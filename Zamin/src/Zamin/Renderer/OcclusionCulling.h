#pragma once

/// @file
/// @brief Occlusion culling for large scenes: HiZBuffer (a max-depth pyramid and the conservative box test, no GPU),
/// HiZBuilder (the depth pyramid's first level made on the GPU and read back) and OcclusionHistory (a view's last
/// pyramid, which sorts the next frame's meshes into the two phases).

#include "Zamin/Core/Base.h"
#include "Zamin/Math/Geometry.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Zamin {

    class Framebuffer;
    class Shader;

    /// A hierarchical depth buffer: level 0 holds, for each block of Downsample x Downsample pixels, the farthest depth
    /// (window depth, 0 near .. 1 far) any of its pixels has; every next level the farthest of 2 x 2 texels of the one
    /// below (odd sizes: the last texel takes what is left). IsOccluded tells whether a box is certainly hidden behind
    /// what that depth buffer holds. No GPU needed.
    class HiZBuffer
    {
    public:
        static constexpr uint32_t Downsample = 4;
        /// How much nearer than the farthest stored depth a box's nearest point must be to count as hidden: more than
        /// the depth buffer's 24-bit step and the GPU's rounding of the vertices.
        static constexpr float DepthEpsilon = 2e-6f;

        /// Level 0 as the GPU made it (HiZBuilder): GetLevelWidth(0) x GetLevelHeight(0) texels for a view of
        /// `pixelWidth` x `pixelHeight` pixels, rows from the bottom. The other levels are made here.
        void Build(uint32_t pixelWidth, uint32_t pixelHeight, std::span<const float> level0);
        /// The same from a whole depth buffer (pixelWidth x pixelHeight window depths, rows from the bottom).
        void BuildFromDepth(uint32_t pixelWidth, uint32_t pixelHeight, std::span<const float> depth);
        void Clear();
        bool IsValid() const { return !m_Sizes.empty(); }

        /// True only when every pixel the box can cover already holds something nearer than the box's nearest point:
        /// the box (and whatever is inside it) cannot be seen. A box crossing the near plane or behind the camera, or
        /// outside the picture, is never occluded. `viewProjection` must be the camera the depth was drawn with.
        bool IsOccluded(const AABB& box, const glm::mat4& viewProjection) const { return Test(box, viewProjection) == Result::Occluded; }
        enum class Result : uint8_t
        {
            Unknown,  ///< the box crosses the near plane, is behind the camera or off the picture (no pyramid, an invalid box)
            Visible,  ///< some pixel it can cover holds something farther
            Occluded, ///< every pixel it can cover holds something nearer
        };
        Result Test(const AABB& box, const glm::mat4& viewProjection) const;

        uint32_t GetPixelWidth() const { return m_PixelWidth; }
        uint32_t GetPixelHeight() const { return m_PixelHeight; }
        uint32_t GetLevelCount() const { return uint32_t(m_Sizes.size()); }
        uint32_t GetLevelWidth(uint32_t level) const;
        uint32_t GetLevelHeight(uint32_t level) const;
        float GetTexel(uint32_t level, uint32_t x, uint32_t y) const;
        /// Level 0's texel count for a view (what the GPU writes and Build expects).
        static glm::uvec2 GetBaseSize(uint32_t pixelWidth, uint32_t pixelHeight);

    private:
        void BuildLevels();
        uint32_t m_PixelWidth = 0, m_PixelHeight = 0;
        std::vector<std::vector<float>> m_Levels; // (more than m_Sizes when an earlier build had more levels)
        std::vector<glm::uvec2> m_Sizes;          // the levels in use
    };

    /// Makes a HiZBuffer's level 0 from a depth texture on the GPU (a max-reduction pass into an R32F target of
    /// HiZBuffer::GetBaseSize) and reads it back - a wait for the GPU: the passes before it must have finished. GL,
    /// main thread.
    class HiZBuilder
    {
    public:
        /// `target`: the R32F framebuffer (at least the base size) the reduction writes. False when the shader is
        /// missing or the sizes do not fit. Binds `target`; the caller binds its own target again.
        static bool Build(uint32_t depthTexture, uint32_t pixelWidth, uint32_t pixelHeight, Framebuffer& target, HiZBuffer& out);
        static void Shutdown();
    };

    /// One view's occlusion state between frames: the depth pyramid of its last frame (after the first phase) and the
    /// camera it was drawn with. The next frame draws first the meshes that pyramid does not hide (the occluders),
    /// builds a new pyramid from them and tests the rest against it (Renderer3D's two-phase occlusion culling).
    struct OcclusionHistory
    {
        HiZBuffer Previous;
        glm::mat4 ViewProjection{ 1.0f };
        uint64_t Frame = 0;          ///< frames that built a pyramid
        /// When a frame's test hid little (less than Renderer3D::MinOcclusionCulledShare of the candidates), the next
        /// frames skip the two phases (one opaque pass, no readback) - this many still; then it tries again.
        uint32_t SkipFrames = 0;
        void Reset()
        {
            Previous.Clear();
            Frame = 0;
            SkipFrames = 0;
        }
    };

}
