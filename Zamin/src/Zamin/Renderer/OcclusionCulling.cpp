#include "Zamin/Renderer/OcclusionCulling.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Renderer/Framebuffer.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Shader.h"
#include "Zamin/Renderer/VertexArray.h"
#include "Zamin/Platform/OpenGL/GLObjects.h"

#include <glad/glad.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

namespace Zamin {

    // ------------------------------------------------------------------ the pyramid (CPU)

    glm::uvec2 HiZBuffer::GetBaseSize(uint32_t pixelWidth, uint32_t pixelHeight)
    {
        return { (pixelWidth + Downsample - 1) / Downsample, (pixelHeight + Downsample - 1) / Downsample };
    }

    void HiZBuffer::Clear()
    {
        m_Sizes.clear(); // (the levels' memory is kept for the next build)
        m_PixelWidth = m_PixelHeight = 0;
    }

    uint32_t HiZBuffer::GetLevelWidth(uint32_t level) const { return level < m_Sizes.size() ? m_Sizes[level].x : 0; }
    uint32_t HiZBuffer::GetLevelHeight(uint32_t level) const { return level < m_Sizes.size() ? m_Sizes[level].y : 0; }

    float HiZBuffer::GetTexel(uint32_t level, uint32_t x, uint32_t y) const
    {
        if (level >= m_Sizes.size() || x >= m_Sizes[level].x || y >= m_Sizes[level].y)
            return 1.0f;
        return m_Levels[level][size_t(y) * m_Sizes[level].x + x];
    }

    void HiZBuffer::Build(uint32_t pixelWidth, uint32_t pixelHeight, std::span<const float> level0)
    {
        const glm::uvec2 base = GetBaseSize(pixelWidth, pixelHeight);
        if (pixelWidth == 0 || pixelHeight == 0 || level0.size() < size_t(base.x) * base.y)
        {
            Clear();
            return;
        }
        m_PixelWidth = pixelWidth;
        m_PixelHeight = pixelHeight;
        m_Sizes.assign(1, base);
        if (m_Levels.empty())
            m_Levels.resize(1);
        m_Levels[0].assign(level0.begin(), level0.begin() + ptrdiff_t(size_t(base.x) * base.y));
        BuildLevels();
    }

    void HiZBuffer::BuildFromDepth(uint32_t pixelWidth, uint32_t pixelHeight, std::span<const float> depth)
    {
        if (pixelWidth == 0 || pixelHeight == 0 || depth.size() < size_t(pixelWidth) * pixelHeight)
        {
            Clear();
            return;
        }
        const glm::uvec2 base = GetBaseSize(pixelWidth, pixelHeight);
        std::vector<float> level0(size_t(base.x) * base.y, 0.0f);
        for (uint32_t y = 0; y < pixelHeight; y++)
            for (uint32_t x = 0; x < pixelWidth; x++)
            {
                float& t = level0[size_t(y / Downsample) * base.x + x / Downsample];
                t = std::max(t, depth[size_t(y) * pixelWidth + x]);
            }
        Build(pixelWidth, pixelHeight, level0);
    }

    void HiZBuffer::BuildLevels()
    {
        // Keep halving down to a single texel; every texel the farthest of the (up to) 2 x 2 below it. The levels' vectors
        // are kept between builds (a steady view allocates nothing).
        while (m_Sizes.back().x > 1 || m_Sizes.back().y > 1)
        {
            const size_t level = m_Sizes.size();
            const glm::uvec2 below = m_Sizes.back();
            const glm::uvec2 size((below.x + 1) / 2, (below.y + 1) / 2);
            if (m_Levels.size() <= level)
                m_Levels.resize(level + 1);
            const std::vector<float>& src = m_Levels[level - 1];
            std::vector<float>& dst = m_Levels[level];
            dst.resize(size_t(size.x) * size.y);
            for (uint32_t y = 0; y < size.y; y++)
                for (uint32_t x = 0; x < size.x; x++)
                {
                    const uint32_t x0 = x * 2, y0 = y * 2, x1 = std::min(x0 + 1, below.x - 1), y1 = std::min(y0 + 1, below.y - 1);
                    dst[size_t(y) * size.x + x] = std::max(std::max(src[size_t(y0) * below.x + x0], src[size_t(y0) * below.x + x1]),
                                                           std::max(src[size_t(y1) * below.x + x0], src[size_t(y1) * below.x + x1]));
                }
            m_Sizes.push_back(size);
        }
    }

    HiZBuffer::Result HiZBuffer::Test(const AABB& box, const glm::mat4& viewProjection) const
    {
        if (m_Sizes.empty() || !box.IsValid())
            return Result::Unknown;
        // The box's corners on the screen (double: the corners of a far box differ in the 7th digit of their depth).
        const glm::dmat4 m(viewProjection);
        glm::dvec2 lo(std::numeric_limits<double>::max()), hi(-std::numeric_limits<double>::max());
        double nearest = std::numeric_limits<double>::max();
        for (int k = 0; k < 8; k++)
        {
            const glm::dvec4 clip = m * glm::dvec4(glm::dvec3(box.GetCorner(k)), 1.0);
            // At or behind the near plane: the box reaches the camera, nothing can be said.
            if (!(clip.w > 1e-6) || clip.z < -clip.w)
                return Result::Unknown;
            const glm::dvec3 ndc = glm::dvec3(clip) / clip.w;
            lo = glm::min(lo, glm::dvec2(ndc));
            hi = glm::max(hi, glm::dvec2(ndc));
            nearest = std::min(nearest, ndc.z * 0.5 + 0.5);
        }
        if (hi.x < -1.0 || hi.y < -1.0 || lo.x > 1.0 || lo.y > 1.0)
            return Result::Unknown; // off the picture: the frustum test's business
        // The pixels whose centres the box can cover, one more on every side.
        const double w = m_PixelWidth, h = m_PixelHeight;
        const int px0 = std::max(0, int(std::floor((lo.x * 0.5 + 0.5) * w)) - 1);
        const int py0 = std::max(0, int(std::floor((lo.y * 0.5 + 0.5) * h)) - 1);
        const int px1 = std::min(int(m_PixelWidth) - 1, int(std::ceil((hi.x * 0.5 + 0.5) * w)) + 1);
        const int py1 = std::min(int(m_PixelHeight) - 1, int(std::ceil((hi.y * 0.5 + 0.5) * h)) + 1);
        if (px1 < px0 || py1 < py0)
            return Result::Unknown;
        // The level where the rectangle spans at most 4 x 4 texels.
        uint32_t x0 = uint32_t(px0) / Downsample, x1 = uint32_t(px1) / Downsample;
        uint32_t y0 = uint32_t(py0) / Downsample, y1 = uint32_t(py1) / Downsample;
        uint32_t level = 0;
        while (level + 1 < m_Sizes.size() && ((x1 >> level) - (x0 >> level) > 3 || (y1 >> level) - (y0 >> level) > 3))
            level++;
        x0 >>= level;
        x1 >>= level;
        y0 >>= level;
        y1 >>= level;
        const glm::uvec2 size = m_Sizes[level];
        const std::vector<float>& texels = m_Levels[level];
        float farthest = 0.0f;
        for (uint32_t y = y0; y <= std::min(y1, size.y - 1); y++)
            for (uint32_t x = x0; x <= std::min(x1, size.x - 1); x++)
                farthest = std::max(farthest, texels[size_t(y) * size.x + x]);
        return nearest > double(farthest) + DepthEpsilon ? Result::Occluded : Result::Visible;
    }

    // ------------------------------------------------------------------ level 0 on the GPU

    namespace {
        const char* s_ReduceVS = R"(#version 410 core
void main()
{
    vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";
        // Each texel: the farthest depth of its 4 x 4 pixels (those inside the picture).
        const char* s_ReduceFS = R"(#version 410 core
layout(location = 0) out float o_Depth;
uniform sampler2D u_Depth;
uniform vec2 u_Size; // the depth texture's size in pixels
void main()
{
    ivec2 base = ivec2(gl_FragCoord.xy) * 4;
    float farthest = 0.0;
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++)
        {
            ivec2 p = base + ivec2(i, j);
            if (float(p.x) < u_Size.x && float(p.y) < u_Size.y)
                farthest = max(farthest, texelFetch(u_Depth, p, 0).r);
        }
    o_Depth = farthest;
}
)";
        Ref<Shader> s_ReduceShader;
        bool s_ReduceFailed = false;
        std::vector<float> s_Readback;
    }

    bool HiZBuilder::Build(uint32_t depthTexture, uint32_t pixelWidth, uint32_t pixelHeight, Framebuffer& target, HiZBuffer& out)
    {
        if (!Reduce(depthTexture, pixelWidth, pixelHeight, target))
            return false;
        // The readback: the GPU finishes the passes before it here (the price of a current-frame pyramid).
        const glm::uvec2 base = HiZBuffer::GetBaseSize(pixelWidth, pixelHeight);
        GLint read = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        s_Readback.resize(size_t(base.x) * base.y);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.GetRendererID());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, GLsizei(base.x), GLsizei(base.y), GL_RED, GL_FLOAT, s_Readback.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
        out.Build(pixelWidth, pixelHeight, s_Readback);
        return out.IsValid();
    }

    bool HiZBuilder::Reduce(uint32_t depthTexture, uint32_t pixelWidth, uint32_t pixelHeight, Framebuffer& target)
    {
        const glm::uvec2 base = HiZBuffer::GetBaseSize(pixelWidth, pixelHeight);
        const auto& spec = target.GetSpecification();
        if (!depthTexture || base.x == 0 || base.y == 0 || spec.Width < base.x || spec.Height < base.y)
            return false;
        if (!s_ReduceShader && !s_ReduceFailed)
        {
            s_ReduceShader = Shader::Create("Renderer3D_HiZ", s_ReduceVS, s_ReduceFS);
            s_ReduceFailed = !s_ReduceShader || !s_ReduceShader->IsValid();
            if (s_ReduceFailed)
                ZM_CORE_ERROR("Occlusion culling: the depth pyramid shader could not be made; occlusion culling is off");
        }
        if (s_ReduceFailed)
            return false;

        const GLboolean blend = glIsEnabled(GL_BLEND), depth = glIsEnabled(GL_DEPTH_TEST), cull = glIsEnabled(GL_CULL_FACE),
                        scissor = glIsEnabled(GL_SCISSOR_TEST);
        GLboolean mask[4] = {};
        glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        GLint active = 0, bound = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        target.Bind();
        glViewport(0, 0, GLsizei(base.x), GLsizei(base.y));
        s_ReduceShader->Bind();
        s_ReduceShader->SetInt("u_Depth", 0);
        s_ReduceShader->SetFloat2("u_Size", { float(pixelWidth), float(pixelHeight) });
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        glBindTexture(GL_TEXTURE_2D, depthTexture);
        RenderCommand::DrawArrays(3);
        glBindTexture(GL_TEXTURE_2D, GLuint(bound));
        glActiveTexture(GLenum(active));

        glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (blend) glEnable(GL_BLEND);
        if (depth) glEnable(GL_DEPTH_TEST);
        if (cull) glEnable(GL_CULL_FACE);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        return true;
    }

    void HiZBuilder::Shutdown()
    {
        s_ReduceShader.reset();
        s_ReduceFailed = false;
        s_Readback = {};
        GPUOcclusion::Shutdown();
    }

    // ------------------------------------------------------------------ phase two's indirect draws (CPU side)

    void OcclusionDrawList::Clear()
    {
        m_Commands.clear();
        m_Boxes.clear();
        m_Draws.clear();
        m_Instances.clear();
    }

    uint32_t OcclusionDrawList::AddDraw(uint32_t indexCount, bool instanced)
    {
        OcclusionDrawCommand command;
        command.Count = indexCount;
        command.BaseInstance = instanced ? uint32_t(m_Instances.size() / InstanceFloats) : 0;
        m_Commands.push_back(command);
        m_Draws.push_back({ GetRecordCount(), 0u, instanced ? 1u : 0u, 0u });
        return uint32_t(m_Commands.size() - 1);
    }

    void OcclusionDrawList::AddInstance(const AABB& box, const float* data)
    {
        if (m_Commands.empty())
            return;
        const uint32_t draw = uint32_t(m_Commands.size() - 1);
        glm::uvec4& info = m_Draws.back();
        uint32_t slot = NoSlot;
        if (info.z != 0)
        {
            slot = uint32_t(m_Instances.size() / InstanceFloats);
            if (data)
                m_Instances.insert(m_Instances.end(), data, data + InstanceFloats);
            else
                m_Instances.resize(m_Instances.size() + InstanceFloats, 0.0f);
        }
        m_Boxes.push_back(glm::vec4(box.Min, glm::uintBitsToFloat(draw)));
        m_Boxes.push_back(glm::vec4(box.Max, glm::uintBitsToFloat(slot)));
        info.y++;
        m_Commands.back().InstanceCount = info.y;
    }

    void OcclusionDrawList::Resolve(const HiZBuffer& pyramid, const glm::mat4& viewProjection, std::vector<OcclusionDrawCommand>& commands,
                                    std::vector<uint8_t>& visible, std::vector<float>* packed) const
    {
        commands = m_Commands;
        visible.assign(GetRecordCount(), 1);
        if (packed)
            *packed = m_Instances;
        for (uint32_t r = 0; r < GetRecordCount(); r++)
        {
            const AABB box{ glm::vec3(m_Boxes[size_t(r) * 2]), glm::vec3(m_Boxes[size_t(r) * 2 + 1]) };
            visible[r] = pyramid.Test(box, viewProjection) == HiZBuffer::Result::Occluded ? 0 : 1;
        }
        for (size_t d = 0; d < m_Draws.size(); d++)
        {
            const glm::uvec4& info = m_Draws[d];
            uint32_t count = 0;
            for (uint32_t r = info.x; r < info.x + info.y; r++)
            {
                if (!visible[r])
                    continue;
                if (info.z != 0 && packed)
                {
                    const uint32_t from = glm::floatBitsToUint(m_Boxes[size_t(r) * 2 + 1].w), to = commands[d].BaseInstance + count;
                    if (from != to)
                        std::memmove(packed->data() + size_t(to) * InstanceFloats, packed->data() + size_t(from) * InstanceFloats,
                                     InstanceFloats * sizeof(float));
                }
                count++;
            }
            commands[d].InstanceCount = count;
        }
    }

    // ------------------------------------------------------------------ the GPU test

    namespace {
        // Every level of the pyramid in one float buffer: (width, height, first float, 0) per level.
        constexpr uint32_t MaxPyramidLevels = 16;
        uint32_t PyramidLayout(uint32_t pixelWidth, uint32_t pixelHeight, std::array<glm::ivec4, MaxPyramidLevels>& levels)
        {
            glm::uvec2 size = HiZBuffer::GetBaseSize(pixelWidth, pixelHeight);
            if (size.x == 0 || size.y == 0)
                return 0;
            uint32_t count = 0, offset = 0;
            while (count < MaxPyramidLevels)
            {
                levels[count++] = glm::ivec4(int(size.x), int(size.y), int(offset), 0);
                offset += size.x * size.y;
                if (size.x <= 1 && size.y <= 1)
                    break;
                size = glm::uvec2((size.x + 1) / 2, (size.y + 1) / 2);
            }
            return count;
        }

        // The extensions' way on a GL 4.1 / 4.2 context, the core one on 4.3.
        std::string ComputeHeader()
        {
            if (GLAD_GL_VERSION_4_3)
                return "#version 430 core\n";
            return "#version 410 core\n#extension GL_ARB_compute_shader : require\n#extension GL_ARB_shader_storage_buffer_object : require\n";
        }

        // Level 0 copied from the reduction's texture (mode 0) or a level made from the one below (mode 1): the farthest
        // of its 2 x 2 texels, an odd size's last texel taking what is left - HiZBuffer::BuildLevels.
        const char* s_PyramidCS = R"(
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, binding = 0) buffer Levels { float t[]; };
uniform sampler2D u_Level0;
uniform int u_Mode;
uniform ivec4 u_Source; // width, height, first float
uniform ivec4 u_Target;
void main()
{
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= u_Target.x || p.y >= u_Target.y)
        return;
    float v;
    if (u_Mode == 0)
        v = texelFetch(u_Level0, p, 0).r;
    else
    {
        int x0 = p.x * 2, y0 = p.y * 2, x1 = min(x0 + 1, u_Source.x - 1), y1 = min(y0 + 1, u_Source.y - 1);
        v = max(max(t[u_Source.z + y0 * u_Source.x + x0], t[u_Source.z + y0 * u_Source.x + x1]),
                max(t[u_Source.z + y1 * u_Source.x + x0], t[u_Source.z + y1 * u_Source.x + x1]));
    }
    t[u_Target.z + p.y * u_Target.x + p.x] = v;
}
)";

        // Phase 0: one invocation a record - HiZBuffer::Test in doubles (precise: no fused multiply-adds), visible unless
        // occluded. Phase 1: one a draw - its visible instances counted into the command and (instanced) packed in order
        // to its first slots (in place: a record only ever moves to a slot at or before its own).
        const char* s_TestCS = R"(
layout(local_size_x = 64) in;
layout(std430, binding = 0) readonly buffer Levels { float t[]; };
layout(std430, binding = 1) readonly buffer Boxes { uvec4 boxes[]; }; // float bits (read as uints: no denormal flushing)
layout(std430, binding = 2) readonly buffer Draws { uvec4 draws[]; };
layout(std430, binding = 3) buffer Commands { uint commands[]; };
layout(std430, binding = 4) buffer Visible { uint visible[]; };
layout(std430, binding = 5) buffer Packed { uint records[]; }; // the instance records, copied as bits
layout(std430, binding = 6) buffer Counters { uint counters[]; };
uniform int u_Phase;
uniform uint u_Count;
uniform dmat4 u_ViewProjection;
uniform ivec2 u_Pixels;
uniform int u_LevelCount;
uniform ivec4 u_Levels[16];
uniform float u_Epsilon;

int Test(vec3 mn, vec3 mx) // 0 unknown, 1 visible, 2 occluded
{
    if (u_LevelCount <= 0 || !(mn.x <= mx.x && mn.y <= mx.y && mn.z <= mx.z))
        return 0;
    dvec2 lo = dvec2(1.0e300LF), hi = dvec2(-1.0e300LF);
    double nearest = 1.0e300LF;
    for (int k = 0; k < 8; k++)
    {
        dvec4 corner = dvec4((k & 1) != 0 ? mx.x : mn.x, (k & 2) != 0 ? mx.y : mn.y, (k & 4) != 0 ? mx.z : mn.z, 1.0LF);
        precise dvec4 clip = u_ViewProjection[0] * corner.x + u_ViewProjection[1] * corner.y + u_ViewProjection[2] * corner.z + u_ViewProjection[3];
        if (!(clip.w > 1.0e-6LF) || clip.z < -clip.w)
            return 0;
        precise dvec3 ndc = clip.xyz / clip.w;
        lo = min(lo, ndc.xy);
        hi = max(hi, ndc.xy);
        precise double depth = ndc.z * 0.5LF + 0.5LF;
        nearest = min(nearest, depth);
    }
    if (hi.x < -1.0LF || hi.y < -1.0LF || lo.x > 1.0LF || lo.y > 1.0LF)
        return 0;
    double w = double(u_Pixels.x), h = double(u_Pixels.y);
    precise double fx0 = (lo.x * 0.5LF + 0.5LF) * w, fy0 = (lo.y * 0.5LF + 0.5LF) * h;
    precise double fx1 = (hi.x * 0.5LF + 0.5LF) * w, fy1 = (hi.y * 0.5LF + 0.5LF) * h;
    int px0 = max(0, int(floor(fx0)) - 1), py0 = max(0, int(floor(fy0)) - 1);
    int px1 = min(u_Pixels.x - 1, int(ceil(fx1)) + 1), py1 = min(u_Pixels.y - 1, int(ceil(fy1)) + 1);
    if (px1 < px0 || py1 < py0)
        return 0;
    uint x0 = uint(px0) / 4u, x1 = uint(px1) / 4u, y0 = uint(py0) / 4u, y1 = uint(py1) / 4u;
    int level = 0;
    while (level + 1 < u_LevelCount && ((x1 >> level) - (x0 >> level) > 3u || (y1 >> level) - (y0 >> level) > 3u))
        level++;
    x0 >>= level; x1 >>= level; y0 >>= level; y1 >>= level;
    ivec4 l = u_Levels[level];
    float farthest = 0.0;
    for (uint y = y0; y <= min(y1, uint(l.y) - 1u); y++)
        for (uint x = x0; x <= min(x1, uint(l.x) - 1u); x++)
            farthest = max(farthest, t[uint(l.z) + y * uint(l.x) + x]);
    return nearest > double(farthest) + double(u_Epsilon) ? 2 : 1;
}

void main()
{
    uint i = gl_GlobalInvocationID.x;
    if (i >= u_Count)
        return;
    if (u_Phase == 0)
    {
        bool hidden = Test(uintBitsToFloat(boxes[i * 2u].xyz), uintBitsToFloat(boxes[i * 2u + 1u].xyz)) == 2;
        visible[i] = hidden ? 0u : 1u;
        if (hidden)
            atomicAdd(counters[0], 1u);
        return;
    }
    uvec4 info = draws[i];
    uint base = commands[i * 5u + 4u], count = 0u;
    for (uint r = info.x; r < info.x + info.y; r++)
    {
        if (visible[r] == 0u)
            continue;
        if (info.z != 0u)
        {
            uint from = boxes[r * 2u + 1u].w, to = base + count;
            if (from != to)
                for (uint k = 0u; k < 26u; k++)
                    records[to * 26u + k] = records[from * 26u + k];
        }
        count++;
    }
    commands[i * 5u + 1u] = count;
    if (count == 0u)
        atomicAdd(counters[1], 1u);
}
)";

        struct GPUState
        {
            bool Tried = false, Supported = false, ShutDown = false;
            GLuint PyramidProgram = 0, TestProgram = 0, Counters = 0;
        };
        GPUState s_GPU;

        GLuint CompileCompute(const char* body, const char* name)
        {
            const std::string source = ComputeHeader() + body;
            const char* text = source.c_str();
            GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
            glShaderSource(shader, 1, &text, nullptr);
            glCompileShader(shader);
            GLint ok = 0;
            glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
            if (!ok)
            {
                char log[2048]{};
                glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
                ZM_CORE_WARN("Occlusion culling: the {} compute shader did not compile ({}); the readback path is used", name, log);
                glDeleteShader(shader);
                return 0;
            }
            GLuint program = GL::CreateProgram();
            glAttachShader(program, shader);
            glLinkProgram(program);
            glDeleteShader(shader);
            glGetProgramiv(program, GL_LINK_STATUS, &ok);
            if (!ok)
            {
                char log[2048]{};
                glGetProgramInfoLog(program, sizeof(log), nullptr, log);
                ZM_CORE_WARN("Occlusion culling: the {} compute program did not link ({}); the readback path is used", name, log);
                GL::DeleteProgram(program);
                return 0;
            }
            return program;
        }

        // Binds a program for a dispatch and gives the previous one back on destruction.
        struct ProgramScope
        {
            GLint Previous = 0;
            explicit ProgramScope(GLuint program)
            {
                glGetIntegerv(GL_CURRENT_PROGRAM, &Previous);
                glUseProgram(program);
            }
            ~ProgramScope() { glUseProgram(GLuint(Previous)); }
        };

        uint32_t Groups(uint32_t count, uint32_t size) { return (count + size - 1) / size; }
    }

    bool GPUOcclusion::IsSupported()
    {
        if (s_GPU.Tried)
            return s_GPU.Supported;
        s_GPU.Tried = true;
        s_GPU.ShutDown = false;
        const bool compute = GLAD_GL_VERSION_4_3 || (GLAD_GL_ARB_compute_shader && GLAD_GL_ARB_shader_storage_buffer_object);
        const bool baseInstance = GLAD_GL_VERSION_4_2 || GLAD_GL_ARB_base_instance;
        if (!compute || !baseInstance || !GLAD_GL_VERSION_4_0 || !glDispatchCompute || !glDrawElementsIndirect || !glUniformMatrix4dv)
        {
            ZM_CORE_INFO("Occlusion culling: no compute shaders on this context; the depth pyramid is read back (a GPU sync point)");
            return false;
        }
        s_GPU.PyramidProgram = CompileCompute(s_PyramidCS, "pyramid");
        s_GPU.TestProgram = s_GPU.PyramidProgram ? CompileCompute(s_TestCS, "test") : 0;
        if (!s_GPU.TestProgram)
        {
            if (s_GPU.PyramidProgram)
                GL::DeleteProgram(s_GPU.PyramidProgram);
            s_GPU.PyramidProgram = 0;
            return false;
        }
        GL::GenBuffers(1, &s_GPU.Counters);
        glBindBuffer(GL_COPY_WRITE_BUFFER, s_GPU.Counters);
        glBufferData(GL_COPY_WRITE_BUFFER, 16, nullptr, GL_DYNAMIC_COPY);
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        s_GPU.Supported = true;
        return true;
    }

    uint64_t GPUOcclusion::GetPyramidBytes(uint32_t pixelWidth, uint32_t pixelHeight)
    {
        std::array<glm::ivec4, MaxPyramidLevels> levels{};
        const uint32_t count = PyramidLayout(pixelWidth, pixelHeight, levels);
        if (count == 0)
            return 0;
        return (uint64_t(levels[count - 1].z) + uint64_t(levels[count - 1].x) * uint64_t(levels[count - 1].y)) * sizeof(float);
    }

    bool GPUOcclusion::BuildPyramid(uint32_t level0Texture, uint32_t pixelWidth, uint32_t pixelHeight, uint32_t levelsBuffer)
    {
        std::array<glm::ivec4, MaxPyramidLevels> levels{};
        const uint32_t count = PyramidLayout(pixelWidth, pixelHeight, levels);
        if (!IsSupported() || count == 0 || !level0Texture || !levelsBuffer)
            return false;
        ProgramScope scope(s_GPU.PyramidProgram);
        const GLuint program = s_GPU.PyramidProgram;
        GLint active = 0, bound = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glActiveTexture(GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
        glBindTexture(GL_TEXTURE_2D, level0Texture);
        glUniform1i(glGetUniformLocation(program, "u_Level0"), 0);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, levelsBuffer);
        const GLint mode = glGetUniformLocation(program, "u_Mode"), source = glGetUniformLocation(program, "u_Source"),
                    target = glGetUniformLocation(program, "u_Target");
        for (uint32_t level = 0; level < count; level++)
        {
            glUniform1i(mode, level == 0 ? 0 : 1);
            if (level > 0)
                glUniform4iv(source, 1, &levels[level - 1].x);
            glUniform4iv(target, 1, &levels[level].x);
            glDispatchCompute(Groups(uint32_t(levels[level].x), 8), Groups(uint32_t(levels[level].y), 8), 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
        glBindTexture(GL_TEXTURE_2D, GLuint(bound));
        glActiveTexture(GLenum(active));
        return true;
    }

    bool GPUOcclusion::Test(const OcclusionDrawList& list, const glm::mat4& viewProjection, uint32_t pixelWidth, uint32_t pixelHeight,
                            const TestBuffers& b)
    {
        std::array<glm::ivec4, MaxPyramidLevels> levels{};
        const uint32_t levelCount = PyramidLayout(pixelWidth, pixelHeight, levels);
        if (!IsSupported() || list.IsEmpty() || !b.Levels || !b.Boxes || !b.Draws || !b.Commands || !b.Visible || !b.Packed)
            return false;
        auto upload = [](GLuint buffer, const void* data, size_t bytes) {
            if (!bytes)
                return;
            glBindBuffer(GL_COPY_WRITE_BUFFER, buffer);
            glBufferSubData(GL_COPY_WRITE_BUFFER, 0, GLsizeiptr(bytes), data);
        };
        upload(b.Boxes, list.GetBoxes().data(), list.GetBoxes().size() * sizeof(glm::vec4));
        upload(b.Draws, list.GetDraws().data(), list.GetDraws().size() * sizeof(glm::uvec4));
        upload(b.Commands, list.GetCommands().data(), list.GetCommands().size() * sizeof(OcclusionDrawCommand));
        upload(b.Packed, list.GetInstances().data(), list.GetInstances().size() * sizeof(float));
        const uint32_t zero[4] = {};
        const GLuint counters = b.Counters ? b.Counters : s_GPU.Counters;
        upload(counters, zero, sizeof(zero));
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);

        ProgramScope scope(s_GPU.TestProgram);
        const GLuint program = s_GPU.TestProgram;
        const GLuint bindings[] = { b.Levels, b.Boxes, b.Draws, b.Commands, b.Visible, b.Packed, counters };
        for (GLuint i = 0; i < 7; i++)
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, bindings[i]);
        const glm::dmat4 vp(viewProjection);
        glUniformMatrix4dv(glGetUniformLocation(program, "u_ViewProjection"), 1, GL_FALSE, &vp[0][0]);
        glUniform2i(glGetUniformLocation(program, "u_Pixels"), GLint(pixelWidth), GLint(pixelHeight));
        glUniform1i(glGetUniformLocation(program, "u_LevelCount"), GLint(levelCount));
        glUniform4iv(glGetUniformLocation(program, "u_Levels[0]"), GLsizei(MaxPyramidLevels), &levels[0].x);
        glUniform1f(glGetUniformLocation(program, "u_Epsilon"), HiZBuffer::DepthEpsilon);
        const GLint phase = glGetUniformLocation(program, "u_Phase"), count = glGetUniformLocation(program, "u_Count");
        glUniform1i(phase, 0);
        glUniform1ui(count, list.GetRecordCount());
        glDispatchCompute(Groups(list.GetRecordCount(), 64), 1, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glUniform1i(phase, 1);
        glUniform1ui(count, list.GetDrawCount());
        glDispatchCompute(Groups(list.GetDrawCount(), 64), 1, 1);
        // (No barrier after the last dispatch: the caller's render graph puts one after its compute pass, with the bits
        // of the passes that use the commands, the visibility and the packed instances.)
        for (GLuint i = 0; i < 7; i++)
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, 0);
        return true;
    }

    void GPUOcclusion::DrawIndirect(const Ref<VertexArray>& vertexArray, uint32_t commandBuffer, uint32_t command)
    {
        vertexArray->Bind();
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, commandBuffer);
        glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, reinterpret_cast<const void*>(uintptr_t(command) * sizeof(OcclusionDrawCommand)));
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    }

    bool GPUOcclusion::ReadBuffer(uint32_t buffer, void* out, uint64_t bytes)
    {
        if (!buffer || !out || bytes == 0)
            return false;
        glBindBuffer(GL_COPY_READ_BUFFER, buffer);
        glGetBufferSubData(GL_COPY_READ_BUFFER, 0, GLsizeiptr(bytes), out);
        glBindBuffer(GL_COPY_READ_BUFFER, 0);
        return true;
    }

    uint32_t GPUOcclusion::GetCounterBuffer() { return IsSupported() ? s_GPU.Counters : 0; }

    void GPUOcclusion::Shutdown()
    {
        if (s_GPU.PyramidProgram)
            GL::DeleteProgram(s_GPU.PyramidProgram);
        if (s_GPU.TestProgram)
            GL::DeleteProgram(s_GPU.TestProgram);
        if (s_GPU.Counters)
            GL::DeleteBuffers(1, &s_GPU.Counters);
        s_GPU = GPUState{};
        s_GPU.ShutDown = true;
    }

    bool GPUOcclusion::IsShutDown() { return s_GPU.ShutDown; }

    // ------------------------------------------------------------------ the asynchronous readback (GPU path)

    struct OcclusionReadback
    {
        struct Slot
        {
            GLuint Pixels = 0, Counters = 0;
            GLsync Fence = nullptr;
            uint64_t Bytes = 0, Frame = 0;
            uint32_t Width = 0, Height = 0, Candidates = 0, Tested = 0;
            glm::mat4 ViewProjection{ 1.0f };
        };
        std::array<Slot, 3> Slots;
        uint64_t Frame = 0;
        std::vector<float> Scratch;
        ~OcclusionReadback()
        {
            if (GPUOcclusion::IsShutDown())
                return; // (the context is gone: so are its objects)
            for (Slot& s : Slots)
            {
                if (s.Fence)
                    GL::DeleteSync(s.Fence);
                if (s.Pixels)
                    GL::DeleteBuffers(1, &s.Pixels);
                if (s.Counters)
                    GL::DeleteBuffers(1, &s.Counters);
            }
        }
    };

    void OcclusionHistory::QueueReadback(uint32_t level0Framebuffer, uint32_t pixelWidth, uint32_t pixelHeight, const glm::mat4& viewProjection,
                                         uint32_t candidates, uint32_t tested)
    {
        const glm::uvec2 base = HiZBuffer::GetBaseSize(pixelWidth, pixelHeight);
        if (!level0Framebuffer || base.x == 0 || base.y == 0)
            return;
        if (!Readback)
            Readback = std::make_shared<OcclusionReadback>();
        OcclusionReadback& r = *Readback;
        r.Frame++;
        OcclusionReadback::Slot* slot = nullptr;
        for (auto& s : r.Slots)
            if (!s.Fence)
            {
                slot = &s;
                break;
            }
        if (!slot)
            return; // every slot still in flight: this frame's pyramid is not kept (the next one will be)
        const uint64_t bytes = uint64_t(base.x) * base.y * sizeof(float);
        if (!slot->Pixels)
        {
            GL::GenBuffers(1, &slot->Pixels);
            GL::GenBuffers(1, &slot->Counters);
            glBindBuffer(GL_COPY_WRITE_BUFFER, slot->Counters);
            glBufferData(GL_COPY_WRITE_BUFFER, 16, nullptr, GL_STREAM_READ);
        }
        glBindBuffer(GL_PIXEL_PACK_BUFFER, slot->Pixels);
        if (slot->Bytes < bytes)
        {
            glBufferData(GL_PIXEL_PACK_BUFFER, GLsizeiptr(bytes), nullptr, GL_STREAM_READ);
            slot->Bytes = bytes;
        }
        GLint read = 0;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, level0Framebuffer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, GLsizei(base.x), GLsizei(base.y), GL_RED, GL_FLOAT, nullptr); // into the pixel buffer: no wait
        glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        if (const GLuint counters = GPUOcclusion::GetCounterBuffer())
        {
            glBindBuffer(GL_COPY_READ_BUFFER, counters);
            glBindBuffer(GL_COPY_WRITE_BUFFER, slot->Counters);
            glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, 16);
            glBindBuffer(GL_COPY_READ_BUFFER, 0);
        }
        glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
        slot->Fence = GL::FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        slot->Frame = r.Frame;
        slot->Width = pixelWidth;
        slot->Height = pixelHeight;
        slot->ViewProjection = viewProjection;
        slot->Candidates = candidates;
        slot->Tested = tested;
    }

    void OcclusionHistory::PollReadback()
    {
        if (!Readback)
            return;
        OcclusionReadback& r = *Readback;
        OcclusionReadback::Slot* newest = nullptr;
        for (auto& s : r.Slots)
        {
            if (!s.Fence)
                continue;
            const GLenum state = glClientWaitSync(s.Fence, 0, 0); // never waits
            if (state != GL_ALREADY_SIGNALED && state != GL_CONDITION_SATISFIED)
                continue;
            GL::DeleteSync(s.Fence);
            s.Fence = nullptr;
            if (!newest || s.Frame > newest->Frame)
                newest = &s;
        }
        if (!newest)
            return;
        const glm::uvec2 base = HiZBuffer::GetBaseSize(newest->Width, newest->Height);
        r.Scratch.resize(size_t(base.x) * base.y);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, newest->Pixels);
        glGetBufferSubData(GL_PIXEL_PACK_BUFFER, 0, GLsizeiptr(r.Scratch.size() * sizeof(float)), r.Scratch.data());
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        uint32_t counts[4] = {};
        GPUOcclusion::ReadBuffer(newest->Counters, counts, sizeof(counts));
        Previous.Build(newest->Width, newest->Height, r.Scratch);
        ViewProjection = newest->ViewProjection;
        LastCulled = counts[0];
        LastCulledDraws = counts[1];
        LastTested = newest->Tested;
        LastCandidates = newest->Candidates;
        LastLatency = uint32_t(r.Frame - newest->Frame);
        Arrived = true;
    }

    void OcclusionHistory::Reset()
    {
        Previous.Clear();
        Frame = 0;
        SkipFrames = 0;
        LastCulled = LastCulledDraws = LastTested = LastCandidates = LastLatency = 0;
        Arrived = false;
        Readback.reset();
    }
}
