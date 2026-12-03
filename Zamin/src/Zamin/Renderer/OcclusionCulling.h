#pragma once

/// @file
/// @brief Occlusion culling for large scenes: HiZBuffer (a max-depth pyramid and the conservative box test, no GPU),
/// HiZBuilder (the depth pyramid's first level made on the GPU and read back), OcclusionDrawList (phase two as indirect
/// draws whose instance counts the GPU test writes), GPUOcclusion (that test and the pyramid on the GPU: no CPU wait) and
/// OcclusionHistory (a view's last pyramid, which sorts the next frame's meshes into the two phases).

#include "Zamin/Core/Base.h"
#include "Zamin/Math/Geometry.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace Zamin {

    class Framebuffer;
    class Shader;
    class VertexArray;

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
        /// The reduction alone (no readback, no wait): level 0 into `target`.
        static bool Reduce(uint32_t depthTexture, uint32_t pixelWidth, uint32_t pixelHeight, Framebuffer& target);
        static void Shutdown();
    };

    /// One indirect draw: the layout glDrawElementsIndirect reads (20 bytes).
    struct OcclusionDrawCommand
    {
        uint32_t Count = 0;         ///< indices
        uint32_t InstanceCount = 0; ///< what the test leaves visible (0: the draw draws nothing)
        uint32_t FirstIndex = 0;
        int32_t BaseVertex = 0;
        uint32_t BaseInstance = 0;  ///< instanced draws: the first slot of its instances in the packed instance buffer
        bool operator==(const OcclusionDrawCommand&) const = default;
    };
    static_assert(sizeof(OcclusionDrawCommand) == 20, "glDrawElementsIndirect's command layout");

    /// Phase two of occlusion culling as indirect draws, built on the CPU while a frame records: each draw and its
    /// instances - one box each; a plain draw has one instance, an instanced draw also its per-instance data (the
    /// renderer's instance record, InstanceFloats floats). The GPU test (GPUOcclusion::Test) writes each draw's instance
    /// count (the instances this frame's pyramid does not hide) and packs the visible instances' records in their order
    /// from BaseInstance on - so phase two draws without waiting for any result. Resolve is the same on the CPU: the
    /// oracle the tests compare the GPU with (and what a draw would get from HiZBuffer::Test one box at a time).
    class OcclusionDrawList
    {
    public:
        static constexpr uint32_t InstanceFloats = 26; ///< a mat4, a mat3 and the entity ID (Renderer3D's instance record)
        static constexpr uint32_t NoSlot = 0xffffffffu;

        void Clear();
        /// A new draw of `indexCount` indices (its index), plain or instanced; its instances follow.
        uint32_t AddDraw(uint32_t indexCount, bool instanced);
        /// An instance of the last draw: its box and (an instanced draw) its InstanceFloats floats.
        void AddInstance(const AABB& box, const float* data = nullptr);

        uint32_t GetDrawCount() const { return uint32_t(m_Commands.size()); }
        uint32_t GetRecordCount() const { return uint32_t(m_Boxes.size() / 2); }
        bool IsEmpty() const { return m_Commands.empty(); }
        /// The commands before the test (InstanceCount = all the draw's instances, as with nothing hidden).
        const std::vector<OcclusionDrawCommand>& GetCommands() const { return m_Commands; }
        /// Two texels a record: (min, the draw's index as float bits), (max, its instance slot as float bits or NoSlot).
        const std::vector<glm::vec4>& GetBoxes() const { return m_Boxes; }
        /// A texel a draw: the first record, the record count, 1 instanced / 0 plain, 0.
        const std::vector<glm::uvec4>& GetDraws() const { return m_Draws; }
        /// The instanced records' data, InstanceFloats a slot.
        const std::vector<float>& GetInstances() const { return m_Instances; }

        /// What the GPU test writes, worked out on the CPU: `commands` with their instance counts, `visible` (one per
        /// record: 1 drawn, 0 hidden) and - when given - `packed`, the instance buffer with each instanced draw's visible
        /// records moved to its first slots in order (the slots past them keep the input). Without a valid pyramid
        /// everything is visible.
        void Resolve(const HiZBuffer& pyramid, const glm::mat4& viewProjection, std::vector<OcclusionDrawCommand>& commands,
                     std::vector<uint8_t>& visible, std::vector<float>* packed = nullptr) const;

    private:
        std::vector<OcclusionDrawCommand> m_Commands;
        std::vector<glm::vec4> m_Boxes;
        std::vector<glm::uvec4> m_Draws;
        std::vector<float> m_Instances;
    };

    /// What the GPU path of occlusion culling needs: compute shaders (OpenGL 4.3, or GL_ARB_compute_shader with
    /// GL_ARB_shader_storage_buffer_object), indirect draws with a base instance (GL 4.2) and doubles in shaders (GL 4.0) -
    /// the test is the same arithmetic as HiZBuffer::Test. Without them the renderer keeps the readback path (HiZBuilder).
    class GPUOcclusion
    {
    public:
        /// Whether this context can run it (the programs are compiled on the first call; an error turns it off).
        static bool IsSupported();
        /// The pyramid's levels after level 0 as one float buffer: the bytes it takes for a view, and each level's
        /// (width, height, first float) - the same sizes as HiZBuffer's.
        static uint64_t GetPyramidBytes(uint32_t pixelWidth, uint32_t pixelHeight);
        /// Level 0 (an R32F texture HiZBuilder::Reduce wrote) copied into `levelsBuffer` and every further level made from
        /// the one below on the GPU (compute, no readback).
        static bool BuildPyramid(uint32_t level0Texture, uint32_t pixelWidth, uint32_t pixelHeight, uint32_t levelsBuffer);
        /// The buffers of one test (made by the caller, e.g. render graph buffers): the list's boxes, draws and instance
        /// data are uploaded, the commands template too, then the test writes `commands`' instance counts, `visible`
        /// (a uint per record) and packs the instances into `packedInstances` (a vertex buffer of at least
        /// GetInstances().size() floats). `counters` (16 bytes) receives the hidden records and draws. No memory barrier
        /// after the last dispatch: the caller issues it (the render graph, after the compute pass).
        struct TestBuffers
        {
            uint32_t Levels = 0, Boxes = 0, Draws = 0, Instances = 0, Commands = 0, Visible = 0, Packed = 0, Counters = 0;
        };
        static bool Test(const OcclusionDrawList& list, const glm::mat4& viewProjection, uint32_t pixelWidth, uint32_t pixelHeight,
                         const TestBuffers& buffers);
        /// One command of `commandBuffer` drawn (`vertexArray` bound; triangles, 32-bit indices).
        static void DrawIndirect(const Ref<VertexArray>& vertexArray, uint32_t commandBuffer, uint32_t command);
        /// Reads a buffer back (a wait: tests, the debug overlay and validation only).
        static bool ReadBuffer(uint32_t buffer, void* out, uint64_t bytes);
        /// A small buffer of the renderer's for the counters (zeroed by Test).
        static uint32_t GetCounterBuffer();
        static void Shutdown();
        static bool IsShutDown();
    };

    struct OcclusionReadback;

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
        /// The GPU path: the pyramid's level 0 and the test's counts come back asynchronously (a pixel buffer and a fence
        /// per frame, picked up a frame or a few later, never waited for); Previous is then that frame's pyramid.
        std::shared_ptr<OcclusionReadback> Readback;
        uint32_t LastCulled = 0, LastCulledDraws = 0, LastTested = 0, LastCandidates = 0; ///< the last completed readback's counts
        uint32_t LastLatency = 0; ///< how many frames late it arrived
        bool Arrived = false;     ///< set by PollReadback when a readback came in (the caller clears it)
        /// Starts the readback of this frame's level 0 (in `level0Framebuffer`, an R32F colour target) and the counters.
        void QueueReadback(uint32_t level0Framebuffer, uint32_t pixelWidth, uint32_t pixelHeight, const glm::mat4& viewProjection,
                           uint32_t candidates, uint32_t tested);
        /// Takes in what has arrived (non-blocking): Previous, ViewProjection, the counts, SkipFrames.
        void PollReadback();
        void Reset();
    };

}
