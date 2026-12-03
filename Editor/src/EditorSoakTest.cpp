// The editor's long-session soak: ZAMIN_EDITOR_SOAK=<seconds> (Tests/soak.py --editor, docs/Quality.md#long-sessions).
// One cycle of ordinary editor work is repeated until the time is up, then the editor closes itself:
//   panels    - every window of the Window menu (and the extra scene views) opened together for a few frames, then
//               put back as they were
//   edit      - an entity moved and duplicated (two undo steps), undone, redone and undone again (the scene ends as
//               it began)
//   play      - Play for ZAMIN_EDITOR_SOAK_PLAY_FRAMES frames (120), Stop
//   external  - (ZAMIN_EDITOR_SOAK_EXTERNAL=1, or =<seconds> to wait longer) the test clicks the toolbar's Play button and then its Stop button
//               itself (xdotool, at the rectangle the layout file - ZAMIN_EDITOR_VISUAL_LAYOUT - gives), the step
//               waits for both (20 s at most)
//   reload    - the game's C++ module loaded again from its file (a hot reload)
//   reimport  - an image of the project written again (same bytes, new time): the asset watcher reimports it
//   world     - with the World panel open (ZAMIN_EDITOR_WORLD_PARTITION=1) on a world: every cell unloaded, then
//               every cell loaded
//   save      - the scene saved (Ctrl+S: its cells too) and an autosave copy written
//   reopen    - the saved scene opened again from its file: the same number of entities must come back
//   scene     - another scene of the project opened, then the soak's own again
// After every cycle a soak sample (ZAMIN_SOAK_FILE / the SOAK log line) with the cycle's counters. The layout file
// gets "soak/cycle", "soak/phase" and "soak/state" values: the test follows the soak (and clicks) through them.
#include "EditorLayer.h"
#include "EditorSoakTest.h"
#include "Panels/NetworkPanel.h"
#include "Panels/PluginsPanel.h"
#include "Panels/TextureResidencyPanel.h"
#include "Panels/VisualGraphLayout.h"
#include "Panels/WorldPartitionPanel.h"
#include "Panels/WorldStreamingPanel.h"

#include <Zamin/Scene/WorldPartition.h>
#include <Zamin/Utils/FileSystem.h>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cstdlib>
#include <format>

namespace Zamin {

    namespace fs = std::filesystem;

    namespace {
        double Since(std::chrono::steady_clock::time_point t)
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
        }
    }

    void EditorLayer::StartSoakTest(double seconds)
    {
        m_SoakTest = std::make_unique<EditorSoakTest>();
        EditorSoakTest& t = *m_SoakTest;
        t.Seconds = std::max(seconds, 1.0);
        if (const char* frames = std::getenv("ZAMIN_EDITOR_SOAK_PLAY_FRAMES"))
            t.PlayFrames = std::clamp(std::atoi(frames), 1, 100000);
        if (const char* external = std::getenv("ZAMIN_EDITOR_SOAK_EXTERNAL"))
        {
            t.External = *external && std::string_view(external) != "0";
            if (const double wait = std::atof(external); wait > 1.0)
                t.ExternalTimeout = wait;
        }
        // Nothing of the run's window docking is kept (as in the smoke test).
        ImGui::GetIO().IniFilename = nullptr;
        // The edits' target: the first root entity with a transform that is not a camera.
        if (m_EditorScene)
            for (auto e : m_EditorScene->GetAllEntitiesWith<TagComponent, TransformComponent>())
            {
                Entity entity{ e, m_EditorScene.get() };
                if (entity.HasComponent<CameraComponent>() || entity.GetName().empty())
                    continue;
                t.EditTarget = entity.GetName();
                break;
            }
        // The image the reimport step writes again (the first PNG of the project), the other scenes (not a world's
        // cells), a prefab, a C++ source and a visual graph for the other steps.
        std::error_code ec;
        t.HomeScene = m_EditorScenePath;
        if (Project::GetActive())
        {
            std::vector<fs::path> files;
            for (auto it = fs::recursive_directory_iterator(Project::GetAssetDirectory(), ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                if (it->is_regular_file(ec))
                    files.push_back(it->path());
            std::sort(files.begin(), files.end());
            for (const fs::path& file : files)
            {
                const std::string ext = file.extension().string();
                if (ext == ".png" && t.ReimportFile.empty())
                    t.ReimportFile = file;
                else if (ext == ".zscene" && file != t.HomeScene && file.parent_path().filename() != "Cells" && t.OtherScenes.size() < 4)
                    t.OtherScenes.push_back(file);
                else if (ext == ".zprefab" && t.Prefab.empty())
                    t.Prefab = Project::GetAssetRelativePath(file);
                else if (ext == ".zgraph" && t.GraphFile.empty())
                    t.GraphFile = file;
            }
            const fs::path source = Project::GetProjectDirectory() / "Source";
            for (auto it = fs::directory_iterator(source, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
                if (it->path().extension() == ".cpp" && t.CodeFile.empty())
                    t.CodeFile = it->path();
        }
        t.Start = std::chrono::steady_clock::now();
        t.Steps = BuildSoakSteps();
        // ZAMIN_EDITOR_SOAK_STEPS=<name>,<name>...: only those steps (the crash tests: "edit,save" saves a changed scene
        // again and again).
        if (const char* only = std::getenv("ZAMIN_EDITOR_SOAK_STEPS"); only && *only)
        {
            const std::string list = std::string(",") + only + ",";
            std::erase_if(t.Steps, [&](const EditorSoakStep& step) { return list.find("," + step.Name + ",") == std::string::npos; });
        }
        ZM_INFO("Editor soak: {:.0f} s of cycles ({} steps each), edit target '{}', reimport '{}', play {} frames{}", t.Seconds, t.Steps.size(),
                t.EditTarget, t.ReimportFile.filename().string(), t.PlayFrames, t.External ? ", external Play / Stop clicks" : "");
    }

    std::vector<EditorSoakStep> EditorLayer::BuildSoakSteps()
    {
        EditorSoakTest& t = *m_SoakTest;
        std::vector<EditorSoakStep> steps;
        // Every window of the Window menu (the smoke test's list, the world / network / plugin / residency windows and
        // the extra scene views) opened together for a few frames, then each put back as it was.
        steps.push_back({ "panels", [this, &t] {
            t.SavedFlags.clear();
            std::vector<bool*> flags;
            for (const auto& [name, flag] : GetWindowToggles())
                if (flag != &m_ShowImGuiDemo)
                    flags.push_back(flag);
            for (bool* flag : { &m_ShowVisualScriptProfiler, PluginsPanelOpen(), NetworkPanelOpen(), WorldStreamingPanelOpen(),
                                TextureResidencyPanelOpen(), WorldPartitionPanelOpen() })
                flags.push_back(flag);
            for (bool* flag : flags)
            {
                t.SavedFlags.emplace_back(flag, *flag);
                *flag = true;
            }
            t.SavedViews.clear();
            for (int i = 0; i < SceneViewSettings::Count; i++)
            {
                t.SavedViews.push_back(m_ViewSettings.SceneViews[i].Open);
                OpenSceneView(i, true);
            }
            t.PanelOpens++;
        }, [this, &t] {
            for (auto& [flag, value] : t.SavedFlags)
                *flag = value;
            t.SavedFlags.clear();
            for (int i = 0; i < (int)t.SavedViews.size(); i++)
                OpenSceneView(i, t.SavedViews[(size_t)i]);
            t.SavedViews.clear();
        }, {}, 10 });
        if (!t.EditTarget.empty())
        {
            const std::string& name = t.EditTarget;
            steps.push_back({ "edit", [this, &t, name] {
                                 ApplyUndoAutomation(std::format("select={0};move={0},0.25,0,0;duplicate", name));
                                 t.Edits += 2;
                             },
                              {}, {}, 3 });
            steps.push_back({ "undo", [this, &t] {
                                 ApplyUndoAutomation("undo=3");
                                 t.Undos += 3;
                             },
                              {}, {}, 3 });
            steps.push_back({ "redo", [this, &t] {
                                 for (int i = 0; i < 3; i++)
                                     Redo();
                                 t.Redos += 3;
                             },
                              {}, {}, 3 });
            steps.push_back({ "undo again", [this, &t] {
                                 ApplyUndoAutomation("undo=3");
                                 t.Undos += 3;
                             },
                              {}, {}, 3 });
        }
        steps.push_back({ "play", [this, &t] {
                             OnScenePlay();
                             t.Plays++;
                         },
                          [this] {
                              if (m_SceneState != SceneState::Edit)
                                  OnSceneStop();
                          },
                          {}, t.PlayFrames });
        if (t.External)
            steps.push_back({ "external", [&t] { t.SawExternalPlay = false; },
                              [this, &t] {
                                  if (t.SawExternalPlay && m_SceneState == SceneState::Edit)
                                      t.ExternalPlays++;
                                  else
                                  {
                                      t.ExternalMissed++;
                                      ZM_WARN("Editor soak: the external Play / Stop clicks did not come (cycle {})", t.Cycles + 1);
                                      if (m_SceneState != SceneState::Edit)
                                          OnSceneStop();
                                  }
                              },
                              [this, &t] {
                                  t.SawExternalPlay |= m_SceneState == SceneState::Play;
                                  return t.SawExternalPlay && m_SceneState == SceneState::Edit;
                              },
                              100000, t.ExternalTimeout });
        if (!Project::GetScriptModulePath().empty() && fs::exists(Project::GetScriptModulePath()))
            steps.push_back({ "reload", [this, &t] {
                                 ReloadScriptModule();
                                 t.Reloads++;
                             },
                              {}, {}, 10 });
        if (!t.ReimportFile.empty())
            steps.push_back({ "reimport", [&t] {
                                 const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(t.ReimportFile);
                                 if (!bytes.empty() && FileSystem::WriteBinaryFile(t.ReimportFile, bytes.data(), bytes.size()))
                                     t.Reimports++;
                             },
                              {}, {}, 90 });
        steps.push_back({ "world", [this, &t] {
                             WorldPartition& partition = EditorWorldPartition();
                             if (!partition.IsOpen() || !m_EditorScene)
                                 return;
                             std::string error;
                             partition.UnloadAll(*m_EditorScene, error);
                             if (!error.empty())
                                 ZM_ERROR("Editor soak: unloading the cells: {}", error);
                             m_SceneHierarchyPanel.GetSelection().Clear();
                             ResetUndoHistory({}, !m_SceneDirty);
                         },
                          [this, &t] {
                              WorldPartition& partition = EditorWorldPartition();
                              if (!partition.IsOpen() || !m_EditorScene)
                                  return;
                              std::string error;
                              partition.LoadAll(*m_EditorScene, error);
                              if (!error.empty())
                                  ZM_ERROR("Editor soak: loading the cells: {}", error);
                              ResetUndoHistory({}, !m_SceneDirty);
                              t.WorldCycles++;
                          },
                          {}, 20 });
        if (!t.Prefab.empty())
            steps.push_back({ "prefab", [this, &t] {
                                 if (OpenPrefabStage(t.Prefab))
                                     t.PrefabStages++;
                             },
                              [this] { DropPrefabStages(); }, {}, 10 });
        if (!t.CodeFile.empty())
            steps.push_back({ "code", [this, &t] {
                                 m_ShowCodeEditor = true;
                                 m_CodeEditorPanel.Open(t.CodeFile, 10);
                             },
                              [this] { m_ShowCodeEditor = false; }, {}, 8 });
        if (!t.GraphFile.empty())
            steps.push_back({ "graph", [this, &t] {
                                 m_ShowVisualGraph = true;
                                 m_VisualGraphPanel.Open(t.GraphFile);
                             },
                              [this] { m_ShowVisualGraph = false; }, {}, 8 });
        steps.push_back({ "save", [this, &t] {
            if (!m_EditorScenePath.empty())
            {
                SaveScene();
                t.Saves++;
            }
            WriteAutosave(true);
        }, {}, {}, 4 });
        // The scene just saved read back from its file (the open scene replaced by it): the same entities must come back.
        steps.push_back({ "reopen", [this, &t] {
            if (m_EditorScenePath.empty() || !m_EditorScene)
                return;
            const size_t before = m_EditorScene->GetRegistry().view<IDComponent>().size();
            const std::filesystem::path path = m_EditorScenePath;
            if (!OpenScene(path) || !m_EditorScene)
            {
                ZM_ERROR("Editor soak: the saved scene {} did not open again", path.string());
                return;
            }
            const size_t after = m_EditorScene->GetRegistry().view<IDComponent>().size();
                             // (A world's cells load on their own schedule after the open: the count is compared without one.)
            if (after != before && !EditorWorldPartition().IsOpen())
                ZM_ERROR("Editor soak: the saved scene came back with {} entities, {} were saved", after, before);
            t.SceneReloads++;
        }, {}, {}, 6 });
        // Another scene of the project opened (the saved one closes), then the soak's own again.
        if (!t.OtherScenes.empty() && !t.HomeScene.empty())
            steps.push_back({ "scene", [this, &t] {
                                 if (OpenScene(t.OtherScenes[t.NextScene++ % t.OtherScenes.size()]))
                                     t.SceneSwitches++;
                             },
                              [this, &t] { OpenScene(t.HomeScene); }, {}, 20 });
        return steps;
    }

    void EditorLayer::UpdateSoakTest()
    {
        if (!m_SoakTest || m_SoakTest->Finished)
            return;
        EditorSoakTest& t = *m_SoakTest;
        if (t.Steps.empty())
        {
            t.Finished = true;
            Application::Get().Close();
            return;
        }
        EditorSoakStep* step = &t.Steps[t.Current];
        if (t.Frame >= 0)
        {
            const bool done = step->Done ? (step->Done() || Since(t.StepStart) >= step->TimeoutSeconds) : t.Frame >= step->Frames;
            if (done)
            {
                if (step->End)
                    step->End();
                t.Frame = -1;
                if (++t.Current >= t.Steps.size())
                {
                    t.Current = 0;
                    t.Cycles++;
                    const uint64_t entities = m_EditorScene ? m_EditorScene->GetRegistry().view<IDComponent>().size() : 0;
                    m_Soak.Sample(m_EditorScene ? m_EditorScene->GetName() : std::string(), entities,
                                  { { "cycle", double(t.Cycles) },
                                    { "plays", double(t.Plays) },
                                    { "external_plays", double(t.ExternalPlays) },
                                    { "external_missed", double(t.ExternalMissed) },
                                    { "reloads", double(t.Reloads) },
                                    { "reimports", double(t.Reimports) },
                                    { "world_cycles", double(t.WorldCycles) },
                                    { "saves", double(t.Saves) },
                                    { "scene_switches", double(t.SceneSwitches) },
                                    { "prefab_stages", double(t.PrefabStages) },
                                    { "panel_opens", double(t.PanelOpens) },
                                    { "scene_reloads", double(t.SceneReloads) },
                                    { "undo_entries", double(m_UndoHistory.GetEntries().size()) },
                                    { "undo_mib", double(m_UndoHistory.GetMemoryUsage()) / (1024.0 * 1024.0) } });
                    if (Since(t.Start) >= t.Seconds)
                    {
                        t.Finished = true;
                        ZM_INFO("Editor soak finished: {} cycles in {:.0f} s ({} plays, {} external, {} missed, {} reloads, {} reimports, {} world "
                                "cycles, {} saves, {} edits, {} undos, {} redos)",
                                t.Cycles, Since(t.Start), t.Plays, t.ExternalPlays, t.ExternalMissed, t.Reloads, t.Reimports, t.WorldCycles, t.Saves,
                                t.Edits, t.Undos, t.Redos);
                        Application::Get().Close();
                        return;
                    }
                }
                step = &t.Steps[t.Current];
            }
        }
        if (t.Frame < 0)
        {
            t.StepStart = std::chrono::steady_clock::now();
            if (step->Begin)
                step->Begin();
            t.Frame = 0;
        }
        t.Frame++;
        GraphLayout::RecordValue("soak/cycle", double(t.Cycles));
        GraphLayout::RecordValue("soak/phase", step->Name);
        GraphLayout::RecordValue("soak/state", std::string(m_SceneState == SceneState::Play ? "play" : m_SceneState == SceneState::Edit ? "edit" : "other"));
    }

}
