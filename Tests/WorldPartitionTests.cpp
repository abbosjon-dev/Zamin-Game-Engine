// World partition v2 (docs/Terrain.md#world-partition-v2): the edit-time cell split / load / save (WorldPartition)
// and the runtime's sources, priorities, cancellation, budgets with eviction, cell-state persistence, always-loaded
// layers, physics with the cells, the definition's version 2 and the graph nodes of format 9.
#include <Zamin/Scene/WorldPartition.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scene/SceneManager.h>
#include <Zamin/Scene/SceneSerializer.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Physics/PhysicsWorld3D.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Scripting/EventBus.h>
#include <Zamin/Scripting/Visual/VisualGraph.h>
#include <Zamin/Utils/FileSystem.h>
#include "TestAssertions.h"
#include <chrono>
#include <functional>
#include <thread>
#include <nlohmann/json.hpp>

using namespace Zamin;
namespace {
    // An N x N XZ grid of 10 m cells, each with one prop (UUID 1000 + index) at its centre, cells 10.. as ids.
    struct GridWorld
    {
        TempDirectory Temp{ "zamin-world-partition" };
        Ref<Project> Previous = Project::GetActive();
        Ref<Project> ProjectRef;
        WorldManifest Manifest;
        WorldStreaming::Policy Policy;
        std::filesystem::path Assets;
        int Size;
        explicit GridWorld(int size = 4, bool physics = false) : Size(size)
        {
            Assets = Temp.GetPath() / "Assets";
            const auto file = Temp.GetPath() / "Grid.zproject";
            CHECK(FileSystem::WriteTextFile(file, R"({"Version":2,"Project":{"Name":"Grid","AssetDirectory":"Assets","StartScene":"Scenes/Anchor.zscene"}})"));
            ProjectRef = Project::Load(file);
            if (!ProjectRef) throw std::runtime_error("Test project unavailable");
            Manifest.CellSize = { 10, 10, 10 };
            for (int z = 0; z < size; ++z)
                for (int x = 0; x < size; ++x)
                {
                    const int i = z * size + x;
                    WorldCell cell;
                    cell.ID = UUID(uint64_t(10 + i));
                    cell.Coordinate = { x, 0, z };
                    cell.ScenePath = "Scenes/Cells/Cell_" + std::to_string(x) + "_" + std::to_string(z) + ".zscene";
                    cell.DeclaredCPUBytes = 100;
                    cell.DeclaredGPUBytes = 100;
                    Manifest.Cells.push_back(cell);
                    Scene scene;
                    auto prop = scene.CreateEntityWithUUID(UUID(uint64_t(1000 + i)), "Prop");
                    prop.GetTransform().Translation = { 5, 0, 5 };
                    if (physics)
                    {
                        prop.AddComponent<Rigidbody3DComponent>().Type = Rigidbody3DComponent::BodyType::Static;
                        prop.AddComponent<BoxCollider3DComponent>().HalfExtents = { 1, 1, 1 };
                    }
                    CHECK(FileSystem::WriteTextFile(Assets / cell.ScenePath, SceneSerializer(Ref<Scene>(&scene, [](Scene*) {})).SerializeToString()));
                }
            Policy.LoadRadius = 6;
            Policy.UnloadRadius = 9;
            Policy.MaxResidentCells = 64;
            Policy.MainThreadMilliseconds = 50;
            Policy.MaxActivationsPerFrame = 16;
            Policy.MaxUnloadsPerFrame = 16;
            Policy.MaxBuildingCells = 8;
            Save();
        }
        ~GridWorld() { Project::SetActive(Previous); }
        void Save()
        {
            std::string error;
            CHECK(WorldStreaming::SaveDefinition(Assets / "Worlds/Main.zworld", Manifest, Policy, error));
        }
        Ref<Scene> Start(SceneManager& manager, glm::dvec3 viewer = { 5, 0, 5 })
        {
            auto anchor = CreateRef<Scene>();
            anchor->CreateEntityWithUUID(UUID(1), "Anchor");
            manager.Start(anchor, "Scenes/Anchor.zscene");
            std::string error;
            CHECK(manager.LoadStreamingWorld("Worlds/Main.zworld", error));
            if (auto* world = manager.GetWorldStreaming()) world->SetViewerOverride(viewer);
            return anchor;
        }
        nlohmann::json Cell(int x, int z) { return nlohmann::json::parse(FileSystem::ReadTextFile(Assets / ("Scenes/Cells/Cell_" + std::to_string(x) + "_" + std::to_string(z) + ".zscene"))); }
    };
    bool Until(SceneManager& manager, const std::function<bool()>& predicate, int seconds = 30)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
        do
        {
            manager.ProcessRequests();
            if (predicate()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }
    size_t Active(WorldStreaming& world)
    {
        size_t n = 0;
        for (const auto& c : world.GetCells()) n += c.Stage == WorldRuntimeStage::Active;
        return n;
    }
}

TEST(WorldPartitionAssignsEntitiesToCellsByPositionAndSavesLocalFiles)
{
    GridWorld g(2);
    std::filesystem::remove_all(g.Assets / "Scenes/Cells");
    g.Manifest.Cells.clear();
    g.Save();
    WorldPartition partition;
    std::string error;
    CHECK(partition.Open(g.Assets, g.Assets / "Worlds/Main.zworld", error));
    CHECK(WorldPartition::CoordinateOf(partition.GetManifest(), 5, { 25, 99, -3 }) == glm::ivec3(2, 0, -1));
    CHECK(WorldPartition::CoordinateOf(partition.GetManifest(), 3, { 25, 99, -3 }) == glm::ivec3(2, 9, 0));
    Scene scene;
    auto camera = scene.CreateEntityWithUUID(UUID(5), "Camera");
    camera.AddComponent<CameraComponent>();
    auto a = scene.CreateEntityWithUUID(UUID(6), "Tree A");
    a.GetTransform().Translation = { 3, 1, 4 };
    auto b = scene.CreateEntityWithUUID(UUID(7), "Tree B");
    b.GetTransform().Translation = { 13, 2, 4 };
    auto leaf = scene.CreateEntityWithUUID(UUID(8), "Leaf");
    scene.SetParent(leaf, b, false);
    leaf.GetTransform().Translation = { 0, 1, 0 };
    CHECK(partition.AssignAll(scene, error) == 2 && error.empty());
    CHECK(partition.GetManifest().Cells.size() == 2 && partition.IsMember(UUID(6)) && !partition.IsMember(UUID(5)));
    CHECK(partition.CellOf(UUID(7)) != UUID(0) && partition.CellOf(UUID(7)) != partition.CellOf(UUID(6)));
    size_t written = 0;
    CHECK(partition.Save(scene, error, &written) && written == 2);
    // The files hold cell-local roots, the child keeps its local transform; the manifest has the new cells.
    auto cell = g.Cell(1, 0);
    CHECK(cell["Entities"].size() == 2);
    CHECK_NEAR(cell["Entities"][0]["Transform"]["Translation"][0].get<double>(), 3.0, 1e-6);
    WorldManifest read;
    WorldStreaming::Policy policy;
    CHECK(WorldStreaming::LoadDefinition(g.Assets / "Worlds/Main.zworld", read, policy, error) && read.Cells.size() == 2);
    // The anchor copy keeps only the camera.
    auto copy = Scene::Copy(Ref<Scene>(&scene, [](Scene*) {}));
    partition.StripCells(*copy);
    CHECK(copy->GetEntityByUUID(UUID(5)) && !copy->GetEntityByUUID(UUID(6)) && !copy->GetEntityByUUID(UUID(8)));
    // Nothing changed: a second save writes nothing.
    CHECK(partition.Save(scene, error, &written) && written == 0 && !partition.HasChanges(scene));
}

TEST(WorldPartitionLoadUnloadMigrateAndRoundTripInEditMode)
{
    GridWorld g(3);
    WorldPartition partition;
    std::string error;
    CHECK(partition.Open(g.Assets, g.Assets / "Worlds/Main.zworld", error));
    Scene scene;
    CHECK(partition.LoadCell(scene, UUID(10), error));
    auto prop = scene.GetEntityByUUID(UUID(1000));
    CHECK(prop && partition.GetCells()[0].Loaded && !partition.HasChanges(scene));
    // In world space while loaded.
    prop.GetTransform().Translation = { 15, 0, 5 }; // into cell (1,0), not loaded
    CHECK(partition.HasChanges(scene));
    size_t written = 0;
    CHECK(partition.Save(scene, error, &written) && written == 2);
    CHECK(g.Cell(0, 0)["Entities"].empty() && g.Cell(1, 0)["Entities"].size() == 2);
    CHECK(partition.CellOf(UUID(1000)) == UUID(11) && partition.GetCells()[1].Loaded); // its new cell was loaded first
    // Unload writes a changed cell first; unload without saving drops the change.
    scene.GetEntityByUUID(UUID(1001)).GetTransform().Translation.y = 7;
    CHECK(partition.UnloadCell(scene, UUID(11), error));
    CHECK(!scene.GetEntityByUUID(UUID(1001)) && !scene.GetEntityByUUID(UUID(1000)));
    CHECK_NEAR(g.Cell(1, 0)["Entities"][0]["Transform"]["Translation"][1].get<double>(), 7.0, 1e-6);
    CHECK(partition.LoadCell(scene, UUID(11), error));
    scene.DestroyEntity(scene.GetEntityByUUID(UUID(1001)));
    CHECK(partition.UnloadCell(scene, UUID(11), error, false));
    CHECK(g.Cell(1, 0)["Entities"].size() == 2);
    // Load all / around / unload all.
    CHECK(partition.LoadAll(scene, error) == 9 && scene.GetEntityByUUID(UUID(1008)));
    CHECK(partition.LoadAround(scene, { 5, 0, 5 }, 1, error) == 1 && !scene.GetEntityByUUID(UUID(1008)));
    CHECK(partition.UnloadAll(scene, error) == 1 && scene.GetEntitiesInOrder().empty());
    // The runtime streams what edit mode saved: the moved prop is in cell (1,0) at x 15.
    SceneManager manager;
    auto anchor = g.Start(manager, { 15, 0, 5 });
    auto* world = manager.GetWorldStreaming();
    CHECK(world && Until(manager, [&] { return bool(anchor->GetEntityByUUID(UUID(1000))); }));
    CHECK_NEAR(anchor->GetEntityByUUID(UUID(1000)).GetTransform().Translation.x, 15.f, 1e-4f);
    manager.Stop();
}

TEST(WorldStreamingPriorityFollowsDistanceAndViewDirection)
{
    GridWorld g(5);
    g.Policy.LoadRadius = 30;
    g.Policy.UnloadRadius = 40;
    g.Policy.ViewDirectionWeight = 4;
    g.Policy.MaxActivationsPerFrame = 1;
    g.Policy.MaxBuildingCells = 1;
    g.Save();
    SceneManager manager;
    auto anchor = g.Start(manager);
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    // A source in cell (2,2) looking along +X (forward -Z of a transform rotated -90 degrees about Y).
    world->ClearViewerOverride();
    auto source = anchor->CreateEntityWithUUID(UUID(2), "Player");
    source.GetTransform().Translation = { 25, 0, 25 };
    source.GetTransform().Rotation = { 0, -1.5707963f, 0 };
    source.AddComponent<StreamingSourceComponent>();
    std::vector<uint64_t> order;
    auto& bus = manager.GetEventBus();
    bus.Subscribe("WorldCellLoaded", [&](const ScriptMessage& m) {
        if (auto* e = m.TryGet<WorldStreaming::CellEvent>()) order.push_back(uint64_t(e->ID));
    });
    CHECK(Until(manager, [&] { return order.size() == 25; }));
    CHECK(world->GetStats().Sources == 1);
    // The priority decides which reads start first. The load order itself is not checked: the loader reads on
    // two workers and a cell whose read finishes first may start building ahead of a more wanted one.
    auto priority = [&](int x, int z) {
        for (const auto& c : world->GetCells())
            if (c.ID == UUID(10 + z * 5 + x)) return c.Priority;
        return -1.0;
    };
    CHECK(priority(2, 2) < priority(3, 2));         // the source's own cell first
    CHECK(priority(3, 2) < priority(1, 2));         // ahead before behind at the same distance
    CHECK(priority(4, 2) < priority(0, 2));
    CHECK(priority(3, 2) < priority(4, 2));         // nearer first
    for (const auto& c : world->GetCells())
        if (c.ID == UUID(10 + 2 * 5 + 1)) CHECK(c.Priority > 0 && c.Distance > 0);
    manager.Stop();
}

TEST(WorldStreamingCancelsCellsWhenTheSourceTurnsBack)
{
    GridWorld g(8);
    g.Policy.MaxActivationsPerFrame = 1;
    g.Policy.MaxBuildingCells = 1;
    g.Save();
    SceneManager manager;
    auto anchor = g.Start(manager);
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    CHECK(Until(manager, [&] { return Active(*world) >= 1; }));
    // Dash across and turn back at once, several times: the far cells never finish.
    for (int i = 0; i < 6; ++i)
    {
        world->SetViewerOverride({ 75, 0, 75 });
        manager.ProcessRequests();
        world->SetViewerOverride({ 5, 0, 5 });
        manager.ProcessRequests();
    }
    CHECK(world->GetStats().Cancellations >= 1);
    CHECK(!anchor->GetEntityByUUID(UUID(1063)));
    CHECK(Until(manager, [&] { return world->GetStats().Building == 0 && world->GetStats().Loader.InFlight == 0; }));
    CHECK(Until(manager, [&] { return bool(anchor->GetEntityByUUID(UUID(1000))); }));
    size_t cancelled = 0;
    for (const auto& c : world->GetCells()) cancelled += c.Cancellations;
    CHECK(cancelled == world->GetStats().Cancellations);
    manager.Stop();
}

TEST(WorldStreamingMeasuredBudgetEvictsLowestPriorityCells)
{
    GridWorld g(4);
    g.Policy.LoadRadius = 40;
    g.Policy.UnloadRadius = 50;
    g.Policy.DeclaredCPUBytes = 450; // 4 cells of 100 bytes declared
    g.Policy.MeasuredBudgets = true;
    g.Save();
    SceneManager manager;
    auto anchor = g.Start(manager, { 5, 0, 5 });
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    CHECK(Until(manager, [&] { return Active(*world) == 4; }));
    auto stats = world->GetStats();
    CHECK(stats.AccountedCPU == 400 && stats.BudgetBlocked > 0 && stats.AccountedCPU <= g.Policy.DeclaredCPUBytes);
    // The four nearest to (5,5).
    for (uint64_t id : { 1000ull, 1001ull, 1004ull, 1005ull }) CHECK(anchor->GetEntityByUUID(UUID(id)));
    // Moving to the far corner: the old cells are the lowest priority now and give their room up.
    world->SetViewerOverride({ 35, 0, 35 });
    CHECK(Until(manager, [&] { return bool(anchor->GetEntityByUUID(UUID(1015))) && Active(*world) == 4; }));
    CHECK(!anchor->GetEntityByUUID(UUID(1000)));
    stats = world->GetStats();
    CHECK(stats.PriorityEvictions >= 1 && stats.PeakAccountedCPU <= g.Policy.DeclaredCPUBytes && stats.BudgetOvershootFrames == 0);
    // A cell measured larger than its estimate counts at its measurement from then on.
    for (const auto& c : world->GetCells())
        if (c.ID == UUID(10)) CHECK(c.Unloads == 1 && c.Loads == 1);
    manager.Stop();
}

TEST(WorldStreamingPersistsMovedAndDestroyedEntitiesAcrossUnload)
{
    GridWorld g(3);
    g.Policy.PersistCellState = true;
    g.Save();
    SceneManager manager;
    auto anchor = g.Start(manager);
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    CHECK(Until(manager, [&] { return anchor->GetEntityByUUID(UUID(1000)) && anchor->GetEntityByUUID(UUID(1001)); }));
    CHECK(world->GetStats().CaptureOnUnload);
    anchor->GetEntityByUUID(UUID(1000)).GetTransform().Translation = { 2, 3, 4 };
    std::string error;
    CHECK(world->RemoveCellEntity(UUID(11), UUID(1001), error));
    world->SetViewerOverride({ 1000, 0, 1000 });
    CHECK(Until(manager, [&] { return Active(*world) == 0; }));
    world->SetViewerOverride({ 5, 0, 5 });
    CHECK(Until(manager, [&] { return bool(anchor->GetEntityByUUID(UUID(1000))) && Active(*world) >= 2; }));
    CHECK_NEAR(anchor->GetEntityByUUID(UUID(1000)).GetTransform().Translation.y, 3.f, 1e-5f);
    CHECK(!anchor->GetEntityByUUID(UUID(1001)));
    CHECK(world->GetStats().Captures >= 2);
    manager.Stop();
}

TEST(WorldStreamingCollidersComeAndGoWithTheirCells)
{
    GridWorld g(4, true);
    SceneManager manager;
    auto anchor = g.Start(manager, { 10, 0, 10 }); // the corner of four cells
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    auto bodies = [&] { return anchor->GetPhysicsWorld3D() ? anchor->GetPhysicsWorld3D()->GetBodyCount() : 0u; };
    auto expected = [&] {
        uint32_t n = 0;
        for (auto e : anchor->GetAllEntitiesWith<Rigidbody3DComponent>()) n += Entity(e, anchor.get()).IsValid();
        return n;
    };
    CHECK(Until(manager, [&] { return Active(*world) == 4; }));
    CHECK(bodies() == 4 && expected() == 4);
    for (glm::dvec3 p : { glm::dvec3(35, 0, 35), glm::dvec3(20, 0, 20), glm::dvec3(1000, 0, 0), glm::dvec3(5, 0, 5) })
    {
        world->SetViewerOverride(p);
        CHECK(Until(manager, [&] { return world->GetStats().Building == 0 && world->GetStats().Admitted == world->GetStats().Active && Active(*world) == world->GetStats().Desired; }));
        CHECK(bodies() == expected() && bodies() == uint32_t(Active(*world)));
    }
    manager.Stop();
}

TEST(WorldStreamingMultipleSourcesAndAlwaysLoadedLayer)
{
    GridWorld g(6);
    g.Manifest.Cells[35].Layer = "persistent"; // the far corner (5,5)
    g.Policy.AlwaysLoadedLayers = { "persistent" };
    g.Save();
    SceneManager manager;
    auto anchor = g.Start(manager);
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    world->ClearViewerOverride();
    WorldStreaming::Source a, b;
    a.Position = { 5, 0, 5 };
    b.Position = { 5, 0, 55 };
    b.Weight = 2;
    world->SetSources({ a, b });
    CHECK(Until(manager, [&] { return anchor->GetEntityByUUID(UUID(1000)) && anchor->GetEntityByUUID(UUID(1030)) && anchor->GetEntityByUUID(UUID(1035)); }));
    CHECK(world->GetStats().Sources == 2 && world->GetSources().front().Weight == 2); // the heavier first
    CHECK(!anchor->GetEntityByUUID(UUID(1014)));
    CHECK(world->IsCellLoaded(UUID(45)) && world->CellAt({ 55, 0, 55 }) == UUID(45) && world->CellAt({ -5, 0, 0 }) == UUID(0));
    // The always-loaded cell stays when every source leaves; the others go.
    world->SetSources({});
    world->SetViewerOverride({ 1000, 0, 1000 });
    CHECK(Until(manager, [&] { return Active(*world) == 1; }));
    CHECK(anchor->GetEntityByUUID(UUID(1035)));
    for (const auto& c : world->GetCells())
        if (c.ID == UUID(45)) CHECK(c.AlwaysLoaded && c.Priority < 0);
    manager.Stop();
}

TEST(WorldDefinitionVersion2PolicyRoundTripAndVersion1LoadsUnchanged)
{
    GridWorld g(1);
    g.Policy.ViewDirectionWeight = 2.5;
    g.Policy.AlwaysLoadedLayers = { "roads" };
    g.Policy.PersistCellState = g.Policy.MeasuredBudgets = true;
    g.Policy.MaxSources = 4;
    g.Save();
    const auto file = g.Assets / "Worlds/Main.zworld";
    auto j = nlohmann::json::parse(FileSystem::ReadTextFile(file));
    CHECK(j["Version"] == WorldManifest::Version && j["Streaming"]["ViewDirectionWeight"] == 2.5);
    WorldManifest manifest;
    WorldStreaming::Policy policy;
    std::string error;
    CHECK(WorldStreaming::LoadDefinition(file, manifest, policy, error));
    CHECK(policy.ViewDirectionWeight == 2.5 && policy.AlwaysLoadedLayers == std::vector<std::string>{ "roads" } && policy.PersistCellState && policy.MeasuredBudgets && policy.MaxSources == 4);
    // A version 1 file (no partition keys) reads with them off.
    j["Version"] = 1;
    for (auto key : { "ViewDirectionWeight", "AlwaysLoadedLayers", "PersistCellState", "MeasuredBudgets", "MaxSources" }) j["Streaming"].erase(key);
    CHECK(FileSystem::WriteTextFile(file, j.dump()));
    CHECK(WorldStreaming::LoadDefinition(file, manifest, policy, error));
    CHECK(policy.ViewDirectionWeight == 0 && policy.AlwaysLoadedLayers.empty() && !policy.PersistCellState && !policy.MeasuredBudgets);
    // Bad values are refused.
    j["Streaming"]["ViewDirectionWeight"] = 9;
    CHECK(FileSystem::WriteTextFile(file, j.dump()));
    CHECK(!WorldStreaming::LoadDefinition(file, manifest, policy, error));
}

TEST(WorldGraphNodesNeedFormat9)
{
    using namespace Visual;
    for (const char* kind : { "Event.WorldCellLoaded", "Event.WorldCellUnloaded", "World.IsCellLoaded", "World.SetStreamingSource" })
    {
        Graph g;
        Node node;
        node.ID = 1;
        node.Kind = kind;
        g.Nodes.push_back(node);
        auto j = g.Serialize();
        CHECK(j["Version"] == Graph::FormatVersion && IsVersion9Node(kind));
        CHECK(Graph::Parse(j).Nodes.size() == 1);
        j["Version"] = 8;
        bool refused = false;
        try
        {
            Graph::Parse(j);
        }
        catch (const std::exception& e)
        {
            refused = std::string(e.what()).find("format version 9") != std::string::npos;
        }
        CHECK(refused);
    }
    CHECK(!IsVersion9Node("Net.Spawn"));
    // The WorldScale sample's flythrough graph (Tools/samples/gen_world_scale.py) uses them and validates.
    const auto assets = std::filesystem::path(ZAMIN_SOURCE_DIR) / "Projects/WorldScale/Assets";
    const auto sample = Graph::Load(assets / "Scripts/Flythrough.zgraph", assets);
    CHECK(sample.SourceVersion == Graph::FormatVersion && sample.Validate().empty());
    size_t world = 0;
    for (const auto& node : sample.Nodes) world += IsVersion9Node(node.Kind);
    CHECK(world == 3);
}
