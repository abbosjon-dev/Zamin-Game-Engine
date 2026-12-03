// ZaminBench --large-scene: clustered lights and occlusion culling on the stress sample's city (Projects/NightCity) with a
// real GL context (xvfb-run without a display; Tests/large_scene_bench.sh). The frame is the player's: one view's render
// graph (ViewFrame), the scene recorded while it updates, then post-processing onto the window. The camera flies along
// the streets (20 m/s, sharp turns at the crossings) - the same path every run.
//
//   ZaminBench --large-scene [--blocks N] [--lights N] [--frames N] [--case <part of a name>] [--size WxH] [--json <file>]
//                            [--shots <folder>]
//
// The cases (16 x 16 blocks, 2048 lights by default):
//   city                 every light, clustered; occlusion culling on (the renderer's defaults)
//   city-noocclusion     the same without occlusion culling (what it saves)
//   city-readback        the same with the depth pyramid read back and tested on the CPU (the GPU test off: a mid-frame wait)
//   city-cpuclusters     the same with the light clusters built on the CPU (the compute pass off: the GL 4.1 path)
//   city-256             256 lights, clustered (16 x 9 x 24), occlusion culling on
//   city-256-oneloop     256 lights in a 1 x 1 x 1 grid: every lit pixel loops over all lights that touch the view (what a
//                        plain forward loop costs; at most 256 a cluster)
//   city-32              32 lights (the old fixed limit), clustered, occlusion culling on
//   city-shadows         every light asks for a shadow (static lamps): the budget (8) shadows the closest, the rest
//                        light without one; occlusion culling on
// For each: CPU and whole-frame milliseconds (avg / median / p95 / max), draw calls, meshes, the light clusters (lights,
// visible, references, the longest list, dropped) and occlusion culling (candidates, occluders, tested, culled, ms).
// The run fails (exit 1) when a case dropped light references or occlusion culling never culled in the city cases.
#include <Zamin/Zamin.h>
#include <Zamin/Renderer/LightClusters.h>

#include "CityLayout.h" // Projects/NightCity/Source

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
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

    class LargeSceneBenchApp : public Application
    {
    public:
        explicit LargeSceneBenchApp(const ApplicationSpecification& spec) : Application(spec) {}
    };

    struct LargeSceneCase
    {
        const char* Name;
        int Lights;            // -1: --lights
        bool Occlusion;
        glm::uvec3 Grid;
        bool Readback = false; // occlusion culling's readback path (the GPU test off)
        bool Shadows = false;  // the lamps and neon spots cast shadows (NightCity::CityOptions::Shadows)
        bool CPUClusters = false; // the light clusters built on the CPU (the "Light cluster build" compute pass off)
    };

    struct LargeSceneResult
    {
        std::string Name;
        int Entities = 0, Lights = 0;
        double CpuAverage = 0, CpuP95 = 0, FrameAverage = 0, FrameMedian = 0, FrameP95 = 0, FrameMax = 0;
        double ClusterMs = 0, OcclusionMs = 0, CulledAverage = 0, TestedAverage = 0, MeshesAverage = 0, LocalShadowMs = 0, LocalShadowViews = 0;
        uint64_t Overflow = 0, Culled = 0;
        RenderStatistics Last;
    };

    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))];
    }

    double Average(const std::vector<double>& v)
    {
        double sum = 0;
        for (double x : v) sum += x;
        return v.empty() ? 0 : sum / double(v.size());
    }

    void PlaceCamera(Entity camera, const NightCity::CityOptions& o, int frame)
    {
        const NightCity::CityCameraPose pose = NightCity::CityCameraAt(o, float(frame) / 60.0f, 20.0f);
        camera.GetTransform().Translation = pose.Position;
        camera.GetTransform().Rotation = { pose.Pitch, pose.Yaw, 0.0f };
    }
}

int RunLargeSceneBench(int argc, char** argv)
{
    uint32_t width = 1280, height = 720;
    int frames = 120, blocks = 16, lights = 2048;
    std::string only, json, shots;
    for (int i = 1; i < argc; i++)
    {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--large-scene")) continue;
        else if (!std::strcmp(argv[i], "--frames")) frames = std::max(1, std::atoi(next()));
        else if (!std::strcmp(argv[i], "--blocks")) blocks = std::clamp(std::atoi(next()), 4, 64);
        else if (!std::strcmp(argv[i], "--lights")) lights = std::clamp(std::atoi(next()), 0, int(Renderer3D::MaxLocalLights));
        else if (!std::strcmp(argv[i], "--case")) only = next();
        else if (!std::strcmp(argv[i], "--json")) json = next();
        else if (!std::strcmp(argv[i], "--shots")) shots = next();
        else if (!std::strcmp(argv[i], "--size"))
        {
            if (std::sscanf(next(), "%ux%u", &width, &height) != 2 || width == 0 || height == 0) width = 1280, height = 720;
        }
        else
        {
            std::printf("ZaminBench --large-scene [--blocks N] [--lights N] [--frames N] [--case <part of a name>] [--size WxH] [--json <file>] "
                        "[--shots <folder>]\n");
            return 1;
        }
    }
    ApplicationSpecification spec;
    spec.Name = "Zamin Large Scene Bench";
    spec.EnableImGui = false;
    spec.Window.Title = "Zamin Large Scene Bench";
    spec.Window.Width = width;
    spec.Window.Height = height;
    spec.Window.VSync = false;
    spec.CommandLineArgs = { argc, argv };
    auto* app = new LargeSceneBenchApp(spec);
    Window& window = app->GetWindow();
    const uint32_t w = window.GetFramebufferWidth(), h = window.GetFramebufferHeight();
    const GraphicsContextInfo& gl = GraphicsContext::GetInfo();
#if defined(NDEBUG)
    const char* build = "Release";
#else
    const char* build = "Debug";
#endif
    std::printf("Zamin large-scene benchmark: %d x %d blocks, %d lights, %d frames, %ux%u, %s\nGL: %s / %s / %s\n\n", blocks, blocks, lights, frames, w,
                h, build, gl.Vendor.c_str(), gl.Renderer.c_str(), gl.Version.c_str());

    FramebufferSpecification targetSpec;
    targetSpec.Width = w;
    targetSpec.Height = h;
    targetSpec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> target = Framebuffer::Create(targetSpec);
    const glm::uvec3 clustered(LightClusterGrid::DefaultTilesX, LightClusterGrid::DefaultTilesY, LightClusterGrid::DefaultSlices);
    std::vector<LargeSceneCase> cases;
    cases.push_back({ "city", -1, true, clustered });
    cases.push_back({ "city-noocclusion", -1, false, clustered });
    cases.push_back({ "city-readback", -1, true, clustered, true });
    cases.push_back({ "city-cpuclusters", -1, true, clustered, false, false, true });
    cases.push_back({ "city-256", 256, true, clustered });
    cases.push_back({ "city-256-oneloop", 256, true, { 1, 1, 1 } });
    cases.push_back({ "city-32", 32, true, clustered });
    cases.push_back({ "city-shadows", -1, true, clustered, false, true });
    std::vector<LargeSceneResult> results;
    int failures = 0;
    for (const LargeSceneCase& c : cases)
    {
        if (!only.empty() && std::string(c.Name).find(only) == std::string::npos)
            continue;
        NightCity::CityOptions options;
        options.Blocks = blocks;
        options.MaxLights = c.Lights < 0 ? lights : std::min(c.Lights, lights);
        options.Shadows = c.Shadows;
        const auto buildStart = std::chrono::steady_clock::now();
        Ref<Scene> scene = CreateRef<Scene>();
        const NightCity::CityStats city = NightCity::BuildCity(*scene, options);
        Entity camera = scene->CreateEntity("Camera");
        auto& cc = camera.AddComponent<CameraComponent>();
        cc.Camera.SetPerspective(glm::radians(60.0f), 0.1f, 600.0f);
        cc.Primary = true;
        PlaceCamera(camera, options, 0);
        scene->OnViewportResize(w, h);
        scene->OnRuntimeStart();
        Renderer3D::SetOcclusionCulling(c.Occlusion);
        Renderer3D::SetGPUOcclusion(!c.Readback);
        Renderer3D::SetGPULightClusters(!c.CPUClusters);
        LightClusterGrid::SetRendererDimensions(c.Grid.x, c.Grid.y, c.Grid.z);
        ViewFrame viewFrame("Large scene benchmark");
        LargeSceneResult r;
        r.Name = c.Name;
        r.Entities = int(scene->GetEntitiesInOrder().size());
        r.Lights = int(city.PointLights + city.SpotLights);
        std::vector<double> cpu, total, clusterMs, occlusionMs, culled, tested, meshes, shadowMs, shadowViews;
        const float dt = 1.0f / 60.0f;
        for (int frame = -10; frame < frames; frame++) // 10 frames to warm up (shaders, uploads, the first pyramid)
        {
            PlaceCamera(camera, options, frame + 10);
            Renderer::ResetStats();
            const auto start = std::chrono::steady_clock::now();
            ViewFrame::Desc desc;
            desc.SceneTarget = target;
            desc.ClearColor = { 0.0f, 0.0f, 0.0f, 1.0f };
            desc.OutputSize = { w, h };
            viewFrame.BeginRecording(desc);
            scene->OnUpdateRuntime(dt);
            viewFrame.EndRecording();
            target->Unbind();
            RenderCommand::SetViewport(0, 0, w, h);
            ViewFrame::PostDesc post;
            post.Projection = scene->GetLastProjection();
            post.OutputWidth = w;
            post.OutputHeight = h;
            post.DeltaTime = dt;
            viewFrame.AddPostProcessing(post, scene->GetSettings().Post, viewFrame.GetGraph().ImportBoundTarget("Window", w, h));
            viewFrame.Execute();
            const auto submitted = std::chrono::steady_clock::now();
            RenderCommand::Finish();
            const auto finished = std::chrono::steady_clock::now();
            const RenderStatistics s = Renderer::GetStats();
            if (frame == -10)
                std::printf("%-17s %d entities, %d lights: built and first frame in %.0f ms\n", c.Name, r.Entities, r.Lights,
                            std::chrono::duration<double, std::milli>(finished - buildStart).count());
            if (frame == frames - 1 && !shots.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(shots, ec);
                std::vector<uint8_t> pixels = RenderCommand::ReadDefaultFramebuffer(w, h);
                Image::WritePNG((std::filesystem::path(shots) / std::format("large-scene-bench-{}.png", c.Name)).string(), w, h, 4, pixels.data(), true);
            }
            window.OnUpdate();
            if (frame < 0)
                continue;
            cpu.push_back(std::chrono::duration<double, std::milli>(submitted - start).count());
            total.push_back(std::chrono::duration<double, std::milli>(finished - start).count());
            clusterMs.push_back(s.LightClusterMilliseconds);
            occlusionMs.push_back(s.OcclusionMilliseconds);
            shadowMs.push_back(s.LocalShadowMilliseconds);
            shadowViews.push_back(double(s.LocalShadowViews));
            culled.push_back(double(s.OcclusionCulled));
            tested.push_back(double(s.OcclusionTested));
            // (The GPU test's phase two issues every tested mesh: its hidden count - a few frames late - is not drawn.)
            meshes.push_back(double(s.MeshCount) - (s.OcclusionGPUScenes ? double(s.OcclusionCulled) : 0.0));
            r.Overflow += s.LightClusterOverflow;
            r.Culled += s.OcclusionCulled;
            r.Last = s;
        }
        scene->OnRuntimeStop();
        r.CpuAverage = Average(cpu);
        r.CpuP95 = Percentile(cpu, 0.95);
        r.FrameAverage = Average(total);
        r.FrameMedian = Percentile(total, 0.5);
        r.FrameP95 = Percentile(total, 0.95);
        r.FrameMax = total.empty() ? 0 : *std::max_element(total.begin(), total.end());
        r.ClusterMs = Average(clusterMs);
        r.OcclusionMs = Average(occlusionMs);
        r.CulledAverage = Average(culled);
        r.TestedAverage = Average(tested);
        r.MeshesAverage = Average(meshes);
        r.LocalShadowMs = Average(shadowMs);
        r.LocalShadowViews = Average(shadowViews);
        const RenderStatistics& s = r.Last;
        std::printf("%-17s CPU %7.2f ms (p95 %7.2f) | frame %7.2f / %7.2f / %7.2f / %7.2f ms | %u draw calls, %.0f meshes drawn on average\n", c.Name,
                    r.CpuAverage, r.CpuP95, r.FrameAverage, r.FrameMedian, r.FrameP95, r.FrameMax, s.DrawCalls, r.MeshesAverage);
        std::printf("%-17s   lights: %u, %u in view, %u references, at most %u a cluster, %llu dropped, %.3f ms | occlusion: %u candidates, "
                    "%u occluders, %.0f tested, %.0f culled on average, %.3f ms (%s)\n",
                    "", s.LocalLights, s.ClusteredLights, s.LightClusterReferences, s.LightClusterMax, (unsigned long long)r.Overflow, r.ClusterMs,
                    s.OcclusionCandidates, s.OcclusionOccluders, r.TestedAverage, r.CulledAverage, r.OcclusionMs,
                    !c.Occlusion ? "off" : s.OcclusionGPUScenes ? "GPU test"
                                                                : "readback");
        if (c.Shadows)
            std::printf("%-17s   local shadows: %u lights ask, %u shadowed, %u left out, %u kept; %.1f views drawn on average, %u caster draws, %.3f ms\n", "",
                        s.LocalShadowCandidates, s.LocalShadowLights, s.LocalShadowSkipped, s.LocalShadowCached, r.LocalShadowViews, s.LocalShadowCasters,
                        r.LocalShadowMs);
        // The checks: no light lost to a full cluster (the 1 x 1 x 1 grid's limit is the case's point), and occlusion culling
        // hides part of a dense city.
        if (r.Overflow > 0 && c.Grid.x > 1)
        {
            std::printf("FAILED %s: %llu light references dropped\n", c.Name, (unsigned long long)r.Overflow);
            failures++;
        }
        if (c.Occlusion && r.Culled == 0)
        {
            std::printf("FAILED %s: occlusion culling culled nothing\n", c.Name);
            failures++;
        }
        results.push_back(r);
    }
    Renderer3D::SetOcclusionCulling(true);
    Renderer3D::SetGPUOcclusion(true);
    Renderer3D::SetGPULightClusters(true);
    LightClusterGrid::SetRendererDimensions(clustered.x, clustered.y, clustered.z);
    if (!json.empty())
    {
        std::ofstream out(json);
        out << "{\n  \"Renderer\": \"" << gl.Renderer << "\",\n  \"Build\": \"" << build << "\",\n  \"Size\": [" << w << ", " << h << "],\n  \"Frames\": " << frames
            << ",\n  \"Blocks\": " << blocks << ",\n  \"Cases\": [\n";
        for (size_t i = 0; i < results.size(); i++)
        {
            const LargeSceneResult& r = results[i];
            out << std::format("    {{ \"Name\": \"{}\", \"Entities\": {}, \"Lights\": {}, \"CpuMs\": {{ \"Average\": {:.3f}, \"P95\": {:.3f} }}, "
                               "\"FrameMs\": {{ \"Average\": {:.3f}, \"Median\": {:.3f}, \"P95\": {:.3f}, \"Max\": {:.3f} }}, \"DrawCalls\": {}, "
                               "\"MeshesDrawn\": {:.1f}, \"ClusterMs\": {:.3f}, \"ClusterReferences\": {}, \"ClusterMax\": {}, \"Dropped\": {}, "
                               "\"OcclusionMs\": {:.3f}, \"Tested\": {:.1f}, \"Culled\": {:.1f}, \"LocalShadowMs\": {:.3f}, \"LocalShadowViews\": {:.1f} }}{}\n",
                               r.Name, r.Entities, r.Lights, r.CpuAverage, r.CpuP95, r.FrameAverage, r.FrameMedian, r.FrameP95, r.FrameMax, r.Last.DrawCalls,
                               r.MeshesAverage, r.ClusterMs, r.Last.LightClusterReferences, r.Last.LightClusterMax, r.Overflow, r.OcclusionMs, r.TestedAverage,
                               r.CulledAverage, r.LocalShadowMs, r.LocalShadowViews, i + 1 < results.size() ? "," : "");
        }
        // The same numbers as Tests/bench_compare.py reads them (ms a frame; lower is better).
        out << "  ],\n  \"Results\": {\n";
        for (size_t i = 0; i < results.size(); i++)
        {
            const LargeSceneResult& r = results[i];
            out << std::format("    \"{0} frame\": {{ \"Ms\": {1:.3f}, \"PerFrame\": true }},\n    \"{0} frame p95\": {{ \"Ms\": {2:.3f}, \"PerFrame\": true }},\n"
                               "    \"{0} CPU\": {{ \"Ms\": {3:.3f}, \"PerFrame\": true }},\n    \"{0} clusters\": {{ \"Ms\": {4:.3f}, \"PerFrame\": true }},\n"
                               "    \"{0} occlusion\": {{ \"Ms\": {5:.3f}, \"PerFrame\": true }}{6}\n",
                               r.Name, r.FrameAverage, r.FrameP95, r.CpuAverage, r.ClusterMs, r.OcclusionMs, i + 1 < results.size() ? "," : "");
        }
        out << "  }\n}\n";
        std::printf("\nResults: %s\n", json.c_str());
    }
    target.reset();
    delete app;
    return results.empty() || failures ? 1 : 0;
}
