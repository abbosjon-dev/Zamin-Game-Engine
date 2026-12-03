#include "Zamin/Renderer/TemporalAA.h"

#include "Zamin/Core/Profiler.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Renderer.h"
#include "Zamin/Renderer/Shader.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

namespace Zamin {

    namespace {
        Ref<Shader> s_Resolve;

        float Halton(uint32_t index, uint32_t base)
        {
            float result = 0.0f, f = 1.0f;
            while (index > 0)
            {
                f /= float(base);
                result += f * float(index % base);
                index /= base;
            }
            return result;
        }

        const char* s_ResolveVS = R"(#version 410 core
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";

        // The resolve: the current (jittered, render size) picture reconstructed at this output pixel from its 3x3
        // texels (a Gaussian of their distance to the pixel), the history reprojected (motion vector of a moved mesh or
        // surface - which may carry its own view depth in .b - else the camera's motion from the closest depth around), clipped to the neighbourhood's colour spread in
        // YCoCg, dropped off screen and where the stored view depth shows another surface (disocclusion). Blending
        // happens on 1 / (1 + luma)-weighted colours so a lone bright sample does not flicker.
        const char* s_ResolveFS = R"(#version 410 core
layout(location = 0) out vec4 o_Color;
layout(location = 1) out vec4 o_Info;
uniform sampler2D u_Color;
uniform sampler2D u_Depth;
uniform sampler2D u_Velocity;
uniform sampler2D u_History;
uniform sampler2D u_HistoryInfo;
uniform int u_HasVelocity;
uniform int u_Reset;
uniform vec2 u_InputSize;
uniform vec2 u_OutputSize;
uniform vec2 u_Jitter;
uniform mat4 u_InvViewProj;
uniform mat4 u_PrevViewProj;
uniform mat4 u_View;
uniform mat4 u_PrevView;
uniform float u_Feedback;
uniform float u_ClipGamma; // how far (in standard deviations) the history may be from the neighbourhood's mean

float Luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec3 Compress(vec3 c) { return c / (1.0 + Luma(c)); }
vec3 Expand(vec3 c) { return c / max(1.0 - Luma(c), 1e-4); }
vec3 ToYCoCg(vec3 c) { return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b); }
vec3 FromYCoCg(vec3 c) { return vec3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }

// Pulls the history towards the box centre until it is inside the box (clipping keeps its hue better than a clamp).
vec3 ClipToBox(vec3 history, vec3 lo, vec3 hi)
{
    vec3 center = 0.5 * (hi + lo), extent = 0.5 * (hi - lo) + 1e-5;
    vec3 offset = history - center;
    vec3 units = abs(offset / extent);
    float m = max(units.x, max(units.y, units.z));
    return m > 1.0 ? center + offset / m : history;
}

void main()
{
    vec2 uv = gl_FragCoord.xy / u_OutputSize;
    vec2 inPos = uv * u_InputSize;
    // Texel t (centre t + 0.5) holds what lies at t + 0.5 - jitter: the nearest one to this pixel.
    ivec2 base = ivec2(floor(inPos + u_Jitter));
    ivec2 last = ivec2(u_InputSize) - 1;
    vec3 sum = vec3(0.0), m1 = vec3(0.0), m2 = vec3(0.0);
    float weights = 0.0, nearest = 0.0, closest = 1.0;
    ivec2 closestTexel = clamp(base, ivec2(0), last);
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++)
        {
            ivec2 t = clamp(base + ivec2(x, y), ivec2(0), last);
            vec3 c = Compress(max(texelFetch(u_Color, t, 0).rgb, vec3(0.0)));
            vec2 d = vec2(t) + 0.5 - u_Jitter - inPos;
            float w = exp(-2.29 * dot(d, d));
            sum += c * w;
            weights += w;
            nearest = max(nearest, w);
            vec3 s = ToYCoCg(c);
            m1 += s;
            m2 += s * s;
            float z = texelFetch(u_Depth, t, 0).r;
            if (z < closest)
            {
                closest = z;
                closestTexel = t;
            }
        }
    vec3 current = sum / max(weights, 1e-5);

    // Where this pixel's surface was last frame.
    vec4 world = u_InvViewProj * vec4(uv * 2.0 - 1.0, closest * 2.0 - 1.0, 1.0);
    world /= world.w;
    float depth = -(u_View * world).z;
    vec2 motion;
    float expected, tolerance;
    vec4 velocity = u_HasVelocity == 1 ? texelFetch(u_Velocity, closestTexel, 0) : vec4(0.0);
    if (velocity.a > 0.5)
    {
        motion = velocity.rg;          // a mesh that moved: its own motion vector
        if (velocity.b > 0.0)
            depth = velocity.b;        // a surface without depth writes (transparent, particles, sprites): its own depth
        expected = depth;              // (its depth last frame is not known: about the same)
        tolerance = 0.25;
    }
    else
    {
        vec4 previous = u_PrevViewProj * world;
        motion = uv - (previous.xy / previous.w * 0.5 + 0.5);
        expected = -(u_PrevView * world).z;
        tolerance = 0.05;
    }
    vec2 historyUV = uv - motion;
    bool usable = u_Reset == 0 && all(greaterThanEqual(historyUV, vec2(0.0))) && all(lessThanEqual(historyUV, vec2(1.0)));
    vec3 result = current;
    if (usable)
    {
        float stored = texelFetch(u_HistoryInfo, clamp(ivec2(historyUV * u_OutputSize), ivec2(0), ivec2(u_OutputSize) - 1), 0).r;
        bool disoccluded = abs(stored - expected) > tolerance * max(abs(expected), 1e-3) + 0.02;
        if (!disoccluded)
        {
            vec3 history = Compress(max(texture(u_History, historyUV).rgb, vec3(0.0)));
            vec3 mean = m1 / 9.0;
            vec3 sigma = sqrt(max(m2 / 9.0 - mean * mean, vec3(0.0)));
            history = FromYCoCg(ClipToBox(ToYCoCg(history), mean - u_ClipGamma * sigma, mean + u_ClipGamma * sigma));
            // The current sample counts less where none of this frame's texels is near the pixel (upscaling).
            float alpha = (1.0 - u_Feedback) * nearest;
            result = mix(history, current, clamp(alpha, 0.0, 1.0));
        }
    }
    result = Expand(result);
    if (any(isnan(result)) || any(isinf(result)))
        result = vec3(0.0);
    o_Color = vec4(result, 1.0);
    o_Info = vec4(depth, 0.0, 0.0, 1.0);
}
)";
    }

    // ------------------------------------------------------------------ jitter

    namespace {
        bool s_SurfaceMotion = true;
    }
    void TemporalAA::SetSurfaceMotionVectors(bool enabled) { s_SurfaceMotion = enabled; }
    bool TemporalAA::AreSurfaceMotionVectorsEnabled() { return s_SurfaceMotion; }

    uint32_t TemporalAA::GetJitterPhaseCount(float renderScale)
    {
        if (!(renderScale > 0.0f) || renderScale >= 1.0f)
            return 8;
        return (uint32_t)std::clamp(std::lround(8.0f / (renderScale * renderScale)), 8l, 32l);
    }

    glm::vec2 TemporalAA::GetJitter(uint32_t index, uint32_t count)
    {
        const uint32_t i = (count ? index % count : 0) + 1;
        return { Halton(i, 2) - 0.5f, Halton(i, 3) - 0.5f };
    }

    glm::mat4 TemporalAA::JitterProjection(const glm::mat4& projection, const glm::vec2& jitterPixels, const glm::vec2& size)
    {
        if (jitterPixels == glm::vec2(0.0f) || size.x <= 0.0f || size.y <= 0.0f)
            return projection;
        // A translation of the clip space (x' = x + t * w): the same for perspective and orthographic cameras.
        const glm::mat4 shift = glm::translate(glm::mat4(1.0f), glm::vec3(2.0f * jitterPixels.x / size.x, 2.0f * jitterPixels.y / size.y, 0.0f));
        return shift * projection;
    }

    void TemporalAA::Init() { s_Resolve = Shader::Create("TemporalAA_Resolve", s_ResolveVS, s_ResolveFS); }

    void TemporalAA::Shutdown() { s_Resolve.reset(); }

    // ------------------------------------------------------------------ motion history

    namespace {
        bool KeyLess(const MotionHistory::Entry& a, int entity, const void* mesh)
        {
            return a.EntityID != entity ? a.EntityID < entity : std::less<const void*>()(a.Mesh, mesh);
        }
    }

    void MotionHistory::Record(int entityID, const void* mesh, const glm::mat4& model, const std::vector<glm::mat4>* joints, uint64_t stamp)
    {
        Entry& e = m_Current.emplace_back();
        e.Stamp = stamp;
        e.EntityID = entityID;
        e.Mesh = mesh;
        e.Order = uint32_t(m_Current.size() - 1);
        e.Model = model;
        e.JointOffset = uint32_t(m_CurrentJoints.size());
        e.JointCount = joints ? uint32_t(joints->size()) : 0u;
        if (joints)
            m_CurrentJoints.insert(m_CurrentJoints.end(), joints->begin(), joints->end());
    }

    void MotionHistory::EndFrame()
    {
        // Sorted by key (stable: the draws of one entity and mesh keep their order, which is their ordinal).
        std::sort(m_Current.begin(), m_Current.end(), [](const Entry& a, const Entry& b) {
            return KeyLess(a, b.EntityID, b.Mesh) || (!KeyLess(b, a.EntityID, a.Mesh) && a.Order < b.Order);
        });
        std::swap(m_Current, m_Previous);
        std::swap(m_CurrentJoints, m_PreviousJoints);
        m_Current.clear();
        m_CurrentJoints.clear();
    }

    void MotionHistory::Clear()
    {
        m_Current.clear();
        m_Previous.clear();
        m_CurrentJoints.clear();
        m_PreviousJoints.clear();
    }

    const MotionHistory::Entry* MotionHistory::FindPrevious(int entityID, const void* mesh, uint32_t ordinal) const
    {
        auto it = std::lower_bound(m_Previous.begin(), m_Previous.end(), 0, [&](const Entry& e, int) { return KeyLess(e, entityID, mesh); });
        it += std::min<ptrdiff_t>(ptrdiff_t(ordinal), m_Previous.end() - it);
        return it != m_Previous.end() && it->EntityID == entityID && it->Mesh == mesh ? &*it : nullptr;
    }

    bool MotionHistory::HasMoved(int entityID, const void* mesh, uint32_t ordinal, const glm::mat4& model, const std::vector<glm::mat4>* joints) const
    {
        const Entry* previous = FindPrevious(entityID, mesh, ordinal);
        if (!previous)
            return false;
        if (std::memcmp(&previous->Model, &model, sizeof(glm::mat4)) != 0)
            return true;
        const uint32_t count = joints ? uint32_t(joints->size()) : 0u;
        if (count != previous->JointCount)
            return true;
        return count && std::memcmp(m_PreviousJoints.data() + previous->JointOffset, joints->data(), sizeof(glm::mat4) * count) != 0;
    }

    std::vector<glm::mat4> MotionHistory::GetPreviousJoints(const Entry& entry) const
    {
        const glm::mat4* data = GetPreviousJointData(entry);
        return data ? std::vector<glm::mat4>(data, data + entry.JointCount) : std::vector<glm::mat4>();
    }

    const glm::mat4* MotionHistory::GetPreviousJointData(const Entry& entry) const
    {
        return entry.JointCount && size_t(entry.JointOffset) + entry.JointCount <= m_PreviousJoints.size() ? m_PreviousJoints.data() + entry.JointOffset : nullptr;
    }

    // ------------------------------------------------------------------ a view's state

    bool TemporalAAState::BeginFrame(const glm::mat4& view, const glm::mat4& projection, const glm::uvec2& renderSize, const glm::uvec2& outputSize)
    {
        bool valid = m_HasPrevious && renderSize == m_PreviousRenderSize && outputSize == m_PreviousOutputSize && renderSize.x > 0 && renderSize.y > 0;
        if (valid)
            for (int c = 0; c < 4 && valid; c++)
                for (int r = 0; r < 4; r++)
                    if (std::abs(projection[c][r] - m_PreviousProjection[c][r]) > 1e-4f * std::max(1.0f, std::abs(projection[c][r])))
                    {
                        valid = false;
                        break;
                    }
        if (valid)
        {
            // A camera cut: a jump or a sharp turn (the history would only smear).
            const glm::mat4 world = glm::inverse(view), previous = glm::inverse(m_PreviousView);
            const float jump = glm::length(glm::vec3(world[3]) - glm::vec3(previous[3]));
            const float turn = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(glm::vec3(world[2])), glm::normalize(glm::vec3(previous[2]))), -1.0f, 1.0f)));
            if (!(jump <= TemporalAA::CutDistance) || !(turn <= TemporalAA::CutAngle))
                valid = false;
        }
        m_HistoryValid = valid;
        m_View = view;
        m_Projection = projection;
        m_RenderSize = renderSize;
        m_OutputSize = outputSize;
        const float scale = outputSize.x ? float(renderSize.x) / float(outputSize.x) : 1.0f;
        const uint32_t phases = TemporalAA::GetJitterPhaseCount(scale);
        m_FrameIndex++;
        m_Jitter = TemporalAA::GetJitter(m_FrameIndex % phases, phases);
        m_JitteredProjection = TemporalAA::JitterProjection(projection, m_Jitter, glm::vec2(renderSize));
        m_Began = true;
        return valid;
    }

    void TemporalAAState::EndFrame()
    {
        if (!m_Began)
            return;
        m_Began = false;
        m_PreviousView = m_View;
        m_PreviousProjection = m_Projection;
        m_PreviousViewProjection = m_Projection * m_View;
        m_PreviousRenderSize = m_RenderSize;
        m_PreviousOutputSize = m_OutputSize;
        m_HasPrevious = true;
        m_Motion.EndFrame();
        m_Current ^= 1;
    }

    void TemporalAAState::Reset()
    {
        m_HasPrevious = false;
        m_HistoryValid = false;
        m_Motion.Clear();
    }

    const Ref<Framebuffer>& TemporalAAState::GetHistoryTarget(bool current)
    {
        Ref<Framebuffer>& target = m_History[current ? m_Current : m_Current ^ 1];
        const uint32_t w = std::max(1u, m_OutputSize.x), h = std::max(1u, m_OutputSize.y);
        if (!target)
        {
            FramebufferSpecification spec;
            spec.Width = w;
            spec.Height = h;
            spec.Attachments = { FramebufferTextureFormat::RGBA16F, FramebufferTextureFormat::RGBA16F };
            target = Framebuffer::Create(spec);
        }
        else if (target->GetSpecification().Width != w || target->GetSpecification().Height != h)
            target->Resize(w, h);
        return target;
    }

    // ------------------------------------------------------------------ the resolve pass

    RenderGraphResource AddTemporalAAResolve(RenderGraph& graph, TemporalAAState& state, const TemporalAAResolveInput& input)
    {
        const RenderGraphResource previous = graph.Import("TAA history", state.GetHistoryTarget(false));
        const RenderGraphResource output = graph.Import("TAA output", state.GetHistoryTarget(true));
        struct Data
        {
            TemporalAAState* State;
            TemporalAAResolveInput Input;
            RenderGraphResource Previous, Output;
        };
        const Data data{ &state, input, previous, output };
        graph.AddPass(
            "TAA resolve",
            [&](RenderGraphBuilder& b) {
            b.Read(input.Color);
            if (input.Depth != input.Color)
                b.Read(input.Depth);
            if (input.Velocity.IsValid())
                b.Read(input.Velocity);
            b.Read(previous);
            b.Write(output);
        },
            [data](RenderGraphContext& ctx) {
            if (!s_Resolve || !s_Resolve->IsValid())
                return;
            ZM_PROFILE_SCOPE("TAA resolve");
            TemporalAAState& s = *data.State;
            ctx.BindTarget(data.Output);
            RenderCommand::SetDepthTest(false);
            RenderCommand::SetDepthWrite(false);
            RenderCommand::SetBlendMode(BlendMode::None);
            s_Resolve->Bind();
            s_Resolve->SetInt("u_Color", 0);
            s_Resolve->SetInt("u_Depth", 1);
            s_Resolve->SetInt("u_Velocity", 2);
            s_Resolve->SetInt("u_History", 3);
            s_Resolve->SetInt("u_HistoryInfo", 4);
            RenderCommand::BindTextureUnit(0, ctx.GetTexture(data.Input.Color, 0));
            RenderCommand::BindTextureUnit(1, ctx.GetDepthTexture(data.Input.Depth));
            RenderCommand::BindTextureUnit(2, data.Input.Velocity.IsValid() ? ctx.GetTexture(data.Input.Velocity, 0) : 0);
            RenderCommand::BindTextureUnit(3, ctx.GetTexture(data.Previous, 0));
            RenderCommand::BindTextureUnit(4, ctx.GetTexture(data.Previous, 1));
            s_Resolve->SetInt("u_HasVelocity", data.Input.Velocity.IsValid() ? 1 : 0);
            s_Resolve->SetInt("u_Reset", s.HasHistory() ? 0 : 1);
            s_Resolve->SetFloat2("u_InputSize", glm::vec2(s.GetRenderSize()));
            s_Resolve->SetFloat2("u_OutputSize", glm::vec2(s.GetOutputSize()));
            s_Resolve->SetFloat2("u_Jitter", s.GetJitter());
            s_Resolve->SetMat4("u_InvViewProj", glm::inverse(s.GetProjection() * s.GetView()));
            s_Resolve->SetMat4("u_PrevViewProj", s.GetPreviousViewProjection());
            s_Resolve->SetMat4("u_View", s.GetView());
            s_Resolve->SetMat4("u_PrevView", s.GetPreviousView());
            s_Resolve->SetFloat("u_Feedback", std::clamp(data.Input.Feedback, TemporalAA::MinFeedback, TemporalAA::MaxFeedback));
            // Upscaling: the 3x3 render texels around a pixel cover more than its neighbourhood (and miss thin features
            // the jitter only hits now and then): the history may stray further before it is clipped.
            s_Resolve->SetFloat("u_ClipGamma", 1.25f * std::max(1.0f, float(s.GetOutputSize().x) / float(std::max(1u, s.GetRenderSize().x))));
            RenderCommand::DrawArrays(3);
            Renderer::GetStats().DrawCalls++;
            for (uint32_t unit = 0; unit < 5; unit++)
                RenderCommand::BindTextureUnit(unit, 0);
            RenderCommand::SetBlendMode(BlendMode::Alpha);
            RenderCommand::SetDepthTest(true);
            RenderCommand::SetDepthWrite(true);
        });
        return output;
    }

}
