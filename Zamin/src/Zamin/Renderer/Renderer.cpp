#include "Zamin/Renderer/Renderer.h"
#include "Zamin/Renderer/GPULightClusters.h"
#include "Zamin/Renderer/SurfaceMotion.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Renderer/ShaderCache.h"
#include "Zamin/Renderer/DisplayPass.h"
#include "Zamin/Renderer/Quality.h"
#include "Zamin/Debug/DebugDraw.h"
#include "Zamin/Renderer/Renderer2D.h"
#include "Zamin/Renderer/Renderer3D.h"
#include "Zamin/Renderer/ParticleRenderer.h"
#include "Zamin/Renderer/Font.h"
#include "Zamin/Renderer/Mesh.h"
#include "Zamin/Renderer/Model.h"
#include "Zamin/Renderer/MaterialAsset.h"
#include "Zamin/Renderer/Environment.h"
#include "Zamin/Renderer/Texture.h"
#include "Zamin/Renderer/RenderGraph.h"
#include "Zamin/Renderer/TemporalAA.h"
#include "Zamin/Renderer/PostProcess.h"
#include "Zamin/Renderer/SelectionOutline.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace Zamin {

    void Renderer::Init()
    {
        {
            ZM_PROFILE_SCOPE("RenderCommand::Init");
            RenderCommand::Init();
        }
        {
            ZM_PROFILE_SCOPE("Renderer2D::Init");
            Renderer2D::Init();
        }
        {
            ZM_PROFILE_SCOPE("Renderer3D::Init");
            Renderer3D::Init();
        }
        {
            ZM_PROFILE_SCOPE("ParticleRenderer::Init");
            ParticleRenderer::Init();
        }
        {
            ZM_PROFILE_SCOPE("PostProcessor::Init");
            PostProcessor::Init();
            TemporalAA::Init();
        }
        const ShaderCache::Stats& shaders = ShaderCache::GetStats();
        ZM_CORE_INFO("Shaders: {} from cache ({:.1f} ms), {} compiled ({:.1f} ms){}", shaders.Hits, shaders.LoadMilliseconds,
                     shaders.Misses, shaders.CompileMilliseconds,
                     ShaderCache::IsAvailable()            ? std::string()
                     : ShaderCache::GetDirectory().empty() ? std::string(" - binary cache off")
                                                           : std::string(" - the driver does not support program binaries"));
    }

    void Renderer::Shutdown()
    {
        Font::ClearCache();
        Model::ClearCache();
        MaterialLibrary::Clear();
        EnvironmentMap::ClearCache();
        MeshLibrary::Clear();
        TextureLibrary::Clear();
        DebugDraw::Shutdown();
        SelectionOutline::Shutdown();
        PostProcessor::Shutdown();
        TemporalAA::Shutdown();
        RenderGraphDebug::Shutdown();
        DisplayPass::Shutdown();
        ParticleRenderer::Shutdown();
        Renderer3D::Shutdown();
        GPULightClusters::Shutdown();
        SurfaceMotion::Shutdown();
        Renderer2D::Shutdown();
        RenderCommand::Shutdown();
    }

    void Renderer::OnWindowResize(uint32_t width, uint32_t height)
    {
        RenderCommand::SetViewport(0, 0, width, height);
    }

    glm::uvec2 Renderer::GetRenderResolution(uint32_t width, uint32_t height, float renderScale)
    {
        if (width == 0 || height == 0)
            return { width, height };
        // The scene's render scale x the quality level's.
        renderScale = Quality::GetActive().ApplyRenderScale(renderScale);
        float scale = std::isfinite(renderScale) ? std::clamp(renderScale, MinRenderScale, MaxRenderScale) : 1.0f;
        scale = std::min({ scale, (float)MaxRenderSize / (float)width, (float)MaxRenderSize / (float)height });
        auto side = [&](uint32_t size) {
            return (uint32_t)std::clamp(std::lround((double)size * scale), 1l, (long)MaxRenderSize);
        };
        return { side(width), side(height) };
    }

    std::string RenderStatistics::FormatCount(uint64_t value)
    {
        if (value < 1000)
            return std::to_string(value);
        static const char* suffixes[] = { "K", "M", "B", "T" };
        double v = (double)value;
        int unit = -1;
        while (v >= 999.5 && unit < 3)
        {
            v /= 1000.0;
            unit++;
        }
        // Three significant digits: 1.24M, 12.3K, 456K.
        std::string text = v < 9.995 ? std::format("{:.2f}", v) : v < 99.95 ? std::format("{:.1f}", v) : std::format("{:.0f}", v);
        return text + suffixes[unit];
    }

    std::string RenderStatistics::Format() const
    {
        return std::format("draw calls {}, triangles {} | mesh: {} drawn, {} culled, {} instanced ({} calls), {} transparent | "
                           "shadow: {} drawn, {} culled ({} out of view), {} instanced ({} calls) | 2D: {} drawn, {} culled | tile chunks: "
                           "{} drawn, {} culled | quads {}, circles {}, lines {} | particles {} ({} instanced, {} calls) | "
                           "2D batch splits: texture {}, kind {}, state {}; reordered {} | uniform buffer {} ({} bytes)",
                           DrawCalls, TriangleCount, MeshCount, CulledMeshCount, InstancedMeshCount, InstancedDrawCount, TransparentCount,
                           ShadowCasterCount, CulledShadowCasterCount, CulledShadowByViewCount, InstancedShadowCasterCount, InstancedShadowDrawCount, SpriteCount,
                           CulledSpriteCount, TileChunkCount, CulledTileChunkCount, QuadCount, CircleCount, LineCount, ParticleCount,
                           InstancedParticleCount, InstancedParticleDrawCount, Flush2DTextures, Flush2DKind, Flush2DState, Reordered2DCount,
                           UniformBufferUploads, UniformBufferBytes) +
               (FoliageBatches ? std::format(" | foliage: {} batches ({} GPU), {} instances, near {}, far {}, shadow {}, HLOD {} instances in {} cells ({} fading), "
                                             "cull {:.2f} ms CPU / {:.2f} ms GPU",
                                             FoliageBatches, FoliageGPUBatches, FoliageInstances, FoliageNear, FoliageFar, FoliageShadowInstances,
                                             FoliageHLODInstances, FoliageHLODCells, FoliageHLODFadingCells, FoliageCullCPUMilliseconds,
                                             FoliageCullGPUMilliseconds)
                               : std::string()) +
               (WorldHLODProxies ? std::format(" | world HLOD: {} proxies, {} triangles, {} calls", WorldHLODProxies, WorldHLODTriangles, WorldHLODDraws) : std::string()) +
               (LocalLights ? std::format(" | lights: {} local, {} clustered, {} references (max {} per cluster, {} dropped), {:.2f} ms", LocalLights,
                                          ClusteredLights, LightClusterReferences, LightClusterMax, LightClusterOverflow, LightClusterMilliseconds)
                            : std::string()) +
               (OcclusionCandidates ? std::format(" | occlusion: {} candidates, {} occluders, {} tested, {} culled, {} proxies culled, {:.2f} ms{}",
                                                  OcclusionCandidates, OcclusionOccluders, OcclusionTested, OcclusionCulled, OcclusionCulledProxies,
                                                  OcclusionMilliseconds,
                                                  OcclusionGPUScenes ? std::format(" (GPU: {} indirect draws, counts {} frames late)", OcclusionIndirectDraws, OcclusionLatency)
                                                                     : std::string(" (readback)"))
                                    : std::string()) +
               (LocalShadowCandidates ? std::format(" | local shadows: {} of {} lights ({} without, {} kept), {} views, {} casters, {:.2f} ms",
                                                    LocalShadowLights, LocalShadowCandidates, LocalShadowSkipped, LocalShadowCached, LocalShadowViews,
                                                    LocalShadowCasters, LocalShadowMilliseconds)
                                      : std::string());
    }

    std::filesystem::path Renderer::GetResourcesDirectory()
    {
        static std::filesystem::path dir = [] {
            std::filesystem::path candidates[] = {
                FileSystem::GetExecutableDirectory() / "Resources",
                FileSystem::GetExecutableDirectory().parent_path() / "Resources",
                std::filesystem::current_path() / "Resources",
            };
            for (auto& c : candidates)
                if (std::filesystem::exists(c))
                    return c;
            ZM_CORE_WARN("'Resources' folder not found");
            return candidates[0];
        }();
        return dir;
    }

}
