// Large-scene visibility and lighting (docs/Rendering.md#clustered-lights-and-occlusion-culling) without a GPU: the light
// cluster grid against a brute-force oracle (every light that reaches a point is in that point's cluster, in ascending
// order), and the occlusion culling's depth pyramid against a per-pixel oracle (no visible box is ever culled).
#include "TestAssertions.h"
#include <Zamin/Renderer/LightClusters.h>
#include <Zamin/Renderer/OcclusionCulling.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_precision.hpp>

#include <algorithm>
#include <random>
#include <vector>

using namespace Zamin;

namespace {
    // A world point at `ndc` and view depth `depth` for this camera (the inverse of what the shader sees).
    glm::vec3 PointAt(const glm::mat4& view, const glm::mat4& projection, glm::vec2 ndc, float depth)
    {
        const glm::dmat4 p(projection);
        const double zc = p[2][2] * -double(depth) + p[3][2], wc = p[2][3] * -double(depth) + p[3][3];
        glm::dvec4 v = glm::inverse(p) * glm::dvec4(ndc.x, ndc.y, zc / wc, 1.0);
        v /= v.w;
        return glm::vec3(glm::inverse(glm::dmat4(view)) * v);
    }

    struct Camera
    {
        glm::mat4 View, Projection;
        float Near, Far;
    };

    Camera RandomCamera(std::mt19937& rng, bool perspective)
    {
        std::uniform_real_distribution<float> u(-1.0f, 1.0f);
        const glm::vec3 eye(u(rng) * 50.0f, 2.0f + u(rng) * 10.0f, u(rng) * 50.0f);
        const glm::vec3 target = eye + glm::vec3(u(rng), u(rng) * 0.4f, u(rng)) * 10.0f + glm::vec3(0.01f, 0.0f, 0.0f);
        Camera c;
        c.View = glm::lookAt(eye, target, glm::vec3(0, 1, 0));
        c.Near = perspective ? 0.05f + (u(rng) + 1.0f) * 0.2f : -5.0f;
        c.Far = perspective ? 200.0f + (u(rng) + 1.0f) * 400.0f : 150.0f;
        if (perspective)
            c.Projection = glm::perspective(glm::radians(40.0f + (u(rng) + 1.0f) * 25.0f), 1.0f + (u(rng) + 1.0f) * 0.5f, c.Near, c.Far);
        else
            c.Projection = glm::ortho(-30.0f, 30.0f, -17.0f, 17.0f, c.Near, c.Far);
        // A temporal AA jitter (sub-pixel offset) on half of them.
        if (u(rng) > 0.0f)
        {
            const glm::vec2 jitter(u(rng) * 0.5f / 960.0f, u(rng) * 0.5f / 540.0f);
            if (perspective)
            {
                c.Projection[2][0] += jitter.x;
                c.Projection[2][1] += jitter.y;
            }
            else
            {
                c.Projection[3][0] += jitter.x;
                c.Projection[3][1] += jitter.y;
            }
        }
        return c;
    }
}

// ------------------------------------------------------------------ clustered lights
TEST(LightClustersMatchABruteForceOracle)
{
    std::mt19937 rng(1234);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f), unit(0.0f, 1.0f);
    uint32_t checkedPoints = 0, reachingPairs = 0;
    for (int trial = 0; trial < 24; trial++)
    {
        const bool perspective = trial % 4 != 3;
        const Camera cam = RandomCamera(rng, perspective);
        const glm::vec3 eye = glm::vec3(glm::inverse(cam.View)[3]);
        std::vector<ClusterLight> lights(1 + rng() % 600);
        for (ClusterLight& l : lights)
        {
            // Around the camera, some behind it, some huge, a few with no range.
            l.Position = eye + glm::vec3(u(rng), u(rng) * 0.3f, u(rng)) * 120.0f;
            const float kind = unit(rng);
            l.Range = kind < 0.05f ? 0.0f : (kind < 0.1f ? 80.0f * unit(rng) : 0.5f + 12.0f * unit(rng));
        }
        LightClusterGrid grid;
        if (trial % 5 == 4)
            grid.SetDimensions(7, 5, 11); // another shape
        grid.Build(cam.View, cam.Projection, lights);
        const LightClusterStats& stats = grid.GetStats();
        CHECK(stats.Lights == lights.size() && stats.Overflow == 0 && stats.Clusters == grid.GetClusterCount());
        CHECK(stats.References == grid.GetIndices().size());
        // Every list in ascending light order (the shader adds them as a plain loop over all lights would).
        for (uint32_t k = 0; k < grid.GetClusterCount(); k++)
        {
            auto list = grid.GetLights(k);
            CHECK(std::is_sorted(list.begin(), list.end()) && std::adjacent_find(list.begin(), list.end()) == list.end());
        }
        // Random points of the view volume, and points on tile and slice boundaries (where rounding decides).
        const float farDepth = std::min(cam.Far, grid.GetFarDepth() * 1.2f);
        for (int i = 0; i < 1500; i++)
        {
            glm::vec2 ndc(u(rng), u(rng));
            float depth = perspective ? cam.Near * std::pow(farDepth / cam.Near, unit(rng)) : cam.Near + (farDepth - cam.Near) * unit(rng);
            if (i % 3 == 1)
                ndc.x = -1.0f + 2.0f * float(rng() % (grid.GetTilesX() + 1)) / float(grid.GetTilesX());
            if (i % 3 == 2)
            {
                const glm::vec3 p = grid.GetSliceParameters();
                const float t = (float(rng() % grid.GetSlices()) - p.y) / p.x;
                depth = p.z > 0.5f ? std::exp(t) : t;
                if (!(depth > cam.Near && depth < cam.Far))
                    continue;
            }
            ndc = glm::clamp(ndc, glm::vec2(-1.0f), glm::vec2(1.0f));
            const glm::vec3 point = PointAt(cam.View, cam.Projection, ndc, depth);
            auto list = grid.GetLights(grid.GetClusterIndex(ndc, depth));
            for (uint32_t l = 0; l < lights.size(); l++)
            {
                // The shader's falloff is 0 at the range and beyond: only a light closer than its range adds light.
                if (glm::length(point - lights[l].Position) >= lights[l].Range)
                    continue;
                reachingPairs++;
                CHECK(std::binary_search(list.begin(), list.end(), l));
            }
            checkedPoints++;
        }
    }
    CHECK(checkedPoints > 20000 && reachingPairs > 1000);
}

TEST(LightClustersSkipLightsOutsideTheViewAndCountTheGrid)
{
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    std::vector<ClusterLight> lights = {
        { { 0, 0, -10 }, 2.0f },   // in front: a handful of clusters
        { { 0, 0, 30 }, 5.0f },    // behind the camera
        { { 400, 0, -10 }, 5.0f }, // far to the side
        { { 0, 0, 0 }, 0.3f },     // around the eye: the near tiles all touch it
    };
    LightClusterGrid grid;
    grid.Build(view, projection, lights);
    const LightClusterStats& s = grid.GetStats();
    CHECK(s.Lights == 4 && s.VisibleLights == 2);
    CHECK(s.Clusters == LightClusterGrid::DefaultTilesX * LightClusterGrid::DefaultTilesY * LightClusterGrid::DefaultSlices);
    CHECK(s.UsedClusters > 0 && s.UsedClusters < s.Clusters / 2 && s.MaxPerCluster <= 2);
    // The slices end at the farthest depth a light reaches (15 m: the one to the side), not at the far plane.
    CHECK(grid.GetFarDepth() > 14.9f && grid.GetFarDepth() < 15.5f);
    for (uint32_t k = 0; k < grid.GetClusterCount(); k++)
        for (uint32_t light : grid.GetLights(k))
            CHECK(light == 0 || light == 3);
    // The centre of the first light is in its cluster; the slice formula is monotonic.
    CHECK(grid.GetLights(grid.GetClusterIndex({ 0, 0 }, 10.0f)).size() >= 1);
    for (float d = 0.1f; d < 12.0f; d *= 1.3f)
        CHECK(grid.GetSlice(d) <= grid.GetSlice(d * 1.3f));
    // No lights: an empty grid.
    grid.Build(view, projection, {});
    CHECK(grid.GetStats().References == 0 && grid.GetLights(0).empty());
    // A cluster takes at most MaxLightsPerCluster lights; the rest are counted, never silently lost.
    std::vector<ClusterLight> crowd(LightClusterGrid::MaxLightsPerCluster + 20, ClusterLight{ { 0, 0, -10 }, 3.0f });
    grid.Build(view, projection, crowd);
    CHECK(grid.GetStats().MaxPerCluster == LightClusterGrid::MaxLightsPerCluster && grid.GetStats().Overflow > 0);
}

TEST(LightClustersGPUWayMatchesTheCPUBuild)
{
    // The GPU build (GPULightClusters) walks the lights per cluster; LightClusterGrid::AssignPerCluster is that on the
    // CPU. On random scenes it lists exactly what the light-major CPU build (Assign) lists: the same offsets, counts,
    // indices and statistics - also with crowded clusters past MaxLightsPerCluster.
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f), unit(0.0f, 1.0f);
    uint64_t compared = 0;
    for (int trial = 0; trial < 16; trial++)
    {
        const Camera cam = RandomCamera(rng, trial % 4 != 3);
        const glm::vec3 eye = glm::vec3(glm::inverse(cam.View)[3]);
        std::vector<ClusterLight> lights(1 + rng() % 500);
        for (ClusterLight& l : lights)
        {
            l.Position = eye + glm::vec3(u(rng), u(rng) * 0.3f, u(rng)) * (trial % 3 == 2 ? 8.0f : 100.0f); // a crowd every third
            const float kind = unit(rng);
            l.Range = kind < 0.05f ? 0.0f : (kind < 0.1f ? 60.0f * unit(rng) : 0.5f + 12.0f * unit(rng));
        }
        LightClusterGrid built, prepared;
        if (trial % 5 == 4)
        {
            built.SetDimensions(7, 5, 11);
            prepared.SetDimensions(7, 5, 11);
        }
        built.Build(cam.View, cam.Projection, lights); // Prepare + Assign
        prepared.Prepare(cam.View, cam.Projection, lights);
        CHECK(prepared.IsPrepared() && prepared.GetCandidates().size() == lights.size());
        LightClusterGrid perCluster = prepared;
        perCluster.AssignPerCluster();
        CHECK(perCluster.GetOffsets() == built.GetOffsets());
        CHECK(perCluster.GetCounts() == built.GetCounts());
        CHECK(perCluster.GetIndices() == built.GetIndices());
        const LightClusterStats &a = built.GetStats(), &b = perCluster.GetStats();
        CHECK(a.References == b.References && a.MaxPerCluster == b.MaxPerCluster && a.Overflow == b.Overflow);
        CHECK(a.UsedClusters == b.UsedClusters && a.VisibleLights == b.VisibleLights && a.Lights == b.Lights);
        // The index buffer the GPU build gets is big enough.
        CHECK(prepared.GetReferenceBound() >= a.References);
        compared += a.References;
        // The input the compute pass reads: per cluster its box, per light its sphere and candidate range.
        std::vector<glm::uvec4> input;
        prepared.PackGPUInput(input);
        CHECK(input.size() == size_t(prepared.GetClusterCount()) * 2 + lights.size() * 2);
        const uint32_t k = prepared.GetClusterCount() / 2;
        CHECK(glm::uintBitsToFloat(input[k * 2].x) == prepared.GetClusterBounds(k).Min.x);
        CHECK(glm::uintBitsToFloat(input[k * 2 + 1].z) == prepared.GetClusterBounds(k).Max.z);
        for (uint32_t i = 0; i < lights.size(); i++)
        {
            const ClusterCandidate& c = prepared.GetCandidates()[i];
            const glm::uvec4 sphere = input[prepared.GetClusterCount() * 2 + i * 2], range = input[prepared.GetClusterCount() * 2 + i * 2 + 1];
            CHECK(glm::uintBitsToFloat(sphere.w) == c.ReachSquared);
            if (c.Valid)
                CHECK(range.x == (uint32_t(c.Min.x) | uint32_t(c.Max.x) << 8 | uint32_t(c.Min.y) << 16 | uint32_t(c.Max.y) << 24) &&
                      range.y == (uint32_t(c.Min.z) | uint32_t(c.Max.z) << 8));
            else
                CHECK(range == glm::uvec4(1u, 0u, 0u, 0u));
        }
        // Each slice's candidates for the GPU build: the lights whose candidate range reaches it, ascending.
        std::vector<glm::uvec4> slices;
        prepared.PackGPUSliceLists(slices);
        const uint32_t sliceCount = prepared.GetSlices();
        for (uint32_t z = 0; z < sliceCount; z++)
        {
            std::vector<uint32_t> expected, got;
            for (uint32_t i = 0; i < lights.size(); i++)
            {
                const ClusterCandidate& c = prepared.GetCandidates()[i];
                if (c.Valid && z >= c.Min.z && z <= c.Max.z)
                    expected.push_back(i);
            }
            for (uint32_t k = slices[z].x; k < slices[z].x + slices[z].y; k++)
                got.push_back(slices[sliceCount + k / 4][k % 4]);
            CHECK(got == expected);
        }
    }
    CHECK(compared > 10000);

    // The global limit: the per-cluster way cuts the last clusters' lists (in cluster order), the light-major way drops
    // light by light - the same number kept and dropped, every kept list a prefix of the full one.
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 16.0f / 9.0f, 0.1f, 500.0f);
    std::vector<ClusterLight> many;
    for (int i = 0; i < 200; i++)
        many.push_back({ { u(rng) * 20.0f, u(rng) * 10.0f, -5.0f - 30.0f * unit(rng) }, 4.0f });
    LightClusterGrid full, limited;
    full.Build(view, projection, many);
    limited.SetMaxReferences(full.GetStats().References / 2);
    limited.Prepare(view, projection, many);
    LightClusterGrid cut = limited;
    cut.AssignPerCluster();
    limited.Assign();
    CHECK(cut.GetStats().References == full.GetStats().References / 2 && limited.GetStats().References == cut.GetStats().References);
    CHECK(cut.GetStats().Overflow == limited.GetStats().Overflow && cut.GetStats().Overflow > 0);
    for (uint32_t k = 0; k < cut.GetClusterCount(); k++)
    {
        auto kept = cut.GetLights(k), all = full.GetLights(k);
        CHECK(kept.size() <= all.size() && std::equal(kept.begin(), kept.end(), all.begin()));
    }
}

// ------------------------------------------------------------------ occlusion culling: the depth pyramid
namespace {
    // A tiny ray caster: the window depth (0 .. 1) where the ray through a pixel centre enters a box, or 2 for a miss.
    struct RayCaster
    {
        glm::dmat4 ViewProjection, Inverse;
        uint32_t Width, Height;

        double EnterDepth(const AABB& box, uint32_t px, uint32_t py) const
        {
            const glm::dvec2 ndc((px + 0.5) / Width * 2.0 - 1.0, (py + 0.5) / Height * 2.0 - 1.0);
            glm::dvec4 a = Inverse * glm::dvec4(ndc, -1.0, 1.0), b = Inverse * glm::dvec4(ndc, 1.0, 1.0);
            const glm::dvec3 from = glm::dvec3(a) / a.w, to = glm::dvec3(b) / b.w, dir = to - from;
            double t0 = 0.0, t1 = 1.0;
            for (int axis = 0; axis < 3; axis++)
            {
                const double lo = box.Min[axis], hi = box.Max[axis];
                if (std::abs(dir[axis]) < 1e-12)
                {
                    if (from[axis] < lo || from[axis] > hi)
                        return 2.0;
                    continue;
                }
                double ta = (lo - from[axis]) / dir[axis], tb = (hi - from[axis]) / dir[axis];
                if (ta > tb)
                    std::swap(ta, tb);
                t0 = std::max(t0, ta);
                t1 = std::min(t1, tb);
                if (t0 > t1)
                    return 2.0;
            }
            const glm::dvec4 clip = ViewProjection * glm::dvec4(from + dir * t0, 1.0);
            return clip.z / clip.w * 0.5 + 0.5;
        }
    };

    // A 24-bit depth buffer's value.
    double Quantize(double depth) { return std::round(std::clamp(depth, 0.0, 1.0) * 16777215.0) / 16777215.0; }
}

TEST(OcclusionPyramidNeverCullsAVisibleBox)
{
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f), unit(0.0f, 1.0f);
    uint32_t visibleBoxes = 0, culledBoxes = 0, falseCulls = 0;
    for (int trial = 0; trial < 16; trial++)
    {
        const bool perspective = trial % 4 != 3;
        const uint32_t width = 120 + rng() % 90, height = 60 + rng() % 60; // odd sizes: partial blocks at the edges
        const Camera cam = RandomCamera(rng, perspective);
        const glm::mat4 viewProjection = cam.Projection * cam.View;
        RayCaster caster{ glm::dmat4(viewProjection), glm::inverse(glm::dmat4(viewProjection)), width, height };
        const glm::mat4 world = glm::inverse(cam.View);
        const glm::vec3 eye(world[3]), forward = -glm::vec3(world[2]), right(world[0]), up(world[1]);
        auto randomBox = [&](float nearest, float farthest, float size) {
            const float depth = nearest + (farthest - nearest) * unit(rng);
            const glm::vec3 c = eye + forward * depth + right * (u(rng) * depth * 0.6f) + up * (u(rng) * depth * 0.4f);
            const glm::vec3 half = glm::vec3(0.2f + unit(rng), 0.2f + unit(rng), 0.2f + unit(rng)) * size;
            return AABB{ c - half, c + half };
        };
        // The occluders: walls near the camera.
        std::vector<AABB> occluders;
        for (int i = 0; i < 30; i++)
            occluders.push_back(randomBox(4.0f, 30.0f, 3.0f + 3.0f * unit(rng)));
        std::vector<float> depth(size_t(width) * height, 1.0f);
        for (uint32_t y = 0; y < height; y++)
            for (uint32_t x = 0; x < width; x++)
            {
                double d = 1.0;
                for (const AABB& o : occluders)
                    d = std::min(d, caster.EnterDepth(o, x, y));
                depth[size_t(y) * width + x] = float(Quantize(d));
            }
        HiZBuffer hiz;
        hiz.BuildFromDepth(width, height, depth);
        CHECK(hiz.IsValid() && hiz.GetLevelWidth(0) == (width + 3) / 4 && hiz.GetLevelWidth(hiz.GetLevelCount() - 1) == 1);
        // Level 0 holds the farthest depth of its 4 x 4 block.
        float block = 0.0f;
        for (uint32_t y = 0; y < 4; y++)
            for (uint32_t x = 0; x < 4; x++)
                block = std::max(block, depth[size_t(y) * width + x]);
        CHECK(hiz.GetTexel(0, 0, 0) == block);

        for (int i = 0; i < 400; i++)
        {
            // Mostly behind the walls, some among them, some crossing the near plane, small and large.
            const AABB box = i % 10 == 0 ? randomBox(-1.0f, 2.0f, 1.0f) : randomBox(2.0f, 80.0f, 0.1f + 2.0f * unit(rng) * unit(rng));
            const bool occluded = hiz.IsOccluded(box, viewProjection);
            // The truth: a pixel where the box's front is nearer than the depth buffer (GL_LESS on 24-bit depth) - among
            // the pixels around the box's corners on the screen (every pixel when a corner is behind the camera).
            glm::ivec2 lo(0), hi(int(width) - 1, int(height) - 1);
            bool inFront = true;
            glm::dvec2 a(1e30), b(-1e30);
            for (int k = 0; k < 8; k++)
            {
                const glm::dvec4 c = caster.ViewProjection * glm::dvec4(glm::dvec3(box.GetCorner(k)), 1.0);
                inFront = inFront && c.w > 1e-6;
                a = glm::min(a, glm::dvec2(c) / c.w);
                b = glm::max(b, glm::dvec2(c) / c.w);
            }
            if (inFront)
            {
                lo = glm::max(lo, glm::ivec2(glm::floor((a * 0.5 + 0.5) * glm::dvec2(width, height))) - 2);
                hi = glm::min(hi, glm::ivec2(glm::ceil((b * 0.5 + 0.5) * glm::dvec2(width, height))) + 2);
            }
            bool visible = false;
            for (int y = lo.y; y <= hi.y && !visible; y++)
                for (int x = lo.x; x <= hi.x && !visible; x++)
                {
                    const double enter = caster.EnterDepth(box, uint32_t(x), uint32_t(y));
                    if (enter <= 1.0 && Quantize(enter) < depth[size_t(y) * width + x])
                        visible = true;
                }
            visibleBoxes += visible ? 1 : 0;
            culledBoxes += occluded ? 1 : 0;
            if (visible && occluded)
                falseCulls++;
        }
    }
    CHECK(falseCulls == 0);
    // ... and it does cull: most hidden boxes are found.
    CHECK(visibleBoxes > 400 && culledBoxes > 2000); // (793 and 4798 of 6400 when written)
}

TEST(OcclusionPyramidEdgeCases)
{
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 2.0f, 0.1f, 100.0f);
    const glm::mat4 vp = projection * view;
    HiZBuffer empty;
    CHECK(!empty.IsValid() && !empty.IsOccluded(AABB{ glm::vec3(-1, -1, -50), glm::vec3(1, 1, -49) }, vp));
    // A wall at 10 m filling the picture (window depth of z = -10).
    const glm::vec4 clip = projection * glm::vec4(0, 0, -10, 1);
    const float wall = clip.z / clip.w * 0.5f + 0.5f;
    std::vector<float> depth(size_t(64) * 32, wall);
    HiZBuffer hiz;
    hiz.BuildFromDepth(64, 32, depth);
    CHECK(hiz.IsOccluded(AABB{ glm::vec3(-1, -1, -50), glm::vec3(1, 1, -49) }, vp));    // behind the wall
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-1, -1, -9.5f), glm::vec3(1, 1, -9) }, vp));  // in front of it
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-1, -1, -11), glm::vec3(1, 1, -9) }, vp));    // through it
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-1, -1, -20), glm::vec3(1, 1, 1) }, vp));     // around the camera
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-1, -1, 5), glm::vec3(1, 1, 6) }, vp));       // behind the camera
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(500, -1, -50), glm::vec3(501, 1, -49) }, vp)); // off the picture
    // One pixel of sky (depth 1) anywhere under the box keeps it.
    depth[size_t(16) * 64 + 32] = 1.0f;
    hiz.BuildFromDepth(64, 32, depth);
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-1, -1, -50), glm::vec3(1, 1, -49) }, vp));
    CHECK(hiz.IsOccluded(AABB{ glm::vec3(-40, -1, -50), glm::vec3(-38, 1, -49) }, vp)); // another part of the wall
    // A box just behind the wall by less than the epsilon is kept (the 24-bit step, the vertices' rounding).
    const float justBehind = -10.0f - 1e-6f * 10.0f;
    CHECK(!hiz.IsOccluded(AABB{ glm::vec3(-40, -1, justBehind - 0.00001f), glm::vec3(-38, 1, justBehind) }, vp));
}

// ------------------------------------------------------------------ phase two's indirect draws (the GPU test's oracle)

TEST(OcclusionDrawListMatchesTheBoxTestAndPacksInOrder)
{
    // Random draws (plain and instanced, 1 .. 40 instances) behind and in front of a wall: each command's instance count is
    // the number of its boxes HiZBuffer::Test does not hide, the visible instances are packed in their order from the
    // draw's first slot, and the boxes' draw / slot indices round-trip through the float bits the GPU reads.
    std::mt19937 rng(91);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f), unit(0.0f, 1.0f);
    const glm::mat4 view = glm::lookAt(glm::vec3(0, 0, 0), glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
    const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 2.0f, 0.1f, 100.0f);
    const glm::mat4 vp = projection * view;
    std::vector<float> depth(size_t(96) * 48, 1.0f);
    for (uint32_t y = 0; y < 48; y++)
        for (uint32_t x = 0; x < 60; x++) // a wall over the left part at 10 m, the sky elsewhere
        {
            const glm::vec4 clip = projection * glm::vec4(0, 0, -10, 1);
            depth[size_t(y) * 96 + x] = clip.z / clip.w * 0.5f + 0.5f;
        }
    HiZBuffer hiz;
    hiz.BuildFromDepth(96, 48, depth);
    OcclusionDrawList list;
    std::vector<AABB> boxes;
    std::vector<std::vector<float>> records;
    uint32_t instancedDraws = 0;
    for (int d = 0; d < 60; d++)
    {
        const bool instanced = d % 3 != 0;
        const uint32_t count = instanced ? 2 + rng() % 39 : 1;
        CHECK(list.AddDraw(36 + d, instanced) == uint32_t(d));
        instancedDraws += instanced ? 1 : 0;
        for (uint32_t i = 0; i < count; i++)
        {
            const glm::vec3 c(u(rng) * 30.0f, u(rng) * 8.0f, -(2.0f + unit(rng) * 40.0f));
            const AABB box{ c - glm::vec3(0.3f + unit(rng)), c + glm::vec3(0.3f + unit(rng)) };
            boxes.push_back(box);
            std::vector<float> data(OcclusionDrawList::InstanceFloats);
            for (float& f : data)
                f = u(rng);
            data.back() = glm::uintBitsToFloat(uint32_t(boxes.size())); // an entity ID (float bits) survives packing
            if (instanced)
                records.push_back(data);
            list.AddInstance(box, instanced ? data.data() : nullptr);
        }
    }
    CHECK(list.GetDrawCount() == 60 && list.GetRecordCount() == boxes.size());
    CHECK(list.GetInstances().size() == records.size() * OcclusionDrawList::InstanceFloats);
    std::vector<OcclusionDrawCommand> commands;
    std::vector<uint8_t> visible;
    std::vector<float> packed;
    list.Resolve(hiz, vp, commands, visible, &packed);
    CHECK(commands.size() == 60 && visible.size() == boxes.size());
    uint32_t hidden = 0, emptyDraws = 0, record = 0;
    for (uint32_t d = 0; d < 60; d++)
    {
        const glm::uvec4 info = list.GetDraws()[d];
        CHECK(info.x == record && commands[d].Count == 36 + d && commands[d].FirstIndex == 0 && commands[d].BaseVertex == 0);
        CHECK(list.GetCommands()[d].InstanceCount == info.y); // the template: everything drawn
        uint32_t expected = 0;
        for (uint32_t r = info.x; r < info.x + info.y; r++)
        {
            CHECK(glm::floatBitsToUint(list.GetBoxes()[size_t(r) * 2].w) == d);
            const bool shown = !hiz.IsOccluded(boxes[r], vp);
            CHECK(bool(visible[r]) == shown);
            hidden += shown ? 0 : 1;
            if (shown && info.z != 0)
            {
                // Packed in order: the expected-th visible record of the draw sits at BaseInstance + expected.
                const uint32_t slot = glm::floatBitsToUint(list.GetBoxes()[size_t(r) * 2 + 1].w);
                const float* at = packed.data() + size_t(commands[d].BaseInstance + expected) * OcclusionDrawList::InstanceFloats;
                CHECK(std::equal(records[slot].begin(), records[slot].end(), at));
            }
            if (info.z == 0)
                CHECK(glm::floatBitsToUint(list.GetBoxes()[size_t(r) * 2 + 1].w) == OcclusionDrawList::NoSlot);
            expected += shown ? 1 : 0;
        }
        CHECK(commands[d].InstanceCount == expected);
        CHECK(info.z == 0 ? commands[d].BaseInstance == 0 : true);
        emptyDraws += expected == 0 ? 1 : 0;
        record += info.y;
    }
    CHECK(hidden > 100 && hidden < boxes.size()); // the wall hides many, the sky side shows many
    CHECK(emptyDraws > 0 && instancedDraws == 40);
    // Without a pyramid every instance is drawn and nothing moves.
    std::vector<OcclusionDrawCommand> all;
    list.Resolve(HiZBuffer{}, vp, all, visible, &packed);
    CHECK(all == list.GetCommands() && packed == list.GetInstances());
    CHECK(std::all_of(visible.begin(), visible.end(), [](uint8_t v) { return v == 1; }));
    list.Clear();
    CHECK(list.IsEmpty() && list.GetRecordCount() == 0 && list.GetInstances().empty());
    list.AddInstance(boxes[0]); // no draw yet: ignored
    CHECK(list.GetRecordCount() == 0);
}
