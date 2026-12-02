// HLOD proxies and the floating origin of a partitioned world (docs/Terrain.md#hlod-proxies-for-unloaded-cells,
// docs/Terrain.md#floating-origin): the bake (deterministic, within its triangle budget, terrain borders that match their
// neighbours), the versioned / content-hashed proxy files and their staleness, the export's cook, the runtime swap
// (a proxy hidden only once its cell is imported, no gap, the proxies' own budget), Scene::ShiftOrigin, the rebase
// of a world 50 km out (precision with and without it), the WorldOriginShifted event and the graph nodes of format 10.
#include <Zamin/Scene/WorldHLOD.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scene/SceneManager.h>
#include <Zamin/Scene/SceneSerializer.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Scene/ParticleSystem.h>
#include <Zamin/Physics/PhysicsWorld3D.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Scripting/EventBus.h>
#include <Zamin/Scripting/Visual/VisualGraph.h>
#include <Zamin/Scripting/Visual/VisualGraphHost.h>
#include <Zamin/Utils/FileSystem.h>
#include "TestAssertions.h"
#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <thread>
#include <nlohmann/json.hpp>

using namespace Zamin;
namespace {
    float Height(double x, double z) { return float(6.0 * std::sin(x * 0.011) * std::cos(z * 0.013) + 3.0 * std::sin((x + 2 * z) * 0.027) + 9.0); }
    // A WorldScale-like cell (64 m): a 17 x 17 terrain tile from one continuous field, packed foliage and props.
    std::string CellText(int cx, int cz, int props = 24)
    {
        using json = nlohmann::json;
        const double ox = cx * 64.0, oz = cz * 64.0;
        json heights = json::array();
        for (int j = 0; j < 17; ++j)
            for (int i = 0; i < 17; ++i) heights.push_back(Height(ox + i * 4.0, oz + j * 4.0));
        json entities = json::array();
        entities.push_back({ { "Entity", 10 }, { "Tag", "Terrain" }, { "Transform", { { "Translation", { 0, 0, 0 } }, { "Rotation", { 0, 0, 0 } }, { "Scale", { 1, 1, 1 } } } },
                             { "Terrain", { { "Resolution", 17 }, { "Size", { 64, 64 } }, { "Heights", heights },
                                            { "Layers", { { { "Color", { .24, .42, .18 } } }, { { "Color", { .4, .3, .17 } } }, { { "Color", { .47, .47, .5 } } }, { { "Color", { .76, .68, .45 } } } } },
                                            { "Paint", { { { "Index", 0 }, { "Weight", { 0, 1, 0, 0 } } } } } } } });
        json instances = json::array();
        for (int k = 0; k < 64; ++k)
        {
            const double x = 2 + (k * 37 % 60), z = 2 + (k * 53 % 60);
            instances.push_back({ { "Position", { x, Height(ox + x, oz + z), z } }, { "Rotation", { 0, k * 0.3, 0 } }, { "Scale", 0.8 + (k % 5) * 0.1 } });
        }
        entities.push_back({ { "Entity", 11 }, { "Tag", "Foliage" }, { "Transform", { { "Translation", { 0, 0, 0 } } } },
                             { "Foliage", { { "NearType", "Cone" }, { "FarType", "Cube" }, { "Tint", { .25, .55, .2, 1 } }, { "Instances", instances } } } });
        const char* meshes[] = { "Sphere", "Cube", "Cylinder", "Cone" };
        for (int n = 0; n < props; ++n)
        {
            const double x = 3 + (n * 29 % 58), z = 3 + (n * 41 % 58), s = 0.8 + (n % 7) * 0.2;
            entities.push_back({ { "Entity", 100 + n }, { "Tag", "Prop" },
                                 { "Transform", { { "Translation", { x, Height(ox + x, oz + z) + s * .5, z } }, { "Rotation", { 0, n * 0.7, 0 } }, { "Scale", { s, s, s } } } },
                                 { "MeshRenderer", { { "Mesh", meshes[n % 4] }, { "Albedo", { .2 + .1 * (n % 5), .4, .3, 1 } } } } });
        }
        // A child: its transform is relative to its parent; an inactive one is left out.
        entities.push_back({ { "Entity", 500 }, { "Tag", "Lamp post" }, { "Transform", { { "Translation", { 32, 10, 32 } }, { "Scale", { 1, 4, 1 } } } },
                             { "MeshRenderer", { { "Mesh", "Cylinder" }, { "Albedo", { .3, .3, .3, 1 } } } } });
        entities.push_back({ { "Entity", 501 }, { "Tag", "Lamp" }, { "Parent", 500 }, { "Transform", { { "Translation", { 0, .6, 0 } }, { "Scale", { 1.5, .3, 1.5 } } } },
                             { "MeshRenderer", { { "Mesh", "Sphere" }, { "Albedo", { .9, .8, .3, 1 } } } } });
        entities.push_back({ { "Entity", 502 }, { "Tag", "Hidden" }, { "Active", false }, { "Transform", { { "Translation", { 10, 50, 10 } }, { "Scale", { 30, 30, 30 } } } },
                             { "MeshRenderer", { { "Mesh", "Cube" } } } });
        return json{ { "Scene", "Cell" }, { "Version", 5 }, { "Entities", entities } }.dump();
    }
    HLODProxy BakeText(const std::string& text, const HLODSettings& settings = {})
    {
        WorldHLOD::BakeInput input;
        input.SceneText = text;
        input.Settings = settings;
        HLODProxy proxy;
        std::string error;
        CHECK(WorldHLOD::Bake(input, proxy, error));
        return proxy;
    }
    // A project with a strip / grid of 10 m cells (one prop each), a world definition and optional baked proxies.
    struct StripWorld
    {
        TempDirectory Temp{ "zamin-world-hlod" };
        Ref<Project> Previous = Project::GetActive();
        Ref<Project> ProjectRef;
        WorldManifest Manifest;
        WorldStreaming::Policy Policy;
        std::filesystem::path Assets, File;
        StripWorld(int width, int depth, glm::dvec3 origin = glm::dvec3(0), bool physics = false)
        {
            Assets = Temp.GetPath() / "Assets";
            File = Assets / "Worlds/Main.zworld";
            const auto project = Temp.GetPath() / "Strip.zproject";
            CHECK(FileSystem::WriteTextFile(project, R"({"Version":2,"Project":{"Name":"Strip","AssetDirectory":"Assets","StartScene":"Scenes/Anchor.zscene"}})"));
            ProjectRef = Project::Load(project);
            if (!ProjectRef) throw std::runtime_error("Test project unavailable");
            Manifest.Origin = origin;
            Manifest.CellSize = { 10, 10, 10 };
            for (int z = 0; z < depth; ++z)
                for (int x = 0; x < width; ++x)
                {
                    const int i = z * width + x;
                    WorldCell cell;
                    cell.ID = UUID(uint64_t(10 + i));
                    cell.Coordinate = { x, 0, z };
                    cell.ScenePath = "Scenes/Cells/Cell_" + std::to_string(x) + "_" + std::to_string(z) + ".zscene";
                    cell.DeclaredCPUBytes = cell.DeclaredGPUBytes = 100;
                    Manifest.Cells.push_back(cell);
                    Scene scene;
                    auto prop = scene.CreateEntityWithUUID(UUID(uint64_t(1000 + i)), "Prop");
                    prop.GetTransform().Translation = { 5, 1, 5 };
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
        ~StripWorld() { Project::SetActive(Previous); }
        void Save()
        {
            std::string error;
            CHECK(WorldStreaming::SaveDefinition(File, Manifest, Policy, error));
        }
        // Proxies whose geometry is a small terrain-like grid of `vertices` vertices (the runtime's tests do not draw
        // them); their scene hash is the cell file's, so they are current.
        void WriteProxies(uint32_t quads)
        {
            for (const auto& cell : Manifest.Cells)
            {
                HLODProxy proxy;
                proxy.Cell = cell.ID;
                proxy.Coordinate = cell.Coordinate;
                for (uint32_t q = 0; q < quads; ++q)
                {
                    const uint32_t base = uint32_t(proxy.Vertices.size());
                    const float x = float(q % 10), z = float(q / 10 % 10);
                    for (auto [dx, dz] : { std::pair{ 0.f, 0.f }, std::pair{ 1.f, 0.f }, std::pair{ 1.f, 1.f }, std::pair{ 0.f, 1.f } })
                        proxy.Vertices.push_back({ { x + dx, 0, z + dz }, { 0, 1, 0 }, { .0625f, .0625f } });
                    proxy.Indices.insert(proxy.Indices.end(), { base, base + 2, base + 1, base, base + 3, base + 2 });
                }
                proxy.Palette = { 0xff336699u };
                proxy.BoundsMax = { 10, 0, 10 };
                const std::string text = FileSystem::ReadTextFile(Assets / cell.ScenePath);
                proxy.SceneHash = WorldHLOD::Hash(text.data(), text.size());
                std::string error;
                CHECK(WorldHLOD::Write(WorldHLOD::FileOf(File, cell.ID), proxy, error));
            }
        }
        Ref<Scene> Start(SceneManager& manager, glm::dvec3 viewer)
        {
            auto anchor = CreateRef<Scene>();
            anchor->CreateEntityWithUUID(UUID(1), "Anchor");
            manager.Start(anchor, "Scenes/Anchor.zscene");
            std::string error;
            CHECK(manager.LoadStreamingWorld("Worlds/Main.zworld", error));
            if (auto* world = manager.GetWorldStreaming()) world->SetViewerOverride(viewer);
            return anchor;
        }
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
    bool Settled(WorldStreaming& world)
    {
        const auto s = world.GetStats();
        return s.Desired == s.Active && s.Building == 0 && s.Loader.InFlight == 0 && s.Proxies.Reading == 0;
    }
}

TEST(WorldHLODBakeIsDeterministicSimplifiedAndWithinBudget)
{
    const std::string text = CellText(3, 5);
    HLODSettings settings;
    settings.MaxTriangles = 1500;
    const HLODProxy a = BakeText(text, settings), b = BakeText(text, settings);
    CHECK(a.Vertices.size() == b.Vertices.size() && a.Indices == b.Indices && a.Palette == b.Palette && a.SourceHash == b.SourceHash);
    CHECK(!a.Vertices.empty() && std::memcmp(a.Vertices.data(), b.Vertices.data(), a.Vertices.size() * sizeof(MeshVertex)) == 0);
    CHECK(a.GetTriangleCount() <= settings.MaxTriangles && a.GetTriangleCount() > 100);
    // Simplified: far fewer triangles than the sources (24 props of up to 2 304 triangles, 64 cones, the terrain).
    CHECK(a.SourceTriangles > 10 * a.GetTriangleCount());
    CHECK(a.SourceObjects == 2 + 24 + 2 && a.Palette.size() >= 4 && a.Palette.size() <= HLODProxy::MaxPalette);
    // The inactive 30 m cube at y 50 is not in it; everything is inside the cell (the lamp on its post included).
    CHECK(a.BoundsMin.x >= -1 && a.BoundsMax.x <= 65 && a.BoundsMin.z >= -1 && a.BoundsMax.z <= 65 && a.BoundsMax.y < 30);
    for (auto index : a.Indices) CHECK(index < a.Vertices.size());
    for (const auto& v : a.Vertices) CHECK(v.TexCoord.x > 0 && v.TexCoord.x < 1 && v.TexCoord.y > 0 && v.TexCoord.y < 1 && std::abs(glm::length(v.Normal) - 1) < 1e-3f);
    // A tighter budget coarsens the meshes / drops the smallest ones but never the terrain or the foliage.
    settings.MaxTriangles = 500;
    const HLODProxy tight = BakeText(text, settings);
    CHECK(tight.GetTriangleCount() <= 500 && tight.SkippedObjects > a.SkippedObjects);
    // Other settings: another source hash (the proxy is stale).
    CHECK(tight.SourceHash != a.SourceHash && tight.SceneHash == a.SceneHash);
    // Garbage is refused.
    WorldHLOD::BakeInput bad;
    bad.SceneText = "{ not json";
    HLODProxy none;
    std::string error;
    CHECK(!WorldHLOD::Bake(bad, none, error) && !error.empty());
}

TEST(WorldHLODTerrainBordersMatchTheNeighbours)
{
    // Two neighbouring cells along X: the right edge of one is the left edge of the other - same heights, no crack.
    const HLODProxy left = BakeText(CellText(2, 1, 0)), right = BakeText(CellText(3, 1, 0));
    auto edge = [](const HLODProxy& p, float x) {
        std::map<int, float> heights;
        for (const auto& v : p.Vertices)
            if (std::abs(v.Position.x - x) < 1e-3f && std::abs(v.Normal.y) > 0.5f && v.Position.y < 30) heights[int(std::lround(v.Position.z * 100))] = v.Position.y;
        return heights;
    };
    const auto a = edge(left, 64), b = edge(right, 0);
    CHECK(a.size() >= 3 && a.size() == b.size());
    for (const auto& [z, h] : a) CHECK(b.count(z) && std::abs(b.at(z) - h) < 1e-4f);
}

TEST(WorldHLODClusterKeepsColoursAndDropsDegenerateTriangles)
{
    // Two overlapping spheres of two palette entries: clustering merges positions but never the two colours.
    std::vector<MeshVertex> vertices, second;
    std::vector<uint32_t> indices, secondIndices;
    MeshLibrary::GeneratePrimitive(PrimitiveMesh::Sphere, vertices, indices);
    MeshLibrary::GeneratePrimitive(PrimitiveMesh::Sphere, second, secondIndices);
    for (auto& v : vertices) v.TexCoord = glm::vec2(.0625f);
    for (auto& v : second)
    {
        v.TexCoord = glm::vec2(.1875f, .0625f);
        v.Position += glm::vec3(.2f, 0, 0);
    }
    const uint32_t base = uint32_t(vertices.size());
    vertices.insert(vertices.end(), second.begin(), second.end());
    for (auto i : secondIndices) indices.push_back(base + i);
    const size_t before = indices.size() / 3;
    WorldHLOD::Cluster(vertices, indices, 0.25f);
    CHECK(indices.size() / 3 < before / 4 && !indices.empty());
    std::set<std::pair<float, float>> colours;
    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        CHECK(indices[i] != indices[i + 1] && indices[i + 1] != indices[i + 2] && indices[i] != indices[i + 2]);
        CHECK(vertices[indices[i]].TexCoord == vertices[indices[i + 1]].TexCoord && vertices[indices[i]].TexCoord == vertices[indices[i + 2]].TexCoord);
        colours.insert({ vertices[indices[i]].TexCoord.x, vertices[indices[i]].TexCoord.y });
    }
    CHECK(colours.size() == 2);
    for (auto index : indices) CHECK(index < vertices.size());
    // A tall thin pillar (WorldScale's waystone, 2 x 12 x 2) keeps its sides: the clusters follow each axis.
    const auto pillar = BakeText(R"({"Scene":"W","Version":5,"Entities":[{"Entity":1,"Transform":{"Translation":[32,15,32],"Scale":[2,12,2]},
        "MeshRenderer":{"Mesh":"Cylinder","Albedo":[0.35,0.65,0.95,1]}}]})");
    CHECK(pillar.GetTriangleCount() >= 8 && pillar.BoundsMax.y - pillar.BoundsMin.y > 8 && pillar.BoundsMax.x - pillar.BoundsMin.x > 1);
}

TEST(WorldHLODProxyFilesAreVersionedAndContentHashed)
{
    TempDirectory temp("zamin-hlod-files");
    const auto world = temp.GetPath() / "Worlds/Main.zworld";
    CHECK(WorldHLOD::Directory(world) == temp.GetPath() / "Worlds/Main.hlod");
    CHECK(WorldHLOD::FileOf(world, UUID(0x2a)).filename() == "000000000000002a.zhlod");
    const std::string text = CellText(0, 0, 8);
    HLODProxy proxy = BakeText(text);
    proxy.Cell = UUID(0x2a);
    proxy.Coordinate = { 4, 0, 7 };
    std::string error;
    const auto file = WorldHLOD::FileOf(world, proxy.Cell);
    CHECK(WorldHLOD::Write(file, proxy, error));
    HLODProxy read;
    CHECK(WorldHLOD::Read(file, read, error));
    CHECK(read.Cell == proxy.Cell && read.Coordinate == proxy.Coordinate && read.SourceHash == proxy.SourceHash && read.Indices == proxy.Indices &&
          read.Palette == proxy.Palette && read.Vertices.size() == proxy.Vertices.size() && read.BoundsMax == proxy.BoundsMax);
    HLODProxy header;
    CHECK(WorldHLOD::Read(file, header, error, true) && header.Vertices.empty() && header.SourceHash == proxy.SourceHash);
    // Current against the same inputs, stale against an edited cell, missing for another cell.
    const auto hash = WorldHLOD::SourceHash(text, temp.GetPath(), {});
    CHECK(hash == proxy.SourceHash);
    CHECK(WorldHLOD::Inspect(world, proxy.Cell, hash) == WorldHLOD::ProxyState::Current);
    std::string edited = text;
    edited.replace(edited.find("\"Prop\""), 6, "\"Rock\"");
    CHECK(WorldHLOD::Inspect(world, proxy.Cell, WorldHLOD::SourceHash(edited, temp.GetPath(), {})) == WorldHLOD::ProxyState::Stale);
    CHECK(WorldHLOD::Inspect(world, UUID(0x2b), hash) == WorldHLOD::ProxyState::Missing);
    // A referenced texture's content is part of the hash (a texture edit makes the proxy stale too).
    nlohmann::json scene = nlohmann::json::parse(text);
    scene["Entities"][2]["MeshRenderer"]["AlbedoMap"] = "Textures/Rock.png";
    const std::string textured = scene.dump();
    CHECK(FileSystem::WriteTextFile(temp.GetPath() / "Textures/Rock.png", "one"));
    const auto first = WorldHLOD::SourceHash(textured, temp.GetPath(), {});
    CHECK(FileSystem::WriteTextFile(temp.GetPath() / "Textures/Rock.png", "two"));
    CHECK(WorldHLOD::SourceHash(textured, temp.GetPath(), {}) != first);
    // Another format version: refused by Read, stale for Inspect (baking again fixes it).
    auto bytes = FileSystem::ReadBinaryFile(file);
    bytes[4] = uint8_t(WorldHLOD::FormatVersion + 1);
    CHECK(FileSystem::WriteBinaryFile(file, bytes.data(), bytes.size()));
    CHECK(!WorldHLOD::Read(file, read, error) && error.find("format") != std::string::npos);
    CHECK(WorldHLOD::Inspect(world, proxy.Cell, hash) == WorldHLOD::ProxyState::Stale);
    // A corrupt payload and a truncated file are refused.
    bytes[4] = uint8_t(WorldHLOD::FormatVersion);
    bytes[bytes.size() - 10] ^= 0x5a;
    CHECK(FileSystem::WriteBinaryFile(file, bytes.data(), bytes.size()));
    CHECK(!WorldHLOD::Read(file, read, error) && error.find("Corrupt") != std::string::npos);
    CHECK(FileSystem::WriteBinaryFile(file, bytes.data(), bytes.size() - 7));
    CHECK(!WorldHLOD::Read(file, read, error));
    CHECK(FileSystem::WriteTextFile(file, "garbage"));
    CHECK(WorldHLOD::Inspect(world, proxy.Cell, hash) == WorldHLOD::ProxyState::Invalid);
}

TEST(WorldHLODCookBakesMissingAndStaleProxiesOnly)
{
    StripWorld w(3, 2);
    for (size_t i = 0; i < w.Manifest.Cells.size(); ++i)
        CHECK(FileSystem::WriteTextFile(w.Assets / w.Manifest.Cells[i].ScenePath, CellText(int(i % 3), int(i / 3), 6)));
    HLODSettings settings;
    auto report = WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, true);
    CHECK(report.Baked == 6 && report.Failed == 0 && report.Triangles > 0 && report.Bytes > 0);
    report = WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, true);
    CHECK(report.Baked == 0 && report.UpToDate == 6);
    // One cell edited: only it is baked again; "all" bakes every one; a selection only those.
    CHECK(FileSystem::WriteTextFile(w.Assets / w.Manifest.Cells[4].ScenePath, CellText(1, 1, 9)));
    report = WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, true);
    CHECK(report.Baked == 1 && report.UpToDate == 5);
    CHECK(WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, false).Baked == 6);
    CHECK(WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, false, { UUID(11) }).Baked == 1);
    // A missing cell scene fails that cell only.
    std::filesystem::remove(w.Assets / w.Manifest.Cells[0].ScenePath);
    report = WorldHLOD::Cook(w.Assets, w.File, w.Manifest, settings, false);
    CHECK(report.Failed == 1 && report.Baked == 5 && !report.FirstError.empty());
}

TEST(WorldHLODRuntimeSwapsProxiesWithoutGapsWithinItsBudget)
{
    StripWorld w(12, 1);
    w.Policy.HLODDistance = 40;
    w.Policy.HLODFadeSeconds = 0.05;
    w.Policy.HLODMaxResidentBytes = 1u << 20;
    w.Save();
    w.WriteProxies(600); // ~90 KB each: the budget holds the ten or so in reach
    SceneManager manager;
    auto anchor = w.Start(manager, { 5, 0, 5 });
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    CHECK(Until(manager, [&] { return Settled(*world) && world->GetStats().Proxies.Resident >= 4; }));
    CHECK(world->GetHLOD() && world->GetStats().HLOD && world->GetStats().Proxies.Available == 12);
    // The source flies along the strip and back: every cell in reach stays drawn - for real or as its proxy.
    auto fly = [&](double from, double to) {
        const double step = from < to ? 1.0 : -1.0;
        for (double x = from; step > 0 ? x <= to : x >= to; x += step)
        {
            world->SetViewerOverride({ x, 0, 5 });
            for (int k = 0; k < 4; ++k)
            {
                manager.ProcessRequests();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const auto s = world->GetStats().Proxies;
            CHECK(s.ResidentBytes <= w.Policy.HLODMaxResidentBytes);
            // A cell that is active never shows its proxy whole; one that is not but has a resident proxy shows it.
            const auto cells = world->GetCells();
            for (size_t i = 0; i < cells.size(); ++i)
            {
                const uint32_t level = world->GetHLOD()->GetFadeLevel(i);
                if (cells[i].Stage != WorldRuntimeStage::Active && world->GetHLOD()->IsResident(i)) CHECK(level == 16);
            }
        }
    };
    fly(5, 115);
    fly(115, 5);
    CHECK(Until(manager, [&] { return Settled(*world); }));
    const auto s = world->GetStats().Proxies;
    CHECK(s.GapFrames == 0 && s.GapCells == 0);
    CHECK(s.Swaps > 0 && s.Shows > 0 && s.Uploads >= 12 && s.Evictions > 0 && s.StaleProxies == 0 && s.FailedProxies == 0);
    CHECK(s.PeakResidentBytes <= w.Policy.HLODMaxResidentBytes);
    // Back at the start: the start cell is active and its proxy, resident, is hidden once the fade is over.
    CHECK(Until(manager, [&] { return world->IsCellLoaded(UUID(10)) && world->GetHLOD()->IsResident(0) && world->GetHLOD()->GetFadeLevel(0) == 0; }));
    manager.Stop();
}

TEST(WorldHLODRuntimeCountsAGapWhenAProxyIsMissing)
{
    StripWorld w(6, 1);
    w.Policy.HLODDistance = 30;
    w.Policy.HLODFadeSeconds = 0;
    w.Save();
    w.WriteProxies(4);
    std::filesystem::remove(WorldHLOD::FileOf(w.File, UUID(10))); // the start cell has none
    SceneManager manager;
    auto anchor = w.Start(manager, { 5, 0, 5 });
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    CHECK(Until(manager, [&] { return Settled(*world) && world->IsCellLoaded(UUID(10)); }));
    // The source leaves: cell 0 unloads with no proxy to take its place - a gap (the gate's measurement).
    world->SetViewerOverride({ 35, 0, 5 });
    CHECK(Until(manager, [&] { return Settled(*world) && !world->IsCellLoaded(UUID(10)); }));
    CHECK(world->GetStats().Proxies.GapCells >= 1 && world->GetStats().Proxies.Available == 5);
    manager.Stop();
}

TEST(SceneShiftOriginMovesTransformsBodiesParticlesAudioAndNavigation)
{
    TempDirectory temp("zamin-origin-shift");
    CHECK(FileSystem::WriteTextFile(temp.GetPath() / "Shift.zproject", R"({"Version":2,"Project":{"Name":"Shift","AssetDirectory":"Assets"}})"));
    auto previous = Project::GetActive();
    auto project = Project::Load(temp.GetPath() / "Shift.zproject");
    CHECK(project);
    auto scene = CreateRef<Scene>();
    auto box = scene->CreateEntityWithUUID(UUID(2), "Box");
    box.GetTransform().Translation = { 1000, 5, -2000 };
    box.AddComponent<Rigidbody3DComponent>().Type = Rigidbody3DComponent::BodyType::Dynamic;
    box.AddComponent<BoxCollider3DComponent>();
    auto child = scene->CreateEntityWithUUID(UUID(3), "Child");
    scene->SetParent(child, box, false);
    child.GetTransform().Translation = { 0, 2, 0 };
    auto canvas = scene->CreateEntityWithUUID(UUID(4), "Canvas");
    canvas.AddComponent<UICanvasComponent>();
    canvas.GetTransform().Translation = { 7, 7, 0 };
    auto sparks = scene->CreateEntityWithUUID(UUID(5), "Sparks");
    auto& ps = sparks.AddComponent<ParticleSystemComponent>();
    ps.Space = ParticleSystemComponent::SimulationSpace::World;
    auto speaker = scene->CreateEntityWithUUID(UUID(6), "Speaker");
    speaker.AddComponent<AudioSourceComponent>();
    auto grid = scene->CreateEntityWithUUID(UUID(7), "Grid");
    grid.AddComponent<NavGrid3DComponent>().Paths.BakeOnStart = false;
    auto walker = scene->CreateEntityWithUUID(UUID(8), "Walker");
    walker.AddComponent<NavAgentComponent>();
    SceneManager manager;
    manager.Start(scene, "Scenes/Shift.zscene");
    // (runtime state: set once the game runs - starting clears it)
    ps.Particles.resize(3);
    for (auto& p : ps.Particles) p.Position = { 1000, 1, -2000 };
    speaker.GetComponent<AudioSourceComponent>().LastPosition = { 1000, 0, -2000 };
    auto& nav = grid.GetComponent<NavGrid3DComponent>();
    nav.Grid.Reset(4, 4, 1.0f, { 990, -2010 });
    nav.Grid.EnableHeights();
    nav.Grid.SetFloorHeight(1, 1, 3);
    const uint32_t revision = nav.Grid.GetRevision();
    auto& agent = walker.GetComponent<NavAgentComponent>();
    agent.Destination = { 1002, 0, -1998 };
    agent.Path = { { 1000, 0, -2000 }, { 1002, 0, -1998 } };
    CHECK(scene->GetPhysicsWorld3D() && box.GetComponent<Rigidbody3DComponent>().RuntimeBodyID != 0xffffffffu);
    auto* physics = scene->GetPhysicsWorld3D();
    const uint32_t body = box.GetComponent<Rigidbody3DComponent>().RuntimeBodyID;
    physics->SetLinearVelocity(body, { 1, 0, 0 });
    const auto stats = scene->ShiftOrigin({ 1000, 0, -2000 });
    CHECK(stats.Roots == 5 && stats.Bodies3D >= 1 && stats.Particles == 3 && stats.NavGrids == 1 && stats.Agents == 1);
    CHECK(box.GetTransform().Translation == glm::vec3(0, 5, 0) && child.GetTransform().Translation == glm::vec3(0, 2, 0));
    CHECK(glm::vec3(scene->GetWorldTransform(child)[3]) == glm::vec3(0, 7, 0));
    CHECK(canvas.GetTransform().Translation == glm::vec3(7, 7, 0)); // screen-space UI stays
    glm::vec3 position;
    glm::quat rotation;
    physics->GetTransform(body, position, rotation);
    CHECK(glm::length(position - glm::vec3(0, 5, 0)) < 1e-3f && glm::length(physics->GetLinearVelocity(body) - glm::vec3(1, 0, 0)) < 1e-4f);
    CHECK(ps.Particles[1].Position == glm::vec3(0, 1, 0));
    CHECK(speaker.GetComponent<AudioSourceComponent>().LastPosition == glm::vec3(0));
    CHECK(nav.Grid.GetOrigin() == glm::vec2(-10, -10) && nav.Grid.GetFloorHeight(1, 1) == 3 && nav.Grid.GetRevision() != revision);
    CHECK(agent.Destination == glm::vec3(2, 0, 2) && agent.Path.front() == glm::vec3(0));
    manager.Stop();
    Project::SetActive(previous);
}

TEST(FloatingOriginPrecisionAt50KilometresWithAndWithoutRebasing)
{
    // A body drifting at 0.37 m/s for two seconds, 50 km from the origin: Jolt integrates in single precision, so
    // without rebasing every step is rounded to the 3.9 mm a float has there; rebased, the error is micrometres.
    const glm::dvec3 start(50000.125, 3.0, -50000.375);
    const glm::dvec3 velocity(0.37, 0.0, 0.11);
    auto simulate = [&](const glm::dvec3& origin) {
        PhysicsWorld3D world(glm::vec3(0));
        PhysicsBody3DDesc desc;
        desc.MotionType = 1;
        desc.LinearDamping = 0;
        desc.AllowSleeping = false;
        desc.Position = glm::vec3(start - origin);
        desc.Shapes.push_back({});
        const uint32_t body = world.CreateBody(desc);
        world.SetLinearVelocity(body, glm::vec3(velocity));
        for (int i = 0; i < 120; ++i) world.Step(1.0f / 60.0f);
        glm::vec3 p;
        glm::quat q;
        world.GetTransform(body, p, q);
        return glm::length(glm::dvec3(p) + origin - (start + velocity * 2.0));
    };
    const double without = simulate(glm::dvec3(0)), with = simulate(glm::dvec3(50000, 0, -50000));
    CHECK(without > 0.05);     // centimetres off after two seconds - visible jitter at 60 Hz
    CHECK(with < 1e-4);        // a tenth of a millimetre
    CHECK(without > 500 * with);
    // The same for a transform moved a millimetre a frame: at 50 km the steps vanish, near the origin they add up.
    auto walk = [](float startX) {
        float x = startX;
        for (int i = 0; i < 1000; ++i) x += 0.001f;
        return std::abs(double(x) - double(startX) - 1.0);
    };
    CHECK(walk(50000.0f) > 0.5 && walk(0.5f) < 1e-3);
    // Shifting a running world keeps a body's velocity and its path: half the steps, rebase, the other half.
    PhysicsWorld3D world(glm::vec3(0));
    PhysicsBody3DDesc desc;
    desc.MotionType = 1;
    desc.LinearDamping = 0;
    desc.AllowSleeping = false;
    desc.Position = glm::vec3(10, 3, -20);
    desc.Shapes.push_back({});
    const uint32_t body = world.CreateBody(desc);
    world.SetLinearVelocity(body, glm::vec3(velocity));
    for (int i = 0; i < 60; ++i) world.Step(1.0f / 60.0f);
    CHECK(world.ShiftOrigin({ 10, 0, -20 }) == 1);
    for (int i = 0; i < 60; ++i) world.Step(1.0f / 60.0f);
    glm::vec3 p;
    glm::quat q;
    world.GetTransform(body, p, q);
    CHECK(glm::length(glm::dvec3(p) - glm::dvec3(0, 3, 0) - velocity * 2.0) < 1e-4);
}

TEST(WorldStreamingRebasesAWorld50KilometresOut)
{
    const glm::dvec3 far(50000, 0, -50000);
    StripWorld w(12, 12, far, true);
    w.Policy.FloatingOriginDistance = 64;
    w.Policy.PersistCellState = true;
    w.Save();
    SceneManager manager;
    std::vector<WorldStreaming::OriginEvent> events;
    manager.GetEventBus().Subscribe("WorldOriginShifted", [&](const ScriptMessage& m) {
        if (const auto* e = m.TryGet<WorldStreaming::OriginEvent>()) events.push_back(*e);
    });
    auto anchor = w.Start(manager, far + glm::dvec3(15, 0, 15));
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    // The first tick moves the origin to the source (whole cells): the cells come in near the scene's (0, 0, 0).
    CHECK(Until(manager, [&] { return anchor->GetEntityByUUID(UUID(1013)) && Settled(*world); }));
    CHECK(world->GetStats().Rebases == 1 && events.size() == 1 && world->GetOrigin() == far + glm::dvec3(20, 0, 20));
    CHECK(events[0].Delta == far + glm::dvec3(20, 0, 20) && events[0].Origin == world->GetOrigin());
    Entity prop = anchor->GetEntityByUUID(UUID(1013)); // cell (1,1) of 12 x 12: world 50015, 1, -49985
    const glm::vec3 local = prop.GetTransform().Translation;
    CHECK(local == glm::vec3(-5, 1, -5));
    CHECK(glm::length(world->ToWorld(glm::dvec3(local)) - (far + glm::dvec3(15, 1, 15))) < 1e-9);
    CHECK(world->CellAt(far + glm::dvec3(15, 0, 15)) == UUID(23));
    // The bodies are where their entities are.
    auto* physics = anchor->GetPhysicsWorld3D();
    CHECK(physics);
    glm::vec3 p;
    glm::quat q;
    physics->GetTransform(prop.GetComponent<Rigidbody3DComponent>().RuntimeBodyID, p, q);
    CHECK(glm::length(p - local) < 1e-4f);
    // A change survives an unload / load after another rebase (the capture stores cell-local positions).
    prop.GetTransform().Translation.y = 4;
    world->SetViewerOverride(far + glm::dvec3(95, 0, 95));
    CHECK(Until(manager, [&] { return !anchor->GetEntityByUUID(UUID(1013)) && Settled(*world); }));
    CHECK(world->GetStats().Rebases == 2 && world->GetOrigin() == far + glm::dvec3(100, 0, 100) && events.size() == 2);
    world->SetViewerOverride(far + glm::dvec3(15, 0, 15));
    CHECK(Until(manager, [&] { return anchor->GetEntityByUUID(UUID(1013)) && Settled(*world); }));
    CHECK(world->GetStats().Rebases == 3 && world->GetOrigin() == far + glm::dvec3(20, 0, 20));
    prop = anchor->GetEntityByUUID(UUID(1013));
    CHECK(glm::length(world->ToWorld(glm::dvec3(prop.GetTransform().Translation)) - (far + glm::dvec3(15, 4, 15))) < 1e-4);
    CHECK(physics->GetBodyCount() == uint32_t(world->GetStats().Active));
    // An explicit Rebase snaps to whole cells; the same origin again moves nothing.
    CHECK(world->Rebase(manager, far + glm::dvec3(3, 0, 3)) && world->GetOrigin() == far);
    CHECK(!world->Rebase(manager, far + glm::dvec3(1, 0, 1)));
    CHECK(glm::length(world->ToWorld(glm::dvec3(anchor->GetEntityByUUID(UUID(1013)).GetTransform().Translation)) - (far + glm::dvec3(15, 4, 15))) < 1e-4);
    manager.Stop();
    // Without the floating origin the same world is refused past +-1 000 000 units and loads 50 km out as before.
    w.Policy.FloatingOriginDistance = 0;
    w.Save();
    SceneManager plain;
    auto anchor2 = w.Start(plain, far + glm::dvec3(15, 0, 15));
    CHECK(plain.GetWorldStreaming() && Until(plain, [&] { return anchor2->GetEntityByUUID(UUID(1013)) && Settled(*plain.GetWorldStreaming()); }));
    CHECK(plain.GetWorldStreaming()->GetStats().Rebases == 0 && anchor2->GetEntityByUUID(UUID(1013)).GetTransform().Translation.x == 50015.0f);
    plain.Stop();
}

TEST(WorldDefinitionVersion3HLODAndOriginKeys)
{
    StripWorld w(1, 1);
    w.Policy.HLODDistance = 300;
    w.Policy.HLODFadeSeconds = 0.5;
    w.Policy.HLODMaxTriangles = 1024;
    w.Policy.HLODClusterSize = 4;
    w.Policy.FloatingOriginDistance = 2048;
    w.Save();
    auto j = nlohmann::json::parse(FileSystem::ReadTextFile(w.File));
    CHECK(j["Version"] == 3 && j["Streaming"]["HLODDistance"] == 300 && j["Streaming"]["FloatingOriginDistance"] == 2048);
    WorldManifest manifest;
    WorldStreaming::Policy policy;
    std::string error;
    CHECK(WorldStreaming::LoadDefinition(w.File, manifest, policy, error));
    CHECK(policy.HLODDistance == 300 && policy.HLODFadeSeconds == 0.5 && policy.HLODMaxTriangles == 1024 && policy.HLODClusterSize == 4 && policy.FloatingOriginDistance == 2048);
    // A version 2 file (no such keys) reads with both off.
    j["Version"] = 2;
    for (auto key : { "HLODDistance", "HLODFadeSeconds", "HLODMaxResidentBytes", "HLODMaxUploadsPerFrame", "HLODMaxTriangles", "HLODClusterSize", "FloatingOriginDistance" })
        j["Streaming"].erase(key);
    CHECK(FileSystem::WriteTextFile(w.File, j.dump()));
    CHECK(WorldStreaming::LoadDefinition(w.File, manifest, policy, error) && policy.HLODDistance == 0 && policy.FloatingOriginDistance == 0);
    // Bad values: an HLOD distance inside the load radius, a tiny rebase distance.
    for (auto [key, value] : { std::pair{ "HLODDistance", 2.0 }, std::pair{ "FloatingOriginDistance", 10.0 }, std::pair{ "HLODClusterSize", 0.1 } })
    {
        auto bad = j;
        bad["Streaming"][key] = value;
        CHECK(FileSystem::WriteTextFile(w.File, bad.dump()));
        CHECK(!WorldStreaming::LoadDefinition(w.File, manifest, policy, error));
    }
}

TEST(WorldOriginGraphNodesNeedFormat10)
{
    using namespace Visual;
    CHECK(Graph::FormatVersion == 10);
    for (const char* kind : { "Event.WorldOriginShifted", "World.GetOrigin" })
    {
        Graph g;
        Node node;
        node.ID = 1;
        node.Kind = kind;
        g.Nodes.push_back(node);
        auto j = g.Serialize();
        CHECK(j["Version"] == 10 && IsVersion10Node(kind) && !IsVersion9Node(kind));
        CHECK(Graph::Parse(j).Nodes.size() == 1);
        j["Version"] = 9;
        bool refused = false;
        try
        {
            Graph::Parse(j);
        }
        catch (const std::exception& e)
        {
            refused = std::string(e.what()).find("format version 10") != std::string::npos;
        }
        CHECK(refused);
    }
    // A format 9 graph without them loads unchanged and is written back as 10 (the migration).
    Graph old;
    Node update;
    update.ID = 1;
    update.Kind = "Event.WorldCellLoaded";
    old.Nodes.push_back(update);
    auto j = old.Serialize();
    j["Version"] = 9;
    const auto parsed = Graph::Parse(j);
    CHECK(parsed.SourceVersion == 9 && parsed.Serialize()["Version"] == 10);
    // The WorldScale flythrough subtracts World.GetOrigin and counts the rebases.
    const auto assets = std::filesystem::path(ZAMIN_SOURCE_DIR) / "Projects/WorldScale/Assets";
    const auto sample = Graph::Load(assets / "Scripts/Flythrough.zgraph", assets);
    size_t origin = 0;
    for (const auto& n : sample.Nodes) origin += IsVersion10Node(n.Kind);
    CHECK(sample.SourceVersion == 10 && sample.Validate().empty() && origin == 2);
}

TEST(WorldOriginGraphKeepsAFlyingCameraInWorldCoordinates)
{
    // The WorldScale pattern: a graph puts its Streaming Source camera at a world position minus World.GetOrigin and
    // counts the rebases with Event.WorldOriginShifted - 50 km out the origin follows it and stays put.
    using namespace Visual;
    const glm::dvec3 far(50000, 0, -50000);
    StripWorld w(12, 12, far);
    w.Policy.FloatingOriginDistance = 64;
    w.Save();
    Graph graph;
    graph.Variables["Rebases"] = { Type::Number, 0.0 };
    graph.Nodes = { { 1, "Event.Update" }, { 2, "MakeVec3", 0, 0, { { "X", 50015.0 }, { "Y", 3.0 }, { "Z", -49985.0 } } }, { 3, "World.GetOrigin" },
                    { 4, "SubtractVec3" }, { 5, "SetPosition" }, { 6, "Event.WorldOriginShifted" }, { 7, "Get.Number", 0, 0, { { "Name", "Rebases" } } },
                    { 8, "Add", 0, 0, { { "B", 1.0 } } }, { 9, "Set.Number", 0, 0, { { "Name", "Rebases" } } } };
    graph.Links = { { 1, "Then", 5, "In" }, { 2, "Value", 4, "A" }, { 3, "Value", 4, "B" }, { 4, "Value", 5, "Vector" },
                    { 6, "Then", 9, "In" }, { 7, "Value", 8, "A" }, { 8, "Value", 9, "Value" } };
    CHECK(graph.Validate().empty());
    CHECK(graph.Save(w.Assets / "Scripts/Fly.zgraph"));
    auto anchor = CreateRef<Scene>();
    auto camera = anchor->CreateEntityWithUUID(UUID(2), "Camera");
    camera.AddComponent<StreamingSourceComponent>();
    auto& script = camera.AddComponent<NativeScriptComponent>();
    script.ClassName = "Zamin.VisualGraph";
    script.Fields["Graph"].Set(std::string("Scripts/Fly.zgraph"));
    SceneManager manager;
    manager.Start(anchor, "Scenes/Anchor.zscene");
    std::string error;
    CHECK(manager.LoadStreamingWorld("Worlds/Main.zworld", error));
    auto* world = manager.GetWorldStreaming();
    if (!world) return;
    for (int i = 0; i < 30; ++i)
    {
        manager.UpdateScenes(Timestep(1.f / 60));
        manager.ProcessRequests();
    }
    auto* host = dynamic_cast<VisualGraphHost*>(camera.GetComponent<NativeScriptComponent>().Instance);
    CHECK(host && host->VM.Error().empty());
    CHECK(world->GetStats().Rebases == 1 && world->GetOrigin() == far + glm::dvec3(20, 0, 20));
    CHECK(camera.GetTransform().Translation == glm::vec3(-5, 3, -5));
    CHECK(host && host->VM.Variables().at("Rebases") == 1.0);
    manager.Stop();
}

