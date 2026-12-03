#pragma once

/// @file
/// @brief GPULightClusters: clustered lighting's assignment as a compute pass (GL 4.3) - every cluster lists the lights
/// whose sphere touches its box, the GPU writing the same records and indices the CPU build (LightClusterGrid::Assign)
/// writes into the clusters' buffer texture.

#include "Zamin/Renderer/LightClusters.h"

#include <cstdint>

namespace Zamin {

    /// The light cluster build on the GPU. The CPU still prepares the grid (LightClusterGrid::Prepare: the slices, each
    /// cluster's box, each light's view-space sphere and candidate clusters - linear in lights and clusters); the compute
    /// passes do the per-cluster work: count the lights touching each cluster (the same float test as the CPU, in light
    /// order, at most MaxLightsPerCluster), a prefix sum into each cluster's first index (the global limit cutting the
    /// last lists), then fill the indices - LightClusterGrid::AssignPerCluster on the GPU. Without GL 4.3 the CPU build
    /// (Assign) runs, as below GL 4.3 always did. Main thread, GL.
    class GPULightClusters
    {
    public:
        /// Whether this context runs it (GL 4.3 compute shaders; the programs are compiled on the first call).
        static bool IsSupported();
        /// The GPU build on or off (on by default; off: the CPU build - tests compare both).
        static void SetEnabled(bool enabled);
        static bool IsEnabled();
        /// Enabled and supported.
        static bool IsActive();

        /// Where the build reads and writes.
        struct Layout
        {
            uint32_t Clusters = 0;      ///< tiles x tiles x slices
            uint32_t TilesX = 1, TilesY = 1;
            uint32_t Lights = 0;
            uint32_t ClusterBase = 0;   ///< the clusters' buffer: the first cluster record (texels of 16 bytes)
            uint32_t IndexBase = 0;     ///< ... and the first index texel
            uint32_t MaxReferences = 0; ///< the most indices it stores in all
            uint32_t SliceBase = 0;     ///< the input's first slice header texel (LightClusterGrid::PackGPUSliceLists, after the statistics)
            uint32_t SliceListBase = 0; ///< ... and its first entry texel
        };
        /// The input buffer (16-byte texels): LightClusterGrid::PackGPUInput's, 2 texels of statistics, then
        /// PackGPUSliceLists' (from SliceBase).
        /// The first statistics texel of the input buffer (references, longest list, dropped, used clusters; then lights
        /// listed). Zero it with the upload.
        static uint64_t GetStatsTexel(const Layout& layout) { return uint64_t(layout.Clusters) * 2 + uint64_t(layout.Lights) * 2; }

        /// Runs the build: `input` holds PackGPUInput's texels (and two zeroed statistics texels), `clusters` the buffer
        /// the mesh shaders read (its lights already uploaded at the start; the records and the indices are written).
        /// The dispatches have barriers between them; the caller's render graph puts the one after the pass.
        static bool Build(const Layout& layout, uint32_t input, uint32_t clusters);

        /// The statistics of a build, read back asynchronously (a copy and a fence; never waited for): queue after
        /// Build, then Poll gets the latest that arrived (a frame or two late) - false while none has.
        static void QueueStatsReadback(const Layout& layout, uint32_t input);
        struct Stats
        {
            uint32_t References = 0, MaxPerCluster = 0, Overflow = 0, UsedClusters = 0, VisibleLights = 0;
            uint64_t Frame = 0;         ///< the build it is of (counted from 1)
        };
        static bool PollStats(Stats& out);
        /// Builds made since start.
        static uint64_t GetBuildCount();

        static void Shutdown();
    };

}
