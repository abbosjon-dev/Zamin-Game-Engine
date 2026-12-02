#pragma once

/// @file
/// @brief LightClusterGrid: clustered forward lighting's CPU side - the camera's view volume cut into tiles x depth
/// slices, every point / spot light listed in the clusters its range touches (conservatively), packed for the mesh
/// shader's buffer texture.

#include "Zamin/Math/Geometry.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace Zamin {

    /// A local light as the cluster grid sees it: the sphere it can light (world space). A spot light gives its
    /// position and range (the cone lies inside that sphere).
    struct ClusterLight
    {
        glm::vec3 Position{ 0.0f };
        float Range = 1.0f;
    };

    /// What one build of the grid did (the scene statistics, the benchmark).
    struct LightClusterStats
    {
        uint32_t Lights = 0;           ///< lights given
        uint32_t VisibleLights = 0;    ///< of them in at least one cluster (their sphere touches the view volume)
        uint32_t Clusters = 0;         ///< tiles x tiles x slices
        uint32_t UsedClusters = 0;     ///< clusters with at least one light
        uint32_t References = 0;       ///< light indices stored (the sum of every cluster's list)
        uint32_t MaxPerCluster = 0;    ///< the longest list
        uint32_t Overflow = 0;         ///< references dropped: a cluster past MaxLightsPerCluster, or past MaxReferences in all
        double CPUMilliseconds = 0.0;  ///< the time Build took
    };

    /// Clustered forward lighting: the view volume is cut into TilesX x TilesY screen tiles and Slices depth slices
    /// (logarithmic for a perspective camera, even for an orthographic one) between the near plane and the farthest
    /// depth a light reaches. Build lists, for each cluster, every light whose sphere touches the cluster's box
    /// (conservative: a light that can reach a point of the cluster is always in its list; the list is in ascending
    /// light order, so the shader adds the lights in the same order as a plain loop over all of them would).
    ///
    /// The mesh shader finds a fragment's cluster from gl_FragCoord (the tile) and its view depth (the slice) with the
    /// same formulas as GetTile / GetSlice. No GPU needed.
    class LightClusterGrid
    {
    public:
        static constexpr uint32_t DefaultTilesX = 16, DefaultTilesY = 9, DefaultSlices = 24;
        /// The longest list one cluster keeps (the rest are dropped and counted in LightClusterStats::Overflow).
        static constexpr uint32_t MaxLightsPerCluster = 256;
        /// The most light indices a build stores in all.
        static constexpr uint32_t MaxReferences = 1u << 20;
        /// With this many lights or fewer the renderer uses one cluster (a 1 x 1 x 1 grid: every light that touches the
        /// view, the plain loop) - no grid to build or upload and no cluster lookup per pixel.
        static constexpr uint32_t SingleClusterLights = 16;

        /// The grid's shape (clamped to 1 .. 64 tiles per side, 1 .. 64 slices).
        void SetDimensions(uint32_t tilesX, uint32_t tilesY, uint32_t slices);
        /// The shape the renderer's grids take (DefaultTilesX x DefaultTilesY x DefaultSlices unless changed; a 1 x 1 x 1
        /// grid lists every light that touches the view in one cluster - the plain loop the render tests compare with).
        static void SetRendererDimensions(uint32_t tilesX, uint32_t tilesY, uint32_t slices);
        static glm::uvec3 GetRendererDimensions();
        uint32_t GetTilesX() const { return m_TilesX; }
        uint32_t GetTilesY() const { return m_TilesY; }
        uint32_t GetSlices() const { return m_Slices; }
        uint32_t GetClusterCount() const { return m_TilesX * m_TilesY * m_Slices; }
        /// The most light indices a build stores (at most MaxReferences; the renderer lowers it to what its buffer
        /// texture can hold).
        void SetMaxReferences(uint32_t count) { m_MaxReferences = std::min(count, MaxReferences); }

        /// Lists the lights of every cluster for a camera (`projection` perspective or orthographic, OpenGL clip space,
        /// jitter allowed). Lights whose sphere misses the view volume are in no list.
        void Build(const glm::mat4& view, const glm::mat4& projection, std::span<const ClusterLight> lights);

        /// The slice a view depth (distance along the view direction) falls into, as the shader computes it:
        /// floor(log(depth) * scale + bias) (perspective) or floor(depth * scale + bias), clamped to the slices.
        int GetSlice(float viewDepth) const;
        /// The tile of a point at `ndc` (-1 .. 1 on both axes), as the shader computes it from gl_FragCoord.
        glm::ivec2 GetTile(const glm::vec2& ndc) const;
        uint32_t GetClusterIndex(uint32_t tileX, uint32_t tileY, uint32_t slice) const { return (slice * m_TilesY + tileY) * m_TilesX + tileX; }
        uint32_t GetClusterIndex(const glm::vec2& ndc, float viewDepth) const;
        /// The lights listed in one cluster (indices into Build's `lights`, ascending).
        std::span<const uint32_t> GetLights(uint32_t cluster) const;
        /// A cluster's box in view space (what the lights' spheres are tested against).
        const AABB& GetClusterBounds(uint32_t cluster) const { return m_Bounds[cluster]; }

        /// The shader's slice formula: x scale, y bias, z 1 for logarithmic (perspective) / 0 for even (orthographic).
        glm::vec3 GetSliceParameters() const { return { m_SliceScale, m_SliceBias, m_Logarithmic ? 1.0f : 0.0f }; }
        /// The view depths the slices cover (the near plane .. the farthest light, at most the far plane).
        float GetNearDepth() const { return m_Near; }
        float GetFarDepth() const { return m_Far; }

        /// Each cluster's first index and count in GetIndices.
        const std::vector<uint32_t>& GetOffsets() const { return m_Offsets; }
        const std::vector<uint32_t>& GetCounts() const { return m_Counts; }
        const std::vector<uint32_t>& GetIndices() const { return m_Indices; }
        const LightClusterStats& GetStats() const { return m_Stats; }

    private:
        uint32_t m_TilesX = DefaultTilesX, m_TilesY = DefaultTilesY, m_Slices = DefaultSlices;
        float m_SliceScale = 1.0f, m_SliceBias = 0.0f, m_Near = 0.1f, m_Far = 100.0f;
        bool m_Logarithmic = true;
        uint32_t m_MaxReferences = MaxReferences;
        std::vector<AABB> m_Bounds;
        std::vector<uint32_t> m_Offsets, m_Counts, m_Indices;
        std::vector<uint64_t> m_Pairs; // (cluster << 32 | light), kept between builds
        LightClusterStats m_Stats;
    };

}
