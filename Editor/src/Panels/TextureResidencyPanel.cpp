#include "TextureResidencyPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Asset/AssetHotReload.h>
#include <Zamin/Asset/AssetImporter.h>
#include <Zamin/Asset/AssetRegistry.h>
#include <Zamin/Asset/ImportSettingsHistory.h>
#include <Zamin/Core/Log.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Renderer/Quality.h>
#include <Zamin/Renderer/TextureStreaming.h>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace Zamin {
    namespace fs = std::filesystem;
    namespace {
        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_TEXTURE_RESIDENCY") != nullptr;
            std::string Filter;
            int Show = 0;          // 0 all, 1 streaming, 2 below wanted, 3 in flight, 4 pinned
            int Sort = 0;          // 0 bytes, 1 name, 2 priority, 3 resident mip
            std::string Selected;  // absolute path of the selected texture
            TextureImportSettings Saved, Edit;
            std::string SettingsFor;
            std::string Status;
            bool StatusError = false;
            bool Focused = false;
            bool SelectFromEnvironment = std::getenv("ZAMIN_EDITOR_TEXTURE_SELECT") != nullptr;
            ImportSettingsHistory History;
        };
        State& S()
        {
            static State s;
            return s;
        }

        std::string MiB(uint64_t bytes) { return std::format("{:.1f} MiB", double(bytes) / 1048576.0); }
        std::string Bytes(uint64_t bytes)
        {
            if (bytes >= (1ull << 20)) return MiB(bytes);
            if (bytes >= 1024) return std::format("{:.1f} KiB", double(bytes) / 1024.0);
            return std::format("{} B", bytes);
        }

        // The asset-relative path of a texture file, or its file name outside the project.
        std::string Relative(const std::string& path)
        {
            if (Project::GetActive())
                if (std::string relative = Project::GetAssetRelativePath(path); !relative.empty()) return relative;
            return fs::path(path).filename().string();
        }

        const AssetMetadata* Meta(const std::string& path)
        {
            AssetRegistry* registry = Project::GetActive() ? Project::GetAssetRegistry() : nullptr;
            return registry ? registry->Find(fs::path(path)) : nullptr;
        }

        // What changed between two settings, for the history's step names.
        std::string Describe(const TextureImportSettings& a, const TextureImportSettings& b)
        {
            std::vector<std::string> parts;
            if (a.MaxSize != b.MaxSize) parts.push_back(b.MaxSize ? std::format("max size {}", b.MaxSize) : std::string("no size limit"));
            if (a.Compression != b.Compression) parts.push_back(std::format("compression {}", AssetImporter::GetCompressionKey(b.Compression)));
            if (a.Streaming != b.Streaming) parts.push_back(b.Streaming ? "streaming on" : "streaming off");
            if (a.SRGB != b.SRGB) parts.push_back(b.SRGB ? "sRGB on" : "sRGB off");
            if (a.Mipmaps != b.Mipmaps) parts.push_back(b.Mipmaps ? "mipmaps on" : "mipmaps off");
            if (a.Filter != b.Filter) parts.push_back(std::format("filter {}", AssetImporter::GetFilterKey(b.Filter)));
            if (a.Wrap != b.Wrap) parts.push_back(std::format("wrap {}", AssetImporter::GetWrapKey(b.Wrap)));
            std::string text;
            for (size_t i = 0; i < parts.size(); i++) text += (i ? ", " : "") + parts[i];
            return text.empty() ? std::string("import settings") : text;
        }

        // Writes `import` into the asset's .zmeta and reimports it (every texture made from the file updates in place).
        bool WriteAndReimport(const std::string& asset, const AssetImportSettings& import, std::string& error)
        {
            AssetRegistry* registry = Project::GetActive() ? Project::GetAssetRegistry() : nullptr;
            const AssetMetadata* meta = registry ? registry->Find(fs::path(asset)) : nullptr;
            if (!meta)
            {
                error = "the texture is not an asset of the project";
                return false;
            }
            const fs::path file = registry->ToFileSystemPath(meta->RelativePath);
            if (!registry->SetImportSettings(meta->Handle, import))
            {
                error = "the .zmeta file could not be written";
                return false;
            }
            bool failed = false;
            AssetHotReload::ReloadAsset(file, &failed);
            if (failed)
            {
                error = "saved, but the reimport failed - see the console";
                return false;
            }
            return true;
        }

        void Apply(State& s)
        {
            const AssetMetadata* meta = Meta(s.Selected);
            if (!meta) return;
            ImportSettingsHistory::Step step;
            step.Asset = meta->RelativePath;
            step.Before = meta->Import;
            step.After = meta->Import;
            AssetImporter::WriteTextureSettings(s.Edit, step.After);
            step.Name = std::format("{}: {}", fs::path(meta->RelativePath).filename().string(), Describe(s.Saved, s.Edit));
            std::string error;
            const std::string name = step.Name;
            const AssetImportSettings after = step.After;
            if (!WriteAndReimport(step.Asset, after, error))
            {
                s.Status = error;
                s.StatusError = true;
                return;
            }
            s.History.Push(std::move(step));
            s.Saved = s.Edit;
            s.Status = "Applied and reimported: " + name;
            s.StatusError = false;
            ZM_INFO("Texture import settings applied: {}", name);
        }

        bool Move(bool undo)
        {
            State& s = S();
            auto step = undo ? s.History.Undo() : s.History.Redo();
            if (!step) return false;
            std::string error;
            const bool ok = WriteAndReimport(step->Asset, undo ? step->Before : step->After, error);
            s.Status = ok ? std::format("{}: {}", undo ? "Undone" : "Redone", step->Name) : error;
            s.StatusError = !ok;
            s.SettingsFor.clear(); // the fields read the file again
            ZM_INFO("Texture import settings {}: {}", undo ? "undone" : "redone", step->Name);
            return ok;
        }

        void Legend()
        {
            const struct { int Delta; bool Streamed; const char* Text; } items[] = {
                { 0, true, "at the wanted mip" }, { -1, true, "finer (kept while there is room)" }, { 1, true, "one mip coarser" },
                { 2, true, "two or more coarser" }, { 0, false, "not streamed" } };
            for (const auto& item : items)
            {
                const glm::vec4 c = TextureStreaming::DebugColor(item.Delta, item.Streamed);
                ImGui::ColorButton(item.Text, ImVec4(c.r, c.g, c.b, 1.0f), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop, ImVec2(12, 12));
                ImGui::SameLine();
                ImGui::TextUnformatted(item.Text);
            }
        }
    }

    bool* TextureResidencyPanelOpen() { return &S().Open; }
    ImportSettingsHistory& TextureImportHistory() { return S().History; }
    bool UndoTextureImport() { return Move(true); }
    bool RedoTextureImport() { return Move(false); }
    bool TextureResidencyPanelFocused() { return S().Open && S().Focused; }

    TextureResidencyResult DrawTextureResidencyPanel()
    {
        TextureResidencyResult result;
        State& s = S();
        s.Focused = false;
        if (!s.Open) return result;
        ImGui::SetNextWindowSize(ImVec2(760, 820), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(ImGui::GetMainViewport()->WorkPos.x + ImGui::GetMainViewport()->WorkSize.x - 790, ImGui::GetMainViewport()->WorkPos.y + 50),
                                ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Texture Residency###TextureResidency", &s.Open))
        {
            ImGui::End();
            return result;
        }
        s.Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        GraphLayout::PushScope("residency");
        const TextureStreaming::Stats stats = TextureStreaming::GetStats();
        std::vector<TextureStreaming::TextureInfo> textures = TextureStreaming::Inspect();

        // ---- the budget
        const int level = Quality::GetLevel();
        ImGui::TextUnformatted(std::format("Quality level: {}", level >= 0 ? Quality::GetLevelName() : std::string("none (no project)")).c_str());
        if (level >= 0 && Project::GetActive())
        {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(140);
            int budget = Quality::GetActive().TextureBudgetMiB;
            if (ImGui::InputInt("Budget (MiB)###budget", &budget, 16, 128))
            {
                // The active level's budget (Project settings > Quality keeps it per level).
                QualitySettings settings = Quality::GetSettings();
                settings.Levels[size_t(level)].TextureBudgetMiB = std::clamp(budget, 0, QualityLevel::MaxTextureBudgetMiB);
                Quality::SetSettings(settings, true);
                Project::GetActive()->GetConfig().Quality = settings;
                result.ProjectChanged = true;
            }
            GraphLayout::Record("Budget (MiB)###budget");
        }
        const uint64_t used = stats.ResidentBytes + stats.TransientBytes;
        if (stats.Budget)
        {
            const float fraction = float(double(used) / double(stats.Budget));
            const bool over = used > stats.Budget;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, over ? ImVec4(0.85f, 0.25f, 0.2f, 1.0f) : fraction > 0.9f ? ImVec4(0.9f, 0.7f, 0.2f, 1.0f)
                                                                                                          : ImVec4(0.25f, 0.65f, 0.35f, 1.0f));
            ImGui::ProgressBar(std::min(1.0f, fraction), ImVec2(-FLT_MIN, 22),
                               std::format("{} / {} ({:.0f}%)", MiB(used), MiB(stats.Budget), fraction * 100.0f).c_str());
            ImGui::PopStyleColor();
        }
        else
            ImGui::ProgressBar(0.0f, ImVec2(-FLT_MIN, 22), std::format("{} resident - no budget (textures load whole)", MiB(used)).c_str());
        GraphLayout::RecordKey("budget-bar");
        ImGui::TextDisabled("%s", std::format("wanted {}  |  peak {}  |  {} textures, {} streaming in, {} below wanted, {} at minimum",
                                              MiB(stats.WantedBytes), MiB(stats.PeakBytes), stats.Textures, stats.InFlight, stats.BelowWanted,
                                              stats.AtMinimum).c_str());
        ImGui::TextDisabled("%s", std::format("uploads {} last frame  |  {} streamed in, {} dropped, {} failed  |  update {:.2f} ms (max {:.2f})",
                                              Bytes(stats.LastFrameUploadBytes), stats.StreamedIn, stats.Dropped, stats.Failed,
                                              stats.LastUpdateMilliseconds, stats.MaxUpdateMilliseconds).c_str());
        if (stats.OverBudgetFrames)
            ImGui::TextColored(ImVec4(0.95f, 0.5f, 0.4f, 1.0f), "%s",
                               std::format("{} frames ended over the budget (while mips were dropped after a budget cut, or the minimum mips alone do not fit)",
                                           stats.OverBudgetFrames).c_str());
        GraphLayout::RecordValue("residency/resident-bytes", double(stats.ResidentBytes));
        GraphLayout::RecordValue("residency/transient-bytes", double(stats.TransientBytes));
        GraphLayout::RecordValue("residency/budget-bytes", double(stats.Budget));
        GraphLayout::RecordValue("residency/peak-bytes", double(stats.PeakBytes));
        GraphLayout::RecordValue("residency/textures", double(stats.Textures));
        GraphLayout::RecordValue("residency/over-budget-frames", double(stats.OverBudgetFrames));
        GraphLayout::RecordValue("residency/below-wanted", double(stats.BelowWanted));

        bool debug = TextureStreaming::IsDebugView();
        if (ImGui::Checkbox("Mip debug view in the viewport###debug-view", &debug))
            TextureStreaming::SetDebugView(debug);
        GraphLayout::Record("Mip debug view in the viewport###debug-view");
        if (debug)
            Legend();

        // ---- the list
        ImGui::SeparatorText("Textures");
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("###filter", "Filter by name", &s.Filter);
        GraphLayout::RecordKey("filter");
        ImGui::SameLine();
        const char* shows[] = { "All", "Streaming", "Below wanted", "Streaming in", "Pinned" };
        ImGui::SetNextItemWidth(140);
        ImGui::Combo("###show", &s.Show, shows, IM_ARRAYSIZE(shows));
        GraphLayout::RecordKey("show");
        ImGui::SameLine();
        const char* sorts[] = { "Largest first", "Name", "Priority", "Resident mip" };
        ImGui::SetNextItemWidth(140);
        ImGui::Combo("###sort", &s.Sort, sorts, IM_ARRAYSIZE(sorts));
        GraphLayout::RecordKey("sort");
        std::string filter = s.Filter;
        std::transform(filter.begin(), filter.end(), filter.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        std::vector<const TextureStreaming::TextureInfo*> rows;
        for (const auto& t : textures)
        {
            std::string name = Relative(t.Name);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (!filter.empty() && name.find(filter) == std::string::npos) continue;
            if ((s.Show == 1 && t.Pinned) || (s.Show == 2 && (t.Pinned || t.Resident <= t.Wanted)) || (s.Show == 3 && !t.InFlight) || (s.Show == 4 && !t.Pinned))
                continue;
            rows.push_back(&t);
        }
        std::sort(rows.begin(), rows.end(), [&](const auto* a, const auto* b) {
            switch (s.Sort)
            {
                case 1: return a->Name < b->Name;
                case 2: return a->Priority != b->Priority ? a->Priority > b->Priority : a->Name < b->Name;
                case 3: return a->Resident != b->Resident ? a->Resident < b->Resident : a->Name < b->Name;
                default: return a->ResidentBytes != b->ResidentBytes ? a->ResidentBytes > b->ResidentBytes : a->Name < b->Name;
            }
        });
        if (s.SelectFromEnvironment && Project::GetActive())
            if (const char* wanted = std::getenv("ZAMIN_EDITOR_TEXTURE_SELECT"))
                for (const auto& t : textures)
                    if (Relative(t.Name) == wanted)
                    {
                        s.Selected = t.Name;
                        s.SelectFromEnvironment = false;
                    }
        const float tableHeight = std::max(160.0f, ImGui::GetContentRegionAvail().y * 0.5f);
        if (ImGui::BeginTable("###textures", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable,
                              ImVec2(0, tableHeight)))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Texture", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 78);
            ImGui::TableSetupColumn("Format", ImGuiTableColumnFlags_WidthFixed, 52);
            ImGui::TableSetupColumn("Resident", ImGuiTableColumnFlags_WidthFixed, 58);
            ImGui::TableSetupColumn("Wanted", ImGuiTableColumnFlags_WidthFixed, 52);
            ImGui::TableSetupColumn("Target", ImGuiTableColumnFlags_WidthFixed, 48);
            ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 74);
            ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 86);
            ImGui::TableHeadersRow();
            for (const auto* t : rows)
            {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const std::string name = Relative(t->Name);
                if (ImGui::Selectable(std::format("{}###row{}", name, t->Name).c_str(), s.Selected == t->Name, ImGuiSelectableFlags_SpanAllColumns))
                    s.Selected = t->Name;
                GraphLayout::RecordKey("row/" + fs::path(t->Name).filename().string());
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", t->Name.c_str());
                auto mipText = [&](uint8_t mip) {
                    return std::format("{} ({})", mip, std::max(TextureBytes::LevelSize(t->Width, mip), TextureBytes::LevelSize(t->Height, mip)));
                };
                ImGui::TableNextColumn();
                ImGui::Text("%u x %u", t->Width, t->Height);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(TextureBytes::FormatName(t->Format));
                ImGui::TableNextColumn();
                const glm::vec4 c = TextureStreaming::DebugColor(int(t->Resident) - int(t->Wanted), !t->Pinned);
                ImGui::TextColored(ImVec4(c.r, c.g, c.b, 1.0f), "%s", mipText(t->Resident).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(t->Pinned ? "-" : mipText(t->Wanted).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(t->Pinned ? "-" : std::to_string(t->Target).c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(Bytes(t->ResidentBytes).c_str());
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", std::format("resident {}\nwanted {}\nwhole {}", Bytes(t->ResidentBytes), Bytes(t->WantedBytes), Bytes(t->FullBytes)).c_str());
                ImGui::TableNextColumn();
                const char* state = t->Failed ? "failed" : t->Pinned ? "pinned" : t->InFlight ? "streaming" : t->Resident == t->MinMip && t->Wanted < t->MinMip ? "minimum"
                                  : t->Resident > t->Wanted ? "budget" : "ok";
                ImGui::TextUnformatted(state);
            }
            ImGui::EndTable();
        }
        GraphLayout::RecordValue("residency/rows", double(rows.size()));

        // ---- the selected texture's import settings
        ImGui::SeparatorText("Import settings");
        const AssetMetadata* meta = s.Selected.empty() ? nullptr : Meta(s.Selected);
        if (!meta)
            ImGui::TextDisabled("%s", s.Selected.empty() ? "Select a texture above." : "This texture is not an asset of the project.");
        else
        {
            const TextureImportSettings saved = AssetImporter::ReadTextureSettings(meta->Import);
            if (s.SettingsFor != s.Selected || !(saved == s.Saved))
            {
                // Another texture, or its .zmeta changed (undo, an edit elsewhere): the fields follow unless they hold edits.
                if (s.SettingsFor != s.Selected || s.Edit == s.Saved) s.Edit = saved;
                s.Saved = saved;
                s.SettingsFor = s.Selected;
            }
            ImGui::TextUnformatted(meta->RelativePath.c_str());
            GraphLayout::RecordValue("residency/selected", meta->RelativePath);
            const uint32_t sizes[] = { 0, 4096, 2048, 1024, 512, 256, 128, 64, 32 };
            const char* sizeNames[] = { "No limit", "4096", "2048", "1024", "512", "256", "128", "64", "32" };
            int sizeIndex = 0;
            for (int i = 0; i < IM_ARRAYSIZE(sizes); i++)
                if (sizes[i] == s.Edit.MaxSize) sizeIndex = i;
            ImGui::SetNextItemWidth(160);
            // (combos of recorded items: the GUI tests click an entry by its key, e.g. residency/max-size/512)
            if (ImGui::BeginCombo("Max size###max-size", sizeNames[sizeIndex]))
            {
                for (int i = 0; i < IM_ARRAYSIZE(sizes); i++)
                {
                    if (ImGui::Selectable(sizeNames[i], i == sizeIndex)) s.Edit.MaxSize = sizes[i];
                    GraphLayout::RecordKey(std::string("max-size/") + sizeNames[i]);
                }
                ImGui::EndCombo();
            }
            GraphLayout::Record("Max size###max-size");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("The largest size it is ever resident and cooked at: larger mip levels are never loaded.");
            const TextureCompression compressions[] = { TextureCompression::Auto, TextureCompression::None, TextureCompression::BC1, TextureCompression::BC3,
                                                        TextureCompression::BC4, TextureCompression::BC5 };
            int compression = int(std::find(std::begin(compressions), std::end(compressions), s.Edit.Compression) - std::begin(compressions));
            const char* compressionNames[6];
            for (int i = 0; i < 6; i++) compressionNames[i] = AssetImporter::GetCompressionName(compressions[i]);
            ImGui::SetNextItemWidth(260);
            if (ImGui::BeginCombo("Compression (cook)###compression", compressionNames[compression]))
            {
                for (int i = 0; i < 6; i++)
                {
                    if (ImGui::Selectable(compressionNames[i], i == compression)) s.Edit.Compression = compressions[i];
                    GraphLayout::RecordKey(std::string("compression/") + AssetImporter::GetCompressionKey(compressions[i]));
                }
                ImGui::EndCombo();
            }
            GraphLayout::Record("Compression (cook)###compression");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("What the export cooks: Auto - BC1 opaque, BC3 with alpha, BC4 one channel for mip-mapped, linear textures; "
                                  "None - lossless. The editor shows the source.");
            ImGui::Checkbox("Streaming###streaming", &s.Edit.Streaming);
            GraphLayout::Record("Streaming###streaming");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Small mips first, larger ones as its on-screen size asks for them, dropped under the budget. Off: always whole.");
            ImGui::SameLine();
            ImGui::Checkbox("sRGB###srgb", &s.Edit.SRGB);
            GraphLayout::Record("sRGB###srgb");
            ImGui::SameLine();
            ImGui::Checkbox("Mipmaps###mipmaps", &s.Edit.Mipmaps);
            GraphLayout::Record("Mipmaps###mipmaps");
            ImGui::SameLine();
            bool nearest = s.Edit.Filter == TextureFilter::Nearest;
            if (ImGui::Checkbox("Nearest filter###nearest", &nearest))
                s.Edit.Filter = nearest ? TextureFilter::Nearest : TextureFilter::Linear;
            GraphLayout::Record("Nearest filter###nearest");

            const bool changed = !(s.Edit == s.Saved);
            ImGui::BeginDisabled(!changed);
            if (GraphLayout::Button("Apply###apply")) Apply(s);
            ImGui::SameLine();
            if (GraphLayout::Button("Revert###revert")) s.Edit = s.Saved;
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (GraphLayout::Button("Reimport###reimport"))
            {
                bool failed = false;
                AssetHotReload::ReloadAsset(fs::path(s.Selected), &failed);
                s.Status = failed ? "The reimport failed - see the console" : "Reimported";
                s.StatusError = failed;
            }
        }
        const ImportSettingsHistory& history = s.History;
        ImGui::BeginDisabled(!history.CanUndo());
        if (GraphLayout::Button("Undo###undo")) UndoTextureImport();
        ImGui::EndDisabled();
        if (history.PeekUndo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Undo (Ctrl+Z): %s", history.PeekUndo()->Name.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(!history.CanRedo());
        if (GraphLayout::Button("Redo###redo")) RedoTextureImport();
        ImGui::EndDisabled();
        if (history.PeekRedo() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Redo (Ctrl+Y): %s", history.PeekRedo()->Name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", std::format("{} step(s)", history.GetCurrent()).c_str());
        GraphLayout::RecordValue("residency/history", double(history.GetCurrent()));
        if (!s.Status.empty())
        {
            if (s.StatusError)
                ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1.0f), "%s", s.Status.c_str());
            else
                ImGui::TextColored(ImVec4(0.5f, 0.85f, 0.6f, 1.0f), "%s", s.Status.c_str());
        }
        GraphLayout::PopScope();
        ImGui::End();
        return result;
    }
}
