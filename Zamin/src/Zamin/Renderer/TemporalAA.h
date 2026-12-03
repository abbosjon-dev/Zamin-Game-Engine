#pragma once

/// @file
/// @brief Temporal anti-aliasing and upscaling: the jitter sequence, a view's history (camera, object transforms,
/// the resolved pictures) and the resolve pass of the render graph.

#include "Zamin/Core/Base.h"
#include "Zamin/Renderer/Framebuffer.h"
#include "Zamin/Renderer/RenderGraph.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace Zamin {

    /// Temporal anti-aliasing: every frame the projection moves by a sub-pixel offset (a Halton 2, 3 sequence), and
    /// the resolve pass blends the new picture with the last frames' result reprojected to where each pixel was -
    /// by the camera's motion (from the depth) and, for meshes that moved, by their motion vectors. The history is
    /// clamped to the colours around the pixel (variance clipping in YCoCg) and dropped where the reprojected point
    /// was hidden last frame (disocclusion: the stored view depth does not match), off screen or after a camera cut.
    /// With a render scale below 1 the resolve writes the output resolution (temporal upscaling): the samples of
    /// several frames fill in the missing pixels.
    class TemporalAA
    {
    public:
        /// Jitter phases for a render scale: 8 at full resolution, 8 / scale^2 below it (at most 32).
        static uint32_t GetJitterPhaseCount(float renderScale);
        /// The `index`-th offset of a cycle of `count`, in render pixels, within [-0.5, 0.5].
        static glm::vec2 GetJitter(uint32_t index, uint32_t count);
        /// `projection` moving the picture by `jitterPixels` (render pixels) on a target of `size`.
        static glm::mat4 JitterProjection(const glm::mat4& projection, const glm::vec2& jitterPixels, const glm::vec2& size);
        /// Feedback (the history's share) limits of PostProcessSettings::TemporalAAFeedback.
        static constexpr float MinFeedback = 0.75f, MaxFeedback = 0.98f;
        /// A camera that moves farther than this (world units) or turns more than CutAngle (degrees) in one frame cut.
        static constexpr float CutDistance = 20.0f, CutAngle = 60.0f;

        /// Motion vectors of the surfaces that do not write depth (docs/Rendering.md#motion-vectors-of-transparent-surfaces-particles-and-sprites):
        /// transparent meshes that moved, particles and moving sprites / circles write their own motion - and their view
        /// depth, for the resolve's disocclusion test - where they cover the pixel enough: their alpha (material x
        /// texture x colour) at least SurfaceMotionAlpha. Thinner parts keep the motion of what is behind them (it
        /// dominates the pixel's colour). On by default; off: only opaque meshes have vectors (as before).
        static void SetSurfaceMotionVectors(bool enabled);
        static bool AreSurfaceMotionVectorsEnabled();
        static constexpr float SurfaceMotionAlpha = 0.5f;

        static void Init();
        static void Shutdown();
    };

    /// Where every mesh of the last frame was (for its motion vectors): the transform (and the joints of a skinned
    /// mesh) by entity, mesh and its n-th draw of that pair. A frame records its draws, then EndFrame makes them the
    /// previous ones. Lists only: a steady frame allocates nothing.
    class MotionHistory
    {
    public:
        struct Entry
        {
            int EntityID = -1;
            const void* Mesh = nullptr;
            glm::mat4 Model{ 1.0f };
            uint32_t JointOffset = 0, JointCount = 0;
            uint32_t Order = 0; ///< recorded n-th this frame (keeps the draws of one entity and mesh in order)
            uint64_t Stamp = 0; ///< the recorder's own number (a particle system: its simulation step)
        };
        /// Records a draw of this frame (its ordinal: how many draws of the same entity and mesh were recorded before).
        void Record(int entityID, const void* mesh, const glm::mat4& model, const std::vector<glm::mat4>* joints, uint64_t stamp = 0);
        void EndFrame();
        void Clear();
        /// The previous frame's draw, or null.
        const Entry* FindPrevious(int entityID, const void* mesh, uint32_t ordinal) const;
        /// Whether the draw moved since the previous frame (false when it was not drawn then).
        bool HasMoved(int entityID, const void* mesh, uint32_t ordinal, const glm::mat4& model, const std::vector<glm::mat4>* joints) const;
        std::vector<glm::mat4> GetPreviousJoints(const Entry& entry) const;
        const glm::mat4* GetPreviousJointData(const Entry& entry) const;
        size_t GetPreviousCount() const { return m_Previous.size(); }

    private:
        std::vector<Entry> m_Current, m_Previous;
        std::vector<glm::mat4> m_CurrentJoints, m_PreviousJoints;
    };

    /// One view's temporal state (the editor viewport, the player's screen): the jitter phase, the camera of the last
    /// frame, the meshes' transforms and the two resolved pictures (this frame's and the last one's).
    class TemporalAAState
    {
    public:
        /// Starts a frame with the camera (unjittered projection) and the render / output sizes: true when the last
        /// frame's picture can be used (same sizes and projection, no camera cut, not reset).
        bool BeginFrame(const glm::mat4& view, const glm::mat4& projection, const glm::uvec2& renderSize, const glm::uvec2& outputSize);
        /// The frame was drawn: this frame's camera and transforms become the previous ones.
        void EndFrame();
        /// The next frame starts without history.
        void Reset();
        /// This frame has no usable history picture (the last frame did not resolve one); the camera stays known.
        void InvalidateHistory() { m_HistoryValid = false; }

        bool HasHistory() const { return m_HistoryValid; }
        uint32_t GetFrameIndex() const { return m_FrameIndex; }
        /// This frame's offset in render pixels and the projection moved by it.
        const glm::vec2& GetJitter() const { return m_Jitter; }
        const glm::mat4& GetJitteredProjection() const { return m_JitteredProjection; }
        const glm::mat4& GetView() const { return m_View; }
        const glm::mat4& GetProjection() const { return m_Projection; }
        const glm::mat4& GetPreviousView() const { return m_PreviousView; }
        const glm::mat4& GetPreviousViewProjection() const { return m_PreviousViewProjection; }
        const glm::uvec2& GetRenderSize() const { return m_RenderSize; }
        const glm::uvec2& GetOutputSize() const { return m_OutputSize; }
        MotionHistory& GetMotion() { return m_Motion; }

        /// The resolved pictures (RGBA16F colour + RGBA16F view depth), output size: this frame's and the last's.
        const Ref<Framebuffer>& GetHistoryTarget(bool current);

    private:
        glm::mat4 m_View{ 1.0f }, m_Projection{ 1.0f }, m_JitteredProjection{ 1.0f };
        glm::mat4 m_PreviousView{ 1.0f }, m_PreviousProjection{ 1.0f }, m_PreviousViewProjection{ 1.0f };
        glm::uvec2 m_RenderSize{ 0 }, m_OutputSize{ 0 }, m_PreviousRenderSize{ 0 }, m_PreviousOutputSize{ 0 };
        glm::vec2 m_Jitter{ 0.0f };
        uint32_t m_FrameIndex = 0;
        bool m_HasPrevious = false, m_HistoryValid = false, m_Began = false;
        MotionHistory m_Motion;
        Ref<Framebuffer> m_History[2];
        int m_Current = 0;
    };

    /// What the resolve pass reads (targets of the frame's graph) and how it blends.
    struct TemporalAAResolveInput
    {
        RenderGraphResource Color;      ///< the scene picture (linear HDR, render size, jittered): attachment 0
        RenderGraphResource Depth;      ///< the target holding the scene's depth attachment
        RenderGraphResource Velocity;   ///< motion vectors of moved meshes (invalid: the camera's motion only)
        float Feedback = 0.9f;          ///< the history's share of a pixel (MinFeedback .. MaxFeedback)
    };

    /// Adds the resolve pass: reads the inputs and the last frame's picture, writes this frame's (imported, output
    /// size). Returns that target (its attachment 0 is the anti-aliased linear HDR picture).
    RenderGraphResource AddTemporalAAResolve(RenderGraph& graph, TemporalAAState& state, const TemporalAAResolveInput& input);

}
