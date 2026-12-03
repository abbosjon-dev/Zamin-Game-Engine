#pragma once

/// @file
/// @brief Renderer: start-up / shutdown of every renderer, the render scale and the frame statistics.

#include "Zamin/Renderer/RenderCommand.h"

#include <filesystem>
#include <string>

namespace Zamin {

    /// What the renderers drew since the last Renderer::ResetStats (the editor's statistics, the
    /// player's `ZAMIN_PLAYER_STATS` log).
    struct RenderStatistics
    {
        uint32_t DrawCalls = 0;
        uint32_t QuadCount = 0;
        uint32_t CircleCount = 0;
        uint32_t LineCount = 0;
        uint32_t MeshCount = 0;
        uint32_t TriangleCount = 0;
        uint32_t TransparentCount = 0; ///< meshes drawn in the sorted transparent pass (also in MeshCount)
        uint32_t CulledMeshCount = 0;  ///< meshes skipped: outside the camera's view (frustum culling)
        uint32_t InstancedMeshCount = 0;  ///< meshes drawn as instances (also in MeshCount)
        uint32_t InstancedDrawCount = 0;  ///< the instanced draw calls they took (also in DrawCalls)
        uint32_t ShadowCasterCount = 0;   ///< shadow caster draws into the cascades (summed over the cascades)
        uint32_t CulledShadowCasterCount = 0; ///< shadow caster draws skipped: outside a cascade's volume, or (below) shadowing nothing seen
        uint32_t CulledShadowByViewCount = 0; ///< of those: inside the cascade, but their shadow cannot reach what the camera sees in it
        uint32_t CascadeShadowCasters[4]{};    ///< ShadowCasterCount per cascade
        uint32_t CascadeCulledShadowCasters[4]{}; ///< CulledShadowCasterCount per cascade
        uint32_t InstancedShadowCasterCount = 0; ///< shadow caster draws done as instances (also in ShadowCasterCount)
        uint32_t InstancedShadowDrawCount = 0;   ///< the instanced draw calls they took (also in DrawCalls)
        uint32_t SpriteCount = 0;         ///< 2D objects drawn: sprites, circles, texts, particle systems
        uint32_t CulledSpriteCount = 0;   ///< 2D objects skipped: outside the camera's view
        uint32_t TileChunkCount = 0;      ///< tilemap chunks drawn (blocks of TilemapChunkSize x TilemapChunkSize tiles)
        uint32_t CulledTileChunkCount = 0; ///< tilemap chunks skipped: outside the camera's view
        uint32_t ParticleCount = 0;       ///< particles drawn (every system)
        uint32_t InstancedParticleCount = 0;     ///< of them drawn as GPU instances (ParticleRenderer)
        uint32_t InstancedParticleDrawCount = 0; ///< the instanced draw calls they took (also in DrawCalls)
        /// Renderer2D batches drawn before the scene's end, by why (each is one more draw call):
        uint32_t Flush2DTextures = 0;   ///< a 17th texture (16 slots, one is white)
        uint32_t Flush2DKind = 0;       ///< sprites / text / circles took turns (another shader or text atlas)
        uint32_t Flush2DState = 0;      ///< blend mode, clip rectangle, 2D lights or output changed
        uint32_t Reordered2DCount = 0;  ///< 2D draws BatchOrder moved next to their batch (they overlap nothing they passed)
        uint32_t UniformBufferUploads = 0; ///< per-frame uniform blocks uploaded (Renderer3D's ZaminFrame: one per 3D scene)
        uint32_t UniformBufferBytes = 0;   ///< the bytes they took
        /// Packed foliage (FoliageBatch; the GPU path's counts are its last completed asynchronous readback):
        uint32_t FoliageBatches = 0, FoliageGPUBatches = 0; ///< batches culled / of them on the GPU (compute)
        uint32_t FoliageInstances = 0;        ///< their instances in all
        uint32_t FoliageNear = 0, FoliageFar = 0; ///< drawn per LOD (camera set)
        uint32_t FoliageShadowInstances = 0;  ///< in the shadow set (culled by the cascades' volumes; drawn into each cascade)
        uint32_t FoliageHLODInstances = 0;    ///< replaced by their HLOD cell's proxy
        uint32_t FoliageHLODCells = 0, FoliageHLODFadingCells = 0; ///< proxy cells drawn / of them in the crossfade
        float FoliageCullCPUMilliseconds = 0; ///< CPU time of the culling passes (the CPU path's loop, or issuing the GPU pass)
        float FoliageCullGPUMilliseconds = 0; ///< GPU time of the compute passes (timestamp queries, a few frames late)
        /// A streamed world's HLOD proxies (WorldHLODBatch): proxies drawn, their triangles, multi-draw calls.
        uint32_t WorldHLODProxies = 0, WorldHLODTriangles = 0, WorldHLODDraws = 0;
        /// Clustered lights (LightClusterGrid; summed over the 3D scenes drawn):
        uint32_t LocalLights = 0;             ///< point + spot lights given to the renderer
        uint32_t ClusteredLights = 0;         ///< of them in at least one cluster (their range touches the view)
        uint32_t LightClusterReferences = 0;  ///< light indices in the clusters' lists
        uint32_t LightClusterMax = 0;         ///< the longest list of one cluster
        uint32_t LightClusterOverflow = 0;    ///< references dropped (a cluster past its limit; then some light is missing)
        float LightClusterMilliseconds = 0;   ///< CPU time of the cluster builds (the GPU build: preparing its input)
        uint32_t LightClusterGPUBuilds = 0;   ///< scenes whose lists a compute pass built (their numbers above: the last GPU build read back)
        uint32_t LightClusterValidated = 0;   ///< clusters of GPU builds compared with the CPU build (Renderer3D::SetLightClusterValidation)
        uint32_t LightClusterMismatches = 0;  ///< of them with another list than the CPU's
        uint32_t LightClusterValidatedReferences = 0; ///< the CPU build's references in those comparisons
        uint32_t TransparentMotionMeshes = 0; ///< temporal AA: transparent meshes that wrote motion vectors (they moved)
        uint32_t SurfaceMotionQuads = 0;      ///< temporal AA: sprite, circle and particle quads that wrote motion vectors
        /// Occlusion culling (Renderer3D's two phases; meshes, HLOD proxies and foliage HLOD cells):
        uint32_t OcclusionCandidates = 0;     ///< meshes inside the frustum when the two phases ran
        uint32_t OcclusionOccluders = 0;      ///< of them drawn first, untested (visible in the last frame's pyramid)
        uint32_t OcclusionTested = 0;         ///< of them tested against this frame's pyramid
        uint32_t OcclusionCulled = 0;         ///< of those hidden: not drawn
        uint32_t OcclusionCulledProxies = 0;  ///< HLOD proxies and foliage HLOD cells hidden
        float OcclusionMilliseconds = 0;      ///< CPU time of the pyramid and the tests (the readback path: the GPU wait included)
        uint32_t OcclusionGPUScenes = 0;      ///< scenes tested on the GPU (the others read the pyramid back)
        uint32_t OcclusionIndirectDraws = 0;  ///< phase two's indirect draws (GPU test); their instances are OcclusionTested
        uint32_t OcclusionLatency = 0;        ///< GPU test: how many frames late OcclusionCulled is (its asynchronous readback)
        uint32_t OcclusionValidated = 0, OcclusionMismatches = 0; ///< Renderer3D::SetOcclusionValidation: records compared / differing
        /// Point and spot light shadows (LocalShadowPlanner):
        uint32_t LocalShadowCandidates = 0;   ///< lights whose CastShadows is on
        uint32_t LocalShadowLights = 0;       ///< of them with a shadow this frame (within the budget, in the atlas)
        uint32_t LocalShadowSkipped = 0;      ///< visible ones left without: past the budget or no room in the atlas
        uint32_t LocalShadowCached = 0;       ///< shadowed lights whose tiles were kept (static, unchanged)
        uint32_t LocalShadowViews = 0;        ///< views drawn into the atlas this frame (a spot light 1, a point light 6)
        uint32_t LocalShadowCasters = 0;      ///< caster draws into those views
        float LocalShadowMilliseconds = 0;    ///< CPU time of the views' culling and draws

        /// One line for logs (ZAMIN_EDITOR_STATS / ZAMIN_PLAYER_STATS): what was drawn, culled
        /// and instanced.
        std::string Format() const;
        /// A count short enough for an overlay: 950, 12.3K, 1.24M, 2.1B.
        static std::string FormatCount(uint64_t value);
    };

    /// The renderer as a whole. The renderers themselves are Renderer2D (sprites, text, UI), Renderer3D
    /// (meshes), ParticleRenderer and PostProcessor; they talk to the GPU only through RenderCommand /
    /// RendererAPI and the resource interfaces (Shader, Texture2D, Framebuffer, VertexArray ...),
    /// whose OpenGL implementation is in Platform/OpenGL.
    class Renderer
    {
    public:
        /// RenderCommand, Renderer2D, Renderer3D, ParticleRenderer and PostProcessor (Application calls it
        /// once the window and its context exist).
        static void Init();
        /// Frees the caches (fonts, models, materials, environment maps, meshes, textures) and every
        /// renderer, in reverse order.
        static void Shutdown();
        /// The default framebuffer's viewport follows the window (Application calls it on a resize).
        static void OnWindowResize(uint32_t width, uint32_t height);

        static RendererAPI::API GetAPI() { return RendererAPI::GetAPI(); }  ///< the graphics API in use (OpenGL)

        /// Render scale (SceneSettings::RenderScale): the 3D scene picture is drawn at this many
        /// times the view's size, then scaled to it with linear filtering (below 1: faster and
        /// softer, above 1: supersampled).
        static constexpr float MinRenderScale = 0.5f;
        static constexpr float MaxRenderScale = 2.0f;
        static constexpr uint32_t MaxRenderSize = 8192; ///< the largest framebuffer side
        /// The size a width x height view is drawn at with `renderScale` (clamped to the range
        /// above): each side rounded, at least 1 pixel; the scale is lowered as needed so that
        /// neither side exceeds MaxRenderSize (the aspect ratio is kept).
        static glm::uvec2 GetRenderResolution(uint32_t width, uint32_t height, float renderScale);

        static RenderStatistics& GetStats() { return s_Stats; }  ///< counted since ResetStats
        static void ResetStats() { s_Stats = {}; }                ///< the editor / player call it every frame

        /// Directory containing engine resources (fonts, icons ...).
        static std::filesystem::path GetResourcesDirectory();

    private:
        static inline RenderStatistics s_Stats;
    };

}
