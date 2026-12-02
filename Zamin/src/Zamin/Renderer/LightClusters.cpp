#include "Zamin/Renderer/LightClusters.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace Zamin {

    void LightClusterGrid::SetDimensions(uint32_t tilesX, uint32_t tilesY, uint32_t slices)
    {
        m_TilesX = std::clamp<uint32_t>(tilesX, 1, 64);
        m_TilesY = std::clamp<uint32_t>(tilesY, 1, 64);
        m_Slices = std::clamp<uint32_t>(slices, 1, 64);
    }

    namespace {
        glm::uvec3 s_RendererDimensions{ LightClusterGrid::DefaultTilesX, LightClusterGrid::DefaultTilesY, LightClusterGrid::DefaultSlices };
    }

    void LightClusterGrid::SetRendererDimensions(uint32_t tilesX, uint32_t tilesY, uint32_t slices)
    {
        s_RendererDimensions = glm::clamp(glm::uvec3(tilesX, tilesY, slices), glm::uvec3(1u), glm::uvec3(64u));
    }

    glm::uvec3 LightClusterGrid::GetRendererDimensions() { return s_RendererDimensions; }

    int LightClusterGrid::GetSlice(float viewDepth) const
    {
        const float v = m_Logarithmic ? std::log(std::max(viewDepth, 1e-6f)) : viewDepth;
        const float s = std::floor(v * m_SliceScale + m_SliceBias);
        if (!(s > 0.0f)) // (NaN too)
            return 0;
        return int(std::min(s, float(m_Slices - 1)));
    }

    glm::ivec2 LightClusterGrid::GetTile(const glm::vec2& ndc) const
    {
        const glm::vec2 rel = ndc * 0.5f + 0.5f;
        const int x = int(std::floor(rel.x * float(m_TilesX))), y = int(std::floor(rel.y * float(m_TilesY)));
        return { std::clamp(x, 0, int(m_TilesX) - 1), std::clamp(y, 0, int(m_TilesY) - 1) };
    }

    uint32_t LightClusterGrid::GetClusterIndex(const glm::vec2& ndc, float viewDepth) const
    {
        const glm::ivec2 tile = GetTile(ndc);
        return GetClusterIndex(uint32_t(tile.x), uint32_t(tile.y), uint32_t(GetSlice(viewDepth)));
    }

    std::span<const uint32_t> LightClusterGrid::GetLights(uint32_t cluster) const
    {
        if (cluster >= m_Counts.size())
            return {};
        return { m_Indices.data() + m_Offsets[cluster], m_Counts[cluster] };
    }

    void LightClusterGrid::Build(const glm::mat4& view, const glm::mat4& projection, std::span<const ClusterLight> lights)
    {
        const auto start = std::chrono::steady_clock::now();
        const uint32_t clusterCount = GetClusterCount();
        m_Stats = {};
        m_Stats.Lights = uint32_t(lights.size());
        m_Stats.Clusters = clusterCount;
        m_Counts.assign(clusterCount, 0);
        m_Offsets.assign(clusterCount, 0);
        m_Indices.clear();
        m_Pairs.clear();

        // The camera's depth range (OpenGL clip space; glm's perspective / ortho with or without a jitter).
        m_Logarithmic = projection[3][3] == 0.0f;
        float camNear, camFar;
        if (m_Logarithmic)
        {
            camNear = projection[3][2] / (projection[2][2] - 1.0f);
            camFar = std::abs(projection[2][2] + 1.0f) > 1e-7f ? projection[3][2] / (projection[2][2] + 1.0f) : std::numeric_limits<float>::infinity();
        }
        else
        {
            camNear = (projection[3][2] + 1.0f) / projection[2][2];
            camFar = (projection[3][2] - 1.0f) / projection[2][2];
        }
        if (!std::isfinite(camNear) || !(camFar > camNear))
        {
            m_Stats.CPUMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            return;
        }
        if (m_Logarithmic)
            camNear = std::max(camNear, 1e-4f);

        // The slices end at the farthest depth a light reaches (none past the far plane): no fragment beyond it is lit.
        float reach = camNear;
        for (const ClusterLight& light : lights)
        {
            const float depth = -(view * glm::vec4(light.Position, 1.0f)).z, r = std::max(light.Range, 0.0f);
            if (depth + r > camNear && depth - r < camFar)
                reach = std::max(reach, depth + r);
        }
        m_Near = camNear;
        m_Far = std::min(camFar, std::max(reach, m_Logarithmic ? camNear * 2.0f : camNear + 1e-3f));
        const float slices = float(m_Slices);
        if (m_Logarithmic)
        {
            m_SliceScale = slices / std::log(m_Far / m_Near);
            m_SliceBias = -std::log(m_Near) * m_SliceScale;
        }
        else
        {
            m_SliceScale = slices / (m_Far - m_Near);
            m_SliceBias = -m_Near * m_SliceScale;
        }

        // Each cluster's box in view space: the corners of its tile at its slice's near and far depth, a little wider
        // (a fragment on a boundary, the shader's own rounding).
        const glm::dmat4 inverse = glm::inverse(glm::dmat4(projection));
        auto unproject = [&](double ndcX, double ndcY, double depth) {
            const double zc = double(projection[2][2]) * -depth + double(projection[3][2]);
            const double wc = double(projection[2][3]) * -depth + double(projection[3][3]);
            const glm::dvec4 v = inverse * glm::dvec4(ndcX, ndcY, zc / wc, 1.0);
            return glm::dvec3(v) / v.w;
        };
        // A slice's depth range, widened: x 1.002 for logarithmic slices, a hundredth of a slice for even ones.
        const double thickness = (double(m_Far) - double(m_Near)) / m_Slices;
        auto boundary = [&](uint32_t k) {
            const double t = (double(k) - double(m_SliceBias)) / double(m_SliceScale);
            return m_Logarithmic ? std::exp(t) : t;
        };
        auto lowDepth = [&](uint32_t z) {
            if (m_Logarithmic)
                return z == 0 ? double(m_Near) * 0.5 : boundary(z) * 0.998;
            return z == 0 ? double(m_Near) - thickness : boundary(z) - thickness * 0.01 - 1e-4;
        };
        auto highDepth = [&](uint32_t z) {
            const double d = z + 1 >= m_Slices ? double(m_Far) : boundary(z + 1);
            return m_Logarithmic ? d * 1.002 : d + thickness * 0.01 + 1e-4;
        };
        m_Bounds.resize(clusterCount);
        for (uint32_t z = 0; z < m_Slices; z++)
        {
            const double d0 = lowDepth(z), d1 = highDepth(z);
            const float margin = float(std::max(std::abs(d0), std::abs(d1))) * 0.002f + 1e-4f;
            // At a fixed depth the unprojection is affine in the NDC: three unprojections a depth, then plain sums.
            glm::dvec3 base[2], ex[2], ey[2];
            for (int k = 0; k < 2; k++)
            {
                const double d = k == 0 ? d0 : d1;
                base[k] = glm::dvec3(unproject(0.0, 0.0, d));
                ex[k] = glm::dvec3(unproject(1.0, 0.0, d)) - base[k];
                ey[k] = glm::dvec3(unproject(0.0, 1.0, d)) - base[k];
            }
            for (uint32_t y = 0; y < m_TilesY; y++)
                for (uint32_t x = 0; x < m_TilesX; x++)
                {
                    const double x0 = -1.0 + 2.0 * x / m_TilesX - 1e-3, x1 = -1.0 + 2.0 * (x + 1) / m_TilesX + 1e-3;
                    const double y0 = -1.0 + 2.0 * y / m_TilesY - 1e-3, y1 = -1.0 + 2.0 * (y + 1) / m_TilesY + 1e-3;
                    glm::dvec3 lo(std::numeric_limits<double>::max()), hi(-std::numeric_limits<double>::max());
                    for (int k = 0; k < 2; k++)
                        for (double nx : { x0, x1 })
                            for (double ny : { y0, y1 })
                            {
                                const glm::dvec3 p = base[k] + ex[k] * nx + ey[k] * ny;
                                lo = glm::min(lo, p);
                                hi = glm::max(hi, p);
                            }
                    m_Bounds[GetClusterIndex(x, y, z)] = { glm::vec3(lo) - glm::vec3(margin), glm::vec3(hi) + glm::vec3(margin) };
                }
        }

        // Every light into the clusters its sphere touches: the slices and tiles its view-space box can reach (one more
        // on each side), then the sphere against each cluster's box.
        const glm::vec2 tiles = { float(m_TilesX), float(m_TilesY) };
        for (uint32_t i = 0; i < lights.size(); i++)
        {
            const float r = std::max(lights[i].Range, 0.0f);
            const glm::vec3 c = glm::vec3(view * glm::vec4(lights[i].Position, 1.0f));
            const float depth = -c.z;
            if (!std::isfinite(depth) || !std::isfinite(r) || !(depth + r >= lowDepth(0)) || depth - r > highDepth(m_Slices - 1))
                continue;
            const int z0 = std::max(0, GetSlice(std::max(depth - r, m_Near)) - 1);
            const int z1 = std::min(int(m_Slices) - 1, GetSlice(depth + r) + 1);
            int x0 = 0, x1 = int(m_TilesX) - 1, y0 = 0, y1 = int(m_TilesY) - 1;
            if (!m_Logarithmic || depth - r > m_Near)
            {
                // Every corner of the sphere's box is in front of the camera: its projection holds the sphere's.
                glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
                for (int k = 0; k < 8; k++)
                {
                    const glm::vec3 corner(c.x + ((k & 1) ? r : -r), c.y + ((k & 2) ? r : -r), c.z + ((k & 4) ? r : -r));
                    const glm::vec4 clip = projection * glm::vec4(corner, 1.0f);
                    const glm::vec2 ndc = glm::vec2(clip) / clip.w;
                    lo = glm::min(lo, ndc);
                    hi = glm::max(hi, ndc);
                }
                if (hi.x < -1.0f || hi.y < -1.0f || lo.x > 1.0f || lo.y > 1.0f)
                    continue;
                const glm::vec2 a = glm::floor((glm::max(lo, glm::vec2(-1.0f)) * 0.5f + 0.5f) * tiles) - 1.0f;
                const glm::vec2 b = glm::floor((glm::min(hi, glm::vec2(1.0f)) * 0.5f + 0.5f) * tiles) + 1.0f;
                x0 = std::max(0, int(a.x));
                y0 = std::max(0, int(a.y));
                x1 = std::min(int(m_TilesX) - 1, int(b.x));
                y1 = std::min(int(m_TilesY) - 1, int(b.y));
            }
            const float reachSquared = (r * 1.0001f + 1e-5f) * (r * 1.0001f + 1e-5f);
            bool any = false;
            for (int z = z0; z <= z1; z++)
                for (int y = y0; y <= y1; y++)
                    for (int x = x0; x <= x1; x++)
                    {
                        const uint32_t cluster = GetClusterIndex(uint32_t(x), uint32_t(y), uint32_t(z));
                        const AABB& box = m_Bounds[cluster];
                        const glm::vec3 d = c - glm::clamp(c, box.Min, box.Max);
                        if (glm::dot(d, d) > reachSquared)
                            continue;
                        if (m_Counts[cluster] >= MaxLightsPerCluster || m_Pairs.size() >= m_MaxReferences)
                        {
                            m_Stats.Overflow++;
                            continue;
                        }
                        m_Counts[cluster]++;
                        m_Pairs.push_back((uint64_t(cluster) << 32) | i);
                        any = true;
                    }
            m_Stats.VisibleLights += any ? 1 : 0;
        }

        // The lists, one after another in cluster order; each in ascending light order (the pairs are in light order).
        uint32_t offset = 0;
        for (uint32_t k = 0; k < clusterCount; k++)
        {
            m_Offsets[k] = offset;
            offset += m_Counts[k];
            m_Stats.UsedClusters += m_Counts[k] ? 1 : 0;
            m_Stats.MaxPerCluster = std::max(m_Stats.MaxPerCluster, m_Counts[k]);
        }
        m_Indices.resize(offset);
        std::vector<uint32_t>& fill = m_Counts; // reused as the fill position, then restored
        std::fill(fill.begin(), fill.end(), 0u);
        for (uint64_t pair : m_Pairs)
        {
            const uint32_t cluster = uint32_t(pair >> 32);
            m_Indices[m_Offsets[cluster] + fill[cluster]++] = uint32_t(pair & 0xffffffffu);
        }
        m_Stats.References = offset;
        m_Stats.CPUMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

}
