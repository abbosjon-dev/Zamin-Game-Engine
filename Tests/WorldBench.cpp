// ZaminBench --world: a flythrough of a large streamed world (world partition v2, docs/Benchmarks.md#world-streaming-
// zaminbench---world) with a real GL context (xvfb-run without a display; Mesa llvmpipe in CI, so the GPU numbers are
// a software rasteriser's).
//
//   ZaminBench --world [--project <folder or .zproject>] [--speed M] [--size WxH] [--sources N] [--hitch-ms MS]
//                      [--p99-ms MS] [--check] [--json <file>] [--shots <folder>]
//
// The project (Projects/WorldScale by default; Tools/samples/gen_world_scale.py --size 32 makes the large one) is
// started as the Player does - its anchor scene in a SceneManager, its StreamingWorld streamed - and the anchor's
// camera (a Streaming Source) flies a fixed path: east along the south edge (turning back for a moment half way: the
// cells ahead are cancelled), north along the east edge and diagonally back to the start, at --speed metres a frame
// (4). --sources 2 adds a second source (SetSources, as a server passes its players) flying the mirrored path.
// Before the flight the camera jumps to the far corner for three frames and back (the cells it admitted are cancelled),
// then a prop of the start cell is moved and another removed; when the camera is back, the start cell
// (unloaded in between) must have both changes (cell-state persistence).
//
// Measured per frame: the world streaming update's main-thread CPU time (ThreadClock: preemption and stolen time
// left out - the timing gate of a busy VM) p50 / p99 / max and the frames over --hitch-ms (16.7), the frame's wall
// time, loads / unloads / cancellations / evictions by priority, the budgets' accounting (max of declared and measured
// per admitted cell) against the policy's CPU / GPU budgets, the requested GPU bytes, RSS and heap peaks, and every 30
// frames that the 3D physics world has exactly one body per Rigidbody3D of the loaded cells. --check (exit code 3):
// the path finished, persistence held, no frame over a budget, no hitch, the 99th percentile within --p99-ms (16.7),
// physics consistent, no failed cell, and at least one cancellation.
//
// HLOD and the floating origin (docs/Terrain.md#hlod-proxies-for-unloaded-cells, #floating-origin): with the policy's
// HLODDistance the missing / stale proxies are baked first (WorldHLOD::Cook, timed) and the flight measures the proxies
// drawn, swapped (hidden once their cell was imported) and shown again, their budget and the gaps (a cell in reach drawn
// by neither its real content nor its proxy in a frame: the gate is 0); with FloatingOriginDistance the camera is
// placed in world coordinates minus the origin and the rebases are counted and timed - they run inside the streaming
// update, so the CPU-time hitch gate covers the streaming, the HLOD swap and the rebase together. --check also gates:
// no HLOD gap, proxies swapped, every rebase within --hitch-ms, and the camera never farther from the scene's origin
// than FloatingOriginDistance plus a frame's flight.
#include <Zamin/Zamin.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scene/WorldHLOD.h>
#include <Zamin/Asset/AssetResidency.h>
#include <Zamin/Asset/AsyncLoader.h>
#include <Zamin/Core/MemoryStats.h>
#include <Zamin/Physics/PhysicsWorld3D.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <vector>

using namespace Zamin;

namespace {
    class WorldBenchApp : public Application
    {
    public:
        explicit WorldBenchApp(const ApplicationSpecification& spec) : Application(spec) {}
    };
    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, size_t(std::ceil(p * double(v.size()))) - (p > 0 ? 1 : 0))];
    }
    double MiB(uint64_t bytes) { return double(bytes) / 1048576.0; }
    // A polyline walked at a fixed speed.
    struct Path
    {
        std::vector<glm::dvec2> Points;
        double Length() const
        {
            double l = 0;
            for (size_t i = 1; i < Points.size(); ++i) l += glm::length(Points[i] - Points[i - 1]);
            return l;
        }
        glm::dvec2 At(double s, glm::dvec2& direction) const
        {
            for (size_t i = 1; i < Points.size(); ++i)
            {
                const double l = glm::length(Points[i] - Points[i - 1]);
                if (s <= l || i + 1 == Points.size())
                {
                    direction = l > 0 ? (Points[i] - Points[i - 1]) / l : glm::dvec2(1, 0);
                    return Points[i - 1] + direction * std::min(s, l);
                }
                s -= l;
            }
            direction = { 1, 0 };
            return Points.empty() ? glm::dvec2(0) : Points.back();
        }
    };
}

int RunWorldBench(int argc, char** argv)
{
    std::filesystem::path projectPath = std::filesystem::path(ZAMIN_SOURCE_DIR) / "Projects/WorldScale";
    double speed = 4, hitchMs = 16.7, p99Ms = 16.7;
    uint32_t width = 640, height = 360;
    int sourceCount = 1;
    bool check = false;
    std::string json, shots;
    for (int i = 1; i < argc; i++)
    {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--world")) continue;
        else if (!std::strcmp(argv[i], "--project")) projectPath = next();
        else if (!std::strcmp(argv[i], "--speed")) speed = std::clamp(std::atof(next()), 0.25, 64.0);
        else if (!std::strcmp(argv[i], "--hitch-ms")) hitchMs = std::max(0.1, std::atof(next()));
        else if (!std::strcmp(argv[i], "--p99-ms")) p99Ms = std::max(0.1, std::atof(next()));
        else if (!std::strcmp(argv[i], "--sources")) sourceCount = std::clamp(std::atoi(next()), 1, 2);
        else if (!std::strcmp(argv[i], "--check")) check = true;
        else if (!std::strcmp(argv[i], "--json")) json = next();
        else if (!std::strcmp(argv[i], "--shots")) shots = next();
        else if (!std::strcmp(argv[i], "--size"))
        {
            if (std::sscanf(next(), "%ux%u", &width, &height) != 2 || width == 0 || height == 0) width = 640, height = 360;
        }
        else
        {
            std::printf("ZaminBench --world [--project <folder or .zproject>] [--speed M] [--size WxH] [--sources N] [--hitch-ms MS] [--p99-ms MS] [--check] [--json <file>] [--shots <folder>]\n");
            return 1;
        }
    }
    if (std::filesystem::is_directory(projectPath))
        for (const auto& entry : std::filesystem::directory_iterator(projectPath))
            if (entry.path().extension() == ".zproject") projectPath = entry.path();
    ApplicationSpecification spec;
    spec.Name = "Zamin World Bench";
    spec.EnableImGui = false;
    spec.Window.Title = spec.Name;
    spec.Window.Width = width;
    spec.Window.Height = height;
    spec.Window.VSync = false;
    spec.CommandLineArgs = { argc, argv };
    auto* app = new WorldBenchApp(spec);
    Window& window = app->GetWindow();
    const uint32_t w = window.GetFramebufferWidth(), h = window.GetFramebufferHeight();
    const GraphicsContextInfo& gl = GraphicsContext::GetInfo();
#if defined(NDEBUG)
    const char* build = "Release";
#else
    const char* build = "Debug";
#endif
    auto project = Project::Load(projectPath);
    if (!project || project->GetConfig().StreamingWorld.empty())
    {
        std::printf("No project with a streamed world: %s\n", projectPath.string().c_str());
        delete app;
        return 1;
    }
    SceneManager manager;
    manager.OnViewportResize(w, h);
    std::string error;
    if (!manager.Start(project->GetConfig().StartScene, &error) || !manager.GetWorldStreaming())
    {
        // (the Player streams the configured world for the start scene: SceneManager::Start does)
        if (manager.GetActiveScene() && !manager.GetWorldStreaming()) manager.LoadStreamingWorld(project->GetConfig().StreamingWorld, error);
        if (!manager.GetWorldStreaming())
        {
            std::printf("The world did not start: %s\n", error.c_str());
            delete app;
            return 1;
        }
    }
    WorldStreaming& world = *manager.GetWorldStreaming();
    Scene& anchor = *manager.GetActiveScene();
    // HLOD: the proxies the world will draw are baked first when missing or stale (the editor's Bake HLOD, headless).
    WorldHLOD::CookReport cook;
    if (world.GetPolicy().HLODDistance > 0)
    {
        HLODSettings settings;
        settings.ClusterSize = float(world.GetPolicy().HLODClusterSize);
        settings.MaxTriangles = world.GetPolicy().HLODMaxTriangles;
        const auto worldFile = FileSystem::SafeJoin(Project::GetAssetDirectory(), project->GetConfig().StreamingWorld);
        cook = WorldHLOD::Cook(Project::GetAssetDirectory(), worldFile, world.GetManifest(), settings, true);
        std::printf("HLOD bake: %zu proxies baked (%zu triangles, %.1f MiB), %zu up to date, %zu failed in %.0f ms%s%s\n", cook.Baked, cook.Triangles,
                    double(cook.Bytes) / 1048576.0, cook.UpToDate, cook.Failed, cook.Milliseconds, cook.FirstError.empty() ? "" : " - ", cook.FirstError.c_str());
        if (cook.Baked)
        {
            // (the world started before they existed: start it again so it sees them)
            manager.ClearStreamingWorld();
            if (!manager.LoadStreamingWorld(project->GetConfig().StreamingWorld, error))
            {
                std::printf("The world did not start again: %s\n", error.c_str());
                delete app;
                return 1;
            }
        }
    }
    WorldStreaming& streamed = *manager.GetWorldStreaming();
    const auto& manifest = streamed.GetManifest();
    const auto& policy = streamed.GetPolicy();
    Entity camera = anchor.GetPrimaryCameraEntity();
    if (!camera)
    {
        std::printf("The anchor scene has no primary camera\n");
        delete app;
        return 1;
    }
    // The benchmark flies the camera itself (the sample's own flythrough graph stops).
    if (auto* script = camera.TryGetComponent<NativeScriptComponent>()) script->Enabled = false;
    // The main layer's extent and the path inside it, 1.5 cells from the edges.
    glm::dvec3 lo(1e18), hi(-1e18);
    size_t mainCells = 0;
    for (const auto& c : manifest.Cells)
        if (std::find(policy.Layers.begin(), policy.Layers.end(), c.Layer) != policy.Layers.end())
        {
            auto [min, max] = manifest.Bounds(c);
            lo = glm::min(lo, min);
            hi = glm::max(hi, max);
            ++mainCells;
        }
    const double cx = manifest.CellSize.x, cz = manifest.CellSize.z;
    const glm::dvec2 p0(lo.x + 1.5 * cx, lo.z + 1.5 * cz), p1(hi.x - 1.5 * cx, lo.z + 1.5 * cz), p2(hi.x - 1.5 * cx, hi.z - 1.5 * cz);
    const glm::dvec2 half = (p0 + p1) * 0.5, back = half - glm::dvec2(2.5 * cx, 0);
    Path path{ { p0, half, back, p1, p2, p0 } };
    Path mirror{ { glm::dvec2(p0.x, p2.y), glm::dvec2(p2.x, p2.y), glm::dvec2(p1.x, p1.y), glm::dvec2(p0.x, p2.y) } };
    const int frames = int(std::ceil(path.Length() / speed));
    auto terrainHeight = [&](glm::dvec2) { return 50.0; };
    auto place = [&](double s) {
        glm::dvec2 direction;
        const glm::dvec2 p = path.At(s, direction);
        auto& t = camera.GetTransform();
        // (world coordinates; the scene's are relative to the floating origin)
        t.Translation = glm::vec3(glm::dvec3(p.x, terrainHeight(p), p.y) - streamed.GetOrigin());
        t.Rotation = { -0.3f, float(std::atan2(-direction.x, -direction.y)), 0 };
        if (sourceCount > 1)
        {
            glm::dvec2 d2;
            const glm::dvec2 q = mirror.At(s * mirror.Length() / path.Length(), d2);
            WorldStreaming::Source second;
            second.Position = { q.x, 50, q.y };
            second.Forward = { d2.x, 0, d2.y };
            streamed.SetSources({ second });
        }
    };
    std::printf("Zamin world streaming benchmark: %s - %zu cells (%zu in %s), %.0f x %.0f m, %d frames at %.1f m/frame, %d source(s), %ux%u, %s\nGL: %s / %s\n"
                "Budgets: CPU %.1f MiB, GPU %.1f MiB, %u cells; main thread %.1f ms; hitch: > %.1f ms CPU\n\n",
                manifest.Name.c_str(), manifest.Cells.size(), mainCells, policy.Layers.front().c_str(), hi.x - lo.x, hi.z - lo.z, frames, speed, sourceCount, w, h, build,
                gl.Vendor.c_str(), gl.Renderer.c_str(), MiB(policy.DeclaredCPUBytes), MiB(policy.DeclaredGPUBytes), policy.MaxResidentCells,
                policy.MainThreadMilliseconds, hitchMs);
    FramebufferSpecification targetSpec;
    targetSpec.Width = w;
    targetSpec.Height = h;
    targetSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> target = Framebuffer::Create(targetSpec);
    PostProcessHistory history;
    const float dt = 1.0f / 60.0f;
    auto frame = [&]() {
        Time::OnFrame(dt);
        target->Bind();
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthWrite(true);
        RenderCommand::SetClearColor({ .5f, .66f, .85f, 1 });
        RenderCommand::Clear();
        manager.OnUpdate(Timestep(dt));
        target->Unbind();
        RenderCommand::SetViewport(0, 0, w, h);
        if (Scene* view = manager.GetRenderScene())
        {
            PostProcessInput input;
            input.ColorTexture = target->GetColorAttachmentRendererID(0);
            input.Width = w;
            input.Height = h;
            input.DepthTexture = target->GetDepthAttachmentRendererID();
            input.Projection = view->GetLastProjection();
            input.OutputWidth = w;
            input.OutputHeight = h;
            input.DeltaTime = dt;
            input.History = &history;
            PostProcessor::Apply(input, view->GetSettings().Post, nullptr);
        }
        manager.ProcessRequests(); // the world streaming update runs here
        AsyncLoader::Update(4.0);
        RenderCommand::Finish();
        window.OnUpdate();
    };
    auto settled = [&] {
        const auto s = streamed.GetStats();
        return s.Desired == s.Active && s.Building == 0 && s.Loader.InFlight == 0;
    };
    // Warm up at the start until it is all there.
    place(0);
    int warm = 0;
    for (; warm < 3000 && !(warm > 5 && settled()); ++warm) frame();
    // The cancellation probe: a jump to the far end for three frames (its cells are admitted and start reading) and
    // straight back - they are cancelled before they become active. Then the start is loaded again.
    const auto beforeJump = streamed.GetStats();
    {
        auto& t = camera.GetTransform();
        const glm::dvec3 home = streamed.ToWorld(glm::dvec3(t.Translation));
        t.Translation = glm::vec3(glm::dvec3(p2.x, 50, p2.y) - streamed.GetOrigin());
        for (int i = 0; i < 3; ++i) frame();
        t.Translation = glm::vec3(home - streamed.GetOrigin());
        for (int i = 0; i < 3000 && !(i > 5 && settled()); ++i) frame();
    }
    // The persistence probe: a prop of the start cell moved, another removed.
    const UUID startCell = streamed.CellAt({ p0.x, 0, p0.y });
    UUID moved{ 0 }, removed{ 0 };
    float movedY = 0;
    for (auto id : streamed.GetCellEntities(startCell))
    {
        Entity e = anchor.GetEntityByUUID(id);
        if (!e || !e.HasComponent<MeshRendererComponent>() || e.HasComponent<Rigidbody3DComponent>()) continue;
        if (!(uint64_t)moved)
        {
            moved = id;
            e.GetTransform().Translation.y += 7;
            movedY = e.GetTransform().Translation.y;
        }
        else if (!(uint64_t)removed)
        {
            removed = id;
            if (!streamed.RemoveCellEntity(startCell, id, error)) removed = UUID(0);
        }
    }
    const auto startStats = streamed.GetStats();
    std::vector<double> stream, wall;
    size_t hitches = 0, physicsChecks = 0, physicsMismatch = 0, peakActive = 0;
    uint64_t peakGPU = 0, peakRSS = 0;
    double worstHitch = 0;
    // HLOD and the floating origin along the flight.
    uint64_t rebases = 0;
    double worstRebase = 0, worstHLOD = 0, farthestLocal = 0;
    size_t peakVisibleProxies = 0;
    uint32_t peakProxyTriangles = 0;
    const double rebaseLimit = streamed.GetPolicy().FloatingOriginDistance;
    // How far the path goes from the scene's origin at the start (the rebases the flight must make, if any).
    double pathReach = 0;
    for (const auto& point : path.Points) pathReach = std::max(pathReach, glm::length(point - glm::dvec2(streamed.GetOrigin().x, streamed.GetOrigin().z)));
    for (int f = 0; f <= frames; ++f)
    {
        place(std::min(path.Length(), double(f) * speed));
        const auto start = std::chrono::steady_clock::now();
        frame();
        wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        const auto s = streamed.GetStats();
        stream.push_back(s.LastCpuMilliseconds);
        if (s.LastCpuMilliseconds > hitchMs)
        {
            std::printf("Hitch at frame %d: %.2f ms CPU (%.2f wall, %llu waits, %llu preemptions) | %zu active, %zu building, activations %llu, unloads %llu, cancellations %llu\n",
                        f, s.LastCpuMilliseconds, s.LastMilliseconds, (unsigned long long)s.LastWaits, (unsigned long long)s.LastPreemptions, s.Active, s.Building,
                        (unsigned long long)s.Activations, (unsigned long long)s.Unloads, (unsigned long long)s.Cancellations);
            ++hitches;
            worstHitch = std::max(worstHitch, s.LastCpuMilliseconds);
        }
        peakActive = std::max(peakActive, s.Active);
        if (s.Rebases != (f ? rebases : startStats.Rebases))
        {
            worstRebase = std::max(worstRebase, s.LastRebaseMilliseconds);
            if (s.LastRebaseMilliseconds > hitchMs) std::printf("Rebase at frame %d took %.2f ms\n", f, s.LastRebaseMilliseconds);
        }
        rebases = s.Rebases;
        worstHLOD = std::max(worstHLOD, s.Proxies.LastMilliseconds);
        peakVisibleProxies = std::max(peakVisibleProxies, s.Proxies.Visible);
        peakProxyTriangles = std::max(peakProxyTriangles, s.Proxies.VisibleTriangles);
        {
            const glm::vec3 local = camera.GetTransform().Translation;
            const uint32_t axes = streamed.GetPolicy().AxisMask;
            double d2 = 0;
            for (int a = 0; a < 3; ++a)
                if (axes & (1u << a)) d2 += double(local[a]) * double(local[a]);
            farthestLocal = std::max(farthestLocal, std::sqrt(d2));
        }
        peakGPU = std::max(peakGPU, s.Residency.RequestedGPUBytes);
        peakRSS = std::max(peakRSS, s.Residency.Process.Resident);
        if (f % 30 == 0 && anchor.GetPhysicsWorld3D())
        {
            uint32_t bodies = 0;
            for (auto e : anchor.GetAllEntitiesWith<Rigidbody3DComponent>()) bodies += Entity(e, &anchor).IsValid();
            ++physicsChecks;
            physicsMismatch += anchor.GetPhysicsWorld3D()->GetBodyCount() != bodies;
        }
        if (!shots.empty() && (f == frames / 4 || f == frames / 2))
        {
            std::error_code ec;
            std::filesystem::create_directories(shots, ec);
            auto pixels = RenderCommand::ReadDefaultFramebuffer(w, h);
            Image::WritePNG((std::filesystem::path(shots) / std::format("world-bench-{}.png", f == frames / 4 ? "quarter" : "half")).string(), w, h, 4, pixels.data(), true);
            if (f == frames / 2 && streamed.GetHLOD())
            {
                // The same view with the proxies alone in a flat colour (the foliage / proxy debug view)
                Renderer3D::SetFoliageLODDebugView(true);
                frame();
                auto debug = RenderCommand::ReadDefaultFramebuffer(w, h);
                Image::WritePNG((std::filesystem::path(shots) / "world-bench-hlod-debug.png").string(), w, h, 4, debug.data(), true);
                Renderer3D::SetFoliageLODDebugView(false);
            }
        }
    }
    // Back at the start: wait for it, then the probe.
    int settle = 0;
    for (; settle < 3000 && !(settle > 5 && settled()); ++settle) frame();
    const auto stats = streamed.GetStats();
    bool persisted = (uint64_t)moved && (uint64_t)removed;
    uint64_t startUnloads = 0;
    for (const auto& c : streamed.GetCells())
        if (c.ID == startCell) startUnloads = c.Unloads;
    persisted = persisted && startUnloads > 0;
    if (persisted)
    {
        Entity e = anchor.GetEntityByUUID(moved);
        persisted = e && std::abs(e.GetTransform().Translation.y - movedY) < 1e-3f && !anchor.GetEntityByUUID(removed);
    }
    const uint64_t loads = stats.Activations - startStats.Activations, unloads = stats.Unloads - startStats.Unloads;
    const uint64_t cancellations = stats.Cancellations - beforeJump.Cancellations, evictions = stats.PriorityEvictions;
    const bool overBudget = stats.BudgetOvershootFrames > 0 || stats.PeakAccountedCPU > policy.DeclaredCPUBytes || stats.PeakAccountedGPU > policy.DeclaredGPUBytes;
    const double p50 = Percentile(stream, .5), p99 = Percentile(stream, .99), max = stream.empty() ? 0 : *std::max_element(stream.begin(), stream.end());
    std::printf("Flight: %d frames (+%d warm-up, +%d settle) | frame %.2f ms (p95 %.2f) wall\n", frames, warm, settle, Percentile(wall, .5), Percentile(wall, .95));
    std::printf("Streaming main thread (CPU): p50 %.3f ms, p99 %.3f ms, max %.3f ms | hitches over %.1f ms: %zu (worst %.2f)\n", p50, p99, max, hitchMs, hitches, worstHitch);
    std::printf("Cells: %llu loads, %llu unloads, %llu cancelled, %llu evicted by priority, peak %zu active, %zu failed\n", (unsigned long long)loads,
                (unsigned long long)unloads, (unsigned long long)cancellations, (unsigned long long)evictions, peakActive, stats.Failed);
    std::printf("Budgets: CPU peak %.2f / %.2f MiB, GPU peak %.2f / %.2f MiB, frames over a budget: %llu | requested GPU peak %.1f MiB, RSS peak %.1f MiB, heap peak %.1f MiB\n",
                MiB(stats.PeakAccountedCPU), MiB(policy.DeclaredCPUBytes), MiB(stats.PeakAccountedGPU), MiB(policy.DeclaredGPUBytes),
                (unsigned long long)stats.BudgetOvershootFrames, MiB(peakGPU), MiB(peakRSS), MiB(stats.PeakHeapBytes));
    std::printf("Physics: %zu checks, %zu mismatches | persistence: %s (start cell unloaded %llu times) | sources %zu\n", physicsChecks, physicsMismatch,
                persisted ? "kept" : "LOST", (unsigned long long)startUnloads, stats.Sources);
    const auto& hlod = stats.Proxies;
    const uint64_t gapFrames = hlod.GapFrames - startStats.Proxies.GapFrames, gapCells = hlod.GapCells - startStats.Proxies.GapCells;
    const uint64_t swaps = hlod.Swaps - startStats.Proxies.Swaps, shows = hlod.Shows - startStats.Proxies.Shows;
    const uint64_t flightRebases = stats.Rebases - startStats.Rebases;
    if (stats.HLOD)
        std::printf("HLOD: %zu proxies available, peak %zu drawn (%u triangles), %llu swapped after their cell's import, %llu shown at unload, %llu uploads, "
                    "%llu evictions | resident peak %.1f / %.1f MiB | gaps: %llu frames (%llu cells) | stale %zu, failed %zu | tick max %.3f ms\n",
                    hlod.Available, peakVisibleProxies, peakProxyTriangles, (unsigned long long)swaps, (unsigned long long)shows, (unsigned long long)hlod.Uploads,
                    (unsigned long long)hlod.Evictions, MiB(hlod.PeakResidentBytes), MiB(streamed.GetPolicy().HLODMaxResidentBytes), (unsigned long long)gapFrames,
                    (unsigned long long)gapCells, hlod.StaleProxies, hlod.FailedProxies, worstHLOD);
    if (rebaseLimit > 0)
        std::printf("Floating origin: %llu rebases in the flight (%llu in all), worst %.3f ms, origin now (%.0f, %.0f, %.0f) | camera at most %.1f m from the scene origin (limit %.0f)\n",
                    (unsigned long long)flightRebases, (unsigned long long)stats.Rebases, worstRebase, stats.Origin.x, stats.Origin.y, stats.Origin.z, farthestLocal, rebaseLimit);
    int failures = 0;
    if (check)
    {
        auto gate = [&](bool ok, const char* what) {
            if (!ok)
            {
                std::printf("FAILED: %s\n", what);
                ++failures;
            }
        };
        gate(persisted, "a moved / removed entity of the start cell did not survive its unload");
        gate(!overBudget, "a budget was exceeded");
        gate(hitches == 0, "the streaming update went over the hitch threshold (CPU time)");
        gate(p99 <= p99Ms, "the streaming update's 99th percentile (CPU time) is over --p99-ms");
        gate(physicsMismatch == 0, "the physics bodies did not match the loaded cells");
        gate(stats.Failed == 0, "a cell failed");
        gate(cancellations > 0, "no cell was cancelled when the camera turned back");
        gate(loads > mainCells / 4, "too few cells loaded along the path");
        if (stats.HLOD)
        {
            gate(cook.Failed == 0, "an HLOD proxy did not bake");
            gate(gapFrames == 0, "a cell in reach was drawn by neither its content nor its HLOD proxy (a gap)");
            gate(swaps > 0 && shows > 0 && peakVisibleProxies > 0, "no HLOD proxy was drawn / swapped");
            gate(hlod.PeakResidentBytes <= streamed.GetPolicy().HLODMaxResidentBytes, "the HLOD proxies went over their budget");
        }
        if (rebaseLimit > 0)
        {
            gate(flightRebases > 0 || pathReach <= rebaseLimit, "the floating origin never moved");
            gate(worstRebase <= hitchMs, "a rebase went over the hitch threshold");
            gate(farthestLocal <= rebaseLimit + 2 * speed + std::max(manifest.CellSize.x, manifest.CellSize.z), "the camera got farther from the scene origin than the rebase distance");
        }
        std::printf("%s\n", failures ? "CHECK FAILED" : "CHECK PASSED");
    }
    if (!json.empty())
    {
        std::ofstream out(json);
        out << std::format("{{\n  \"Build\": \"{}\",\n  \"Renderer\": \"{}\",\n  \"Size\": [{}, {}],\n  \"World\": \"{}\",\n  \"Cells\": {},\n  \"Frames\": {},\n  \"Speed\": {},\n  \"Sources\": {},\n",
                           build, gl.Renderer, w, h, manifest.Name, manifest.Cells.size(), frames, speed, sourceCount);
        out << "  \"Results\": {\n";
        out << std::format("    \"world.FrameMs\": {{ \"Ms\": {:.3f}, \"PerFrame\": true }},\n", Percentile(wall, .5));
        out << std::format("    \"world.StreamCpuP50\": {{ \"Ms\": {:.4f}, \"PerFrame\": true }},\n", p50);
        out << std::format("    \"world.StreamCpuP99\": {{ \"Ms\": {:.4f}, \"PerFrame\": true }},\n", p99);
        out << std::format("    \"world.StreamCpuMax\": {{ \"Ms\": {:.4f}, \"PerFrame\": true }},\n", max);
        out << std::format("    \"world.PeakAccountedCPUMiB\": {{ \"Value\": {:.2f}, \"Unit\": \"MiB\" }},\n", MiB(stats.PeakAccountedCPU));
        out << std::format("    \"world.PeakAccountedGPUMiB\": {{ \"Value\": {:.2f}, \"Unit\": \"MiB\" }},\n", MiB(stats.PeakAccountedGPU));
        out << std::format("    \"world.PeakRequestedGPUMiB\": {{ \"Value\": {:.2f}, \"Unit\": \"MiB\" }},\n", MiB(peakGPU));
        out << std::format("    \"world.PeakRSSMiB\": {{ \"Value\": {:.2f}, \"Unit\": \"MiB\" }}\n", MiB(peakRSS));
        out << "  },\n";
        out << std::format("  \"Loads\": {}, \"Unloads\": {}, \"Cancellations\": {}, \"PriorityEvictions\": {}, \"PeakActive\": {}, \"Failed\": {},\n", loads, unloads,
                           cancellations, evictions, peakActive, stats.Failed);
        out << std::format("  \"Hitches\": {}, \"HitchMs\": {}, \"WorstHitchMs\": {:.3f}, \"BudgetOvershootFrames\": {}, \"BudgetCPUBytes\": {}, \"BudgetGPUBytes\": {},\n",
                           hitches, hitchMs, worstHitch, stats.BudgetOvershootFrames, policy.DeclaredCPUBytes, policy.DeclaredGPUBytes);
        out << std::format("  \"PeakHeapBytes\": {}, \"PhysicsChecks\": {}, \"PhysicsMismatches\": {}, \"Persisted\": {},\n",
                           stats.PeakHeapBytes, physicsChecks, physicsMismatch, persisted ? "true" : "false");
        out << std::format("  \"HLOD\": {{ \"Enabled\": {}, \"Available\": {}, \"Baked\": {}, \"BakeMs\": {:.1f}, \"PeakVisible\": {}, \"PeakTriangles\": {}, \"Swaps\": {}, \"Shows\": {}, "
                           "\"Uploads\": {}, \"Evictions\": {}, \"PeakResidentMiB\": {:.2f}, \"BudgetMiB\": {:.2f}, \"GapFrames\": {}, \"GapCells\": {}, \"Stale\": {}, \"WorstTickMs\": {:.4f} }},\n",
                           stats.HLOD ? "true" : "false", hlod.Available, cook.Baked, cook.Milliseconds, peakVisibleProxies, peakProxyTriangles, swaps, shows, hlod.Uploads,
                           hlod.Evictions, MiB(hlod.PeakResidentBytes), MiB(streamed.GetPolicy().HLODMaxResidentBytes), gapFrames, gapCells, hlod.StaleProxies, worstHLOD);
        out << std::format("  \"FloatingOrigin\": {{ \"Distance\": {}, \"Rebases\": {}, \"WorstRebaseMs\": {:.4f}, \"FarthestLocal\": {:.2f}, \"Origin\": [{}, {}, {}] }},\n",
                           rebaseLimit, flightRebases, worstRebase, farthestLocal, stats.Origin.x, stats.Origin.y, stats.Origin.z);
        out << std::format("  \"CheckFailures\": {}\n}}\n", failures);
        std::printf("\nResult: %s\n", json.c_str());
    }
    manager.Stop();
    target.reset();
    delete app;
    return failures ? 3 : 0;
}
