#include "Zamin/Renderer/SurfaceMotion.h"
#include "Zamin/Core/Profiler.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Renderer.h"
#include "Zamin/Renderer/Shader.h"
#include "Zamin/Renderer/TemporalAA.h"
#include "Zamin/Renderer/VertexArray.h"

#include <algorithm>

namespace Zamin {

    namespace {

        // A corner: where it is now (jittered for the position, unjittered for the motion) and was, its UV, and the
        // quad's alpha, shape and ring.
        const char* s_MotionVS = R"(#version 410 core
layout(location = 0) in vec3 a_Current;
layout(location = 1) in vec3 a_Previous;
layout(location = 2) in vec2 a_UV;
layout(location = 3) in vec4 a_Params;   // alpha, shape (0 quad, 1 circle), thickness, fade
uniform mat4 u_ViewProjection;
uniform mat4 u_CurrentViewProjection;
uniform mat4 u_PrevViewProjection;
uniform mat4 u_View;
out vec4 v_Current;
out vec4 v_Previous;
out vec2 v_UV;
out vec4 v_Params;
out float v_ViewDepth;
void main()
{
    vec4 world = vec4(a_Current, 1.0);
    v_Current = u_CurrentViewProjection * world;
    v_Previous = u_PrevViewProjection * vec4(a_Previous, 1.0);
    v_UV = a_UV;
    v_Params = a_Params;
    v_ViewDepth = -(u_View * world).z;
    gl_Position = u_ViewProjection * world;
}
)";
        const char* s_MotionFS = R"(#version 410 core
layout(location = 0) out vec4 o_Velocity;
in vec4 v_Current;
in vec4 v_Previous;
in vec2 v_UV;
in vec4 v_Params;
in float v_ViewDepth;
uniform sampler2D u_Texture;
uniform int u_Textured;
uniform float u_AlphaThreshold;
void main()
{
    float alpha = v_Params.x;
    if (v_Params.y > 0.5)
    {
        // Renderer2D's circle: the ring from the edge inwards (UV 0 .. 1 across the quad).
        float distance = 1.0 - length(v_UV * 2.0 - 1.0);
        alpha *= smoothstep(0.0, v_Params.w, distance) * smoothstep(v_Params.z + v_Params.w, v_Params.z, distance);
    }
    else if (u_Textured == 1)
        alpha *= texture(u_Texture, v_UV).a;
    if (alpha < u_AlphaThreshold)
        discard;
    vec2 current = v_Current.xy / v_Current.w * 0.5 + 0.5;
    vec2 previous = v_Previous.xy / v_Previous.w * 0.5 + 0.5;
    o_Velocity = vec4(current - previous, max(v_ViewDepth, 1e-4), 1.0);
}
)";

        struct Vertex
        {
            glm::vec3 Current, Previous;
            glm::vec2 UV;
            glm::vec4 Params;
        };
        static_assert(sizeof(Vertex) == 12 * sizeof(float), "the vertex layout below");

        constexpr uint32_t MaxQuadsPerDraw = 4096;

        struct State
        {
            bool Recording = false;
            const glm::mat4* Delta = nullptr;
            const glm::mat4* ParticleSpace = nullptr;
            std::vector<SurfaceMotion::Quad> Quads;
            std::vector<Vertex> Vertices;
            Ref<VertexArray> Array;
            Ref<VertexBuffer> Buffer;
            Ref<Shader> Program;
            bool Tried = false;
        };
        State s_State;

        bool EnsureProgram()
        {
            if (s_State.Tried)
                return s_State.Program && s_State.Program->IsValid();
            s_State.Tried = true;
            s_State.Program = Shader::Create("SurfaceMotion", s_MotionVS, s_MotionFS);
            if (!s_State.Program || !s_State.Program->IsValid())
                return false;
            s_State.Array = VertexArray::Create();
            s_State.Buffer = VertexBuffer::Create(MaxQuadsPerDraw * 4 * (uint32_t)sizeof(Vertex));
            s_State.Buffer->SetLayout({
                { ShaderDataType::Float3, "a_Current" },
                { ShaderDataType::Float3, "a_Previous" },
                { ShaderDataType::Float2, "a_UV" },
                { ShaderDataType::Float4, "a_Params" },
            });
            s_State.Array->AddVertexBuffer(s_State.Buffer);
            std::vector<uint32_t> indices(size_t(MaxQuadsPerDraw) * 6);
            for (uint32_t q = 0; q < MaxQuadsPerDraw; q++)
            {
                const uint32_t base = q * 4;
                const uint32_t quad[6] = { base, base + 1, base + 2, base + 2, base + 3, base };
                std::copy(quad, quad + 6, indices.begin() + size_t(q) * 6);
            }
            s_State.Array->SetIndexBuffer(IndexBuffer::Create(indices.data(), uint32_t(indices.size())));
            return true;
        }

    }

    void SurfaceMotion::Begin()
    {
        s_State.Quads.clear();
        s_State.Delta = nullptr;
        s_State.Recording = true;
    }

    void SurfaceMotion::End()
    {
        s_State.Recording = false;
        s_State.Delta = nullptr;
        s_State.ParticleSpace = nullptr;
    }

    bool SurfaceMotion::IsRecording() { return s_State.Recording; }

    void SurfaceMotion::SetDelta(const glm::mat4* delta) { s_State.Delta = s_State.Recording ? delta : nullptr; }
    const glm::mat4* SurfaceMotion::GetDelta() { return s_State.Delta; }
    void SurfaceMotion::SetParticleSpace(const glm::mat4* previousSpace) { s_State.ParticleSpace = s_State.Recording ? previousSpace : nullptr; }
    const glm::mat4* SurfaceMotion::GetParticleSpace() { return s_State.ParticleSpace; }

    void SurfaceMotion::Add(const Quad& quad)
    {
        if (s_State.Recording)
            s_State.Quads.push_back(quad);
    }

    void SurfaceMotion::AddWithDelta(const glm::vec3 corners[4], const glm::vec2 uvs[4], float alpha, const Ref<Texture2D>& texture, Shape kind,
                                     float thickness, float fade)
    {
        if (!s_State.Recording || !s_State.Delta || alpha < TemporalAA::SurfaceMotionAlpha)
            return; // (the quad's own alpha already below the threshold: no texel of it reaches it)
        Quad& q = s_State.Quads.emplace_back();
        for (int i = 0; i < 4; i++)
        {
            q.Current[i] = corners[i];
            q.Previous[i] = glm::vec3(*s_State.Delta * glm::vec4(corners[i], 1.0f));
            q.UV[i] = uvs[i];
        }
        q.Alpha = alpha;
        q.Kind = kind;
        q.Thickness = thickness;
        q.Fade = fade;
        q.Texture = texture;
    }

    const std::vector<SurfaceMotion::Quad>& SurfaceMotion::GetQuads() { return s_State.Quads; }

    uint32_t SurfaceMotion::Draw(const glm::mat4& jitteredViewProjection, const glm::mat4& currentViewProjection, const glm::mat4& previousViewProjection,
                                 const glm::mat4& view)
    {
        if (s_State.Quads.empty() || !EnsureProgram())
            return 0;
        ZM_PROFILE_SCOPE("Surface motion vectors");
        Shader& sh = *s_State.Program;
        sh.Bind();
        sh.SetMat4("u_ViewProjection", jitteredViewProjection);
        sh.SetMat4("u_CurrentViewProjection", currentViewProjection);
        sh.SetMat4("u_PrevViewProjection", previousViewProjection);
        sh.SetMat4("u_View", view);
        sh.SetInt("u_Texture", 0);
        sh.SetFloat("u_AlphaThreshold", TemporalAA::SurfaceMotionAlpha);
        RenderCommand::SetBlendMode(BlendMode::None);
        RenderCommand::SetDepthTest(true);
        RenderCommand::SetDepthWrite(false);
        RenderCommand::SetCullMode(CullMode::None);
        RenderCommand::SetDepthBias(-1.0f, -1.0f); // (sprites that wrote their own depth pass against it)
        auto& stats = Renderer::GetStats();
        // In the order they were drawn (the last one over a pixel wins), one draw per run of a texture.
        const std::vector<Quad>& quads = s_State.Quads;
        size_t first = 0;
        while (first < quads.size())
        {
            const Texture2D* texture = quads[first].Kind == Shape::Quad ? quads[first].Texture.get() : nullptr;
            size_t end = first + 1;
            while (end < quads.size() && end - first < MaxQuadsPerDraw &&
                   (quads[end].Kind == Shape::Quad ? quads[end].Texture.get() : nullptr) == texture)
                end++;
            s_State.Vertices.clear();
            for (size_t k = first; k < end; k++)
            {
                const Quad& q = quads[k];
                const glm::vec4 params(q.Alpha, q.Kind == Shape::Circle ? 1.0f : 0.0f, q.Thickness, std::max(q.Fade, 1e-4f));
                for (int i = 0; i < 4; i++)
                    s_State.Vertices.push_back({ q.Current[i], q.Previous[i], q.UV[i], params });
            }
            sh.SetInt("u_Textured", texture ? 1 : 0);
            if (texture)
                texture->Bind(0);
            s_State.Buffer->StreamData(s_State.Vertices.data(), uint32_t(s_State.Vertices.size() * sizeof(Vertex)));
            RenderCommand::DrawIndexed(s_State.Array, uint32_t(end - first) * 6);
            stats.DrawCalls++;
            first = end;
        }
        RenderCommand::SetDepthBias(0.0f, 0.0f);
        RenderCommand::SetBlendMode(BlendMode::Alpha);
        RenderCommand::SetDepthWrite(true);
        const uint32_t drawn = uint32_t(quads.size());
        s_State.Quads.clear();
        return drawn;
    }

    void SurfaceMotion::Clear()
    {
        s_State.Quads.clear();
        s_State.Delta = nullptr;
    }

    void SurfaceMotion::Shutdown()
    {
        s_State.Quads.clear();
        s_State.Quads.shrink_to_fit();
        s_State.Array.reset();
        s_State.Buffer.reset();
        s_State.Program.reset();
        s_State.Tried = false;
        s_State.Recording = false;
        s_State.Delta = nullptr;
    }

}
