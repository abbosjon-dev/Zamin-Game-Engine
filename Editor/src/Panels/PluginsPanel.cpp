#include "PluginsPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Core/Log.h>
#include <Zamin/ImGui/Icons.h>
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Plugin/PluginManager.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Utils/PlatformUtils.h>
#include <imgui.h>
#include <imgui_stdlib.h>
#include <algorithm>
#include <cstdlib>
#include <format>
#include <string>
#include <vector>

namespace Zamin {
    namespace {
        enum class Action { None, Unload, Disable };
        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_PLUGINS") != nullptr;
            std::string Selected;
            std::string Message;      // the last action's result
            bool MessageError = false;
            // An unload / disable that waits for the user: the open scene uses the plugin's components.
            Action Pending = Action::None;
            std::string PendingName;
            std::vector<std::string> PendingDependents, PendingTypes;
            size_t PendingUses = 0;
            bool OpenConfirm = false;
            // The importer section: a file to import.
            std::string ImportPath;
            int ImportWritten = -1; // files the last import wrote (automation)
        } s;

        ImVec4 StateColor(PluginState state)
        {
            switch (state)
            {
                case PluginState::Loaded: return { 0.45f, 0.85f, 0.45f, 1.0f };
                case PluginState::Failed: return { 1.0f, 0.45f, 0.4f, 1.0f };
                case PluginState::Crashed: return { 1.0f, 0.3f, 0.3f, 1.0f };
                case PluginState::Disabled:
                case PluginState::Skipped: return { 0.6f, 0.6f, 0.6f, 1.0f };
                default: return { 0.85f, 0.8f, 0.55f, 1.0f };
            }
        }

        void Report(bool ok, std::string message)
        {
            s.Message = std::move(message);
            s.MessageError = !ok;
            if (ok) ZM_INFO("{}", s.Message);
        }

        // Everything that is unloaded with the plugin: its loaded dependents first, then it.
        std::vector<std::string> UnloadSet(const std::string& name)
        {
            std::vector<std::string> set = PluginManager::GetDependents(name);
            set.push_back(name);
            return set;
        }

        void Perform(const PluginsPanelContext& context, Action action, const std::string& name, bool strip)
        {
            if (context.StopPlay)
                context.StopPlay();
            if (strip && context.EditScene)
            {
                size_t removed = 0;
                for (const auto& plugin : UnloadSet(name))
                    removed += PluginManager::StripComponents(*context.EditScene, plugin);
                if (removed && context.SceneChanged)
                    context.SceneChanged(std::format("Strip {} plugin components", name));
            }
            std::string error;
            std::vector<std::string> unloaded;
            bool ok = true;
            if (action == Action::Disable)
            {
                unloaded = UnloadSet(name);
                ok = PluginManager::SetEnabled(name, false, &error);
            }
            else
                ok = PluginManager::Unload(name, &error, &unloaded);
            std::string list;
            for (const auto& n : unloaded)
                if (n != name) list += (list.empty() ? "" : ", ") + n;
            Report(ok, ok ? std::format("{}: {}{}", action == Action::Disable ? "Disabled" : "Unloaded", name,
                                        unloaded.size() > 1 ? " (with " + list + ")" : std::string())
                          : error);
        }

        // Unload / disable: straight away, or after the user chose what happens to the components the scene uses.
        void Request(const PluginsPanelContext& context, Action action, const std::string& name)
        {
            const PluginInfo* info = PluginManager::Find(name);
            if (!info || !info->IsLoaded())
            {
                if (action == Action::Disable)
                {
                    std::string error;
                    const bool ok = PluginManager::SetEnabled(name, false, &error);
                    Report(ok, ok ? "Disabled: " + name : error);
                }
                return;
            }
            s.PendingDependents = PluginManager::GetDependents(name);
            s.PendingUses = 0;
            s.PendingTypes.clear();
            if (context.EditScene)
                for (const auto& plugin : UnloadSet(name))
                {
                    std::vector<std::string> types;
                    s.PendingUses += PluginManager::CountComponentUses(*context.EditScene, plugin, &types);
                    s.PendingTypes.insert(s.PendingTypes.end(), types.begin(), types.end());
                }
            if (s.PendingUses == 0 && s.PendingDependents.empty())
            {
                Perform(context, action, name, false);
                return;
            }
            s.Pending = action;
            s.PendingName = name;
            s.OpenConfirm = true;
        }

        void DrawConfirm(const PluginsPanelContext& context)
        {
            if (s.OpenConfirm)
            {
                ImGui::OpenPopup("Unload plugin###plugins/confirm");
                s.OpenConfirm = false;
            }
            ImGui::SetNextWindowSize({ 520, 0 }, ImGuiCond_Appearing);
            if (!ImGui::BeginPopupModal("Unload plugin###plugins/confirm", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
                return;
            GraphLayout::PushScope("plugins");
            GraphLayout::RecordValue("plugins/confirm/uses", double(s.PendingUses));
            ImGui::Text("%s %s", s.Pending == Action::Disable ? "Disable" : "Unload", s.PendingName.c_str());
            ImGui::Separator();
            if (!s.PendingDependents.empty())
            {
                std::string list;
                for (const auto& n : s.PendingDependents) list += (list.empty() ? "" : ", ") + n;
                ImGui::TextWrapped("These plugins depend on it and are unloaded first: %s.", list.c_str());
            }
            if (s.PendingUses > 0)
            {
                std::string types;
                for (const auto& t : s.PendingTypes) types += (types.empty() ? "" : ", ") + t;
                ImGui::TextWrapped("%zu %s of the open scene %s its components (%s).", s.PendingUses, s.PendingUses == 1 ? "entity" : "entities",
                                   s.PendingUses == 1 ? "has" : "have", types.c_str());
                ImGui::Spacing();
                ImGui::TextWrapped("Keep the data: the components stay on the entities as they are (shown as unbound, saved with the scene) "
                                   "and work again when the plugin is loaded.");
                ImGui::TextWrapped("Strip: the components are removed from the scene's entities - one undo step (Ctrl+Z brings them back).");
            }
            ImGui::Spacing();
            bool close = false;
            if (GraphLayout::Button(s.PendingUses > 0 ? "Keep data and unload###confirm/keep" : "Unload###confirm/keep"))
            {
                Perform(context, s.Pending, s.PendingName, false);
                close = true;
            }
            if (s.PendingUses > 0)
            {
                ImGui::SameLine();
                if (GraphLayout::Button("Strip components and unload###confirm/strip"))
                {
                    Perform(context, s.Pending, s.PendingName, true);
                    close = true;
                }
            }
            ImGui::SameLine();
            if (GraphLayout::Button("Cancel###confirm/cancel"))
                close = true;
            if (close)
            {
                s.Pending = Action::None;
                ImGui::CloseCurrentPopup();
            }
            GraphLayout::PopScope();
            ImGui::EndPopup();
        }

        void DrawDetails(const PluginInfo& p)
        {
            ImGui::SeparatorText(p.Name.c_str());
            if (!p.ManifestError.empty())
            {
                ImGui::TextColored(StateColor(PluginState::Failed), "Invalid manifest: %s", p.ManifestError.c_str());
                ImGui::TextDisabled("%s", p.ManifestPath.string().c_str());
                return;
            }
            const PluginManifest& m = p.Manifest;
            if (!m.Description.empty())
                ImGui::TextWrapped("%s", m.Description.c_str());
            ImGui::TextDisabled("Version %s  |  engine ABI %d  |  %s%s%s", m.Version.ToString().c_str(), m.EngineABI, m.Editor ? "editor" : "",
                                m.Editor && m.Runtime ? " + " : "", m.Runtime ? "game" : "");
            if (!m.Author.empty())
                ImGui::TextDisabled("Author: %s", m.Author.c_str());
            if (!m.Dependencies.empty())
            {
                std::string deps;
                for (const auto& d : m.Dependencies)
                    deps += (deps.empty() ? "" : ", ") + d.Name + (d.MinVersion == PluginVersion{} ? "" : " >= " + d.MinVersion.ToString());
                ImGui::TextDisabled("Depends on: %s", deps.c_str());
            }
            ImGui::TextDisabled("Library: %s", m.Module.generic_string().c_str());
            if (!p.Error.empty())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, StateColor(p.State));
                ImGui::TextWrapped("%s", p.Error.c_str());
                ImGui::PopStyleColor();
            }
            if (p.ModuleChanged())
                ImGui::TextColored({ 1.0f, 0.8f, 0.35f, 1.0f }, "The library changed on disk since it was loaded: Reload to use it.");
            if (!p.IsLoaded())
                return;
            // What it registered.
            auto list = [](const char* title, const std::vector<std::string>& names) {
                if (names.empty())
                    return;
                std::string text;
                for (const auto& n : names) text += (text.empty() ? "" : ", ") + n;
                ImGui::TextWrapped("%s: %s", title, text.c_str());
            };
            std::vector<std::string> components, systems, importers, panels, items;
            for (const auto& c : PluginRegistry::GetComponentTypes()) if (c.Plugin == p.Name) components.push_back(c.Name);
            for (const auto& x : PluginRegistry::GetSystems()) if (x.Plugin == p.Name) systems.push_back(x.Name);
            for (const auto& x : PluginRegistry::GetImporters()) if (x.Plugin == p.Name) for (const auto& e : x.Extensions) importers.push_back(x.Name + " (" + e + ")");
            for (const auto& x : PluginRegistry::GetPanels()) if (x.Plugin == p.Name) panels.push_back(x.Title);
            for (const auto& x : PluginRegistry::GetMenuItems()) if (x.Plugin == p.Name) items.push_back(x.Path);
            list("Components", components);
            list("Systems", systems);
            list("Graph function libraries", p.ScriptNames.Libraries);
            list("Script classes", p.ScriptNames.Classes);
            list("Importers", importers);
            list("Panels", panels);
            list("Menu items", items);
        }
    }

    bool* PluginsPanelOpen() { return &s.Open; }

    void DrawPluginsPanel(const PluginsPanelContext& context)
    {
        // Automation: the state of every plugin, also while the window is closed.
        size_t loaded = 0;
        for (const PluginInfo& p : PluginManager::GetPlugins())
        {
            loaded += p.IsLoaded() ? 1 : 0;
            GraphLayout::RecordValue("plugins/" + p.Name + "/state", PluginStateName(p.State));
            GraphLayout::RecordValue("plugins/" + p.Name + "/error", p.Error);
            GraphLayout::RecordValue("plugins/" + p.Name + "/loads", double(p.LoadCount));
        }
        GraphLayout::RecordValue("plugins/loaded", double(loaded));
        GraphLayout::RecordValue("plugins/components", double(PluginRegistry::GetComponentTypes().size()));
        GraphLayout::RecordValue("plugins/panels", double(PluginRegistry::GetPanels().size()));
        GraphLayout::RecordValue("plugins/message", s.Message);
        if (!s.Open)
            return;
        ImGui::SetNextWindowSize({ 760, 520 }, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(ICON_FA_CUBES "  Plugins###Plugins", &s.Open))
        {
            ImGui::End();
            return;
        }
        GraphLayout::PushScope("plugins");
        const auto& plugins = PluginManager::GetPlugins();
        if (PluginManager::GetProjectDirectory().empty())
            ImGui::TextDisabled("Open a project: its plugins are the folders of <project>/Plugins.");
        else
        {
            ImGui::TextDisabled("%zu plugins in %s (%zu loaded)", plugins.size(), PluginManager::GetPluginsDirectory().string().c_str(), loaded);
            ImGui::SameLine();
            if (GraphLayout::SmallButton(ICON_FA_ARROWS_ROTATE " Rescan###Rescan"))
            {
                PluginManager::Rescan();
                Report(true, "Plugins folder scanned again");
            }
            ImGui::SameLine();
            if (GraphLayout::SmallButton(ICON_FA_FOLDER_OPEN " Open folder###Open folder"))
                Platform::OpenInFileBrowser(PluginManager::GetPluginsDirectory());
        }
        if (!s.Message.empty())
            ImGui::TextColored(s.MessageError ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.85f, 0.6f, 1.0f), "%s", s.Message.c_str());

        // An action chosen in the table runs after it was drawn (the list changes).
        std::string actName;
        enum class Click { None, Load, Unload, Reload, Enable, Disable } click = Click::None;
        const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollY;
        const float tableHeight = std::min(ImGui::GetContentRegionAvail().y * 0.55f, ImGui::GetFrameHeightWithSpacing() * (float(plugins.size()) + 1.6f));
        if (!plugins.empty() && ImGui::BeginTable("plugins", 6, flags, { 0, tableHeight }))
        {
            ImGui::TableSetupColumn("On");
            ImGui::TableSetupColumn("Plugin", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Version");
            ImGui::TableSetupColumn("State");
            ImGui::TableSetupColumn("Hosts");
            ImGui::TableSetupColumn("Actions");
            ImGui::TableHeadersRow();
            for (const PluginInfo& p : plugins)
            {
                ImGui::PushID(p.Name.c_str());
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                bool enabled = p.Enabled;
                if (ImGui::Checkbox(("##enabled/" + p.Name).c_str(), &enabled))
                {
                    actName = p.Name;
                    click = enabled ? Click::Enable : Click::Disable;
                }
                GraphLayout::RecordKey("enabled/" + p.Name);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Enabled in this project (Plugins/%s)", PluginManager::SettingsFileName);
                ImGui::TableNextColumn();
                if (ImGui::Selectable((p.Name + "##row").c_str(), s.Selected == p.Name, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
                    s.Selected = p.Name;
                GraphLayout::RecordKey("row/" + p.Name);
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.ManifestError.empty() ? p.Manifest.Version.ToString().c_str() : "-");
                ImGui::TableNextColumn();
                ImGui::TextColored(StateColor(p.State), "%s%s", PluginStateName(p.State), p.ModuleChanged() ? " *" : "");
                if (!p.Error.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", p.Error.c_str());
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", !p.ManifestError.empty() ? "" : p.Manifest.Editor && p.Manifest.Runtime ? "editor, game" : p.Manifest.Editor ? "editor" : "game");
                ImGui::TableNextColumn();
                if (p.IsLoaded())
                {
                    if (GraphLayout::SmallButton(("Unload###unload/" + p.Name).c_str())) { actName = p.Name; click = Click::Unload; }
                    ImGui::SameLine();
                    if (GraphLayout::SmallButton(("Reload###reload/" + p.Name).c_str())) { actName = p.Name; click = Click::Reload; }
                }
                else if (p.Enabled && p.State != PluginState::Crashed && p.State != PluginState::Skipped)
                {
                    if (GraphLayout::SmallButton(("Load###load/" + p.Name).c_str())) { actName = p.Name; click = Click::Load; }
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        else if (plugins.empty() && !PluginManager::GetProjectDirectory().empty())
            ImGui::TextWrapped("No plugins. A plugin is a folder in Plugins/ with a <Name>.zplugin manifest and its library (docs/Plugins.md).");

        if (click != Click::None)
        {
            std::string error;
            bool ok = true;
            switch (click)
            {
                case Click::Load:
                    ok = PluginManager::Load(actName, &error);
                    Report(ok, ok ? "Loaded: " + actName : error);
                    break;
                case Click::Reload:
                    if (context.StopPlay) context.StopPlay();
                    ok = PluginManager::Reload(actName, &error);
                    Report(ok, ok ? "Reloaded: " + actName : error);
                    break;
                case Click::Enable:
                    ok = PluginManager::SetEnabled(actName, true, &error);
                    Report(ok, ok ? "Enabled and loaded: " + actName : error);
                    break;
                case Click::Unload: Request(context, Action::Unload, actName); break;
                case Click::Disable: Request(context, Action::Disable, actName); break;
                default: break;
            }
            s.Selected = actName;
        }
        DrawConfirm(context);

        if (const PluginInfo* selected = PluginManager::Find(s.Selected))
            DrawDetails(*selected);

        if (!PluginRegistry::GetImporters().empty() && Project::GetActive())
        {
            ImGui::SeparatorText("Import with a plugin");
            std::string extensions;
            for (const auto& importer : PluginRegistry::GetImporters())
                for (const auto& e : importer.Extensions) extensions += (extensions.empty() ? "" : " ") + e;
            ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Import").x - ImGui::GetStyle().FramePadding.x * 4);
            ImGui::InputTextWithHint("##import path", ("A file to import (" + extensions + ")").c_str(), &s.ImportPath);
            GraphLayout::RecordKey("import/path");
            ImGui::SameLine();
            if (GraphLayout::Button("Import###import/run"))
            {
                std::vector<std::filesystem::path> written;
                std::string error;
                bool handled = false;
                const auto destination = Project::GetAssetDirectory() / "Imported";
                std::error_code ec;
                std::filesystem::create_directories(destination, ec);
                const bool ok = ImportWithPlugin(s.ImportPath, destination, written, error, handled);
                if (ok && context.FilesImported)
                    context.FilesImported(written);
                Report(ok, ok ? std::format("Imported {}: {} files in Assets/Imported", std::filesystem::path(s.ImportPath).filename().string(), written.size())
                              : !handled ? "No plugin importer takes " + std::filesystem::path(s.ImportPath).extension().string() : error);
                s.ImportWritten = ok ? int(written.size()) : 0;
            }
            GraphLayout::RecordValue("plugins/import/written", double(s.ImportWritten));
        }
        GraphLayout::PopScope();
        ImGui::End();
    }

    void DrawPluginWindows()
    {
        for (PluginPanel& panel : PluginRegistry::GetPanels())
        {
            if (!panel.Open)
                continue;
            ImGui::SetNextWindowSize({ 420, 320 }, ImGuiCond_FirstUseEver);
            const std::string title = panel.Title + "###plugin/" + panel.Plugin + "/" + panel.Title;
            const bool visible = ImGui::Begin(title.c_str(), &panel.Open);
            GraphLayout::RecordValue("plugins/panel/" + panel.Title, visible ? 1.0 : 0.0);
            if (visible)
                panel.Draw(panel.User);
            ImGui::End();
        }
    }

    void DrawPluginsMenu(bool hasProject)
    {
        const bool menuOpen = ImGui::BeginMenu("Plugins###PluginsMenu");
        GraphLayout::RecordKey("menu/Plugins");
        if (!menuOpen)
            return;
        GraphLayout::PushScope("plugins/menu");
        if (ImGui::MenuItem(ICON_FA_CUBES "  Manage plugins...###Manage", nullptr, s.Open, hasProject))
            s.Open = !s.Open;
        GraphLayout::Record("Manage plugins###Manage");
        auto& panels = PluginRegistry::GetPanels();
        const auto& items = PluginRegistry::GetMenuItems();
        if (!panels.empty() || !items.empty())
            ImGui::Separator();
        for (PluginPanel& panel : panels)
        {
            ImGui::MenuItem((panel.Title + "###panel/" + panel.Title).c_str(), nullptr, &panel.Open);
            GraphLayout::RecordKey("panel/" + panel.Title);
        }
        // Menu items: "Group/Item" -> a sub menu Group.
        std::vector<std::string> groups;
        for (const auto& item : items)
        {
            const size_t slash = item.Path.rfind('/');
            const std::string group = slash == std::string::npos ? std::string() : item.Path.substr(0, slash);
            if (std::find(groups.begin(), groups.end(), group) == groups.end())
                groups.push_back(group);
        }
        PluginActionFunction run = nullptr;
        void* runUser = nullptr;
        for (const auto& group : groups)
        {
            const bool open = group.empty() || ImGui::BeginMenu((group + "###group/" + group).c_str());
            if (!group.empty())
                GraphLayout::RecordKey("group/" + group);
            if (!open)
                continue;
            for (const auto& item : items)
            {
                const size_t slash = item.Path.rfind('/');
                if ((slash == std::string::npos ? std::string() : item.Path.substr(0, slash)) != group)
                    continue;
                if (ImGui::MenuItem((item.Path.substr(slash == std::string::npos ? 0 : slash + 1) + "###item/" + item.Path).c_str()))
                {
                    run = item.Action;
                    runUser = item.User;
                }
                GraphLayout::RecordKey("item/" + item.Path);
            }
            if (!group.empty())
                ImGui::EndMenu();
        }
        GraphLayout::PopScope();
        ImGui::EndMenu();
        if (run)
            run(runUser);
    }

    bool ImportWithPlugin(const std::filesystem::path& file, const std::filesystem::path& destination, std::vector<std::filesystem::path>& written,
                          std::string& error, bool& handled)
    {
        const PluginAssetImporter* importer = PluginRegistry::FindImporter(file);
        handled = importer != nullptr;
        if (!importer)
            return false;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec))
        {
            error = "Import: no such file: " + file.string();
            return false;
        }
        PluginImportRequest request{ file, destination };
        PluginImportResult result;
        if (!PluginRegistry::RunImporter(*importer, request, result))
        {
            error = std::format("Import of {} by the plugin {} ({}) failed: {}", file.filename().string(), importer->Plugin, importer->Name, result.Error);
            ZM_WARN("{}", error);
            return false;
        }
        written = std::move(result.Written);
        ZM_INFO("Imported {} with the plugin {} ({}): {} files", file.filename().string(), importer->Plugin, importer->Name, written.size());
        return true;
    }
}
