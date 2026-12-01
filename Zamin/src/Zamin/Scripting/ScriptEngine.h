#pragma once

#include "Zamin/Scripting/ScriptField.h"
#include "Zamin/Scripting/ScriptMethod.h"

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace Zamin {

    class ScriptableEntity;

    struct ScriptClassInfo
    {
        std::string Name;
        ScriptableEntity* (*Factory)() = nullptr;
        std::vector<ScriptFieldInfo> Fields;
        /// Methods graphs can call (ZM_METHOD): instance methods and static members.
        std::vector<ScriptMethodInfo> Methods;
        const ScriptMethodInfo* FindMethod(const std::string& name) const;
    };

    /// Global registry of C++ script classes. Classes register themselves
    /// through ZM_REGISTER_SCRIPT when the game module (.so) is loaded and
    /// unregister automatically when it is unloaded (hot reload).
    class ScriptRegistry
    {
    public:
        static void Register(const ScriptClassInfo& info);
        static void Unregister(const std::string& name);

        static const ScriptClassInfo* Find(const std::string& name);
        static const std::map<std::string, ScriptClassInfo>& GetAll();
        static ScriptableEntity* Instantiate(const std::string& name);

        /// C++ enums / structs graphs use (ZM_SCRIPT_ENUM / ZM_SCRIPT_STRUCT) and free function libraries
        /// (ZM_REGISTER_FUNCTIONS); like classes they come and go with the game module.
        static void RegisterEnum(const ScriptEnumInfo& info);
        static void UnregisterEnum(const std::string& name);
        static const ScriptEnumInfo* FindEnum(const std::string& name);
        static const std::map<std::string, ScriptEnumInfo>& GetEnums();
        static void RegisterStruct(const ScriptStructInfo& info);
        static void UnregisterStruct(const std::string& name);
        static const ScriptStructInfo* FindStruct(const std::string& name);
        static const std::map<std::string, ScriptStructInfo>& GetStructs();
        static void RegisterLibrary(const ScriptLibraryInfo& info);
        static void UnregisterLibrary(const std::string& name);
        static const ScriptLibraryInfo* FindLibrary(const std::string& name);
        static const std::map<std::string, ScriptLibraryInfo>& GetLibraries();
        /// A reflected method or free function by its graph key "Class.Method" / "Library.Function".
        static const ScriptMethodInfo* FindMethod(const std::string& key, std::string* owner = nullptr);

        /// Changes on every (un)registration that the live registry sees (a module load, unload or hot
        /// reload): a cached method binding of an older generation is looked up again.
        static uint64_t Generation();

        /// The names of a set of registrations, per table (ScriptRegistryStage: what a plugin owns).
        struct Names
        {
            std::vector<std::string> Classes, Enums, Structs, Libraries;
            bool Empty() const { return Classes.empty() && Enums.empty() && Structs.empty() && Libraries.empty(); }
            size_t Count() const { return Classes.size() + Enums.size() + Structs.size() + Libraries.size(); }
        };
        /// Removes these classes, enums, structs and libraries from the live registry (a plugin unloads): a new
        /// generation, so graph nodes bound to them look them up again and find them unbound.
        static void Remove(const Names& names);
    };

    /// Registrations captured instead of going live (Plugin/PluginManager): while the stage is capturing, every
    /// ScriptRegistry::Register* / Unregister* call - a module's static registrars at dlopen and dlclose, a plugin's
    /// startup function - writes to the stage. Commit moves what was staged into the live registry at once (one new
    /// generation); a stage that is destroyed without a commit is thrown away. One stage (or ScriptEngine::LoadModule)
    /// at a time.
    class ScriptRegistryStage
    {
    public:
        ScriptRegistryStage();
        ~ScriptRegistryStage();
        ScriptRegistryStage(const ScriptRegistryStage&) = delete;
        ScriptRegistryStage& operator=(const ScriptRegistryStage&) = delete;
        /// False when another stage or a module load was capturing already (nothing is captured then).
        bool IsValid() const { return m_Valid; }
        void Capture(bool capture);
        ScriptRegistry::Names GetNames() const;
        /// Staged names that the live registry already has ("class Foo", "library Bar"), sorted.
        std::vector<std::string> GetConflicts() const;
        /// Moves the staged registrations into the live registry and stops capturing; returns their names.
        ScriptRegistry::Names Commit();
        /// Throws the staged registrations away now (while the code they point into is still loaded); keeps capturing.
        void Discard();

    private:
        struct Data;
        Data* m_Data = nullptr;
        bool m_Valid = false;
    };

    /// Loads the game's compiled C++ script module (lib<Game>.so).
    class ScriptEngine
    {
    public:
        /// Loads (or reloads) the module. Copies it to a temp file first so the
        /// original can be rebuilt while the editor is running.
        static bool LoadModule(const std::filesystem::path& path);
        static void UnloadModule();
        static bool IsModuleLoaded();
        static const std::filesystem::path& GetModulePath();
        static std::filesystem::file_time_type GetLoadedModuleWriteTime();

        /// Called before the module is unloaded so live script instances can be destroyed.
        static void SetBeforeUnloadCallback(const std::function<void()>& callback);
        /// The loaded copies (`<name>-<pid>-<n>.so` in `folder`, LoadModule's) of processes that no longer run -
        /// left behind by a crash or a killed run - are deleted; returns how many. LoadModule does this in the
        /// temporary folder before it copies.
        static int RemoveStaleModuleCopies(const std::filesystem::path& folder);
    };

    struct ScriptRegistrar
    {
        /// The members are ZM_FIELD (inspector fields) and ZM_METHOD (methods for graphs) entries, in any order.
        ScriptRegistrar(const char* name, ScriptableEntity* (*factory)(), std::vector<ScriptMember> members)
            : Name(name)
        {
            ScriptClassInfo info{ name, factory, {}, {} };
            for (auto& member : members)
            {
                if (member.IsField) info.Fields.push_back(std::move(member.Field));
                else info.Methods.push_back(std::move(member.Method));
            }
            ScriptRegistry::Register(info);
        }
        ~ScriptRegistrar() { ScriptRegistry::Unregister(Name); }
        std::string Name;
    };

    template<typename Class, typename T>
    ScriptFieldInfo MakeScriptField(const char* name, void* (*accessor)(ScriptableEntity*))
    {
        ScriptFieldInfo info;
        info.Name = name;
        info.Type = ScriptFieldTypeOf<T>();
        info.Accessor = accessor;
        if constexpr (std::is_enum_v<T>)
        {
            info.EnumSize = (uint8_t)sizeof(T);
            info.EnumSigned = std::is_signed_v<std::underlying_type_t<T>>;
        }
        return info;
    }

    // Compile-time checked attribute helpers behind the ZM_FIELD_* macros.
    namespace ScriptFieldAttributes {

        template<typename T>
        ScriptFieldInfo Color(ScriptFieldInfo info, bool hdr)
        {
            static_assert(std::is_same_v<T, glm::vec3> || std::is_same_v<T, glm::vec4>,
                          "ZM_FIELD_COLOR: the field must be glm::vec3 or glm::vec4");
            info.Color(hdr);
            return info;
        }

        template<typename T>
        ScriptFieldInfo Range(ScriptFieldInfo info, float min, float max)
        {
            static_assert(std::is_same_v<T, float> || std::is_same_v<T, int> || std::is_same_v<T, glm::vec2> ||
                          std::is_same_v<T, glm::vec3> || std::is_same_v<T, glm::vec4> || std::is_same_v<T, AnimationCurve>,
                          "ZM_FIELD_RANGE: the field must be float, int, glm::vec2, glm::vec3, glm::vec4 or AnimationCurve");
            info.Range(min, max);
            return info;
        }

        template<typename T>
        ScriptFieldInfo Enum(ScriptFieldInfo info, std::initializer_list<ScriptEnumOption> options)
        {
            static_assert(std::is_enum_v<T> || std::is_same_v<T, int>,
                          "ZM_FIELD_ENUM: the field must be an enum (or int)");
            info.Options(options);
            return info;
        }

    }

}

#define ZM_FIELD_TYPE(Class, Member) std::remove_cvref_t<decltype(std::declval<Class&>().Member)>

/// Registers a member for the inspector:  ZM_REGISTER_SCRIPT(Player, ZM_FIELD(Player, Speed), ...)
/// Methods for Visual Script graphs go in the same list: ZM_METHOD(Player, Heal, "Amount") (ScriptMethod.h).
/// Attributes can be chained:  ZM_FIELD(Player, Speed).Range(0, 20).Tooltip("...").Header("Harakat")
#define ZM_FIELD(Class, Member) \
    ::Zamin::MakeScriptField<Class, ZM_FIELD_TYPE(Class, Member)>(#Member, \
        [](::Zamin::ScriptableEntity* s) -> void* { return &static_cast<Class*>(s)->Member; })

/// A field the server replicates to the clients (Network/NetSession.h):  ZM_REPLICATED(Player, Score)
/// With a callback a client runs after a new value arrived:  ZM_REPLICATED_NOTIFY(Player, Score, OnScoreChanged)
#define ZM_REPLICATED(Class, Member) ZM_FIELD(Class, Member).Replicated()
#define ZM_REPLICATED_NOTIFY(Class, Member, Callback) \
    ZM_FIELD(Class, Member).Notify([](::Zamin::ScriptableEntity* s) { static_cast<Class*>(s)->Callback(); })

/// glm::vec3 / glm::vec4 edited with a color picker (HDR: components may exceed 1).
#define ZM_FIELD_COLOR(Class, Member) \
    ::Zamin::ScriptFieldAttributes::Color<ZM_FIELD_TYPE(Class, Member)>(ZM_FIELD(Class, Member), false)
#define ZM_FIELD_COLOR_HDR(Class, Member) \
    ::Zamin::ScriptFieldAttributes::Color<ZM_FIELD_TYPE(Class, Member)>(ZM_FIELD(Class, Member), true)

/// float / int / glm::vecN edited with a slider limited to [Min, Max] (AnimationCurve: the values its
/// curve editor shows at least).
#define ZM_FIELD_RANGE(Class, Member, Min, Max) \
    ::Zamin::ScriptFieldAttributes::Range<ZM_FIELD_TYPE(Class, Member)>(ZM_FIELD(Class, Member), (float)(Min), (float)(Max))

/// Help text shown when the mouse is over the field.
#define ZM_FIELD_TOOLTIP(Class, Member, Text) ZM_FIELD(Class, Member).Tooltip(Text)

/// enum (or int) shown as a dropdown:  ZM_FIELD_ENUM(Enemy, State, "Idle", "Patrol", {"Boss", 10})
#define ZM_FIELD_ENUM(Class, Member, ...) \
    ::Zamin::ScriptFieldAttributes::Enum<ZM_FIELD_TYPE(Class, Member)>(ZM_FIELD(Class, Member), { __VA_ARGS__ })

#define ZM_REGISTER_SCRIPT(Class, ...) \
    static ::Zamin::ScriptRegistrar s_ZaminScriptRegistrar_##Class(#Class, \
        []() -> ::Zamin::ScriptableEntity* { return new Class(); }, { __VA_ARGS__ });
