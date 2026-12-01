#pragma once
#include "Zamin/Plugin/PluginManifest.h"
#include "Zamin/Scripting/ScriptEngine.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// The plugins of the active project (docs/Plugins.md): found in <project>/Plugins/*/<Name>.zplugin, loaded in
// dependency order, unloaded / reloaded at runtime (the editor's Plugins window) without leaving anything behind.
//
// Loading a plugin: its manifest's EngineABI must be PluginEngineABI and its dependencies loaded first (missing,
// disabled or too old ones refuse it with a message that names them); its library is checked like a game module
// (ModuleABI: the engine SDK fingerprint, before any of its code runs), copied to a temporary file and opened; its
// static registrars and its startup function register into a stage that goes live only when the startup succeeded
// and nothing it registered clashes with what is there. A startup that returns false or throws drops everything; one
// that crashes (SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT on this thread) is caught too: the plugin is marked Crashed,
// its library stays mapped but unused (its state is unknown) and the host goes on.
//
// Unloading: the plugins that depend on it go first; the host is told (the editor stops Play); the shutdown function
// runs; every registration the plugin made is removed (component types, systems, importers, panels, menu items, script
// classes / enums / structs / function libraries - a new registry generation, so graph nodes bound to its functions
// show as unbound); then the library is closed and its copy deleted. Component data on entities is plain data and
// stays (PluginComponentsComponent) - the host may strip it instead (StripComponents).
namespace Zamin {

    class Scene;

    enum class PluginState
    {
        NotLoaded, ///< found, not loaded (yet)
        Loaded,
        Disabled,  ///< turned off in the project (Plugins/PluginSettings.json)
        Skipped,   ///< not for this host (an editor-only plugin in the game, a game-only one in the editor)
        Failed,    ///< refused or failed to start; Error says why
        Crashed    ///< its code crashed while it was loading; Error says where
    };
    const char* PluginStateName(PluginState state);

    struct PluginInfo
    {
        std::string Name;                   ///< the manifest's (the folder's name when the manifest is unreadable)
        PluginManifest Manifest;            ///< valid when ManifestError is empty
        std::string ManifestError;
        std::filesystem::path Directory;    ///< its folder
        std::filesystem::path ManifestPath;
        std::filesystem::path ModulePath;   ///< Directory / Manifest.Module
        PluginState State = PluginState::NotLoaded;
        std::string Error;                  ///< why it failed / crashed / was refused
        bool Enabled = true;                ///< the project's setting
        std::filesystem::file_time_type LoadedWriteTime{}; ///< the module file's time when it was loaded
        ScriptRegistry::Names ScriptNames;  ///< script classes / enums / structs / libraries it registered
        size_t Registrations = 0;           ///< component types, systems, importers, panels, menu items
        uint32_t LoadCount = 0;             ///< loads in this session

        bool IsLoaded() const { return State == PluginState::Loaded; }
        /// The module changed on disk since it was loaded (rebuilt): Reload picks the new one up.
        bool ModuleChanged() const;
    };

    class PluginManager
    {
    public:
        enum class Host { Editor, Runtime };
        static void SetHost(Host host);
        static Host GetHost();

        /// Unloads what is loaded and finds the plugins of a project folder (<project>/Plugins). Loads nothing.
        static void Discover(const std::filesystem::path& projectDirectory);
        /// Finds them again (a plugin folder was added / removed), keeping the loaded ones.
        static void Rescan();
        static const std::filesystem::path& GetProjectDirectory();
        static std::filesystem::path GetPluginsDirectory();
        /// Every enabled plugin for this host, dependencies first. Returns how many are loaded afterwards.
        static size_t LoadAll();
        static void UnloadAll();

        static const std::vector<PluginInfo>& GetPlugins();
        static const PluginInfo* Find(const std::string& name);

        /// Loads the plugin (and its dependencies first). False: `error` (and the plugin's Error) says why.
        static bool Load(const std::string& name, std::string* error = nullptr);
        /// Unloads the plugin and, first, the loaded plugins that depend on it (`unloaded`: every one, in order).
        static bool Unload(const std::string& name, std::string* error = nullptr, std::vector<std::string>* unloaded = nullptr);
        /// Unload + load: the module file is copied again, so a rebuilt one is picked up. The dependents unloaded on the
        /// way are loaded again too.
        static bool Reload(const std::string& name, std::string* error = nullptr);
        /// The project's setting (Plugins/PluginSettings.json): disabling unloads it (and its dependents), enabling loads it.
        static bool SetEnabled(const std::string& name, bool enabled, std::string* error = nullptr);

        /// The loaded plugins that depend on it, directly or not (unloaded before it).
        static std::vector<std::string> GetDependents(const std::string& name);

        /// Called before plugins unload (with their names, in order): the host stops what could still call them (the
        /// editor stops Play). Not called for plugins that never loaded.
        static void SetBeforeUnloadCallback(std::function<void(const std::vector<std::string>&)> callback);

        /// Entities of a scene that have components of the plugin's types (registered or, for an unloaded plugin,
        /// the types it registered when it was last loaded; `types` lists them).
        static size_t CountComponentUses(Scene& scene, const std::string& plugin, std::vector<std::string>* types = nullptr);
        /// Removes those components from every entity of the scene; returns how many were removed.
        static size_t StripComponents(Scene& scene, const std::string& plugin);
        /// The component types a plugin registered when it was last loaded (kept after it unloads).
        static std::vector<std::string> GetComponentTypes(const std::string& plugin);

        /// An export (docs/Plugins.md): every enabled plugin that the game loads (Runtime) - its manifest and module -
        /// copied to <gameDirectory>/Plugins/<folder>/; the editor-only and the disabled ones stay out. Each module is
        /// checked (ModuleABI) and its dependencies must be exported too. Returns false with `errors` on a problem.
        struct ExportResult
        {
            std::vector<std::string> Exported, Skipped; ///< names; Skipped with the reason: "Name (editor only)"
            std::vector<std::filesystem::path> Modules; ///< the copied .so files (for stripping)
            std::vector<std::string> Errors;
        };
        static ExportResult ExportRuntimePlugins(const std::filesystem::path& projectDirectory, const std::filesystem::path& gameDirectory);

        static constexpr const char* SettingsFileName = "PluginSettings.json";
    };
}
