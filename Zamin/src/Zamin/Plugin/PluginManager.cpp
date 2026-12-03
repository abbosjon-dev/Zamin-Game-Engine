#include "Zamin/Plugin/PluginManager.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Plugin/PluginAPI.h"
#include "Zamin/Core/Log.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scripting/ModuleABI.h"
#include "Zamin/Utils/FileSystem.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <set>

#include <dlfcn.h>
#include <unistd.h>

namespace Zamin {
    namespace fs = std::filesystem;

    const char* PluginStateName(PluginState state)
    {
        switch (state)
        {
            case PluginState::NotLoaded: return "Not loaded";
            case PluginState::Loaded: return "Loaded";
            case PluginState::Disabled: return "Disabled";
            case PluginState::Skipped: return "Not for this host";
            case PluginState::Failed: return "Failed";
            case PluginState::Crashed: return "Crashed";
        }
        return "?";
    }

    bool PluginInfo::ModuleChanged() const
    {
        if (State != PluginState::Loaded)
            return false;
        std::error_code ec;
        const auto time = fs::last_write_time(ModulePath, ec);
        return !ec && time != LoadedWriteTime;
    }

    // ------------------------------------------------------------------ crash guard
    namespace {
        // A plugin's code (its library's constructors, its startup / shutdown) runs under a guard: a crash signal on
        // this thread jumps back here instead of ending the process. The plugin's state is unknown afterwards - it is
        // never called again and its library stays mapped (closing it could run more of its broken code).
        struct GuardResult
        {
            int Signal = 0;
            std::string Exception;
            bool Failed() const { return Signal != 0 || !Exception.empty(); }
            std::string Describe() const
            {
                if (Signal)
                {
                    const char* name = Signal == SIGSEGV ? "SIGSEGV" : Signal == SIGBUS ? "SIGBUS" : Signal == SIGFPE ? "SIGFPE"
                                     : Signal == SIGILL ? "SIGILL" : Signal == SIGABRT ? "SIGABRT" : "a signal";
                    return std::format("crashed ({}, signal {})", name, Signal);
                }
                return "threw: " + Exception;
            }
        };
        // Static (not on the guarded frame's stack): what siglongjmp leaves behind is well defined.
        sigjmp_buf* s_Jump = nullptr;
        GuardResult s_GuardResult;

        void GuardHandler(int signal)
        {
            if (s_Jump)
                siglongjmp(*s_Jump, signal);
            std::signal(signal, SIG_DFL);
            std::raise(signal);
        }

        GuardResult RunGuarded(const std::function<void()>& function)
        {
            constexpr int signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };
            struct sigaction previous[std::size(signals)];
            struct sigaction action
            {
            };
            action.sa_handler = GuardHandler;
            sigemptyset(&action.sa_mask);
            action.sa_flags = SA_NODEFER;
            for (size_t i = 0; i < std::size(signals); ++i)
                sigaction(signals[i], &action, &previous[i]);
            sigjmp_buf jump;
            sigjmp_buf* outer = s_Jump;
            s_GuardResult = {};
            if (const int signal = sigsetjmp(jump, 1); signal == 0)
            {
                s_Jump = &jump;
                try
                {
                    function();
                }
                catch (const std::exception& e)
                {
                    s_GuardResult.Exception = *e.what() ? e.what() : "an exception";
                }
                catch (...)
                {
                    s_GuardResult.Exception = "an unknown exception";
                }
            }
            else
                s_GuardResult.Signal = signal;
            s_Jump = outer;
            for (size_t i = 0; i < std::size(signals); ++i)
                sigaction(signals[i], &previous[i], nullptr);
            return s_GuardResult;
        }

        using AbiFunction = int (*)();
        using StartupFunction = bool (*)(PluginContext&);
        using ShutdownFunction = void (*)(PluginContext&);

        struct LoadedPlugin
        {
            void* Handle = nullptr;
            fs::path Copy;
            std::unique_ptr<PluginContext> Context;
            ShutdownFunction Shutdown = nullptr;
        };

        struct ManagerData
        {
            PluginManager::Host Host = PluginManager::Host::Editor;
            fs::path ProjectDirectory;
            std::vector<PluginInfo> Plugins;
            std::map<std::string, LoadedPlugin> Loaded;
            std::map<std::string, std::vector<std::string>> ComponentTypes; // a plugin's types when it was last loaded
            std::function<void(const std::vector<std::string>&)> BeforeUnload;
            uint32_t CopyCounter = 0;
        };
        ManagerData& M()
        {
            static ManagerData data;
            return data;
        }

        PluginInfo* FindMutable(const std::string& name)
        {
            for (auto& p : M().Plugins)
                if (p.Name == name) return &p;
            return nullptr;
        }

        std::set<std::string> ReadDisabled(const fs::path& pluginsDirectory)
        {
            std::set<std::string> disabled;
            const fs::path file = pluginsDirectory / PluginManager::SettingsFileName;
            std::error_code ec;
            if (!fs::is_regular_file(file, ec))
                return disabled;
            const auto j = ParseJson<nlohmann::json>(FileSystem::ReadTextFile(file), false);
            if (j.is_object() && j.contains("Disabled") && j["Disabled"].is_array())
                for (const auto& name : j["Disabled"])
                    if (name.is_string()) disabled.insert(name.get<std::string>());
            return disabled;
        }

        bool WriteDisabled(const fs::path& pluginsDirectory, const std::vector<PluginInfo>& plugins)
        {
            nlohmann::ordered_json list = nlohmann::ordered_json::array();
            std::vector<std::string> names;
            for (const auto& p : plugins)
                if (!p.Enabled) names.push_back(p.Name);
            std::sort(names.begin(), names.end());
            for (const auto& name : names) list.push_back(name);
            nlohmann::ordered_json j;
            j["Disabled"] = std::move(list);
            return FileSystem::WriteTextFileAtomic(pluginsDirectory / PluginManager::SettingsFileName, j.dump(2) + "\n");
        }

        // The plugin folders of a Plugins directory: Plugins/<folder>/<Name>.zplugin (one manifest a folder).
        std::vector<PluginInfo> Scan(const fs::path& pluginsDirectory)
        {
            std::vector<PluginInfo> found;
            std::error_code ec;
            if (!fs::is_directory(pluginsDirectory, ec))
                return found;
            std::vector<fs::path> folders;
            for (auto it = fs::directory_iterator(pluginsDirectory, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
                if (it->is_directory(ec))
                    folders.push_back(it->path());
            std::sort(folders.begin(), folders.end());
            const std::set<std::string> disabled = ReadDisabled(pluginsDirectory);
            std::set<std::string> names;
            for (const fs::path& folder : folders)
            {
                std::vector<fs::path> manifests;
                for (auto it = fs::directory_iterator(folder, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
                    if (it->path().extension() == ".zplugin" && it->is_regular_file(ec))
                        manifests.push_back(it->path());
                if (manifests.empty())
                    continue; // not a plugin folder
                std::sort(manifests.begin(), manifests.end());
                PluginInfo info;
                info.Directory = folder;
                info.ManifestPath = manifests.front();
                info.Name = folder.filename().string();
                if (manifests.size() > 1)
                    info.ManifestError = "the folder has more than one .zplugin manifest";
                else if (PluginManifest::Load(info.ManifestPath, info.Manifest, &info.ManifestError))
                {
                    info.Name = info.Manifest.Name;
                    info.ModulePath = folder / info.Manifest.Module;
                }
                if (!info.ManifestError.empty())
                {
                    info.State = PluginState::Failed;
                    info.Error = "invalid manifest " + info.ManifestPath.filename().string() + ": " + info.ManifestError;
                }
                else if (!names.insert(info.Name).second)
                {
                    info.State = PluginState::Failed;
                    info.ManifestError = "another plugin folder has the name " + info.Name;
                    info.Error = info.ManifestError;
                    info.Name += " (" + folder.filename().string() + ")";
                }
                info.Enabled = !disabled.contains(info.Name);
                if (!info.Enabled && info.State == PluginState::NotLoaded)
                    info.State = PluginState::Disabled;
                found.push_back(std::move(info));
            }
            return found;
        }

        std::string Requirement(const PluginDependency& d)
        {
            return d.MinVersion == PluginVersion{} ? d.Name : std::format("{} {} or newer", d.Name, d.MinVersion.ToString());
        }

        // Closes a plugin library with its static destructors' registry calls going to a throwaway stage: they never
        // touch the live registry (a name the plugin was refused for may belong to someone else).
        void CloseLibrary(void* handle)
        {
            if (!handle)
                return;
            ScriptRegistryStage sink;
            dlclose(handle);
        }

        void RemoveCopy(const fs::path& copy)
        {
            std::error_code ec;
            if (!copy.empty())
                fs::remove(copy, ec);
        }

        bool LoadOne(PluginInfo& p, std::vector<std::string>& chain, std::string& error);

        bool Fail(PluginInfo& p, std::string& error, std::string message, PluginState state = PluginState::Failed)
        {
            p.State = state;
            p.Error = std::move(message);
            error = std::format("Plugin {}: {}", p.Name, p.Error);
            ZM_CORE_ERROR("{}", error);
            return false;
        }

        bool LoadDependencies(PluginInfo& p, std::vector<std::string>& chain, std::string& error)
        {
            const bool editor = M().Host == PluginManager::Host::Editor;
            for (const PluginDependency& d : p.Manifest.Dependencies)
            {
                PluginInfo* dep = FindMutable(d.Name);
                if (!dep)
                    return Fail(p, error, std::format("it needs the plugin {}, which is not in the project's Plugins folder", Requirement(d)));
                if (!dep->ManifestError.empty())
                    return Fail(p, error, std::format("it needs the plugin {}, whose manifest is invalid: {}", d.Name, dep->ManifestError));
                if (dep->Manifest.Version < d.MinVersion)
                    return Fail(p, error, std::format("it needs the plugin {}; the project has version {}", Requirement(d), dep->Manifest.Version.ToString()));
                if (!dep->Enabled)
                    return Fail(p, error, std::format("it needs the plugin {}, which is disabled in this project", d.Name));
                if (editor ? !dep->Manifest.Editor : !dep->Manifest.Runtime)
                    return Fail(p, error, std::format("it needs the plugin {}, which is not loaded in the {}", d.Name, editor ? "editor" : "game"));
                if (std::find(chain.begin(), chain.end(), d.Name) != chain.end())
                {
                    std::string cycle;
                    for (const auto& name : chain) cycle += name + " -> ";
                    return Fail(p, error, "its dependencies form a cycle: " + cycle + d.Name);
                }
                std::string inner;
                if (!LoadOne(*dep, chain, inner))
                    return Fail(p, error, std::format("its dependency {} did not load ({})", d.Name, dep->Error));
            }
            return true;
        }

        bool LoadOne(PluginInfo& p, std::vector<std::string>& chain, std::string& error)
        {
            if (p.State == PluginState::Loaded)
                return true;
            ManagerData& m = M();
            const bool editor = m.Host == PluginManager::Host::Editor;
            if (!p.ManifestError.empty())
                return Fail(p, error, "invalid manifest: " + p.ManifestError);
            if (!p.Enabled)
            {
                p.State = PluginState::Disabled;
                p.Error.clear();
                error = std::format("Plugin {}: disabled in this project", p.Name);
                return false;
            }
            if (editor ? !p.Manifest.Editor : !p.Manifest.Runtime)
            {
                p.State = PluginState::Skipped;
                p.Error = editor ? "a game-only plugin (\"Editor\": false)" : "an editor-only plugin (\"Runtime\": false)";
                error = std::format("Plugin {}: {}", p.Name, p.Error);
                return false;
            }
            if (p.Manifest.EngineABI != PluginEngineABI)
                return Fail(p, error, std::format("it was built for plugin engine ABI {}; this engine uses {}. Rebuild it with this engine's SDK",
                                                  p.Manifest.EngineABI, PluginEngineABI));
            chain.push_back(p.Name);
            const bool dependencies = LoadDependencies(p, chain, error);
            chain.pop_back();
            if (!dependencies)
                return false;

            std::error_code ec;
            if (!fs::is_regular_file(p.ModulePath, ec))
                return Fail(p, error, std::format("its library {} is missing (build the plugin first)", p.Manifest.Module.generic_string()));
            const fs::path temp = FileSystem::GetTempDirectory() / "zamin-plugins";
            fs::create_directories(temp, ec);
            ScriptEngine::RemoveStaleModuleCopies(temp);
            const fs::path copy = temp / std::format("{}-{}-{}.so", p.Name, getpid(), ++m.CopyCounter);
            const auto writeTime = fs::last_write_time(p.ModulePath, ec);
            fs::copy_file(p.ModulePath, copy, fs::copy_options::overwrite_existing, ec);
            if (ec)
                return Fail(p, error, "its library could not be copied: " + ec.message());
            // Before any of its code runs: the library must be built with this engine's SDK.
            const ModuleABIReport abi = ModuleABI::Inspect(copy);
            if (!abi.Compatible())
            {
                RemoveCopy(copy);
                return Fail(p, error, "its library does not match this engine: " + abi.Message);
            }

            ScriptRegistryStage stage;
            if (!stage.IsValid())
            {
                RemoveCopy(copy);
                return Fail(p, error, "another module is loading");
            }
            void* handle = nullptr;
            const GuardResult opened = RunGuarded([&] { handle = dlopen(copy.c_str(), RTLD_NOW | RTLD_LOCAL); });
            if (opened.Failed())
                return Fail(p, error, "its library " + opened.Describe() + " while it was opened; it stays unused until the editor restarts",
                            PluginState::Crashed);
            if (!handle)
            {
                const char* why = dlerror();
                RemoveCopy(copy);
                return Fail(p, error, std::string("its library could not be opened: ") + (why ? why : "unknown error"));
            }
            // A refused library: its staged registrations go while its code is still mapped, then it is closed.
            auto closeRefused = [&] {
                stage.Discard();
                CloseLibrary(handle);
                RemoveCopy(copy);
            };
            auto abiFunction = reinterpret_cast<AbiFunction>(dlsym(handle, "ZaminPluginEngineABI"));
            auto startup = reinterpret_cast<StartupFunction>(dlsym(handle, "ZaminPluginStartup"));
            auto shutdown = reinterpret_cast<ShutdownFunction>(dlsym(handle, "ZaminPluginShutdown"));
            if (!abiFunction || !startup || !shutdown)
            {
                closeRefused();
                return Fail(p, error, "its library has no plugin entry points (ZM_PLUGIN)");
            }
            if (const int built = abiFunction(); built != PluginEngineABI)
            {
                closeRefused();
                return Fail(p, error, std::format("its library was built for plugin engine ABI {}; this engine uses {}", built, PluginEngineABI));
            }

            auto context = std::make_unique<PluginContext>(p.Name, p.Manifest.Version.ToString(), p.Directory, editor);
            bool started = false;
            const GuardResult ran = RunGuarded([&] { started = startup(*context); });
            if (ran.Signal)
            {
                // Its registrations are dropped with the stage; its library stays mapped (never called again).
                return Fail(p, error, "its startup " + ran.Describe() + "; it stays unused until the editor restarts", PluginState::Crashed);
            }
            if (ran.Failed() || !started)
            {
                const std::string why = ran.Failed() ? "its startup " + ran.Describe()
                                      : "its startup failed: " + (context->GetError().empty() ? std::string("it returned false") : context->GetError());
                closeRefused();
                return Fail(p, error, why);
            }
            std::vector<std::string> conflicts = stage.GetConflicts();
            for (auto& c : PluginRegistry::GetConflicts(context->GetPending()))
                conflicts.push_back(std::move(c));
            if (!conflicts.empty())
            {
                std::string list;
                for (const auto& c : conflicts) list += (list.empty() ? "" : ", ") + c;
                RunGuarded([&] { shutdown(*context); });
                closeRefused();
                return Fail(p, error, "it registers names that exist already: " + list);
            }

            // Everything goes live at once.
            p.ScriptNames = stage.Commit();
            auto& types = m.ComponentTypes[p.Name];
            types.clear();
            for (const auto& c : context->GetPending().Components)
                types.push_back(c.Name);
            p.Registrations = context->GetPending().Count();
            PluginRegistry::Commit(context->GetPending());
            LoadedPlugin& loaded = m.Loaded[p.Name];
            loaded.Handle = handle;
            loaded.Copy = copy;
            loaded.Context = std::move(context);
            loaded.Shutdown = shutdown;
            p.State = PluginState::Loaded;
            p.Error.clear();
            p.LoadedWriteTime = writeTime;
            ++p.LoadCount;
            ZM_CORE_INFO("Plugin loaded: {} {} ({} registrations, {} script names)", p.Name, p.Manifest.Version.ToString(), p.Registrations,
                         p.ScriptNames.Count());
            return true;
        }

        void UnloadOne(PluginInfo& p)
        {
            ManagerData& m = M();
            auto it = m.Loaded.find(p.Name);
            if (it == m.Loaded.end())
                return;
            LoadedPlugin loaded = std::move(it->second);
            m.Loaded.erase(it);
            const GuardResult stopped = RunGuarded([&] { loaded.Shutdown(*loaded.Context); });
            // Its registrations go whatever its shutdown did: nothing the engine keeps points into it afterwards.
            PluginRegistry::RemovePlugin(p.Name);
            ScriptRegistry::Remove(p.ScriptNames);
            p.ScriptNames = {};
            p.Registrations = 0;
            loaded.Context.reset();
            if (stopped.Signal)
            {
                p.State = PluginState::Crashed;
                p.Error = "its shutdown " + stopped.Describe() + "; its library stays mapped but unused";
                ZM_CORE_ERROR("Plugin {}: {}", p.Name, p.Error);
                return;
            }
            if (stopped.Failed())
                ZM_CORE_WARN("Plugin {}: its shutdown {}", p.Name, stopped.Describe());
            CloseLibrary(loaded.Handle);
            RemoveCopy(loaded.Copy);
            p.State = p.Enabled ? PluginState::NotLoaded : PluginState::Disabled;
            p.Error.clear();
            ZM_CORE_INFO("Plugin unloaded: {}", p.Name);
        }

        void CollectDependents(const std::string& name, std::vector<std::string>& out)
        {
            for (const auto& p : M().Plugins)
            {
                if (!p.IsLoaded() || std::find(out.begin(), out.end(), p.Name) != out.end())
                    continue;
                for (const auto& d : p.Manifest.Dependencies)
                    if (d.Name == name)
                    {
                        CollectDependents(p.Name, out); // the ones that depend on it go before it
                        if (std::find(out.begin(), out.end(), p.Name) == out.end())
                            out.push_back(p.Name);
                        break;
                    }
            }
        }
    }

    // ------------------------------------------------------------------ manager
    void PluginManager::SetHost(Host host) { M().Host = host; }
    PluginManager::Host PluginManager::GetHost() { return M().Host; }
    const fs::path& PluginManager::GetProjectDirectory() { return M().ProjectDirectory; }
    fs::path PluginManager::GetPluginsDirectory() { return M().ProjectDirectory.empty() ? fs::path() : M().ProjectDirectory / "Plugins"; }
    const std::vector<PluginInfo>& PluginManager::GetPlugins() { return M().Plugins; }
    const PluginInfo* PluginManager::Find(const std::string& name) { return FindMutable(name); }
    void PluginManager::SetBeforeUnloadCallback(std::function<void(const std::vector<std::string>&)> callback) { M().BeforeUnload = std::move(callback); }

    void PluginManager::Discover(const fs::path& projectDirectory)
    {
        UnloadAll();
        ManagerData& m = M();
        m.ProjectDirectory = projectDirectory;
        m.Plugins = projectDirectory.empty() ? std::vector<PluginInfo>() : Scan(GetPluginsDirectory());
        if (!m.Plugins.empty())
            ZM_CORE_INFO("Plugins found: {} ({})", m.Plugins.size(), GetPluginsDirectory().string());
    }

    void PluginManager::Rescan()
    {
        ManagerData& m = M();
        if (m.ProjectDirectory.empty())
            return;
        std::vector<PluginInfo> found = Scan(GetPluginsDirectory());
        std::vector<PluginInfo> next;
        for (auto& p : m.Plugins)
            if (p.IsLoaded() || p.State == PluginState::Crashed)
                next.push_back(std::move(p)); // a loaded plugin stays as it is (its manifest is re-read on reload)
        for (auto& f : found)
            if (std::none_of(next.begin(), next.end(), [&](const PluginInfo& p) { return p.Name == f.Name; }))
                next.push_back(std::move(f));
        std::sort(next.begin(), next.end(), [](const PluginInfo& a, const PluginInfo& b) { return a.Directory < b.Directory; });
        m.Plugins = std::move(next);
    }

    size_t PluginManager::LoadAll()
    {
        size_t loaded = 0;
        for (size_t i = 0; i < M().Plugins.size(); ++i)
        {
            PluginInfo& p = M().Plugins[i];
            if (p.State == PluginState::NotLoaded)
            {
                std::vector<std::string> chain;
                std::string error;
                LoadOne(p, chain, error);
            }
        }
        for (const auto& p : M().Plugins)
            loaded += p.IsLoaded() ? 1 : 0;
        return loaded;
    }

    void PluginManager::UnloadAll()
    {
        ManagerData& m = M();
        std::vector<std::string> order;
        for (const auto& p : m.Plugins)
            if (p.IsLoaded() && std::find(order.begin(), order.end(), p.Name) == order.end())
            {
                CollectDependents(p.Name, order);
                if (std::find(order.begin(), order.end(), p.Name) == order.end())
                    order.push_back(p.Name);
            }
        if (order.empty())
            return;
        if (m.BeforeUnload)
            m.BeforeUnload(order);
        for (const auto& name : order)
            if (PluginInfo* p = FindMutable(name))
                UnloadOne(*p);
    }

    bool PluginManager::Load(const std::string& name, std::string* error)
    {
        std::string message;
        PluginInfo* p = FindMutable(name);
        if (!p)
            message = "Plugin " + name + ": not found in the project's Plugins folder";
        else
        {
            if (p->State == PluginState::Crashed)
                message = "Plugin " + name + ": it crashed earlier; restart to try it again";
            else
            {
                if (p->IsLoaded())
                    return true;
                // A failed plugin is tried again from its manifest as it is now (it may have been fixed).
                if (p->State == PluginState::Failed || p->State == PluginState::Skipped || p->State == PluginState::NotLoaded)
                {
                    PluginManifest manifest;
                    std::string manifestError;
                    if (PluginManifest::Load(p->ManifestPath, manifest, &manifestError) && manifest.Name == p->Name)
                    {
                        p->Manifest = std::move(manifest);
                        p->ManifestError.clear();
                        p->ModulePath = p->Directory / p->Manifest.Module;
                    }
                    else if (!manifestError.empty())
                        p->ManifestError = manifestError;
                }
                std::vector<std::string> chain;
                if (LoadOne(*p, chain, message))
                    return true;
            }
        }
        if (error) *error = message;
        return false;
    }

    std::vector<std::string> PluginManager::GetDependents(const std::string& name)
    {
        std::vector<std::string> out;
        CollectDependents(name, out);
        return out;
    }

    bool PluginManager::Unload(const std::string& name, std::string* error, std::vector<std::string>* unloaded)
    {
        PluginInfo* p = FindMutable(name);
        if (!p || !p->IsLoaded())
        {
            if (error) *error = "Plugin " + name + ": not loaded";
            return false;
        }
        std::vector<std::string> order = GetDependents(name);
        order.push_back(name);
        if (M().BeforeUnload)
            M().BeforeUnload(order);
        for (const auto& n : order)
            if (PluginInfo* q = FindMutable(n))
                UnloadOne(*q);
        if (unloaded) *unloaded = order;
        return true;
    }

    bool PluginManager::Reload(const std::string& name, std::string* error)
    {
        std::vector<std::string> unloaded;
        const PluginInfo* p = Find(name);
        if (p && p->IsLoaded() && !Unload(name, error, &unloaded))
            return false;
        if (unloaded.empty())
            unloaded.push_back(name);
        // The plugin itself first (the list has it last), then its dependents again.
        bool ok = Load(name, error);
        for (auto it = unloaded.rbegin(); ok && it != unloaded.rend(); ++it)
            if (*it != name)
            {
                std::string dependentError;
                if (!Load(*it, &dependentError))
                    ZM_CORE_WARN("{}", dependentError);
            }
        return ok;
    }

    bool PluginManager::SetEnabled(const std::string& name, bool enabled, std::string* error)
    {
        PluginInfo* p = FindMutable(name);
        if (!p)
        {
            if (error) *error = "Plugin " + name + ": not found";
            return false;
        }
        if (p->Enabled == enabled)
            return true;
        if (!enabled)
        {
            if (p->IsLoaded())
                Unload(name, error);
            p = FindMutable(name);
            p->Enabled = false;
            if (p->State != PluginState::Crashed)
            {
                p->State = PluginState::Disabled;
                p->Error.clear();
            }
        }
        else
        {
            p->Enabled = true;
            if (p->State == PluginState::Disabled)
                p->State = PluginState::NotLoaded;
        }
        if (!WriteDisabled(GetPluginsDirectory(), M().Plugins))
            ZM_CORE_WARN("The plugin settings could not be written: {}", (GetPluginsDirectory() / SettingsFileName).string());
        return enabled ? Load(name, error) : true;
    }

    std::vector<std::string> PluginManager::GetComponentTypes(const std::string& plugin)
    {
        std::vector<std::string> types;
        if (auto it = M().ComponentTypes.find(plugin); it != M().ComponentTypes.end())
            types = it->second;
        for (const auto& type : PluginRegistry::GetComponentTypes())
            if (type.Plugin == plugin && std::find(types.begin(), types.end(), type.Name) == types.end())
                types.push_back(type.Name);
        return types;
    }

    // A type belongs to the plugin when it registered it, or (never loaded in this session) by the "Plugin." prefix.
    static bool OwnsType(const std::string& type, const std::string& plugin, const std::vector<std::string>& known)
    {
        if (std::find(known.begin(), known.end(), type) != known.end())
            return true;
        if (const PluginComponentType* live = PluginRegistry::FindComponentType(type))
            return live->Plugin == plugin;
        return type.size() > plugin.size() && type.compare(0, plugin.size(), plugin) == 0 && type[plugin.size()] == '.';
    }

    size_t PluginManager::CountComponentUses(Scene& scene, const std::string& plugin, std::vector<std::string>* types)
    {
        const std::vector<std::string> known = GetComponentTypes(plugin);
        std::set<std::string> seen;
        size_t entities = 0;
        auto& registry = scene.GetRegistry();
        for (auto e : registry.view<PluginComponentsComponent>())
        {
            bool uses = false;
            for (const auto& item : registry.get<PluginComponentsComponent>(e).Items)
                if (OwnsType(item.Type, plugin, known))
                {
                    uses = true;
                    seen.insert(item.Type);
                }
            entities += uses ? 1 : 0;
        }
        if (types) types->assign(seen.begin(), seen.end());
        return entities;
    }

    size_t PluginManager::StripComponents(Scene& scene, const std::string& plugin)
    {
        const std::vector<std::string> known = GetComponentTypes(plugin);
        size_t removed = 0;
        auto& registry = scene.GetRegistry();
        std::vector<entt::entity> empty;
        for (auto e : registry.view<PluginComponentsComponent>())
        {
            auto& c = registry.get<PluginComponentsComponent>(e);
            removed += std::erase_if(c.Items, [&](const PluginComponentData& item) { return OwnsType(item.Type, plugin, known); });
            if (c.Items.empty())
                empty.push_back(e);
        }
        for (auto e : empty)
            registry.remove<PluginComponentsComponent>(e);
        return removed;
    }

    PluginManager::ExportResult PluginManager::ExportRuntimePlugins(const fs::path& projectDirectory, const fs::path& gameDirectory)
    {
        ExportResult result;
        const std::vector<PluginInfo> plugins = Scan(projectDirectory / "Plugins");
        std::error_code ec;
        fs::remove_all(gameDirectory / "Plugins", ec); // a folder exported before keeps nothing left out now
        auto exported = [&](const PluginInfo& p) { return p.ManifestError.empty() && p.Enabled && p.Manifest.Runtime; };
        for (const PluginInfo& p : plugins)
        {
            if (!p.ManifestError.empty())
            {
                result.Errors.push_back(std::format("plugin folder {}: {}", p.Directory.filename().string(), p.Error));
                continue;
            }
            if (!p.Enabled)
            {
                result.Skipped.push_back(p.Name + " (disabled)");
                continue;
            }
            if (!p.Manifest.Runtime)
            {
                result.Skipped.push_back(p.Name + " (editor only)");
                continue;
            }
            bool ok = true;
            for (const auto& d : p.Manifest.Dependencies)
            {
                auto dep = std::find_if(plugins.begin(), plugins.end(), [&](const PluginInfo& q) { return q.Name == d.Name; });
                if (dep == plugins.end() || !exported(*dep) || dep->Manifest.Version < d.MinVersion)
                {
                    result.Errors.push_back(std::format("plugin {} needs {}, which the game does not get ({})", p.Name, Requirement(d),
                                                        dep == plugins.end() ? "missing" : !dep->ManifestError.empty() ? "invalid manifest"
                                                        : !dep->Enabled ? "disabled" : !dep->Manifest.Runtime ? "editor only" : "too old"));
                    ok = false;
                }
            }
            if (p.Manifest.EngineABI != PluginEngineABI)
            {
                result.Errors.push_back(std::format("plugin {} was built for plugin engine ABI {} (this engine: {})", p.Name, p.Manifest.EngineABI, PluginEngineABI));
                ok = false;
            }
            if (!fs::is_regular_file(p.ModulePath, ec))
            {
                result.Errors.push_back(std::format("plugin {}: its library {} is missing (build the plugin first)", p.Name, p.Manifest.Module.generic_string()));
                ok = false;
            }
            else if (const ModuleABIReport abi = ModuleABI::Inspect(p.ModulePath); !abi.Compatible())
            {
                result.Errors.push_back(std::format("plugin {}: its library does not match this engine: {}", p.Name, abi.Message));
                ok = false;
            }
            if (!ok)
                continue;
            const fs::path target = gameDirectory / "Plugins" / p.Directory.filename();
            fs::create_directories(target / p.Manifest.Module.parent_path(), ec);
            fs::copy_file(p.ManifestPath, target / p.ManifestPath.filename(), fs::copy_options::overwrite_existing, ec);
            if (!ec)
                fs::copy_file(p.ModulePath, target / p.Manifest.Module, fs::copy_options::overwrite_existing, ec);
            // Data files the plugin reads at runtime (PluginContext::GetDirectory() / "Data").
            if (!ec && fs::is_directory(p.Directory / "Data"))
                fs::copy(p.Directory / "Data", target / "Data", fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec)
            {
                result.Errors.push_back(std::format("plugin {} could not be copied: {}", p.Name, ec.message()));
                continue;
            }
            result.Exported.push_back(p.Name);
            result.Modules.push_back(target / p.Manifest.Module);
        }
        return result;
    }
}
