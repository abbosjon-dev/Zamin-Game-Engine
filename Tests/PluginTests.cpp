// ---------- Plugins: manifests, registry, component data, discovery and refusals, registry stage
// docs/Plugins.md: manifests and versions, the registry, plugin component data, discovery and refusals without libraries,
// the script registry stage, export selection. The loading of real plugin libraries
// (crash isolation, unload, reload, ASan loops, the exported game) is ctest PluginSystem (Tests/PluginLoadTests.cpp).
#include "TestAssertions.h"
#include "Zamin/Plugin/PluginAPI.h"
#include "Zamin/Plugin/PluginManager.h"
#include "Zamin/Plugin/PluginManifest.h"
#include "Zamin/Scene/Components.h"
#include "Zamin/Scene/ComponentRegistry.h"
#include "Zamin/Scene/Entity.h"
#include "Zamin/Scene/Scene.h"
#include "Zamin/Scene/SceneSerializer.h"
#include "Zamin/Scripting/ScriptEngine.h"
#include "Zamin/Utils/FileSystem.h"

#include <filesystem>
#include <format>
#include <stdexcept>

using namespace Zamin;
namespace fs = std::filesystem;

namespace {
    const char* ValidManifest = R"({ "Name": "Spinner", "Version": "1.2.3", "EngineABI": 1, "Module": "Binaries/libSpinner.so",
        "Description": "Turns things", "Author": "Tests", "Dependencies": [ "Core", { "Name": "Math", "MinVersion": "2.1" } ],
        "Editor": true, "Runtime": false })";

    std::string ParseError(const std::string& text)
    {
        PluginManifest m;
        std::string error;
        return PluginManifest::Parse(text, m, &error) ? std::string() : error;
    }

    // A plugin folder with a manifest only (no library: everything checked before the library is opened).
    void Folder(const fs::path& plugins, const std::string& name, const std::string& body)
    {
        fs::create_directories(plugins / name);
        FileSystem::WriteTextFile(plugins / name / (name + ".zplugin"), body);
    }
    std::string Manifest(const std::string& name, const std::string& extra = {}, int abi = PluginEngineABI)
    {
        return std::format(R"({{ "Name": "{}", "Version": "1.0.0", "EngineABI": {}, "Module": "lib{}.so"{} }})", name, abi, name, extra);
    }

    void Nop(Scene&, float, void*) {}
    int s_Ticks = 0, s_EditorTicks = 0;
    void Count(Scene&, float, void*) { ++s_Ticks; }
    void CountEditor(Scene&, float, void*) { ++s_EditorTicks; }
}

TEST(PluginVersionParsesAndOrders)
{
    CHECK(PluginVersion::Parse("1.2.3") == (PluginVersion{ 1, 2, 3 }));
    CHECK(PluginVersion::Parse("4") == (PluginVersion{ 4, 0, 0 }));
    CHECK(PluginVersion::Parse("2.10") == (PluginVersion{ 2, 10, 0 }));
    for (const char* bad : { "", "1.", ".1", "1.2.3.4", "a.b", "1.-2", "1 .2", "1234567.0" })
        CHECK(!PluginVersion::Parse(bad));
    CHECK((PluginVersion{ 1, 10, 0 }) > (PluginVersion{ 1, 9, 9 }));
    CHECK((PluginVersion{ 2, 0, 0 }) > (PluginVersion{ 1, 99, 99 }));
    CHECK(PluginVersion::Parse("1.2.3")->ToString() == "1.2.3");
}

TEST(PluginManifestReadsEveryField)
{
    PluginManifest m;
    std::string error;
    CHECK(PluginManifest::Parse(ValidManifest, m, &error));
    CHECK(m.Name == "Spinner" && m.Version == (PluginVersion{ 1, 2, 3 }) && m.EngineABI == 1);
    CHECK(m.Module == fs::path("Binaries/libSpinner.so") && m.Description == "Turns things" && m.Author == "Tests");
    CHECK(m.Dependencies.size() == 2 && m.Dependencies[0].Name == "Core" && m.Dependencies[0].MinVersion == PluginVersion{});
    CHECK(m.Dependencies[1].Name == "Math" && m.Dependencies[1].MinVersion == (PluginVersion{ 2, 1, 0 }));
    CHECK(m.Editor && !m.Runtime);
    // Written and read again: the same manifest.
    PluginManifest again;
    CHECK(PluginManifest::Parse(m.ToJson(), again, &error));
    CHECK(again.ToJson() == m.ToJson());
    // Editor / Runtime default to true.
    CHECK(PluginManifest::Parse(Manifest("Plain"), m, &error) && m.Editor && m.Runtime && m.Dependencies.empty());
}

TEST(PluginManifestRefusesBadFieldsWithTheReason)
{
    CHECK(ParseError("[1, 2]").find("not a JSON object") != std::string::npos);
    CHECK(ParseError("{").find("not a JSON object") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "9lives", "Version": "1.0.0", "EngineABI": 1, "Module": "a.so" })").find("\"Name\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A b", "Version": "1.0.0", "EngineABI": 1, "Module": "a.so" })").find("\"Name\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "EngineABI": 1, "Module": "a.so" })").find("\"Version\" is missing") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "one", "EngineABI": 1, "Module": "a.so" })").find("not major.minor.patch") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "Module": "a.so" })").find("\"EngineABI\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": "1", "Module": "a.so" })").find("\"EngineABI\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": 0, "Module": "a.so" })").find("\"EngineABI\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": 1 })").find("\"Module\"") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": 1, "Module": "/usr/lib/a.so" })").find("relative") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": 1, "Module": "../b/a.so" })").find("'..'") != std::string::npos);
    CHECK(ParseError(R"({ "Name": "A", "Version": "1.0.0", "EngineABI": 1, "Module": "a.dll" })").find(".so") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Editor": false, "Runtime": false)")).find("nothing would load") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Editor": 1)")).find("\"Editor\"") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Dependencies": "B")")).find("must be a list") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Dependencies": [ "A" ])")).find("depends on itself") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Dependencies": [ "B", "B" ])")).find("listed twice") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Dependencies": [ { "Name": "B", "MinVersion": "x" } ])")).find("MinVersion") != std::string::npos);
    CHECK(ParseError(Manifest("A", R"(, "Dependencies": [ 7 ])")).find("a dependency must be") != std::string::npos);
    CHECK(ParseError(Manifest("A")).empty());
}

TEST(PluginComponentDataGetSetAndFallbacks)
{
    PluginComponentData data;
    data.Type = "Spinner.Spin";
    data.Set("Speed", 45.0f);
    data.Set("Axis", glm::vec3(0, 0, 1));
    data.Set("Name", std::string("wheel"));
    CHECK(data.Get<float>("Speed") == 45.0f);
    CHECK(data.Get<glm::vec3>("Axis") == glm::vec3(0, 0, 1));
    CHECK(data.Get<std::string>("Name") == "wheel");
    CHECK(data.Get<float>("Missing", 7.0f) == 7.0f);
    CHECK(data.Get<int>("Speed", -1) == -1); // another type: the fallback
    PluginComponentsComponent c;
    c.Items.push_back(data);
    CHECK(c.Has("Spinner.Spin") && !c.Has("Other"));
    CHECK(c.Remove("Spinner.Spin") && !c.Remove("Spinner.Spin") && c.Items.empty());
    CHECK(ComponentRegistry::Find("PluginComponents") != nullptr);
}

TEST(PluginComponentsSaveAndLoadUnchangedWithoutThePlugin)
{
    // Data of types no loaded plugin declares: read, kept and written back as it was.
    Ref<Scene> scene = CreateRef<Scene>();
    Entity e = scene->CreateEntityWithUUID(UUID(77), "Wheel");
    auto& c = e.AddComponent<PluginComponentsComponent>();
    PluginComponentData spin;
    spin.Type = "Spinner.Spin";
    spin.Set("Speed", 45.0f);
    spin.Set("Axis", glm::vec3(1, 0, 0));
    spin.Set("Enabled", false);
    spin.Set("Target", EntityRef{ 1234 });
    PluginComponentData other;
    other.Type = "Other.Thing";
    other.Set("Count", 3);
    c.Items = { spin, other };
    const std::string text = SceneSerializer(scene).SerializeToString();
    CHECK(text.find("\"PluginComponents\"") != std::string::npos);
    Ref<Scene> loaded = CreateRef<Scene>();
    CHECK(SceneSerializer(loaded).DeserializeFromString(text));
    Entity again = loaded->GetEntityByUUID(UUID(77));
    CHECK((bool)again && again.HasComponent<PluginComponentsComponent>());
    const auto& items = again.GetComponent<PluginComponentsComponent>();
    CHECK(items.Items.size() == 2);
    const PluginComponentData* read = items.Find("Spinner.Spin");
    CHECK(read && read->Get<float>("Speed") == 45.0f && read->Get<glm::vec3>("Axis") == glm::vec3(1, 0, 0) && !read->Get<bool>("Enabled", true));
    CHECK(read && read->Get<EntityRef>("Target").ID == 1234);
    CHECK(items.Find("Other.Thing") && items.Find("Other.Thing")->Get<int>("Count") == 3);
    CHECK(SceneSerializer(loaded).SerializeToString() == text);
    // Copied with the entity (a play-mode copy, a duplicate).
    Ref<Scene> copy = Scene::Copy(loaded);
    Entity copied = copy->GetEntityByUUID(UUID(77));
    CHECK(copied.GetComponent<PluginComponentsComponent>().Items.size() == 2);
    // Broken entries are skipped, the rest is read.
    Ref<Scene> broken = CreateRef<Scene>();
    CHECK(SceneSerializer(broken).DeserializeFromString(R"({ "Scene": "B", "Version": 5, "Entities": [ { "Entity": 5, "Tag": "E",
        "PluginComponents": { "": {}, "A.B": 7, "C.D": { "X": { "Type": "Float", "Value": 2 }, "Y": 3 } } } ] })"));
    Entity brokenEntity = broken->GetEntityByUUID(UUID(5));
    const auto& kept = brokenEntity.GetComponent<PluginComponentsComponent>();
    CHECK(kept.Items.size() == 1 && kept.Items[0].Type == "C.D" && kept.Items[0].Fields.size() == 1 && kept.Items[0].Get<float>("X") == 2.0f);
}

TEST(PluginContextChecksRegistrationsAndRegistryRemovesByPlugin)
{
    Log::SetMinLevel(LogLevel::Critical); // the refusals below are expected
    const uint64_t generation = PluginRegistry::Generation();
    {
        PluginContext ctx("UnitA", "1.0.0", {}, true);
        CHECK(ctx.IsEditor() && ctx.GetName() == "UnitA");
        CHECK(ctx.RegisterComponent(PluginComponentType("UnitA.Spin", "Spin").Field("Speed", 90.0f).Field("Label", std::string("x"))));
        CHECK(!ctx.RegisterComponent(PluginComponentType("UnitA.Spin")));                   // twice
        CHECK(!ctx.RegisterComponent(PluginComponentType("")));                              // no name
        CHECK(!ctx.RegisterComponent(PluginComponentType("UnitA.Dup").Field("A", 1).Field("A", 2))); // a field twice
        CHECK(!ctx.RegisterSystem({ "UnitA.Tick", nullptr }));                              // no function
        CHECK(ctx.RegisterSystem({ "UnitA.Tick", &Count }));
        CHECK(ctx.RegisterSystem({ "UnitA.Preview", &CountEditor, nullptr, true }));
        CHECK(!ctx.RegisterSystem({ "UnitA.Tick", &Nop }));
        CHECK(!ctx.RegisterImporter({ "Bad", { "gpl" }, "", [](const PluginImportRequest&, PluginImportResult&, void*) { return true; } }));
        CHECK(ctx.RegisterImporter({ "Pal", { ".GPL" }, "", [](const PluginImportRequest&, PluginImportResult&, void*) { return true; } }));
        CHECK(!ctx.RegisterImporter({ "Pal2", { ".gpl" }, "", [](const PluginImportRequest&, PluginImportResult&, void*) { return true; } }));
        CHECK(ctx.RegisterPanel({ "UnitA panel", [](void*) {} }));
        CHECK(!ctx.RegisterPanel({ "UnitA panel", [](void*) {} }));
        CHECK(!ctx.RegisterMenuItem({ "/Bad", [](void*) {} }));
        CHECK(ctx.RegisterMenuItem({ "UnitA/Do it", [](void*) {} }));
        CHECK(ctx.GetPending().Count() == 6);
        CHECK(PluginRegistry::GetConflicts(ctx.GetPending()).empty());
        PluginRegistry::Commit(ctx.GetPending());
    }
    CHECK(PluginRegistry::Generation() != generation);
    const PluginComponentType* type = PluginRegistry::FindComponentType("UnitA.Spin");
    CHECK(type && type->Plugin == "UnitA" && type->GetDisplayName() == "Spin" && type->Fields.size() == 2);
    const PluginComponentData made = PluginRegistry::MakeComponent("UnitA.Spin");
    CHECK(made.Type == "UnitA.Spin" && made.Get<float>("Speed") == 90.0f && made.Get<std::string>("Label") == "x");
    CHECK(PluginRegistry::MakeComponent("Nobody.Knows").Type.empty());
    CHECK(PluginRegistry::FindImporter("/tmp/Warm.GpL") && PluginRegistry::FindImporter("/tmp/Warm.GpL")->Name == "Pal");
    CHECK(!PluginRegistry::FindImporter("/tmp/noextension"));
    // A second plugin cannot take the names.
    {
        PluginContext other("UnitB", "1.0.0", {}, false);
        CHECK(!other.RegisterComponent(PluginComponentType("UnitA.Spin")));
        CHECK(!other.RegisterImporter({ "Pal", { ".gpl" }, "", [](const PluginImportRequest&, PluginImportResult&, void*) { return true; } }));
        PluginContext::Pending pending;
        pending.Components.push_back(PluginComponentType("UnitA.Spin"));
        pending.Panels.push_back({ "UnitA panel", [](void*) {} });
        CHECK(PluginRegistry::GetConflicts(pending).size() == 2);
    }
    // Systems: the game runs both, the editor's edit scene the preview one only.
    Scene scene;
    s_Ticks = s_EditorTicks = 0;
    PluginRegistry::TickSystems(scene, 0.1f, false);
    CHECK(s_Ticks == 1 && s_EditorTicks == 1);
    PluginRegistry::TickSystems(scene, 0.1f, true);
    CHECK(s_Ticks == 1 && s_EditorTicks == 2);
    // An importer that throws is reported, not propagated.
    PluginAssetImporter thrower{ "Thrower", { ".x" }, "", [](const PluginImportRequest&, PluginImportResult&, void*) -> bool {
        throw std::runtime_error("bad bytes"); } };
    PluginImportResult result;
    CHECK(!PluginRegistry::RunImporter(thrower, {}, result) && result.Error.find("bad bytes") != std::string::npos);
    // Everything of UnitA goes at once.
    CHECK(PluginRegistry::RemovePlugin("UnitA") == 6);
    CHECK(!PluginRegistry::FindComponentType("UnitA.Spin") && PluginRegistry::GetSystems().empty() && PluginRegistry::GetPanels().empty() &&
          PluginRegistry::GetMenuItems().empty() && PluginRegistry::GetImporters().empty());
    Log::SetMinLevel(LogLevel::Trace);
}

TEST(ScriptRegistryStageCapturesCommitsAndDiscards)
{
    const uint64_t generation = ScriptRegistry::Generation();
    {
        ScriptRegistryStage stage;
        CHECK(stage.IsValid());
        ScriptRegistryStage second; // one at a time
        CHECK(!second.IsValid());
        ScriptRegistry::RegisterLibrary({ "StageLib", {} });
        ScriptRegistry::RegisterEnum({ "StageEnum", {} });
        CHECK(!ScriptRegistry::FindLibrary("StageLib")); // staged, not live
        CHECK(stage.GetNames().Libraries == std::vector<std::string>{ "StageLib" } && stage.GetNames().Count() == 2);
        CHECK(stage.GetConflicts().empty());
        CHECK(ScriptRegistry::Generation() == generation);
    } // never committed: dropped
    CHECK(!ScriptRegistry::FindLibrary("StageLib") && !ScriptRegistry::FindEnum("StageEnum"));
    ScriptRegistry::Names names;
    {
        ScriptRegistryStage stage;
        ScriptRegistry::RegisterLibrary({ "StageLib", {} });
        names = stage.Commit();
        ScriptRegistry::RegisterStruct({ "AfterCommit", {} }); // capturing stopped at the commit: live
    }
    CHECK(ScriptRegistry::FindLibrary("StageLib") && ScriptRegistry::FindStruct("AfterCommit"));
    CHECK(ScriptRegistry::Generation() != generation);
    {
        ScriptRegistryStage stage;
        ScriptRegistry::RegisterLibrary({ "StageLib", {} });
        CHECK(stage.GetConflicts() == std::vector<std::string>{ "function library StageLib" });
        ScriptRegistry::UnregisterLibrary("StageLib"); // a destructor while capturing: the stage, not the live one
        stage.Discard();
        CHECK(stage.GetNames().Empty());
    }
    CHECK(ScriptRegistry::FindLibrary("StageLib"));
    const uint64_t before = ScriptRegistry::Generation();
    ScriptRegistry::Remove(names);
    ScriptRegistry::UnregisterStruct("AfterCommit");
    CHECK(!ScriptRegistry::FindLibrary("StageLib") && ScriptRegistry::Generation() != before);
}

TEST(PluginManagerDiscoversAndRefusesBeforeOpeningALibrary)
{
    Log::SetMinLevel(LogLevel::Critical); // the refusals below are expected
    TempDirectory temp("zamin-plugins-unit");
    const fs::path project = temp.GetPath();
    const fs::path plugins = project / "Plugins";
    Folder(plugins, "Base", Manifest("Base"));
    Folder(plugins, "NeedsNewBase", Manifest("NeedsNewBase", R"(, "Dependencies": [ { "Name": "Base", "MinVersion": "3.0.0" } ])"));
    Folder(plugins, "NeedsGhost", Manifest("NeedsGhost", R"(, "Dependencies": [ "Ghost" ])"));
    Folder(plugins, "FutureABI", Manifest("FutureABI", {}, PluginEngineABI + 1));
    Folder(plugins, "GameOnly", Manifest("GameOnly", R"(, "Editor": false)"));
    Folder(plugins, "Broken", "{ not json");
    Folder(plugins, "Twin", Manifest("Base")); // a second folder with the name Base
    Folder(plugins, "CycleA", Manifest("CycleA", R"(, "Dependencies": [ "CycleB" ])"));
    Folder(plugins, "CycleB", Manifest("CycleB", R"(, "Dependencies": [ "CycleA" ])"));
    Folder(plugins, "Off", Manifest("Off"));
    fs::create_directories(plugins / "NotAPlugin");
    FileSystem::WriteTextFile(plugins / PluginManager::SettingsFileName, R"({ "Disabled": [ "Off" ] })");

    PluginManager::SetHost(PluginManager::Host::Editor);
    PluginManager::Discover(project);
    CHECK(PluginManager::GetPlugins().size() == 10); // NotAPlugin has no manifest
    auto state = [](const std::string& name) { return PluginManager::Find(name) ? PluginManager::Find(name)->State : PluginState::Failed; };
    auto error = [](const std::string& name) { return PluginManager::Find(name) ? PluginManager::Find(name)->Error : std::string(); };
    CHECK(state("Off") == PluginState::Disabled && !PluginManager::Find("Off")->Enabled);
    CHECK(state("Broken") == PluginState::Failed && error("Broken").find("invalid manifest") != std::string::npos);
    CHECK(PluginManager::Find("Base (Twin)") && error("Base (Twin)").find("another plugin folder has the name Base") != std::string::npos);
    CHECK(PluginManager::LoadAll() == 0);
    // Base has no library: refused with the file it looked for; the others before their libraries.
    CHECK(error("Base").find("its library libBase.so is missing") != std::string::npos);
    CHECK(error("NeedsNewBase").find("needs the plugin Base 3.0.0 or newer; the project has version 1.0.0") != std::string::npos);
    CHECK(error("NeedsGhost").find("needs the plugin Ghost, which is not in the project's Plugins folder") != std::string::npos);
    CHECK(error("FutureABI").find(std::format("built for plugin engine ABI {}; this engine uses {}", PluginEngineABI + 1, PluginEngineABI)) != std::string::npos);
    CHECK(state("GameOnly") == PluginState::Skipped && error("GameOnly").find("game-only") != std::string::npos);
    CHECK(error("CycleA").find("cycle") != std::string::npos && error("CycleB").find("cycle") != std::string::npos);
    std::string message;
    CHECK(!PluginManager::Load("Nobody", &message) && message.find("not found") != std::string::npos);
    CHECK(!PluginManager::Load("Off", &message) && message.find("disabled") != std::string::npos);
    // The game skips the other way round.
    PluginManager::SetHost(PluginManager::Host::Runtime);
    PluginManager::Discover(project);
    PluginManager::LoadAll();
    CHECK(state("GameOnly") == PluginState::Failed && error("GameOnly").find("libGameOnly.so is missing") != std::string::npos);
    // Enabling writes the project's setting.
    CHECK(!PluginManager::SetEnabled("Off", true)); // enabled, then it fails to load (no library)
    CHECK(FileSystem::ReadTextFile(plugins / PluginManager::SettingsFileName).find("Off") == std::string::npos);
    CHECK(PluginManager::SetEnabled("Base", false));
    PluginManager::Discover(project);
    CHECK(state("Base") == PluginState::Disabled && PluginManager::Find("Off")->Enabled);
    // Export: the broken folders are errors, the disabled one is left out.
    const PluginManager::ExportResult exported = PluginManager::ExportRuntimePlugins(project, project / "Out");
    CHECK(exported.Exported.empty());
    CHECK(std::find(exported.Skipped.begin(), exported.Skipped.end(), "Base (disabled)") != exported.Skipped.end());
    bool brokenReported = false;
    for (const auto& e : exported.Errors) brokenReported |= e.find("plugin folder Broken") != std::string::npos;
    CHECK(brokenReported);
    PluginManager::SetHost(PluginManager::Host::Editor);
    PluginManager::Discover({});
    CHECK(PluginManager::GetPlugins().empty());
    Log::SetMinLevel(LogLevel::Trace);
}

TEST(PluginManagerCountsAndStripsComponentsByPrefix)
{
    Scene scene;
    for (int i = 0; i < 3; ++i)
    {
        Entity e = scene.CreateEntity("E" + std::to_string(i));
        auto& c = e.AddComponent<PluginComponentsComponent>();
        PluginComponentData data;
        data.Type = i == 2 ? "Other.Thing" : "Spinner.Spin";
        c.Items.push_back(data);
        if (i == 1)
        {
            data.Type = "SpinnerTools.Note"; // another plugin whose name starts the same
            c.Items.push_back(data);
        }
    }
    std::vector<std::string> types;
    CHECK(PluginManager::CountComponentUses(scene, "Spinner", &types) == 2 && types == std::vector<std::string>{ "Spinner.Spin" });
    CHECK(PluginManager::CountComponentUses(scene, "SpinnerTools") == 1);
    CHECK(PluginManager::StripComponents(scene, "Spinner") == 2);
    CHECK(PluginManager::CountComponentUses(scene, "Spinner") == 0 && PluginManager::CountComponentUses(scene, "SpinnerTools") == 1);
    size_t withComponents = 0;
    for (auto e : scene.GetAllEntitiesWith<PluginComponentsComponent>()) { (void)e; ++withComponents; }
    CHECK(withComponents == 2); // the entity that only had Spinner.Spin lost the component
}
