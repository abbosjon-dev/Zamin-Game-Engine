#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Scripting/ModuleABI.h"
#include "Zamin/Scripting/Visual/VisualGraphHost.h"
#include "Zamin/Core/GameState.h"
#include "Zamin/Core/Services.h"
#include "Zamin/Scripting/ScriptableEntity.h"
#include "Zamin/Core/Log.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <cerrno>
#include <string>

#if defined(__linux__) || defined(__APPLE__)
    #include <dlfcn.h>
    #include <signal.h>
    #include <unistd.h>
#endif

namespace Zamin {
    namespace {
        // Everything a module registers: script classes, C++ enums / structs for graphs and function libraries.
        struct RegistryData
        {
            std::map<std::string, ScriptClassInfo> Classes;
            std::map<std::string, ScriptEnumInfo> Enums;
            std::map<std::string, ScriptStructInfo> Structs;
            std::map<std::string, ScriptLibraryInfo> Libraries;
        };
        // A new module's static registrars must not replace the working module's metadata
        // until dlopen succeeds and the old module has finished its unload callback.
        RegistryData* s_StagedRegistry = nullptr;
        bool s_LoadingModule = false;
        uint64_t s_Generation = 1;
    }

    static RegistryData& Registry()
    {
        static RegistryData registry = [] {
            RegistryData data;
            data.Classes = { { "Zamin.VisualGraph", MakeVisualGraphClassInfo() } };
            return data;
        }();
        return registry;
    }
    // Where a registrar writes: the staged registry while a module loads, else the live one (a change of the live
    // registry is a new generation).
    static RegistryData& Target()
    {
        if (s_StagedRegistry) return *s_StagedRegistry;
        ++s_Generation;
        return Registry();
    }

    const ScriptMethodInfo* ScriptClassInfo::FindMethod(const std::string& name) const
    {
        for (const auto& method : Methods)
            if (method.Name == name) return &method;
        return nullptr;
    }

    void ScriptRegistry::Register(const ScriptClassInfo& info)
    {
        if (info.Name != "Zamin.VisualGraph") Target().Classes[info.Name] = info;
    }

    void ScriptRegistry::Unregister(const std::string& name) { if (name != "Zamin.VisualGraph") Target().Classes.erase(name); }

    const ScriptClassInfo* ScriptRegistry::Find(const std::string& name)
    {
        auto it = Registry().Classes.find(name);
        return it != Registry().Classes.end() ? &it->second : nullptr;
    }

    const std::map<std::string, ScriptClassInfo>& ScriptRegistry::GetAll() { return Registry().Classes; }

    ScriptableEntity* ScriptRegistry::Instantiate(const std::string& name)
    {
        const ScriptClassInfo* info = Find(name);
        return info && info->Factory ? info->Factory() : nullptr;
    }

    void ScriptRegistry::RegisterEnum(const ScriptEnumInfo& info) { Target().Enums[info.Name] = info; }
    void ScriptRegistry::UnregisterEnum(const std::string& name) { Target().Enums.erase(name); }
    const ScriptEnumInfo* ScriptRegistry::FindEnum(const std::string& name)
    {
        auto it = Registry().Enums.find(name);
        return it != Registry().Enums.end() ? &it->second : nullptr;
    }
    const std::map<std::string, ScriptEnumInfo>& ScriptRegistry::GetEnums() { return Registry().Enums; }
    void ScriptRegistry::RegisterStruct(const ScriptStructInfo& info) { Target().Structs[info.Name] = info; }
    void ScriptRegistry::UnregisterStruct(const std::string& name) { Target().Structs.erase(name); }
    const ScriptStructInfo* ScriptRegistry::FindStruct(const std::string& name)
    {
        auto it = Registry().Structs.find(name);
        return it != Registry().Structs.end() ? &it->second : nullptr;
    }
    const std::map<std::string, ScriptStructInfo>& ScriptRegistry::GetStructs() { return Registry().Structs; }
    void ScriptRegistry::RegisterLibrary(const ScriptLibraryInfo& info) { Target().Libraries[info.Name] = info; }
    void ScriptRegistry::UnregisterLibrary(const std::string& name) { Target().Libraries.erase(name); }
    const ScriptLibraryInfo* ScriptRegistry::FindLibrary(const std::string& name)
    {
        auto it = Registry().Libraries.find(name);
        return it != Registry().Libraries.end() ? &it->second : nullptr;
    }
    const std::map<std::string, ScriptLibraryInfo>& ScriptRegistry::GetLibraries() { return Registry().Libraries; }
    const ScriptMethodInfo* ScriptRegistry::FindMethod(const std::string& key, std::string* owner)
    {
        const size_t dot = key.rfind('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 == key.size()) return nullptr;
        const std::string name = key.substr(0, dot), method = key.substr(dot + 1);
        if (owner) *owner = name;
        if (const auto* info = Find(name)) return info->FindMethod(method);
        if (const auto* library = FindLibrary(name))
            for (const auto& function : library->Functions)
                if (function.Name == method) return &function;
        return nullptr;
    }
    uint64_t ScriptRegistry::Generation() { return s_Generation; }

    void ScriptRegistry::Remove(const Names& names)
    {
        RegistryData& live = Registry();
        for (const auto& name : names.Classes) if (name != "Zamin.VisualGraph") live.Classes.erase(name);
        for (const auto& name : names.Enums) live.Enums.erase(name);
        for (const auto& name : names.Structs) live.Structs.erase(name);
        for (const auto& name : names.Libraries) live.Libraries.erase(name);
        ++s_Generation;
    }

    // ------------------------------------------------------------------ stages (plugins)
    struct ScriptRegistryStage::Data
    {
        RegistryData Staged;
        bool Capturing = false;
    };
    static bool s_StageActive = false;

    ScriptRegistryStage::ScriptRegistryStage()
    {
        if (s_StageActive || s_LoadingModule || s_StagedRegistry)
            return;
        m_Data = new Data();
        m_Valid = true;
        s_StageActive = true;
        Capture(true);
    }

    ScriptRegistryStage::~ScriptRegistryStage()
    {
        if (!m_Valid)
            return;
        Capture(false);
        delete m_Data;
        s_StageActive = false;
    }

    void ScriptRegistryStage::Capture(bool capture)
    {
        if (!m_Valid || m_Data->Capturing == capture)
            return;
        m_Data->Capturing = capture;
        s_StagedRegistry = capture ? &m_Data->Staged : nullptr;
    }

    ScriptRegistry::Names ScriptRegistryStage::GetNames() const
    {
        ScriptRegistry::Names names;
        if (!m_Valid)
            return names;
        for (const auto& [name, info] : m_Data->Staged.Classes) names.Classes.push_back(name);
        for (const auto& [name, info] : m_Data->Staged.Enums) names.Enums.push_back(name);
        for (const auto& [name, info] : m_Data->Staged.Structs) names.Structs.push_back(name);
        for (const auto& [name, info] : m_Data->Staged.Libraries) names.Libraries.push_back(name);
        return names;
    }

    std::vector<std::string> ScriptRegistryStage::GetConflicts() const
    {
        std::vector<std::string> conflicts;
        if (!m_Valid)
            return conflicts;
        const RegistryData& live = Registry();
        for (const auto& [name, info] : m_Data->Staged.Classes) if (live.Classes.contains(name)) conflicts.push_back("script class " + name);
        for (const auto& [name, info] : m_Data->Staged.Enums) if (live.Enums.contains(name)) conflicts.push_back("enum " + name);
        for (const auto& [name, info] : m_Data->Staged.Structs) if (live.Structs.contains(name)) conflicts.push_back("struct " + name);
        for (const auto& [name, info] : m_Data->Staged.Libraries) if (live.Libraries.contains(name)) conflicts.push_back("function library " + name);
        std::sort(conflicts.begin(), conflicts.end());
        return conflicts;
    }

    void ScriptRegistryStage::Discard()
    {
        if (m_Valid)
            m_Data->Staged = {};
    }

    ScriptRegistry::Names ScriptRegistryStage::Commit()
    {
        ScriptRegistry::Names names = GetNames();
        if (!m_Valid)
            return names;
        Capture(false);
        RegistryData& live = Registry();
        for (auto& [name, info] : m_Data->Staged.Classes) live.Classes[name] = std::move(info);
        for (auto& [name, info] : m_Data->Staged.Enums) live.Enums[name] = std::move(info);
        for (auto& [name, info] : m_Data->Staged.Structs) live.Structs[name] = std::move(info);
        for (auto& [name, info] : m_Data->Staged.Libraries) live.Libraries[name] = std::move(info);
        m_Data->Staged = {};
        ++s_Generation;
        return names;
    }

    // ------------------------------------------------------------------ modules
    namespace {
        struct ModuleData
        {
            void* Handle = nullptr;
            std::filesystem::path Path;
            std::filesystem::path LoadedCopy;
            std::filesystem::file_time_type WriteTime{};
            std::function<void()> BeforeUnload;
            uint32_t Generation = 0;
        };
        ModuleData s_Module;
    }

    void ScriptEngine::SetBeforeUnloadCallback(const std::function<void()>& callback) { s_Module.BeforeUnload = callback; }

    bool ScriptEngine::IsModuleLoaded() { return s_Module.Handle != nullptr; }
    const std::filesystem::path& ScriptEngine::GetModulePath() { return s_Module.Path; }
    std::filesystem::file_time_type ScriptEngine::GetLoadedModuleWriteTime() { return s_Module.WriteTime; }

    void ScriptEngine::UnloadModule()
    {
        if (!s_Module.Handle)
            return;
        if (s_Module.BeforeUnload)
            s_Module.BeforeUnload();
        // Services and state listeners the module's code made must go while that code is loaded.
        Services::Clear();
        GameState::ClearListeners();
#if defined(__linux__) || defined(__APPLE__)
        dlclose(s_Module.Handle);
#endif
        s_Module.Handle = nullptr;
        std::error_code ec;
        if (!s_Module.LoadedCopy.empty())
            std::filesystem::remove(s_Module.LoadedCopy, ec);
        s_Module.LoadedCopy.clear();
        ZM_CORE_INFO("Script module closed");
    }

    int ScriptEngine::RemoveStaleModuleCopies(const std::filesystem::path& folder)
    {
        int removed = 0;
#if defined(__linux__) || defined(__APPLE__)
        std::error_code ec;
        for (auto it = std::filesystem::directory_iterator(folder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        {
            // <name>-<pid>-<generation><ext>: the pid is the second number from the end.
            const std::string stem = it->path().stem().string();
            const size_t last = stem.rfind('-');
            const size_t before = last == std::string::npos || last == 0 ? std::string::npos : stem.rfind('-', last - 1);
            if (before == std::string::npos)
                continue;
            const std::string pidText = stem.substr(before + 1, last - before - 1);
            if (pidText.empty() || pidText.find_first_not_of("0123456789") != std::string::npos || pidText.size() > 9)
                continue;
            const pid_t pid = (pid_t)std::stol(pidText);
            if (pid <= 0 || pid == getpid() || kill(pid, 0) == 0 || errno != ESRCH)
                continue; // running (or not ours to judge)
            std::error_code removeError;
            if (std::filesystem::remove(it->path(), removeError))
                removed++;
        }
#else
        (void)folder;
#endif
        return removed;
    }

    bool ScriptEngine::LoadModule(const std::filesystem::path& path)
    {
        if (s_LoadingModule || s_StagedRegistry) { ZM_CORE_ERROR("A module cannot be loaded while another module is loading"); return false; }
        struct LoadingGuard { LoadingGuard(){s_LoadingModule=true;} ~LoadingGuard(){s_LoadingModule=false;} } loading;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
        {
            ZM_CORE_WARN("Script module not found: '{}' (compile the scripts first)", path.string());
            return false;
        }

#if defined(__linux__) || defined(__APPLE__)
        // Load a uniquely named copy so dlopen never returns a cached handle
        // and the build system can overwrite the original file.
        std::filesystem::path tmpDir = FileSystem::GetTempDirectory() / "zamin-modules";
        std::filesystem::create_directories(tmpDir, ec);
        // Copies of runs that crashed or were killed (UnloadModule deletes the others) are not kept for ever.
        if (const int stale = RemoveStaleModuleCopies(tmpDir); stale > 0)
            ZM_CORE_INFO("Old script module copies deleted: {} ({})", stale, tmpDir.string());
        std::filesystem::path copy = tmpDir / (path.stem().string() + "-" + std::to_string(getpid()) + "-" +
                                               std::to_string(++s_Module.Generation) + path.extension().string());
        const auto sourceWriteTime = std::filesystem::last_write_time(path, ec);
        if (ec) return false;
        std::filesystem::copy_file(path, copy, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec)
        {
            ZM_CORE_ERROR("Could not copy the module: {}", ec.message());
            return false;
        }

        // dlopen runs static constructors. Reject incompatible bytes before executing any of them,
        // and before destroying the working module or its live instances.
        auto compatibility = ModuleABI::Inspect(copy);
        if (!compatibility.Compatible())
        {
            ZM_CORE_ERROR("Script module rejected: {}: {} (engine={}, module={})", path.filename().string(), compatibility.Message,
                          compatibility.EngineFingerprint.substr(0,12), compatibility.ModuleFingerprint.substr(0,12));
            std::filesystem::remove(copy, ec);
            return false;
        }
        RegistryData staged;
        void* handle = nullptr;
        {
            struct RegistrationGuard {
                explicit RegistrationGuard(RegistryData& target){s_StagedRegistry=&target;}
                ~RegistrationGuard(){s_StagedRegistry=nullptr;}
            } registration(staged);
            handle = dlopen(copy.c_str(), RTLD_NOW | RTLD_LOCAL);
        }
        if (!handle)
        {
            ZM_CORE_ERROR("Script module failed to load: {}", dlerror());
            std::filesystem::remove(copy, ec);
            return false;
        }
        UnloadModule();
        const size_t classCount = staged.Classes.size();
        for (auto& [name, info] : staged.Classes) Registry().Classes[name] = std::move(info);
        for (auto& [name, info] : staged.Enums) Registry().Enums[name] = std::move(info);
        for (auto& [name, info] : staged.Structs) Registry().Structs[name] = std::move(info);
        for (auto& [name, info] : staged.Libraries) Registry().Libraries[name] = std::move(info);
        ++s_Generation;
        s_Module.Handle = handle;
        s_Module.Path = path;
        s_Module.LoadedCopy = copy;
        s_Module.WriteTime = sourceWriteTime;
        ZM_CORE_INFO("Script module loaded: {} ({} script classes)", path.filename().string(),
                     classCount);
        return true;
#else
        ZM_CORE_ERROR("Script modules are not supported on this platform yet");
        return false;
#endif
    }

}
