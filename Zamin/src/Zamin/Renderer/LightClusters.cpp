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
        Prepare(view, projection, lights);
        Assign();
        m_Stats.CPUMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    void LightClusterGrid::Prepare(const glm::mat4& view, const glm::mat4& projection, std::span<const ClusterLight> lights)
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
        m_Candidates.assign(lights.size(), ClusterCandidate{});
        m_Bounds.resize(clusterCount);
        m_Prepared = false;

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
        m_Prepared = true;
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

        // Every light's candidates: the slices and tiles its view-space box can reach (one more on each side); Assign
        // (or the GPU) then tests the sphere against each candidate cluster's box.
        const glm::vec2 tiles = { float(m_TilesX), float(m_TilesY) };
        for (uint32_t i = 0; i < lights.size(); i++)
        {
            ClusterCandidate& cand = m_Candidates[i];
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
            if (x0 > x1 || y0 > y1 || z0 > z1)
                continue;
            cand.Center = c;
            cand.ReachSquared = (r * 1.0001f + 1e-5f) * (r * 1.0001f + 1e-5f);
            cand.Min = { uint8_t(x0), uint8_t(y0), uint8_t(z0) };
            cand.Max = { uint8_t(x1), uint8_t(y1), uint8_t(z1) };
            cand.Valid = true;
        }
        m_Stats.CPUMilliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    bool LightClusterGrid::Touches(const ClusterCandidate& cand, uint32_t cluster) const
    {
        // (The same operations in the same order as the GPU's test: no fused multiply-add on either side.)
        const AABB& box = m_Bounds[cluster];
        const glm::vec3 d = cand.Center - glm::clamp(cand.Center, box.Min, box.Max);
        const float distance = d.x * d.x + d.y * d.y + d.z * d.z;
        return !(distance > cand.ReachSquared);
    }

    void LightClusterGrid::FinishLists(bool fromPairs)
    {
        const uint32_t clusterCount = GetClusterCount();
        // The lists, one after another in cluster order; each in ascending light order.
        uint32_t offset = 0;
        for (uint32_t k = 0; k < clusterCount; k++)
        {
            m_Offsets[k] = offset;
            offset += m_Counts[k];
            m_Stats.UsedClusters += m_Counts[k] ? 1 : 0;
            m_Stats.MaxPerCluster = std::max(m_Stats.MaxPerCluster, m_Counts[k]);
        }
        m_Stats.References = offset;
        if (!fromPairs)
            return;
        m_Indices.resize(offset);
        std::vector<uint32_t>& fill = m_Counts; // reused as the fill position, then restored
        std::fill(fill.begin(), fill.end(), 0u);
        for (uint64_t pair : m_Pairs)
        {
            const uint32_t cluster = uint32_t(pair >> 32);
            m_Indices[m_Offsets[cluster] + fill[cluster]++] = uint32_t(pair & 0xffffffffu);
        }
    }

    void LightClusterGrid::Assign()
    {
        const auto start = std::chrono::steady_clock::now();
        if (!m_Prepared)
            return;
        // Every light into the candidate clusters its sphere touches (light by light: the pairs are in light order).
        for (uint32_t i = 0; i < m_Candidates.size(); i++)
        {
            const ClusterCandidate& cand = m_Candidates[i];
            if (!cand.Valid)
                continue;
            bool any = false;
            for (int z = cand.Min.z; z <= cand.Max.z; z++)
                for (int y = cand.Min.y; y <= cand.Max.y; y++)
                    for (int x = cand.Min.x; x <= cand.Max.x; x++)
                    {
                        const uint32_t cluster = GetClusterIndex(uint32_t(x), uint32_t(y), uint32_t(z));
                        if (!Touches(cand, cluster))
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
        FinishLists(true);
        m_Stats.CPUMilliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    }

    void LightClusterGrid::AssignPerCluster()
    {
        if (!m_Prepared)
            return;
        // The GPU's way: each cluster on its own walks every light in order (count, a prefix sum, fill).
        const uint32_t clusterCount = GetClusterCount();
        std::vector<uint8_t> visible(m_Candidates.size(), 0);
        auto inside = [&](const ClusterCandidate& cand, uint32_t x, uint32_t y, uint32_t z) {
            return cand.Valid && x >= cand.Min.x && x <= cand.Max.x && y >= cand.Min.y && y <= cand.Max.y && z >= cand.Min.z && z <= cand.Max.z;
        };
        std::vector<uint32_t> found(clusterCount, 0);
        for (uint32_t z = 0; z < m_Slices; z++)
            for (uint32_t y = 0; y < m_TilesY; y++)
                for (uint32_t x = 0; x < m_TilesX; x++)
                {
                    const uint32_t cluster = GetClusterIndex(x, y, z);
                    uint32_t n = 0;
                    for (uint32_t i = 0; i < m_Candidates.size(); i++)
                        if (inside(m_Candidates[i], x, y, z) && Touches(m_Candidates[i], cluster))
                            n++;
                    found[cluster] = n;
                    m_Counts[cluster] = std::min(n, MaxLightsPerCluster);
                }
        // The prefix sum, the global limit cutting the last lists.
        uint32_t offset = 0;
        for (uint32_t k = 0; k < clusterCount; k++)
        {
            const uint32_t room = offset < m_MaxReferences ? m_MaxReferences - offset : 0u;
            const uint32_t kept = std::min(m_Counts[k], room);
            m_Stats.Overflow += found[k] - kept;
            m_Counts[k] = kept;
            offset += kept;
        }
        FinishLists(false);
        m_Indices.assign(m_Stats.References, 0u);
        for (uint32_t z = 0; z < m_Slices; z++)
            for (uint32_t y = 0; y < m_TilesY; y++)
                for (uint32_t x = 0; x < m_TilesX; x++)
                {
                    const uint32_t cluster = GetClusterIndex(x, y, z);
                    uint32_t n = 0;
                    for (uint32_t i = 0; i < m_Candidates.size() && n < m_Counts[cluster]; i++)
                        if (inside(m_Candidates[i], x, y, z) && Touches(m_Candidates[i], cluster))
                        {
                            m_Indices[m_Offsets[cluster] + n++] = i;
                            visible[i] = 1;
                        }
                }
        for (uint8_t v : visible)
            m_Stats.VisibleLights += v;
    }

    uint64_t LightClusterGrid::GetReferenceBound() const
    {
        uint64_t total = 0;
        for (const ClusterCandidate& cand : m_Candidates)
            if (cand.Valid)
                total += uint64_t(cand.Max.x - cand.Min.x + 1) * uint64_t(cand.Max.y - cand.Min.y + 1) * uint64_t(cand.Max.z - cand.Min.z + 1);
        return std::min<uint64_t>(total, std::min<uint64_t>(m_MaxReferences, uint64_t(GetClusterCount()) * MaxLightsPerCluster));
    }

    void LightClusterGrid::PackGPUSliceLists(std::vector<glm::uvec4>& out) const
    {
        std::vector<uint32_t> first(size_t(m_Slices) + 1, 0u);
        if (m_Prepared)
            for (const ClusterCandidate& cand : m_Candidates)
                if (cand.Valid)
                    for (uint32_t z = cand.Min.z; z <= uint32_t(cand.Max.z) && z < m_Slices; z++)
                        first[z + 1]++;
        for (uint32_t z = 0; z < m_Slices; z++)
            first[z + 1] += first[z];
        for (uint32_t z = 0; z < m_Slices; z++)
            out.push_back({ first[z], first[z + 1] - first[z], 0u, 0u });
        const uint32_t total = first[m_Slices];
        const size_t list = out.size();
        out.resize(list + (total + 3) / 4, glm::uvec4(0u));
        std::vector<uint32_t> next(first.begin(), first.end() - 1);
        for (uint32_t i = 0; m_Prepared && i < uint32_t(m_Candidates.size()); i++)
        {
            const ClusterCandidate& cand = m_Candidates[i];
            if (!cand.Valid)
                continue;
            for (uint32_t z = cand.Min.z; z <= uint32_t(cand.Max.z) && z < m_Slices; z++)
            {
                const uint32_t k = next[z]++;
                out[list + k / 4][k % 4] = i;
            }
        }
    }

    void LightClusterGrid::PackGPUInput(std::vector<glm::uvec4>& out) const
    {
        out.clear();
        if (!m_Prepared)
            return;
        out.reserve(size_t(GetClusterCount()) * 2 + m_Candidates.size() * 2);
        for (const AABB& box : m_Bounds)
        {
            out.push_back(glm::floatBitsToUint(glm::vec4(box.Min, 0.0f)));
            out.push_back(glm::floatBitsToUint(glm::vec4(box.Max, 0.0f)));
        }
        for (const ClusterCandidate& cand : m_Candidates)
        {
            out.push_back(glm::floatBitsToUint(glm::vec4(cand.Center, cand.ReachSquared)));
            if (!cand.Valid)
            {
                out.push_back({ 1u, 0u, 0u, 0u }); // an empty range (x0 1 > x1 0)
                continue;
            }
            out.push_back({ uint32_t(cand.Min.x) | uint32_t(cand.Max.x) << 8 | uint32_t(cand.Min.y) << 16 | uint32_t(cand.Max.y) << 24,
                            uint32_t(cand.Min.z) | uint32_t(cand.Max.z) << 8, 0u, 0u });
        }
    }

}
