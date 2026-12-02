// The content script (ZAMIN_EDITOR_SCRIPT=<file>): the editor runs a list of authoring steps one after another - every
// asset imported, the asset inspector's import settings and material edits applied, entities moved, undo / redo, the
// scene saved, the project's files hashed and the game exported - as a user would with the inspector, the viewport and
// Ctrl+Z / Ctrl+Y. Tests/content_roundtrip_test.py drives the Brookside samples through it; each step writes one line
// "CONTENT <n> <command>: ok|FAILED <why>" to the log and the run ends with "CONTENT done: <steps> steps, <failures>
// failed" (and the editor closes when the script says "quit").
//
// One command per line ('#' starts a comment); a command runs once the steps before it settled (a few frames apart):
//   import-all                        every registered asset loaded through its importer: counts per type, failures
//   asset <path>                      the asset inspector shows that asset (relative to Assets)
//   import <Key=Value,...>            its import settings edited and applied (texture / model / audio), like Apply
//   material <Key=Value,...>          the shown material's values edited and saved, like the material editor's Save
//   select <name> / move <name>,dx,dy,dz   the hierarchy's selection / an entity moved (each its own undo step)
//   heightmap <name>,<picture>        the terrain's "Heightmap import" (PNG 8 / 16-bit or R16, relative to Assets)
//   undo [n] / redo [n]               the editor's Undo / Redo (Ctrl+Z / Ctrl+Y)
//   save                              the scene saved (Ctrl+S)
//   hash <file.json>                  every file of the project (not the caches) hashed into a JSON object
//   export <folder>                   the game exported there (the export thread awaited)
//   remove <path>                     a file or folder of the project removed (a cache: Build/CookCache)
//   history <file.json>               the Undo history's step names written there
//   wait <frames> / quit
#include "EditorLayer.h"
#include "EditorContentScript.h"

#include <Zamin/Asset/SpriteAtlas.h>
#include <Zamin/Asset/TextureAtlas.h>

#include <cstdio>
#include <format>
#include <fstream>
#include <map>
#include <sstream>

namespace Zamin {

    namespace fs = std::filesystem;

    namespace {
        std::string Trim(std::string_view s)
        {
            size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
            return a == std::string_view::npos ? std::string() : std::string(s.substr(a, b - a + 1));
        }

        // "Key=Value,Key=Value" -> pairs (a value may hold ':' for vectors, "0.9:0.2:0.2:1").
        std::vector<std::pair<std::string, std::string>> Pairs(std::string_view text)
        {
            std::vector<std::pair<std::string, std::string>> out;
            while (!text.empty())
            {
                const size_t comma = text.find(',');
                const std::string_view pair = text.substr(0, comma);
                text = comma == std::string_view::npos ? std::string_view() : text.substr(comma + 1);
                if (const size_t eq = pair.find('='); eq != std::string_view::npos)
                    out.emplace_back(Trim(pair.substr(0, eq)), Trim(pair.substr(eq + 1)));
            }
            return out;
        }

        std::vector<float> Numbers(const std::string& value)
        {
            std::vector<float> numbers;
            for (size_t start = 0; start <= value.size();)
            {
                const size_t colon = value.find(':', start);
                numbers.push_back(std::strtof(value.substr(start, colon - start).c_str(), nullptr));
                if (colon == std::string::npos)
                    break;
                start = colon + 1;
            }
            return numbers;
        }

        // Every file of the project but its caches (.zamin, Build) and the editor's scene thumbnails: path -> 64-bit hash.
        std::map<std::string, std::string> HashProject(const fs::path& root)
        {
            std::map<std::string, std::string> files;
            std::error_code ec;
            for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                const std::string name = it->path().filename().string();
                if (it->is_directory(ec))
                {
                    if (name == ".zamin" || (name == "Build" && it->path().parent_path() == root))
                        it.disable_recursion_pending();
                    continue;
                }
                if (!it->is_regular_file(ec) || (name.size() > 1 && name[0] == '.' && name.ends_with(".png")))
                    continue;
                const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(it->path());
                files[fs::relative(it->path(), root, ec).generic_string()] = std::format("{:016x}", HashBytes(bytes.data(), bytes.size()));
            }
            return files;
        }
    }

    void EditorLayer::StartContentScript(const fs::path& file)
    {
        std::ifstream in(file);
        if (!in)
        {
            ZM_ERROR("CONTENT script not found: {}", file.string());
            return;
        }
        m_ContentScript = std::make_unique<EditorContentScript>();
        for (std::string line; std::getline(in, line);)
        {
            line = Trim(line.substr(0, line.find('#')));
            if (!line.empty())
                m_ContentScript->Lines.push_back(line);
        }
        ZM_INFO("CONTENT script: {} steps from {}", m_ContentScript->Lines.size(), file.string());
    }

    void EditorLayer::UpdateContentScript()
    {
        if (!m_ContentScript)
            return;
        EditorContentScript& s = *m_ContentScript;
        if (m_Exporting || (s.Wait > 0 && s.Wait--))
            return;
        if (s.Next >= s.Lines.size())
        {
            ZM_INFO("CONTENT done: {} steps, {} failed", s.Steps, s.Failures);
            m_ContentScript.reset();
            return;
        }
        const std::string line = s.Lines[s.Next++];
        const size_t space = line.find(' ');
        const std::string command = line.substr(0, space);
        const std::string argument = space == std::string::npos ? std::string() : Trim(std::string_view(line).substr(space + 1));
        s.Steps++;
        s.Wait = 4; // the next step a few frames later (reimports, the inspector's sync, the undo tracking)
        std::string error;
        AssetRegistry* registry = Project::GetActive() ? Project::GetAssetRegistry() : nullptr;

        if (command == "wait")
            s.Wait = std::max(1, std::atoi(argument.c_str()));
        else if (command == "import-all")
        {
            if (!registry)
                error = "no project";
            else
            {
                std::map<std::string, int> counts;
                int failed = 0;
                for (const AssetMetadata* meta : registry->GetAssets())
                {
                    const fs::path file = registry->ToFileSystemPath(meta->RelativePath);
                    bool ok = true;
                    switch (meta->Type)
                    {
                        case AssetType::Texture:         ok = TextureLibrary::Load(file) != nullptr; break;
                        case AssetType::Model:           ok = Model::Load(file) != nullptr; break;
                        case AssetType::Material:        ok = MaterialLibrary::Load(file) != nullptr; break;
                        case AssetType::Audio:           ok = AudioClip::GetInfo(file).Valid; break;
                        case AssetType::SpriteAnimation: ok = SpriteClipLibrary::Load(file) != nullptr; break;
                        case AssetType::VisualGraph:     ok = Visual::ReadGraphJson(file).is_object(); break;
                        case AssetType::Scene:
                        {
                            Ref<Scene> probe = CreateRef<Scene>();
                            ok = SceneSerializer(probe).Deserialize(file);
                            break;
                        }
                        default: break;
                    }
                    ok = ok && !AssetImportLog::HasError(file);
                    counts[AssetTypes::GetKey(meta->Type)]++;
                    if (!ok)
                    {
                        failed++;
                        ZM_ERROR("CONTENT import failed: {}", meta->RelativePath);
                    }
                }
                // Sprite atlases: the pages are what their sources make (nothing stale).
                int atlases = 0;
                std::error_code ec;
                const fs::path assets = Project::GetAssetDirectory();
                for (auto it = fs::recursive_directory_iterator(assets, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                    if (it->is_regular_file(ec) && FileSystem::HasExtension(it->path(), SpriteAtlasDefinition::Extension))
                    {
                        atlases++;
                        if (SpriteAtlas::IsStale(assets, it->path()))
                        {
                            failed++;
                            ZM_ERROR("CONTENT atlas is stale: {}", FileSystem::RelativePath(it->path(), assets));
                        }
                    }
                std::string summary;
                for (const auto& [type, count] : counts)
                    summary += std::format("{}={} ", type, count);
                ZM_INFO("CONTENT imported: {}Atlas={} total={} failed={}", summary, atlases, registry->GetCount(), failed);
                if (failed)
                    error = std::format("{} assets failed to import", failed);
            }
        }
        else if (command == "asset")
        {
            const fs::path file = Project::GetAssetFileSystemPath(argument);
            std::error_code ec;
            if (!fs::exists(file, ec))
                error = "no such asset";
            else
            {
                // As a click in the content browser: the inspector shows the file instead of the selected entity.
                m_ContentBrowserPanel.Reveal({ file.lexically_normal() });
                m_AssetInspectorPanel.SetAsset(file.lexically_normal());
                m_SceneHierarchyPanel.AcknowledgeSelection();
                m_ShowInspector = true;
                s.Wait = 8; // the inspector loads it while it draws
            }
        }
        else if (command == "import")
        {
            if (!m_AssetInspectorPanel.HasAsset())
                error = "no asset shown";
            else
            {
                AssetImportSettings import;
                AssetImporter::WriteTextureSettings(m_AssetInspectorPanel.GetEditedTextureSettings(), import);
                AssetImporter::WriteModelSettings(m_AssetInspectorPanel.GetEditedModelSettings(), import);
                AssetImporter::WriteAudioSettings(m_AssetInspectorPanel.GetEditedAudioSettings(), import);
                for (const auto& [key, value] : Pairs(argument))
                {
                    char* end = nullptr;
                    const double number = std::strtod(value.c_str(), &end);
                    if (value == "true" || value == "false")
                        import.SetBool(key, value == "true");
                    else if (end && *end == '\0' && !value.empty())
                        import.SetNumber(key, number);
                    else
                        import.SetString(key, value);
                }
                m_AssetInspectorPanel.GetEditedTextureSettings() = AssetImporter::ReadTextureSettings(import);
                m_AssetInspectorPanel.GetEditedModelSettings() = AssetImporter::ReadModelSettings(import);
                m_AssetInspectorPanel.GetEditedAudioSettings() = AssetImporter::ReadAudioSettings(import);
                if (!m_AssetInspectorPanel.Apply())
                    error = "nothing applied (the settings did not change, or the asset is unknown)";
                s.Wait = 10;
            }
        }
        else if (command == "material")
        {
            MaterialData* d = m_AssetInspectorPanel.GetEditedMaterial();
            if (!d)
                error = "no material shown";
            else
            {
                for (const auto& [key, value] : Pairs(argument))
                {
                    const std::vector<float> n = Numbers(value);
                    auto at = [&](size_t i) { return n[std::min(i, n.size() - 1)]; };
                    if (key == "Metallic") d->Metallic = at(0);
                    else if (key == "Roughness") d->Roughness = at(0);
                    else if (key == "NormalStrength") d->NormalStrength = at(0);
                    else if (key == "EmissionStrength") d->EmissionStrength = at(0);
                    else if (key == "Albedo") d->Albedo = { at(0), at(1), at(2), n.size() > 3 ? at(3) : 1.0f };
                    else if (key == "Emission") d->Emission = { at(0), at(1), at(2) };
                    else if (key == "Tiling") d->Tiling = { at(0), at(1) };
                    else if (key == "Offset") d->Offset = { at(0), at(1) };
                    else error = "unknown field " + key;
                }
                m_AssetInspectorPanel.ApplyMaterialEdit();
                if (error.empty() && !m_AssetInspectorPanel.SaveMaterial())
                    error = "the material was not saved";
            }
        }
        else if (command == "select" || command == "move")
        {
            if (!m_EditorScene || m_SceneState != SceneState::Edit)
                error = "not editing a scene";
            else
            {
                const std::string name = argument.substr(0, argument.find(','));
                if (!m_EditorScene->FindEntityByName(name))
                    error = "no entity named " + name;
                else
                    ApplyUndoAutomation(command + "=" + argument);
            }
        }
        else if (command == "heightmap")
        {
            // The terrain panel's "Heightmap import": the entity's terrain takes the picture's heights (an undo step).
            const size_t comma = argument.find(',');
            Entity entity = m_EditorScene && comma != std::string::npos ? m_EditorScene->FindEntityByName(argument.substr(0, comma)) : Entity();
            if (!entity || !entity.HasComponent<TerrainComponent>() || m_SceneState != SceneState::Edit)
                error = "no terrain entity named " + argument.substr(0, comma);
            else if (std::string why; !TerrainTools::ImportHeightmap(entity.GetComponent<TerrainComponent>(),
                                                                     Project::GetAssetFileSystemPath(argument.substr(comma + 1)), why))
                error = why;
            else
            {
                MarkDirty("Heightmap import");
                CommitUndo();
            }
        }
        else if (command == "undo" || command == "redo")
        {
            for (int i = std::max(1, std::atoi(argument.c_str())); i > 0; i--)
            {
                if (command == "undo" ? !m_UndoHistory.CanUndo() && !m_PendingUndo : !m_UndoHistory.CanRedo())
                {
                    error = "nothing to " + command;
                    break;
                }
                command == "undo" ? Undo() : Redo();
            }
            s.Wait = 10;
        }
        else if (command == "save")
        {
            SaveScene();
            if (m_SceneDirty)
                error = "the scene was not saved";
        }
        else if (command == "hash" || command == "history")
        {
            std::string json = "{\n";
            if (command == "hash")
            {
                const auto files = HashProject(Project::GetProjectDirectory());
                size_t i = 0;
                for (const auto& [path, hash] : files)
                    json += std::format("  \"{}\": \"{}\"{}\n", path, hash, ++i < files.size() ? "," : "");
            }
            else
            {
                json += std::format("  \"Current\": {},\n  \"Steps\": [", m_UndoHistory.GetCurrentIndex());
                const auto& entries = m_UndoHistory.GetEntries();
                for (size_t i = 0; i < entries.size(); i++)
                {
                    std::string name;
                    for (char c : entries[i].Name)
                        name += c == '"' || c == '\\' ? std::string("\\") + c : std::string(1, c);
                    json += std::format("{}\n    {{ \"Name\": \"{}\", \"Files\": {} }}", i ? "," : "", name, entries[i].Files.size());
                }
                json += "\n  ]\n";
            }
            json += "}\n";
            if (!FileSystem::WriteTextFile(argument, json))
                error = "could not write " + argument;
        }
        else if (command == "export")
        {
            BuildGame(argument);
            if (!m_Exporting && !m_ExportThread.joinable())
                error = "the export did not start";
            s.Wait = 2; // UpdateContentScript waits while m_Exporting
        }
        else if (command == "remove")
        {
            // A cache of the project (Build/CookCache ...) removed between steps: a path inside the project only.
            const fs::path root = Project::GetProjectDirectory();
            const fs::path target = FileSystem::SafeJoin(root, argument);
            std::error_code ec;
            if (target.empty() || argument.empty() || !FileSystem::IsSubPathOnDisk(target, root))
                error = "not a path inside the project";
            else
                fs::remove_all(target, ec);
            if (ec)
                error = ec.message();
        }
        else if (command == "quit")
        {
            ZM_INFO("CONTENT done: {} steps, {} failed", s.Steps, s.Failures);
            m_ContentScript.reset();
            Application::Get().Close();
            return;
        }
        else
            error = "unknown command";

        if (error.empty())
            ZM_INFO("CONTENT {} {}: ok", s.Next, line);
        else
        {
            s.Failures++;
            ZM_ERROR("CONTENT {} {}: FAILED {}", s.Next, line, error);
        }
    }

}
