#include "Zamin/Renderer/OcclusionCulling.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Renderer/Framebuffer.h"
#include "Zamin/Renderer/RenderCommand.h"
#include "Zamin/Renderer/Shader.h"

#include <glad/glad.h>

#include <algorithm>
#include <cmath>
#include <limits>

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
        GLint active = 0, bound = 0, read = 0;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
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

        // The readback: the GPU finishes the passes before it here (the price of a current-frame pyramid).
        s_Readback.resize(size_t(base.x) * base.y);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.GetRendererID());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glReadPixels(0, 0, GLsizei(base.x), GLsizei(base.y), GL_RED, GL_FLOAT, s_Readback.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));

        glColorMask(mask[0], mask[1], mask[2], mask[3]);
        if (blend) glEnable(GL_BLEND);
        if (depth) glEnable(GL_DEPTH_TEST);
        if (cull) glEnable(GL_CULL_FACE);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        out.Build(pixelWidth, pixelHeight, s_Readback);
        return out.IsValid();
    }

    void HiZBuilder::Shutdown()
    {
        s_ReduceShader.reset();
        s_ReduceFailed = false;
        s_Readback = {};
    }

}
