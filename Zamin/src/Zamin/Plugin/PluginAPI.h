#pragma once
// The plugin SDK (docs/Plugins.md): what a plugin's C++ code sees. A plugin is a shared library built with
// zamin_add_plugin (cmake/ZaminGame.cmake) next to a <Name>.zplugin manifest in the project's Plugins/<Name>/ folder.
// It defines its entry points with ZM_PLUGIN and registers everything it adds through the PluginContext it is given;
// the engine removes all of it again when the plugin is unloaded (editor: the Plugins window), so nothing the engine
// keeps points into a closed library.
//
//   static bool Startup(Zamin::PluginContext& plugin)
//   {
//       plugin.RegisterComponent(Zamin::PluginComponentType("Spinner.Spin", "Spin")
//                                    .Field("Speed", 90.0f, "Degrees a second").Field("Axis", glm::vec3(0, 1, 0)));
//       plugin.RegisterSystem({ "Spinner.Rotate", &Rotate });
//       return true;
//   }
//   static void Shutdown(Zamin::PluginContext&) {}
//   ZM_PLUGIN(Startup, Shutdown)
#include "Zamin/Scripting/ScriptField.h"
#include "Zamin/Scripting/ScriptMethod.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Zamin {

    class Scene;
    struct PluginComponentData;

    /// The version of the plugin interface: PluginContext, the types below and the ZM_PLUGIN entry points. A manifest
    /// names the one its plugin was built for ("EngineABI"); a plugin built for another one is refused before its
    /// library is opened. (The library is also checked against the engine's SDK fingerprint, like a game module.)
    inline constexpr int PluginEngineABI = 1;

    /// One field of a plugin component: how the inspector shows it (ScriptFieldInfo's attributes: label, tooltip,
    /// range, color, options; no accessor) and its default value.
    struct PluginComponentField
    {
        ScriptFieldInfo Info;
        ScriptFieldValue Default;
    };

    /// A component type a plugin adds. Its instances are plain data on the entity (PluginComponentsComponent), so they
    /// outlive the plugin: unloaded, the entity keeps them unchanged (shown as unbound), loaded again, they are bound.
    struct PluginComponentType
    {
        std::string Name;        ///< unique, "Plugin.Type" by convention; the scene files' key
        std::string DisplayName; ///< the inspector's title (empty: Name)
        std::string Tooltip;
        std::vector<PluginComponentField> Fields;
        std::string Plugin;      ///< the plugin that registered it (set by the context)

        PluginComponentType() = default;
        PluginComponentType(std::string name, std::string displayName = {}, std::string tooltip = {})
            : Name(std::move(name)), DisplayName(std::move(displayName)), Tooltip(std::move(tooltip)) {}

        /// Adds a field (float, int, bool, glm::vec2/3/4, std::string, EntityRef) with its default value.
        template<typename T>
        PluginComponentType& Field(const std::string& name, const T& defaultValue, const std::string& tooltip = {})
        {
            PluginComponentField field;
            field.Info.Name = name;
            field.Info.Type = ScriptFieldTypeOf<T>();
            field.Info.TooltipText = tooltip;
            field.Default.Set(defaultValue);
            Fields.push_back(std::move(field));
            return *this;
        }
        /// The last field added (to chain ScriptFieldInfo attributes: .Last().Range(0, 10)).
        ScriptFieldInfo& Last() { return Fields.back().Info; }
        const PluginComponentField* FindField(const std::string& name) const
        {
            for (const auto& field : Fields)
                if (field.Info.Name == name) return &field;
            return nullptr;
        }
        const std::string& GetDisplayName() const { return DisplayName.empty() ? Name : DisplayName; }
    };

    /// Code a plugin runs every frame of a scene: in the game (Play, the player) and, with Editor set, also on the
    /// edit scene in the editor.
    using PluginSystemFunction = void (*)(Scene& scene, float deltaTime, void* user);
    struct PluginSystem
    {
        std::string Name;
        PluginSystemFunction Update = nullptr;
        void* User = nullptr;
        bool Editor = false;  ///< also runs on the editor's edit scene (a preview)
        std::string Plugin;
    };

    /// An asset importer: turns a dropped / imported file with one of its extensions into engine files.
    struct PluginImportRequest
    {
        std::filesystem::path Source;      ///< the file being imported (outside the project)
        std::filesystem::path Destination; ///< the Assets folder the results go into (exists)
    };
    struct PluginImportResult
    {
        std::vector<std::filesystem::path> Written; ///< every file the importer wrote
        std::string Error;                          ///< why it failed (return false)
    };
    using PluginImportFunction = bool (*)(const PluginImportRequest& request, PluginImportResult& result, void* user);
    struct PluginAssetImporter
    {
        std::string Name;
        std::vector<std::string> Extensions; ///< lower case with the dot: ".gpl"
        std::string Description;
        PluginImportFunction Import = nullptr;
        void* User = nullptr;
        std::string Plugin;
    };

    /// An editor window a plugin adds (the editor's Plugins menu opens it). The editor calls ImGui::Begin / End around
    /// Draw; Draw draws the window's contents with ImGui.
    using PluginPanelFunction = void (*)(void* user);
    struct PluginPanel
    {
        std::string Title;
        PluginPanelFunction Draw = nullptr;
        void* User = nullptr;
        bool Open = false;   ///< open now (the editor's menu toggles it)
        std::string Plugin;
    };

    /// An item of the editor's Plugins menu ("Spinner/Spin selected" - '/' makes sub menus).
    using PluginActionFunction = void (*)(void* user);
    struct PluginMenuItem
    {
        std::string Path;
        PluginActionFunction Action = nullptr;
        void* User = nullptr;
        std::string Plugin;
    };

    /// What a plugin is given at startup and shutdown. Every Register* call is checked (a unique name, a function
    /// given); one that fails returns false and says why in the log - the plugin may go on or fail its startup.
    /// Everything registered is removed by the engine when the plugin unloads.
    class PluginContext
    {
    public:
        PluginContext(std::string name, std::string version, std::filesystem::path directory, bool editor);
        ~PluginContext();
        PluginContext(const PluginContext&) = delete;
        PluginContext& operator=(const PluginContext&) = delete;

        const std::string& GetName() const { return m_Name; }
        const std::string& GetVersion() const { return m_Version; }
        /// The plugin's folder (its manifest's): data files it ships.
        const std::filesystem::path& GetDirectory() const { return m_Directory; }
        /// Loaded by the editor (panels, menu items and importers are used there only), else by the game.
        bool IsEditor() const { return m_Editor; }

        bool RegisterComponent(PluginComponentType type);
        bool RegisterSystem(PluginSystem system);
        /// Free functions for Visual Script graphs ("Library.Function" nodes), as ZM_REGISTER_FUNCTIONS does:
        ///   plugin.RegisterFunctions("SpinnerMath", { ZM_PURE_FUNCTION(TurnsToDegrees, "Turns") });
        bool RegisterFunctions(const std::string& library, std::vector<ScriptMethodInfo> functions);
        bool RegisterImporter(PluginAssetImporter importer);
        bool RegisterPanel(PluginPanel panel);
        bool RegisterMenuItem(PluginMenuItem item);

        /// Why the startup failed (shown in the Plugins window) when the startup function returns false.
        void SetError(std::string message) { m_Error = std::move(message); }
        const std::string& GetError() const { return m_Error; }

        struct Pending;
        /// What was registered and not yet committed (PluginManager).
        Pending& GetPending() { return *m_Pending; }

    private:
        std::string m_Name, m_Version;
        std::filesystem::path m_Directory;
        bool m_Editor = false;
        std::string m_Error;
        std::unique_ptr<Pending> m_Pending;
    };

    /// The live plugin registrations (what loaded plugins added). The editor and the scene read it; plugin code may
    /// too (another plugin's component types).
    class PluginRegistry
    {
    public:
        static const std::vector<PluginComponentType>& GetComponentTypes();
        static const PluginComponentType* FindComponentType(const std::string& name);
        static const std::vector<PluginSystem>& GetSystems();
        static const std::vector<PluginAssetImporter>& GetImporters();
        /// The importer for a file's extension (case-insensitive), or null.
        static const PluginAssetImporter* FindImporter(const std::filesystem::path& file);
        static std::vector<PluginPanel>& GetPanels();
        static const std::vector<PluginMenuItem>& GetMenuItems();
        /// Changes whenever something is added or removed (a plugin loads or unloads).
        static uint64_t Generation();

        /// The scene the host shows now (the editor: the edit scene, or the game's while it plays; the game: its active
        /// scene), for panels and menu items; null when there is none. The host keeps it up to date.
        static Scene* GetActiveScene();
        static void SetActiveScene(Scene* scene);

        /// A new component of a registered type with its default values (Type empty when the type is unknown).
        static PluginComponentData MakeComponent(const std::string& type);
        /// Runs the systems on a scene: in the game (editor = false) every system, on the editor's edit scene only
        /// the ones registered with Editor set.
        static void TickSystems(Scene& scene, float deltaTime, bool editor);
        /// Runs an importer; false with result.Error set when it fails or throws.
        static bool RunImporter(const PluginAssetImporter& importer, const PluginImportRequest& request, PluginImportResult& result);

        // PluginManager: a plugin's pending registrations go live / everything a plugin added goes.
        static void Commit(PluginContext::Pending& pending);
        static size_t RemovePlugin(const std::string& plugin);
        /// Names of the pending registrations that are taken already ("component Foo").
        static std::vector<std::string> GetConflicts(const PluginContext::Pending& pending);
    };

    struct PluginContext::Pending
    {
        std::vector<PluginComponentType> Components;
        std::vector<PluginSystem> Systems;
        std::vector<PluginAssetImporter> Importers;
        std::vector<PluginPanel> Panels;
        std::vector<PluginMenuItem> MenuItems;
        size_t Count() const { return Components.size() + Systems.size() + Importers.size() + Panels.size() + MenuItems.size(); }
    };
}

/// A plugin's entry points: its startup function (bool(Zamin::PluginContext&), false: the plugin fails to load and
/// everything it registered is dropped) and its shutdown function (void(Zamin::PluginContext&), before it unloads).
#define ZM_PLUGIN(StartupFunction, ShutdownFunction)                                                                         \
    extern "C" __attribute__((visibility("default"))) int ZaminPluginEngineABI() { return ::Zamin::PluginEngineABI; }        \
    extern "C" __attribute__((visibility("default"))) bool ZaminPluginStartup(::Zamin::PluginContext& context)              \
    {                                                                                                                        \
        return StartupFunction(context);                                                                                     \
    }                                                                                                                        \
    extern "C" __attribute__((visibility("default"))) void ZaminPluginShutdown(::Zamin::PluginContext& context)            \
    {                                                                                                                        \
        ShutdownFunction(context);                                                                                           \
    }
