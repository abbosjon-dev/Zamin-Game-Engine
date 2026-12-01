// The plugin system with real plugin libraries (ctest PluginSystem, docs/Plugins.md): the sample plugins Spinner and
// SpinnerTools, a second build of Spinner, and the test plugins of Tests/Fixtures/Plugins, put into a temporary
// project's Plugins/ folder. It checks:
//   - loading in dependency order; refusals with a clear message (plugin engine ABI, a missing / too old dependency);
//   - a startup that crashes (SIGSEGV) or throws does not end the process and leaves nothing registered;
//   - a refused plugin that registers a name another plugin owns does not remove the owner's registration;
//   - static registrations (ZM_REGISTER_SCRIPT / ZM_REGISTER_FUNCTIONS) are staged and removed with the plugin;
//   - unloading removes every registration (components, systems, importers, panels, menu items, graph functions) and
//     unloads the dependents first; component data on entities stays and is saved unchanged; it can be stripped;
//   - load / unload / reload many times (under AddressSanitizer: no access to an unloaded plugin), a rebuilt library
//     is picked up by a reload;
//   - the project setting (enabled / disabled) persists; the runtime host skips editor-only plugins;
//   - an export bundles only the enabled runtime plugins, and the exported game (ZaminPlayer --headless) loads them
//     and runs their system.
//   ZaminPluginTests <libSpinner> <libSpinnerV2> <libSpinnerTools> <libGadget> <libCrasher> <libThrower> <libClash>
//                    <ZaminPlayer> [loops]
#include <Zamin/Zamin.h>
#include <Zamin/Core/Process.h>
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Plugin/PluginManager.h>
#include <Zamin/Scene/SceneSerializer.h>
#include <Zamin/Utils/FileSystem.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

using namespace Zamin;
namespace fs = std::filesystem;

namespace {
    int s_Checks = 0;
    void Check(bool ok, const std::string& message)
    {
        ++s_Checks;
        if (!ok) throw std::runtime_error(message);
    }
    bool Contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

    void WriteManifest(const fs::path& folder, const std::string& name, const std::string& version, int abi, const std::string& module,
                       const std::string& dependencies = "[]", bool editor = true, bool runtime = true)
    {
        fs::create_directories(folder);
        FileSystem::WriteTextFile(folder / (name + ".zplugin"),
                                  std::format(R"({{ "Name": "{}", "Version": "{}", "EngineABI": {}, "Module": "{}", "Dependencies": {},
                                                  "Editor": {}, "Runtime": {} }})",
                                              name, version, abi, module, dependencies, editor ? "true" : "false", runtime ? "true" : "false"));
    }
    void Install(const fs::path& folder, const fs::path& library, const std::string& module)
    {
        fs::create_directories((folder / module).parent_path());
        fs::copy_file(library, folder / module, fs::copy_options::overwrite_existing);
    }
    const PluginInfo& Info(const std::string& name)
    {
        const PluginInfo* p = PluginManager::Find(name);
        Check(p != nullptr, "plugin found: " + name);
        return *p;
    }
    void ExpectState(const std::string& name, PluginState state, const std::string& errorPart = {})
    {
        const PluginInfo& p = Info(name);
        Check(p.State == state, std::format("{}: state {} (expected {}): {}", name, PluginStateName(p.State), PluginStateName(state), p.Error));
        if (!errorPart.empty())
            Check(Contains(p.Error, errorPart), std::format("{}: the error names the cause '{}': {}", name, errorPart, p.Error));
    }
    float Turns(float turns)
    {
        const ScriptMethodInfo* method = ScriptRegistry::FindMethod("SpinnerMath.TurnsToDegrees");
        Check(method && method->Invoke, "SpinnerMath.TurnsToDegrees is registered");
        ScriptValue argument = turns;
        return method->Invoke(nullptr, &argument).get<float>();
    }
    bool NothingOf(const std::string& plugin)
    {
        auto mine = [&](const auto& list) {
            for (const auto& item : list)
                if (item.Plugin == plugin) return true;
            return false;
        };
        return !mine(PluginRegistry::GetComponentTypes()) && !mine(PluginRegistry::GetSystems()) && !mine(PluginRegistry::GetImporters()) &&
               !mine(PluginRegistry::GetPanels()) && !mine(PluginRegistry::GetMenuItems());
    }
}

int main(int argc, char** argv)
{
    if (argc < 9)
    {
        std::fprintf(stderr, "usage: ZaminPluginTests <libSpinner> <libSpinnerV2> <libSpinnerTools> <libGadget> <libCrasher> <libThrower> <libClash> <ZaminPlayer> [loops]\n");
        return 2;
    }
    const fs::path spinner = argv[1], spinnerV2 = argv[2], tools = argv[3], gadget = argv[4], crasher = argv[5], thrower = argv[6], clash = argv[7],
                   player = argv[8];
    const int loops = argc > 9 ? std::max(1, std::atoi(argv[9])) : 100;
    const fs::path work = FileSystem::CreateTempDirectory("zamin-plugin-test");
    int result = 0;
    const auto began = std::chrono::steady_clock::now();
    try
    {
        // ------------------------------------------------------------ a project with every kind of plugin
        const fs::path project = work / "Project";
        const fs::path plugins = project / "Plugins";
        fs::create_directories(project / "Assets" / "Scenes");
        FileSystem::WriteTextFile(project / "PluginTest.zproject", R"({ "Version": 2, "Project": { "Name": "PluginTest", "StartScene": "Scenes/Main.zscene",
            "AssetDirectory": "Assets" } })");
        // The scene: one entity that spins (45 degrees a second around Y) and one with another plugin's data.
        FileSystem::WriteTextFile(project / "Assets" / "Scenes" / "Main.zscene", R"({ "Scene": "Main", "Version": 5, "Entities": [
            { "Entity": 1001, "Tag": "Wheel", "Transform": { "Translation": [0,0,0], "Rotation": [0,0,0], "Scale": [1,1,1] },
              "PluginComponents": { "Spinner.Spin": { "Speed": { "Type": "Float", "Value": 45.0 }, "Axis": { "Type": "Vec3", "Value": [0,1,0] },
                                                      "Enabled": { "Type": "Bool", "Value": true } } } },
            { "Entity": 1002, "Tag": "Box", "Transform": { "Translation": [1,0,0], "Rotation": [0,0,0], "Scale": [1,1,1] },
              "PluginComponents": { "Gadget.Battery": { "Charge": { "Type": "Float", "Value": 0.25 } } } } ] })");
        WriteManifest(plugins / "Spinner", "Spinner", "1.0.0", PluginEngineABI, "Binaries/libSpinner.so");
        Install(plugins / "Spinner", spinner, "Binaries/libSpinner.so");
        WriteManifest(plugins / "SpinnerTools", "SpinnerTools", "1.0.0", PluginEngineABI, "Binaries/libSpinnerTools.so",
                      R"([ { "Name": "Spinner", "MinVersion": "1.0.0" } ])", true, false);
        Install(plugins / "SpinnerTools", tools, "Binaries/libSpinnerTools.so");
        WriteManifest(plugins / "Gadget", "Gadget", "0.3.0", PluginEngineABI, "lib/libGadget.so", R"([ "Spinner" ])");
        Install(plugins / "Gadget", gadget, "lib/libGadget.so");
        WriteManifest(plugins / "Crasher", "Crasher", "1.0.0", PluginEngineABI, "libCrasher.so");
        Install(plugins / "Crasher", crasher, "libCrasher.so");
        WriteManifest(plugins / "Thrower", "Thrower", "1.0.0", PluginEngineABI, "libThrower.so");
        Install(plugins / "Thrower", thrower, "libThrower.so");
        WriteManifest(plugins / "Clash", "Clash", "1.0.0", PluginEngineABI, "libClash.so", R"([ "Spinner" ])"); // loads after Spinner
        Install(plugins / "Clash", clash, "libClash.so");
        WriteManifest(plugins / "OldABI", "OldABI", "1.0.0", PluginEngineABI + 98, "libOld.so");
        Install(plugins / "OldABI", spinner, "libOld.so");
        WriteManifest(plugins / "Orphan", "Orphan", "1.0.0", PluginEngineABI, "libOrphan.so", R"([ "Missing" ])");
        Install(plugins / "Orphan", gadget, "libOrphan.so");
        WriteManifest(plugins / "TooNew", "TooNew", "1.0.0", PluginEngineABI, "libTooNew.so", R"([ { "Name": "Spinner", "MinVersion": "2.0.0" } ])");
        Install(plugins / "TooNew", gadget, "libTooNew.so");

        Check(Project::Load(project / "PluginTest.zproject") != nullptr, "the project loads");
        std::vector<std::string> beforeUnload;
        PluginManager::SetBeforeUnloadCallback([&](const std::vector<std::string>& names) { beforeUnload = names; });
        PluginManager::SetHost(PluginManager::Host::Editor);
        PluginManager::Discover(project);
        Check(PluginManager::GetPlugins().size() == 9, "nine plugin folders found");
        const size_t loaded = PluginManager::LoadAll();
        Check(loaded == 3, std::format("Spinner, SpinnerTools and Gadget load ({} loaded)", loaded));
        ExpectState("Spinner", PluginState::Loaded);
        ExpectState("SpinnerTools", PluginState::Loaded);
        ExpectState("Gadget", PluginState::Loaded);
        ExpectState("Crasher", PluginState::Crashed, "SIGSEGV");
        ExpectState("Thrower", PluginState::Failed, "refuses to start");
        ExpectState("Clash", PluginState::Failed, "function library SpinnerMath");
        ExpectState("OldABI", PluginState::Failed, "plugin engine ABI 99");
        ExpectState("Orphan", PluginState::Failed, "needs the plugin Missing, which is not in the project's Plugins folder");
        ExpectState("TooNew", PluginState::Failed, "needs the plugin Spinner 2.0.0 or newer; the project has version 1.0.0");
        std::puts("PASS: load order, crash / throw isolation, ABI and dependency refusals");

        // What the loaded ones registered - and nothing of the refused ones.
        Check(PluginRegistry::FindComponentType("Spinner.Spin") && PluginRegistry::FindComponentType("Spinner.Spin")->Plugin == "Spinner",
              "Spinner.Spin is Spinner's");
        Check(PluginRegistry::FindComponentType("Gadget.Battery"), "Gadget.Battery registered");
        Check(!PluginRegistry::FindComponentType("Crasher.Thing") && !PluginRegistry::FindComponentType("Clash.Own"), "no refused component");
        Check(NothingOf("Crasher") && NothingOf("Thrower") && NothingOf("Clash"), "the refused plugins left nothing registered");
        Check(PluginRegistry::GetPanels().size() == 1 && PluginRegistry::GetMenuItems().size() == 1 && PluginRegistry::GetImporters().size() == 1,
              "SpinnerTools' panel, menu item and importer");
        Check(Turns(2.0f) == 720.0f, "the graph function SpinnerMath.TurnsToDegrees runs Spinner's code (the clash did not replace it)");
        Check(ScriptRegistry::FindLibrary("GadgetMath") && ScriptRegistry::Find("GadgetProbe"), "Gadget's static registrations went live");
        {
            std::unique_ptr<ScriptableEntity> probe(ScriptRegistry::Instantiate("GadgetProbe"));
            Check(probe && *static_cast<float*>(ScriptRegistry::Find("GadgetProbe")->Fields[0].Accessor(probe.get())) == 3.5f, "GadgetProbe instance");
        }
        Check(Info("Gadget").ScriptNames.Classes.size() == 1 && Info("Gadget").ScriptNames.Libraries.size() == 1, "Gadget owns its static names");

        // A palette through SpinnerTools' importer.
        {
            const fs::path palette = work / "Warm.gpl";
            FileSystem::WriteTextFile(palette, "GIMP Palette\nName: Warm\n#\n255 0 0 Red\n0 128 255\n");
            const PluginAssetImporter* importer = PluginRegistry::FindImporter(palette);
            Check(importer && importer->Plugin == "SpinnerTools", "the .gpl importer");
            PluginImportResult imported;
            fs::create_directories(project / "Assets" / "Imported");
            Check(PluginRegistry::RunImporter(*importer, { palette, project / "Assets" / "Imported" }, imported) && imported.Written.size() == 2,
                  "the palette became two materials: " + imported.Error);
            Check(fs::exists(project / "Assets" / "Imported" / "Warm" / "Red.zmat"), "Warm/Red.zmat written");
            FileSystem::WriteTextFile(palette, "not a palette\n");
            PluginImportResult bad;
            Check(!PluginRegistry::RunImporter(*importer, { palette, project / "Assets" / "Imported" }, bad) && Contains(bad.Error, "GIMP Palette"),
                  "a broken palette is refused with the reason");
        }

        // ------------------------------------------------------------ the scene runs the plugin's system
        Ref<Scene> scene = CreateRef<Scene>();
        Check(SceneSerializer(scene).Deserialize(project / "Assets" / "Scenes" / "Main.zscene"), "the scene loads");
        Entity wheel = scene->GetEntityByUUID(1001);
        Check((bool)wheel && wheel.HasComponent<PluginComponentsComponent>(), "the wheel has plugin components");
        PluginRegistry::TickSystems(*scene, 2.0f, true);
        Check(wheel.GetComponent<TransformComponent>().Rotation.y == 0.0f, "Spinner's system does not run on the editor's scene");
        PluginRegistry::TickSystems(*scene, 2.0f, false);
        const float turned = wheel.GetComponent<TransformComponent>().Rotation.y;
        Check(std::abs(turned - glm::radians(90.0f)) < 1e-4f, std::format("2 s at 45 deg/s turned the wheel 90 degrees ({})", glm::degrees(turned)));

        // ------------------------------------------------------------ unload: dependents first, everything goes, data stays
        const std::string before = SceneSerializer(scene).SerializeToString();
        const uint64_t generation = ScriptRegistry::Generation();
        std::vector<std::string> unloaded;
        Check(PluginManager::Unload("Spinner", nullptr, &unloaded), "Spinner unloads");
        Check(unloaded.size() == 3 && unloaded.back() == "Spinner" &&
                  std::find(unloaded.begin(), unloaded.end(), "SpinnerTools") != unloaded.end() &&
                  std::find(unloaded.begin(), unloaded.end(), "Gadget") != unloaded.end(),
              "SpinnerTools and Gadget unloaded before Spinner");
        Check(beforeUnload == unloaded, "the host was told before anything unloaded");
        Check(PluginRegistry::GetComponentTypes().empty() && PluginRegistry::GetSystems().empty() && PluginRegistry::GetPanels().empty() &&
                  PluginRegistry::GetMenuItems().empty() && PluginRegistry::GetImporters().empty(),
              "every plugin registration is gone");
        Check(ScriptRegistry::Generation() != generation && !ScriptRegistry::FindMethod("SpinnerMath.TurnsToDegrees") &&
                  !ScriptRegistry::FindLibrary("GadgetMath") && !ScriptRegistry::Find("GadgetProbe"),
              "graph functions and script classes are gone (a new generation: bound graph nodes look again and find them unbound)");
        PluginRegistry::TickSystems(*scene, 1.0f, false);
        Check(wheel.GetComponent<TransformComponent>().Rotation.y == turned, "nothing runs the unloaded system");
        Check(SceneSerializer(scene).SerializeToString() == before, "the scene saves the same text with the plugins unloaded (data kept)");
        Check(wheel.GetComponent<PluginComponentsComponent>().Find("Spinner.Spin")->Get<float>("Speed") == 45.0f, "the wheel keeps Speed 45");
        {
            // Read again while unbound: the same data.
            Ref<Scene> again = CreateRef<Scene>();
            Check(SceneSerializer(again).DeserializeFromString(before), "the scene reads without the plugins");
            Check(SceneSerializer(again).SerializeToString() == before, "unbound plugin data survives a save / load round trip");
        }
        std::puts("PASS: unload removes every registration, dependents first; the scene keeps the data");

        // ------------------------------------------------------------ load / unload / reload many times
        for (int i = 0; i < loops; ++i)
        {
            std::string error;
            Check(PluginManager::Load("Gadget", &error), "Gadget loads with Spinner first: " + error);
            Check(Info("Spinner").IsLoaded() && Turns(1.0f) == 360.0f, "Spinner loaded as a dependency");
            if (i % 3 == 0)
            {
                Check(PluginManager::Reload("Spinner", &error), "reload: " + error);
                Check(Info("Gadget").IsLoaded(), "a reload loads the dependents again");
            }
            PluginRegistry::TickSystems(*scene, 0.01f, false);
            Check(PluginManager::Unload("Spinner", &error), "unload: " + error);
            Check(PluginRegistry::GetComponentTypes().empty() && !ScriptRegistry::FindLibrary("GadgetMath"), "nothing left after an unload");
        }
        Check(Info("Spinner").LoadCount > (uint32_t)loops, "Spinner was loaded again and again");
        std::printf("PASS: %d load / reload / unload rounds\n", loops);

        // A rebuilt library: Reload picks it up (the second build's default speed is 180).
        Check(PluginManager::Load("Spinner"), "Spinner loads");
        Check(PluginRegistry::MakeComponent("Spinner.Spin").Get<float>("Speed") == 90.0f, "build 1: default speed 90");
        fs::copy_file(spinnerV2, plugins / "Spinner" / "Binaries" / "libSpinner.so", fs::copy_options::overwrite_existing);
        fs::last_write_time(plugins / "Spinner" / "Binaries" / "libSpinner.so", fs::file_time_type::clock::now() + std::chrono::seconds(2));
        Check(Info("Spinner").ModuleChanged(), "the rebuilt library is noticed");
        Check(PluginManager::Reload("Spinner"), "reload the rebuilt Spinner");
        Check(PluginRegistry::MakeComponent("Spinner.Spin").Get<float>("Speed") == 180.0f, "build 2: default speed 180");
        Check(!Info("Spinner").ModuleChanged(), "the reload took the new library");
        fs::copy_file(spinner, plugins / "Spinner" / "Binaries" / "libSpinner.so", fs::copy_options::overwrite_existing);
        Check(PluginManager::Reload("Spinner") && PluginRegistry::MakeComponent("Spinner.Spin").Get<float>("Speed") == 90.0f, "back to build 1");
        std::puts("PASS: a reload picks up a rebuilt library");

        // ------------------------------------------------------------ strip the components of an unloaded plugin
        std::vector<std::string> types;
        Check(PluginManager::CountComponentUses(*scene, "Spinner", &types) == 1 && types == std::vector<std::string>{ "Spinner.Spin" },
              "one entity uses Spinner.Spin");
        Check(PluginManager::CountComponentUses(*scene, "Gadget") == 1, "one entity uses Gadget's component (known by its prefix)");
        PluginManager::Unload("Spinner");
        Check(PluginManager::StripComponents(*scene, "Spinner") == 1 && !wheel.HasComponent<PluginComponentsComponent>(), "stripped");
        Check(scene->GetEntityByUUID(1002).HasComponent<PluginComponentsComponent>(), "another plugin's data stays");

        // ------------------------------------------------------------ enable / disable persists
        Check(PluginManager::SetEnabled("Gadget", false), "Gadget disabled");
        Check(Contains(FileSystem::ReadTextFile(plugins / PluginManager::SettingsFileName), "Gadget"), "the setting is written");
        PluginManager::Discover(project);
        ExpectState("Gadget", PluginState::Disabled);
        std::string disabledError;
        Check(!PluginManager::Load("Gadget", &disabledError) && Contains(disabledError, "disabled"), "a disabled plugin does not load");
        Check(PluginManager::SetEnabled("Gadget", true) && Info("Gadget").IsLoaded(), "enabled again: loaded with its dependency");
        PluginManager::UnloadAll();

        // ------------------------------------------------------------ the game: editor-only plugins are skipped
        PluginManager::SetHost(PluginManager::Host::Runtime);
        PluginManager::Discover(project);
        PluginManager::LoadAll();
        ExpectState("SpinnerTools", PluginState::Skipped, "editor-only");
        ExpectState("Spinner", PluginState::Loaded);
        PluginManager::Discover({});
        Check(PluginManager::GetPlugins().empty() && PluginRegistry::GetComponentTypes().empty(), "no project: nothing loaded");
        std::puts("PASS: strip, enable / disable, runtime host");

        // ------------------------------------------------------------ export: only the enabled runtime plugins
        for (const char* broken : { "Crasher", "Thrower", "Clash", "OldABI", "Orphan", "TooNew" })
            fs::remove_all(plugins / broken);
        FileSystem::WriteTextFile(plugins / PluginManager::SettingsFileName, R"({ "Disabled": [ "Gadget" ] })");
        const fs::path game = work / "Export" / "Game";
        fs::create_directories(game);
        PluginManager::ExportResult exported = PluginManager::ExportRuntimePlugins(project, game);
        Check(exported.Errors.empty(), "export without errors" + (exported.Errors.empty() ? std::string() : ": " + exported.Errors.front()));
        Check(exported.Exported == std::vector<std::string>{ "Spinner" }, "only Spinner is exported");
        Check(exported.Skipped.size() == 2 && Contains(exported.Skipped[0] + exported.Skipped[1], "SpinnerTools (editor only)") &&
                  Contains(exported.Skipped[0] + exported.Skipped[1], "Gadget (disabled)"),
              "SpinnerTools (editor only) and Gadget (disabled) are left out");
        Check(fs::exists(game / "Plugins" / "Spinner" / "Spinner.zplugin") && fs::exists(game / "Plugins" / "Spinner" / "Binaries" / "libSpinner.so") &&
                  !fs::exists(game / "Plugins" / "SpinnerTools") && !fs::exists(game / "Plugins" / "Gadget"),
              "Game/Plugins has Spinner only");
        // A runtime plugin that needs a left-out one is an export error.
        FileSystem::WriteTextFile(plugins / PluginManager::SettingsFileName, R"({ "Disabled": [ "Spinner" ] })");
        PluginManager::ExportResult broken = PluginManager::ExportRuntimePlugins(project, work / "Export2");
        Check(broken.Errors.size() == 1 && Contains(broken.Errors[0], "Gadget needs Spinner, which the game does not get (disabled)"),
              "a dependency left out is an export error");
        FileSystem::WriteTextFile(plugins / PluginManager::SettingsFileName, R"({ "Disabled": [ "Gadget" ] })");

        // The exported game: the project and its assets next to the plugins; the headless player loads Spinner (not
        // SpinnerTools) and its system turns the wheel.
        fs::copy_file(project / "PluginTest.zproject", game / "PluginTest.zproject");
        fs::copy(project / "Assets", game / "Assets", fs::copy_options::recursive);
        const fs::path home = work / "home";
        fs::create_directories(home);
        std::string log;
        ProcessResult run = RunProcess({ "env", "HOME=" + home.string(), player.string(), (game / "PluginTest.zproject").string(), "--headless",
                                         "--quit-after", "1.5", "--no-log-file" },
                                       [&](const std::string& line) { log += line + "\n"; });
        Check(run.Succeeded(), "the exported game ran (exit code " + std::to_string(run.ExitCode) + "):\n" + log);
        Check(Contains(log, "Plugin loaded: Spinner 1.0.0") && Contains(log, "Spinner: turning 1 entities"),
              "the exported game loaded Spinner and its system ran:\n" + log);
        Check(!Contains(log, "SpinnerTools") && !Contains(log, "Gadget"), "the exported game knows nothing of the plugins left out");
        std::puts("PASS: the export bundles only the enabled runtime plugins; the exported game runs them");
        std::printf("PASS: %d checks, %.1f s\n", s_Checks, std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        result = 1;
    }
    PluginManager::SetBeforeUnloadCallback({});
    PluginManager::Discover({});
    Project::SetActive(nullptr);
    std::error_code ec;
    fs::remove_all(work, ec);
    return result;
}
