#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
// The editor's plugins (docs/Plugins.md): the Plugins window (Window > Plugins) lists the project's plugins (Plugins/),
// loads, unloads, reloads, enables and disables them without a restart; the Plugins menu opens the plugins' own panels
// and runs their menu items; dropped files with a plugin importer's extension go through it.
//
// Unloading a plugin whose components the open scene uses asks first: keep the data (the components stay on the
// entities, shown as unbound, and are bound again when the plugin is loaded) or strip them (one undo step).
namespace Zamin {
    class Scene;

    struct PluginsPanelContext
    {
        Scene* EditScene = nullptr;                        ///< the scene being edited (component uses, strip)
        std::function<void()> StopPlay;                    ///< Play stops before anything unloads
        std::function<void(const std::string&)> SceneChanged; ///< the edit scene changed (an undo step with this name)
        std::function<void(const std::vector<std::filesystem::path>&)> FilesImported; ///< an importer wrote these files
    };

    bool* PluginsPanelOpen();
    void DrawPluginsPanel(const PluginsPanelContext& context);
    /// The open panels of the loaded plugins (each in its own window).
    void DrawPluginWindows();
    /// The main menu's Plugins menu: the Plugins window, the plugins' panels and menu items.
    void DrawPluginsMenu(bool hasProject);
    /// Imports a file with the plugin importer for its extension into `destination` (an Assets folder). False with
    /// `error` when it failed; `handled` false when no importer takes the extension.
    bool ImportWithPlugin(const std::filesystem::path& file, const std::filesystem::path& destination, std::vector<std::filesystem::path>& written,
                          std::string& error, bool& handled);
}
