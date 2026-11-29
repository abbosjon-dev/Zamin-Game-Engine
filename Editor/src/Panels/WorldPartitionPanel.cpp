#include "WorldPartitionPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Scene/WorldPartition.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scene/SceneManager.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Renderer/Renderer2D.h>
#include <Zamin/Utils/FileSystem.h>
#include <Zamin/Core/MemoryStats.h>
#include <Zamin/Editor/EditorLanguage.h>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <unordered_map>

namespace Zamin {
    namespace {
        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_WORLD_PARTITION") != nullptr;
            std::filesystem::path Project;
            std::string Path = "Worlds/Main.zworld", Error, Message;
            std::weak_ptr<Scene> EditScene;
            bool Overlay = true;
            float CellSize = 64;
            int Axes = 1; // 0: XY (2D), 1: XZ (3D)
            int Frame = 0;
        } s;
        WorldPartition& Partition()
        {
            static WorldPartition partition;
            return partition;
        }
        std::filesystem::path WorldFile()
        {
            if (std::filesystem::path(s.Path).extension() != ".zworld") return {};
            return FileSystem::SafeJoin(Project::GetAssetDirectory(), s.Path);
        }
        void OpenWorld()
        {
            s.Error.clear();
            const auto file = WorldFile();
            if (file.empty() || !Partition().Open(Project::GetAssetDirectory(), file, s.Error))
            {
                if (s.Error.empty()) s.Error = Tr("Asset papkasi ichidagi .zworld yolini kiriting");
                else ZM_ERROR("The world {} could not be opened: {}", s.Path, s.Error);
                Partition().Close();
            }
        }
        std::string CellName(const glm::ivec3& c, uint32_t axes)
        {
            return axes == 3 ? std::format("{}_{}", c.x, c.y) : axes == 5 ? std::format("{}_{}", c.x, c.z) : std::format("{}_{}_{}", c.x, c.y, c.z);
        }
        glm::vec4 StageColor(WorldRuntimeStage stage, float alpha)
        {
            switch (stage)
            {
                case WorldRuntimeStage::Active:    return { .18f, .82f, .52f, alpha };
                case WorldRuntimeStage::Failed:    return { .9f, .3f, .35f, alpha };
                case WorldRuntimeStage::Loading:   return { .3f, .55f, .95f, alpha };
                case WorldRuntimeStage::Building:
                case WorldRuntimeStage::Staging:
                case WorldRuntimeStage::Resolving: return { .95f, .72f, .25f, alpha };
                default:                           return { .45f, .5f, .6f, alpha * .45f };
            }
        }
        double MiB(uint64_t bytes) { return double(bytes) / 1048576.0; }
        template<class... Args>
        void Line(const char* uzbek, Args&&... args)
        {
            ImGui::TextUnformatted(std::vformat(Tr(uzbek), std::make_format_args(args...)).c_str());
        }
        // The grid as squares: the cells' state, the sources (white) - the budget / eviction view.
        void MiniMap(const WorldManifest& manifest, uint32_t axes, const std::function<ImU32(size_t)>& color, const std::vector<glm::dvec3>& sources)
        {
            if (manifest.Cells.empty()) return;
            const int u = 0, v = axes == 3 ? 1 : 2;
            glm::ivec2 lo(INT32_MAX), hi(INT32_MIN);
            for (const auto& c : manifest.Cells)
            {
                lo = glm::min(lo, glm::ivec2(c.Coordinate[u], c.Coordinate[v]));
                hi = glm::max(hi, glm::ivec2(c.Coordinate[u], c.Coordinate[v]));
            }
            const glm::ivec2 span = hi - lo + 1;
            const float size = std::min(ImGui::GetContentRegionAvail().x, 300.0f);
            const float cell = std::clamp(size / float(std::max(span.x, span.y)), 2.0f, 36.0f);
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            auto* draw = ImGui::GetWindowDrawList();
            for (size_t i = 0; i < manifest.Cells.size(); ++i)
            {
                const auto& c = manifest.Cells[i].Coordinate;
                // +v up the screen, as a map
                const float x = origin.x + float(c[u] - lo.x) * cell, y = origin.y + float(hi.y - c[v]) * cell;
                draw->AddRectFilled({ x + .5f, y + .5f }, { x + cell - .5f, y + cell - .5f }, color(i));
            }
            for (const auto& p : sources)
            {
                const float x = origin.x + float((p[u] - manifest.Origin[u]) / manifest.CellSize[u] - lo.x) * cell;
                const float y = origin.y + float(hi.y + 1 - (p[v] - manifest.Origin[v]) / manifest.CellSize[v]) * cell;
                if (x < origin.x || y < origin.y || x > origin.x + cell * float(span.x) || y > origin.y + cell * float(span.y)) continue;
                draw->AddCircleFilled({ x, y }, std::clamp(cell * .35f, 3.0f, 6.0f), IM_COL32(255, 255, 255, 255));
            }
            ImGui::Dummy({ cell * float(span.x), cell * float(span.y) });
            GraphLayout::RecordKey("minimap");
        }
    }

    bool* WorldPartitionPanelOpen() { return &s.Open; }
    WorldPartition& EditorWorldPartition() { return Partition(); }

    WorldPanelResult DrawWorldPartitionPanel(const WorldPanelContext& context)
    {
        WorldPanelResult result;
        auto& partition = Partition();
        // Another project or another edit scene: the cells loaded into the old one are gone with it.
        if (Project::GetActive() && s.Project != Project::GetProjectDirectory())
        {
            s.Project = Project::GetProjectDirectory();
            const auto configured = Project::GetActive()->GetConfig().StreamingWorld;
            s.Path = configured.empty() ? "Worlds/Main.zworld" : configured.generic_string();
            s.EditScene = context.EditScene;
            partition.Close();
            if (!configured.empty()) OpenWorld();
        }
        if (context.EditScene && s.EditScene.lock() != context.EditScene)
        {
            s.EditScene = context.EditScene;
            if (partition.IsOpen()) OpenWorld();
        }
        if (!s.Open) return result;
        ImGui::SetNextWindowSize(ImVec2(520, 820), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->WorkPos.x + ImGui::GetMainViewport()->WorkSize.x - 540, ImGui::GetMainViewport()->WorkPos.y + 60), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(Tr("Dunyo###World"), &s.Open))
        {
            ImGui::End();
            return result;
        }
        GraphLayout::PushScope("world");
        if (!Project::GetActive())
        {
            ImGui::TextDisabled("%s", Tr("Avval loyihani oching."));
            GraphLayout::PopScope();
            ImGui::End();
            return result;
        }
        Scene* scene = context.EditScene.get();
        // ---- the world definition
        ImGui::SetNextItemWidth(-90);
        ImGui::InputText("##worldfile", &s.Path);
        GraphLayout::RecordKey("path");
        ImGui::SameLine();
        if (GraphLayout::Button(Tr("Ochish###Open"))) OpenWorld();
        if (!partition.IsOpen())
        {
            ImGui::SeparatorText(Tr("Sahnadan dunyo###Scene to world"));
            ImGui::TextWrapped("%s", Tr("Sahnaning ildiz obyektlari joylashuviga ko'ra katak fayllariga ajratiladi; kamera, quyosh, UI va streaming manbalari langarda qoladi"));
            ImGui::SetNextItemWidth(120);
            ImGui::InputFloat(Tr("Katak o'lchami###Cell size"), &s.CellSize, 0, 0, "%.0f");
            GraphLayout::Record(Tr("Katak o'lchami###Cell size"));
            s.CellSize = std::clamp(s.CellSize, 1.0f, 4096.0f);
            ImGui::SameLine();
            ImGui::RadioButton("XY (2D)", &s.Axes, 0);
            ImGui::SameLine();
            ImGui::RadioButton("XZ (3D)", &s.Axes, 1);
            ImGui::BeginDisabled(!context.EditMode || !scene);
            if (GraphLayout::Button(Tr("Sahnadan dunyo yaratish###Create world")))
            {
                const auto file = WorldFile();
                const glm::dvec3 size = s.Axes == 0 ? glm::dvec3(s.CellSize, s.CellSize, 1000) : glm::dvec3(s.CellSize, 1000, s.CellSize);
                const glm::dvec3 origin = s.Axes == 0 ? glm::dvec3(0, 0, -500) : glm::dvec3(0, -500, 0);
                if (file.empty()) s.Error = Tr("Asset papkasi ichidagi .zworld yolini kiriting");
                else if (WorldPartition::Create(file, Project::GetActive()->GetConfig().Name, origin, size, s.Axes == 0 ? 3u : 5u, s.Error))
                {
                    OpenWorld();
                    size_t written = 0;
                    const size_t moved = partition.AssignAll(*scene, s.Error);
                    if (s.Error.empty() && partition.Save(*scene, s.Error, &written))
                    {
                        Project::GetActive()->GetConfig().StreamingWorld = s.Path;
                        result.ProjectChanged = true;
                        s.Message = TrFormat("{} obyekt {} katakka ajratildi; loyiha shu dunyoni yuklaydi (sahnani saqlang)", moved, partition.GetManifest().Cells.size());
                    }
                    result.SceneChanged = true;
                }
            }
            ImGui::EndDisabled();
        }
        if (!s.Error.empty()) ImGui::TextColored({ 1, .45f, .4f, 1 }, "%s", s.Error.c_str());
        if (!s.Message.empty()) ImGui::TextColored({ .4f, .9f, .7f, 1 }, "%s", s.Message.c_str());
        ImGui::Checkbox(Tr("Katak to'rini ko'rsatish###Show cell grid"), &s.Overlay);
        GraphLayout::Record(Tr("Katak to'rini ko'rsatish###Show cell grid"));

        WorldStreaming* world = context.Runtime ? context.Runtime->GetWorldStreaming() : nullptr;
        if (partition.IsOpen() && context.EditMode && scene)
        {
            const auto& manifest = partition.GetManifest();
            const auto& policy = partition.GetPolicy();
            if (++s.Frame % 30 == 0) partition.Refresh(*scene); // which loaded cells changed
            ImGui::SeparatorText(Tr("Tahrir rejimi###Edit mode"));
            auto act = [&](auto&& f) {
                s.Error.clear();
                f();
                result.SceneChanged = true;
            };
            if (GraphLayout::Button(Tr("Hammasini yuklash###Load all"))) act([&] { partition.LoadAll(*scene, s.Error); });
            GraphLayout::SameLineIfFits(GraphLayout::ButtonWidth(Tr("Hammasini bo'shatish###Unload all")));
            if (GraphLayout::Button(Tr("Hammasini bo'shatish###Unload all"))) act([&] { partition.UnloadAll(*scene, s.Error); });
            GraphLayout::SameLineIfFits(GraphLayout::ButtonWidth(Tr("Kamera atrofida###Load around camera")));
            if (GraphLayout::Button(Tr("Kamera atrofida###Load around camera")))
                act([&] { partition.LoadAround(*scene, glm::dvec3(context.Camera), policy.LoadRadius, s.Error); });
            if (GraphLayout::Button(Tr("Tanlanganni kataklarga###Assign selection")))
                act([&] { s.Message = TrFormat("{} obyekt kataklarga o'tdi", partition.Assign(*scene, context.Selection, s.Error)); });
            GraphLayout::SameLineIfFits(GraphLayout::ButtonWidth(Tr("Hammasini kataklarga###Assign all")));
            if (GraphLayout::Button(Tr("Hammasini kataklarga###Assign all")))
                act([&] { s.Message = TrFormat("{} obyekt kataklarga o'tdi", partition.AssignAll(*scene, s.Error)); });
            GraphLayout::SameLineIfFits(GraphLayout::ButtonWidth(Tr("Kataklarni saqlash###Save cells")));
            if (GraphLayout::Button(Tr("Kataklarni saqlash###Save cells")))
            {
                size_t written = 0;
                s.Error.clear();
                if (partition.Save(*scene, s.Error, &written)) s.Message = TrFormat("{} katak fayli yozildi", written);
                GraphLayout::RecordValue("world/written", double(written));
                result.SceneChanged = true;
            }
            const auto cells = partition.GetCells();
            size_t loaded = 0, dirty = 0, members = 0;
            uint64_t bytes = 0;
            for (const auto& c : cells)
            {
                loaded += c.Loaded;
                dirty += c.Dirty;
                members += c.Entities;
                bytes += c.FileBytes;
            }
            Line("{} katak | {} yuklangan | {} o'zgargan | {} obyekt | diskda {:.2f} MB", cells.size(), loaded, dirty, members, MiB(bytes));
            GraphLayout::RecordValue("world/cells", double(cells.size()));
            GraphLayout::RecordValue("world/loaded", double(loaded));
            GraphLayout::RecordValue("world/dirty", double(dirty));
            GraphLayout::RecordValue("world/members", double(members));
            ImGui::TextDisabled("%s", Tr("Katakni bosing: yuklash / bo'shatish (o'zgargan bo'lsa avval saqlanadi). Ctrl+S kataklarni ham saqlaydi"));
            std::vector<ImU32> colors;
            for (const auto& c : cells) colors.push_back(c.Dirty ? IM_COL32(236, 160, 60, 255) : c.Loaded ? IM_COL32(46, 190, 130, 255) : IM_COL32(70, 80, 98, 255));
            MiniMap(manifest, policy.AxisMask, [&](size_t i) { return colors[i]; }, { glm::dvec3(context.Camera) });
            if (ImGui::BeginChild("worldcells", { 0, 220 }, ImGuiChildFlags_Borders))
            {
                GraphLayout::RecordRegion("worldcells");
                if (ImGui::BeginTable("cells", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
                {
                    ImGui::TableSetupColumn(Tr("Katak"));
                    ImGui::TableSetupColumn(Tr("Holat"));
                    ImGui::TableSetupColumn(Tr("Obyekt"));
                    ImGui::TableSetupColumn(Tr("Fayl"));
                    ImGui::TableHeadersRow();
                    for (const auto& c : cells)
                    {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        const auto name = CellName(c.Coordinate, policy.AxisMask);
                        if (ImGui::Selectable(std::format("{}  {}##{}", name, c.Layer, name).c_str(), c.Loaded, ImGuiSelectableFlags_SpanAllColumns))
                            act([&] { c.Loaded ? partition.UnloadCell(*scene, c.ID, s.Error) : partition.LoadCell(*scene, c.ID, s.Error); });
                        GraphLayout::RecordKey("cell/" + name);
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(c.Dirty ? Tr("o'zgargan") : c.Loaded ? Tr("yuklangan") : Tr("diskda"));
                        ImGui::TableNextColumn();
                        if (c.Loaded) ImGui::Text("%zu", c.Entities);
                        ImGui::TableNextColumn();
                        ImGui::Text("%.1f KB", double(c.FileBytes) / 1024.0);
                    }
                    ImGui::EndTable();
                }
            }
            ImGui::EndChild();
        }
        // ---- play: the runtime world
        if (world)
        {
            const auto stats = world->GetStats();
            const auto& policy = world->GetPolicy();
            const auto& manifest = world->GetManifest();
            const auto cells = world->GetCells();
            ImGui::SeparatorText(Tr("O'yin: streaming###Runtime streaming"));
            Line("{} manba | {} faol / {} kerak | {} yuklanmoqda | {} xato", stats.Sources, stats.Active, stats.Desired, stats.Building + stats.Loader.Queued + stats.Loader.Reading, stats.Failed);
            Line("Yuklash {} | bo'shatish {} | bekor qilingan {} | ustuvorlik bo'yicha chiqarilgan {}", stats.Activations, stats.Unloads, stats.Cancellations, stats.PriorityEvictions);
            Line("Byudjet CPU: {:.2f} / {:.2f} MB (eng ko'p {:.2f}) | GPU: {:.2f} / {:.2f} MB (eng ko'p {:.2f})", MiB(stats.AccountedCPU), MiB(policy.DeclaredCPUBytes),
                 MiB(stats.PeakAccountedCPU), MiB(stats.AccountedGPU), MiB(policy.DeclaredGPUBytes), MiB(stats.PeakAccountedGPU));
            Line("Heap {:.1f} MB (eng ko'p {:.1f}) | so'ralgan GPU {:.1f} MB | asosiy oqim {:.2f} ms CPU (eng ko'p {:.2f})", MiB(stats.HeapBytes), MiB(stats.PeakHeapBytes),
                 MiB(stats.Residency.RequestedGPUBytes), stats.LastCpuMilliseconds, stats.PeakCpuMilliseconds);
            GraphLayout::RecordValue("world/runtime/active", double(stats.Active));
            GraphLayout::RecordValue("world/runtime/sources", double(stats.Sources));
            GraphLayout::RecordValue("world/runtime/activations", double(stats.Activations));
            GraphLayout::RecordValue("world/runtime/unloads", double(stats.Unloads));
            GraphLayout::RecordValue("world/runtime/cancellations", double(stats.Cancellations));
            GraphLayout::RecordValue("world/runtime/priorityEvictions", double(stats.PriorityEvictions));
            GraphLayout::RecordValue("world/runtime/accountedCPU", double(stats.AccountedCPU));
            GraphLayout::RecordValue("world/runtime/peakAccountedCPU", double(stats.PeakAccountedCPU));
            GraphLayout::RecordValue("world/runtime/budgetCPU", double(policy.DeclaredCPUBytes));
            GraphLayout::RecordValue("world/runtime/peakCpuMs", stats.PeakCpuMilliseconds);
            std::vector<glm::dvec3> sources;
            for (const auto& source : world->GetSources()) sources.push_back(source.Position);
            MiniMap(manifest, policy.AxisMask, [&](size_t i) { return ImGui::ColorConvertFloat4ToU32(ImVec4(StageColor(cells[i].Stage, 1).r, StageColor(cells[i].Stage, 1).g, StageColor(cells[i].Stage, 1).b, cells[i].Stage == WorldRuntimeStage::Dormant ? .45f : 1.f)); }, sources);
            if (ImGui::BeginChild("runtimecells", { 0, 200 }, ImGuiChildFlags_Borders) &&
                ImGui::BeginTable("rcells", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn(Tr("Katak"));
                ImGui::TableSetupColumn(Tr("Bosqich"));
                ImGui::TableSetupColumn(Tr("Ustuvorlik"));
                ImGui::TableSetupColumn("CPU / GPU");
                ImGui::TableSetupColumn(Tr("Y / B / X"));
                ImGui::TableHeadersRow();
                // The wanted / busy cells first, by priority.
                std::vector<size_t> order;
                for (size_t i = 0; i < cells.size(); ++i)
                    if (cells[i].Stage != WorldRuntimeStage::Dormant || cells[i].Desired) order.push_back(i);
                std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return cells[a].Priority < cells[b].Priority; });
                for (auto i : order)
                {
                    const auto& c = cells[i];
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(CellName(manifest.Cells[i].Coordinate, policy.AxisMask).c_str());
                    ImGui::TableNextColumn();
                    const auto color = StageColor(c.Stage, 1);
                    ImGui::TextColored({ color.r, color.g, color.b, 1 }, "%s%s", WorldStreaming::StageName(c.Stage), c.AlwaysLoaded ? " *" : "");
                    ImGui::TableNextColumn();
                    ImGui::Text("%.1f", c.Priority);
                    ImGui::TableNextColumn();
                    ImGui::Text("%.0f / %.0f KB", double(std::max(manifest.Cells[i].DeclaredCPUBytes, c.MeasuredCPUBytes)) / 1024.0, double(std::max(manifest.Cells[i].DeclaredGPUBytes, c.MeasuredGPUBytes)) / 1024.0);
                    ImGui::TableNextColumn();
                    ImGui::Text("%llu / %llu / %llu", (unsigned long long)c.Loads, (unsigned long long)c.Unloads, (unsigned long long)c.Cancellations);
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
        }
        else if (!context.EditMode)
            ImGui::TextDisabled("%s", Tr("O'yinda streaming dunyosi yo'q (loyiha sozlamalari: StreamingWorld)"));
        GraphLayout::RecordRegion("world");
        GraphLayout::PopScope();
        ImGui::End();
        return result;
    }

    void DrawWorldCellOverlay(SceneManager* runtime)
    {
        if (!s.Overlay) return;
        const WorldStreaming* world = runtime ? runtime->GetWorldStreaming() : nullptr;
        const auto& partition = Partition();
        if (!world && !partition.IsOpen()) return;
        const auto& manifest = world ? world->GetManifest() : partition.GetManifest();
        const uint32_t axes = world ? world->GetPolicy().AxisMask : partition.GetPolicy().AxisMask;
        std::vector<glm::vec4> colors;
        if (world)
            for (const auto& c : world->GetCells()) colors.push_back(StageColor(c.Stage, .9f));
        else
            for (const auto& c : partition.GetCells())
                colors.push_back(c.Dirty ? glm::vec4(.95f, .62f, .2f, .95f) : c.Loaded ? glm::vec4(.2f, .85f, .55f, .9f) : glm::vec4(.5f, .56f, .68f, .4f));
        for (size_t i = 0; i < manifest.Cells.size() && i < colors.size(); ++i)
        {
            auto [min, max] = manifest.Bounds(manifest.Cells[i]);
            // Inset a little so neighbours' borders show both colours.
            const double inset = .02 * std::min(manifest.CellSize.x, axes == 3 ? manifest.CellSize.y : manifest.CellSize.z);
            glm::vec3 a, b, c, d;
            if (axes == 3)
            {
                const float z = float(std::clamp(0.0, min.z, max.z));
                a = { min.x + inset, min.y + inset, z };
                b = { max.x - inset, min.y + inset, z };
                c = { max.x - inset, max.y - inset, z };
                d = { min.x + inset, max.y - inset, z };
            }
            else
            {
                const float y = float(std::clamp(0.0, min.y, max.y) + 0.05);
                a = { min.x + inset, y, min.z + inset };
                b = { max.x - inset, y, min.z + inset };
                c = { max.x - inset, y, max.z - inset };
                d = { min.x + inset, y, max.z - inset };
            }
            Renderer2D::DrawLine(a, b, colors[i]);
            Renderer2D::DrawLine(b, c, colors[i]);
            Renderer2D::DrawLine(c, d, colors[i]);
            Renderer2D::DrawLine(d, a, colors[i]);
        }
    }
}
