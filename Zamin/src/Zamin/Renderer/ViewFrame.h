#pragma once

/// @file
/// @brief ViewFrame: one view's frame (the editor viewport, a scene view, the player's screen) as a render graph -
/// the scene's passes recorded while the scene draws, then temporal AA, post-processing and the view's overlays.

#include "Zamin/Core/Base.h"
#include "Zamin/Renderer/Framebuffer.h"
#include "Zamin/Renderer/PostProcess.h"
#include "Zamin/Renderer/RenderGraph.h"
#include "Zamin/Renderer/OcclusionCulling.h"
#include "Zamin/Renderer/TemporalAA.h"

#include <glm/glm.hpp>

#include <string>

namespace Zamin {

    /// While a view's frame is being recorded (ViewFrame::BeginRecording .. EndRecording), Renderer3D::EndScene and
    /// Scene::RenderScene add their passes to its graph instead of drawing at once. Main thread only.
    struct FrameRecording
    {
        RenderGraph* Graph = nullptr;
        RenderGraphResource SceneTarget;      ///< colour (0, linear HDR), entity IDs (1, when the view has them), depth
        RenderGraphResource Velocity;         ///< motion vectors of moved meshes (invalid without temporal AA)
        TemporalAAState* Temporal = nullptr;  ///< the view's camera and motion history (motion vectors; null: none)
        OcclusionHistory* Occlusion = nullptr; ///< the view's last depth pyramid (occlusion culling's first phase)
        bool Jitter = false;                  ///< temporal AA this frame: the projection is jittered
        glm::uvec2 RenderSize{ 0 }, OutputSize{ 0 };
        uint32_t Scenes = 0;                  ///< 3D scenes recorded (additive scenes, previews)
        bool CameraSet = false;               ///< a scene's main camera started the temporal frame
        bool VelocityWritten = false;         ///< a velocity pass cleared the motion vectors already

        /// The projection a scene draws with: unchanged without temporal AA (Jitter), jittered with it. The first main camera
        /// (`mainCamera`: not an overlay of another scene) starts the temporal frame (TemporalAAState::BeginFrame).
        glm::mat4 JitterCamera(const glm::mat4& view, const glm::mat4& projection, bool mainCamera);
        /// The recording in progress, or null (then everything draws at once, as without a graph).
        static FrameRecording* GetActive();
    };

    /// One view's frame as a render graph. A view keeps its ViewFrame (the graph, temporal AA's and auto exposure's
    /// history) and every frame:
    ///
    ///     frame.BeginRecording(desc);        // clears the scene target (a pass); scenes record from here on
    ///     scene->OnUpdateRuntime(ts);        // shadows, opaque, velocity, sky, grid, transparent, 2D and UI passes
    ///     frame.EndRecording();
    ///     frame.AddPostProcessing(post, settings, output); // temporal AA resolve, SSAO, bloom, exposure, tonemap, FXAA
    ///     frame.GetGraph().AddPass(...);     // the view's own passes: picking readback, debug drawing, gizmos
    ///     frame.Execute();
    class ViewFrame
    {
    public:
        explicit ViewFrame(std::string name);
        ~ViewFrame();
        ViewFrame(const ViewFrame&) = delete;
        ViewFrame& operator=(const ViewFrame&) = delete;

        struct Desc
        {
            Ref<Framebuffer> SceneTarget;       ///< render size: HDR colour (0), entity IDs (1, optional), depth
            glm::vec4 ClearColor{ 0.0f, 0.0f, 0.0f, 1.0f }; ///< linear
            bool ClearEntityIDs = false;        ///< attachment 1 to -1 (the editor's picking)
            bool TemporalAA = false;            ///< the scene asks for it (the quality level may turn it off)
            glm::uvec2 OutputSize{ 0 };         ///< the final picture's size (temporal AA writes it; 0: the scene target's)
        };
        /// Starts the frame: a new graph with the scene target imported and cleared first, the scene target bound
        /// (code that reads the viewport sees the view's), and the recording active.
        void BeginRecording(const Desc& desc);
        void EndRecording();
        bool IsRecording() const { return m_Recording; }

        RenderGraph& GetGraph() { return m_Graph; }
        RenderGraphResource GetSceneTarget() const { return m_SceneTarget; }
        /// Temporal AA runs this frame: asked for, allowed and a scene recorded its camera.
        bool IsTemporalAAActive() const;

        /// What post-processing needs besides the settings.
        struct PostDesc
        {
            glm::mat4 Projection{ 1.0f };       ///< the camera's projection (unjittered; SSAO)
            uint32_t OutputWidth = 0, OutputHeight = 0;
            float DeltaTime = 0.0f;
            int PixelZoom = 0;
            glm::ivec2 PixelOffset{ 0 }, OutputOrigin{ 0 };
        };
        /// Adds temporal AA's resolve (when active) and the post-processing passes writing `output`.
        void AddPostProcessing(const PostDesc& desc, const PostProcessSettings& settings, RenderGraphResource output);
        /// Runs the graph; the temporal frame ends (its history moves on) or, without one, starts over.
        bool Execute();

        PostProcessHistory& GetPostHistory() { return m_PostHistory; }
        TemporalAAState& GetTemporal() { return m_Temporal; }
        OcclusionHistory& GetOcclusion() { return m_Occlusion; }
        /// Both histories start over (a scene switch, a camera cut the view knows about).
        void ResetHistory();

    private:
        RenderGraph m_Graph;
        RenderGraphResource m_SceneTarget, m_Velocity;
        Ref<Framebuffer> m_SceneFramebuffer;
        FrameRecording m_Record;
        TemporalAAState m_Temporal;
        OcclusionHistory m_Occlusion;
        PostProcessHistory m_PostHistory;
        glm::uvec2 m_OutputSize{ 0 };
        bool m_Recording = false, m_TemporalRequested = false;
        bool m_Resolved = false, m_ResolvedLastFrame = false; // temporal AA's resolve ran this / the last frame
    };

}
