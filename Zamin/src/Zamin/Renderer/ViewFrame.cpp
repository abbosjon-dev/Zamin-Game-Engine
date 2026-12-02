#include "Zamin/Renderer/ViewFrame.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Renderer/Quality.h"
#include "Zamin/Renderer/RenderCommand.h"

namespace Zamin {

    namespace {
        FrameRecording* s_Active = nullptr;
    }

    FrameRecording* FrameRecording::GetActive() { return s_Active; }

    glm::mat4 FrameRecording::JitterCamera(const glm::mat4& view, const glm::mat4& projection, bool mainCamera)
    {
        if (!Temporal)
            return projection;
        if (!CameraSet && mainCamera)
        {
            Temporal->BeginFrame(view, projection, RenderSize, OutputSize);
            CameraSet = true;
        }
        return CameraSet && Jitter ? TemporalAA::JitterProjection(projection, Temporal->GetJitter(), glm::vec2(RenderSize)) : projection;
    }

    ViewFrame::ViewFrame(std::string name) : m_Graph(std::move(name)) {}

    ViewFrame::~ViewFrame()
    {
        if (s_Active == &m_Record)
            s_Active = nullptr;
    }

    void ViewFrame::BeginRecording(const Desc& desc)
    {
        if (s_Active && s_Active != &m_Record)
            ZM_CORE_WARN("Render graph '{}': another view's frame is still recording", m_Graph.GetName());
        m_Graph.Reset();
        m_SceneFramebuffer = desc.SceneTarget;
        m_SceneTarget = m_Graph.Import("Scene", desc.SceneTarget);
        const glm::uvec2 renderSize = desc.SceneTarget ? glm::uvec2(desc.SceneTarget->GetSpecification().Width, desc.SceneTarget->GetSpecification().Height)
                                                       : glm::uvec2(0);
        m_OutputSize = desc.OutputSize.x && desc.OutputSize.y ? desc.OutputSize : renderSize;
        m_TemporalRequested = desc.TemporalAA && Quality::GetActive().TemporalAA && renderSize.x > 0 && renderSize.y > 0;
        // The motion vectors are always declared: only temporal AA's resolve (or the target viewer) reads them, so
        // without it the graph culls their passes and never makes the target.
        m_Velocity = renderSize.x > 0 && renderSize.y > 0
                         ? m_Graph.CreateTarget("Velocity", RenderGraphTargetDesc::ColorDepth(renderSize.x, renderSize.y, FramebufferTextureFormat::RGBA16F))
                         : RenderGraphResource{};
        m_Resolved = false;
        m_Record = {};
        m_Record.Graph = &m_Graph;
        m_Record.SceneTarget = m_SceneTarget;
        m_Record.Velocity = m_Velocity;
        m_Record.Temporal = m_Velocity.IsValid() ? &m_Temporal : nullptr;
        m_Record.Occlusion = &m_Occlusion;
        m_Record.Jitter = m_TemporalRequested;
        m_Record.RenderSize = renderSize;
        m_Record.OutputSize = m_OutputSize;

        struct ClearData
        {
            RenderGraphResource Target;
            glm::vec4 Color;
            bool IDs;
        };
        const ClearData clear{ m_SceneTarget, desc.ClearColor, desc.ClearEntityIDs };
        m_Graph.AddPass(
            "Clear", [&](RenderGraphBuilder& b) { b.Write(clear.Target); },
            [clear](RenderGraphContext& ctx) {
            ctx.BindTarget(clear.Target);
                // The scene's passes start from the renderers' default state, whatever the last frame's overlays left.
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthWrite(true);
            RenderCommand::SetBlendMode(BlendMode::Alpha);
            RenderCommand::SetClearColor(clear.Color);
            RenderCommand::Clear();
            if (clear.IDs)
                if (Framebuffer* fb = ctx.GetFramebuffer(clear.Target))
                    fb->ClearAttachment(1, -1);
        });
        if (desc.SceneTarget)
            desc.SceneTarget->Bind();
        s_Active = &m_Record;
        m_Recording = true;
    }

    void ViewFrame::EndRecording()
    {
        if (s_Active == &m_Record)
            s_Active = nullptr;
        m_Recording = false;
    }

    bool ViewFrame::IsTemporalAAActive() const { return m_TemporalRequested && m_Record.CameraSet; }

    void ViewFrame::AddPostProcessing(const PostDesc& desc, const PostProcessSettings& settings, RenderGraphResource output)
    {
        if (!m_SceneFramebuffer)
            return;
        const auto& spec = m_SceneFramebuffer->GetSpecification();
        PostProcessGraphInput in;
        if (IsTemporalAAActive() && desc.PixelZoom == 0)
        {
            TemporalAAResolveInput taa;
            taa.Color = m_SceneTarget;
            taa.Depth = m_SceneTarget;
            taa.Velocity = m_Velocity;
            taa.Feedback = settings.TemporalAAFeedback;
            if (!m_ResolvedLastFrame)
                m_Temporal.InvalidateHistory(); // (the last frame wrote no resolved picture)
            m_Resolved = true;
            in.Color = AddTemporalAAResolve(m_Graph, m_Temporal, taa);
            in.Width = m_OutputSize.x;
            in.Height = m_OutputSize.y;
            in.DepthWidth = spec.Width;
            in.DepthHeight = spec.Height;
        }
        else
        {
            in.Color = m_SceneTarget;
            in.Width = spec.Width;
            in.Height = spec.Height;
        }
        in.Depth = m_SceneTarget;
        in.Projection = desc.Projection;
        in.OutputWidth = desc.OutputWidth;
        in.OutputHeight = desc.OutputHeight;
        in.DeltaTime = desc.DeltaTime;
        in.History = &m_PostHistory;
        in.PixelZoom = desc.PixelZoom;
        in.PixelOffset = desc.PixelOffset;
        in.OutputOrigin = desc.OutputOrigin;
        PostProcessor::AddPasses(m_Graph, in, settings, output);
    }

    bool ViewFrame::Execute()
    {
        if (m_Recording)
            EndRecording();
        const bool ran = m_Graph.Execute();
        m_ResolvedLastFrame = m_Resolved && ran;
        if (m_Record.CameraSet && ran)
            m_Temporal.EndFrame();
        else
            m_Temporal.Reset();
        m_SceneFramebuffer.reset();
        return ran;
    }

    void ViewFrame::ResetHistory()
    {
        m_Temporal.Reset();
        m_Occlusion.Reset();
        m_PostHistory.Reset();
    }

}
