// Point and spot light shadows' CPU side (docs/Rendering.md#local-light-shadows) without a GPU: which lights get a
// shadow under the budget, the atlas packing (no overlap, inside the atlas, smaller tiles when full), the static cache
// and the views' matrices (the face the shader picks holds the point).
#include "TestAssertions.h"
#include <Zamin/Renderer/LocalShadows.h>
#include <Zamin/Scene/Components.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Scene/SceneSerializer.h>

#include <algorithm>
#include <random>
#include <vector>

using namespace Zamin;

namespace {
    LocalShadowCandidate Light(uint64_t key, glm::vec3 position, float range, bool point = true, float priority = 1.0f)
    {
        LocalShadowCandidate c;
        c.Key = key;
        c.Point = point;
        c.Position = position;
        c.Range = range;
        c.Priority = priority;
        c.Light = uint32_t(key);
        return c;
    }

    bool InsideAtlas(const LocalShadowRect& r, uint32_t atlas) { return r.Width > 0 && r.X + r.Width <= atlas && r.Y + r.Height <= atlas; }

    // Every tile of every slot inside the atlas, aligned to its size, and no two overlapping.
    bool TilesAreDisjoint(const std::vector<LocalShadowSlot>& slots, uint32_t atlas)
    {
        std::vector<LocalShadowRect> tiles;
        for (const LocalShadowSlot& s : slots)
            for (uint32_t v = 0; v < s.ViewCount; v++)
                tiles.push_back(s.GetTile(v));
        for (size_t i = 0; i < tiles.size(); i++)
        {
            if (!InsideAtlas(tiles[i], atlas) || tiles[i].X % tiles[i].Width || tiles[i].Y % tiles[i].Height)
                return false;
            for (size_t k = i + 1; k < tiles.size(); k++)
                if (tiles[i].Overlaps(tiles[k]))
                    return false;
        }
        return true;
    }
}

// ------------------------------------------------------------------ local light shadows: budget, atlas, cache
TEST(LocalShadowsSelectTheBestLightsWithinTheBudget)
{
    // Twenty lights along a line from the camera, every third hidden, one with no priority, one far but important.
    std::vector<LocalShadowCandidate> lights;
    for (uint32_t i = 0; i < 20; i++)
    {
        LocalShadowCandidate c = Light(i + 1, { 0.0f, 0.0f, -4.0f * float(i) }, 3.0f, i % 2 == 0);
        c.Visible = i % 3 != 2;
        lights.push_back(c);
    }
    lights[1].Priority = 0.0f;
    lights[18].Priority = 100.0f; // far, but it matters most

    LocalShadowPlanner planner;
    const LocalShadowPlanner::Settings settings = LocalShadowPlanner::Settings::ForAtlas(4096, 5);
    const std::vector<LocalShadowSlot>& slots = planner.Plan(lights, glm::vec3(0.0f), settings);
    CHECK(slots.size() == 5);
    // The oracle: the visible lights with a priority, by score (ties by key), the first five.
    std::vector<uint32_t> expected;
    for (uint32_t i = 0; i < lights.size(); i++)
        if (LocalShadowPlanner::GetScore(lights[i], glm::vec3(0.0f)) > 0.0f)
            expected.push_back(i);
    std::stable_sort(expected.begin(), expected.end(), [&](uint32_t a, uint32_t b) {
        return LocalShadowPlanner::GetScore(lights[a], glm::vec3(0.0f)) > LocalShadowPlanner::GetScore(lights[b], glm::vec3(0.0f));
    });
    CHECK(expected.front() == 18);
    for (size_t k = 0; k < slots.size(); k++)
        CHECK(slots[k].Candidate == expected[k]);
    for (const LocalShadowSlot& s : slots)
        CHECK(lights[s.Candidate].Visible && lights[s.Candidate].Priority > 0.0f);
    const LocalShadowStats& stats = planner.GetStats();
    CHECK(stats.Candidates == 20);
    CHECK(stats.Hidden == 20 - uint32_t(expected.size()));
    CHECK(stats.Selected == 5);
    CHECK(stats.OverBudget == uint32_t(expected.size()) - 5);
    CHECK(stats.NoRoom == 0);
    // The views: six for a point light, one for a spot light, numbered in order.
    uint32_t views = 0;
    for (const LocalShadowSlot& s : slots)
    {
        CHECK(s.ViewCount == (lights[s.Candidate].Point ? 6u : 1u));
        CHECK(s.FirstView == views);
        views += s.ViewCount;
    }
    CHECK(stats.Views == views);
    CHECK(TilesAreDisjoint(slots, settings.AtlasSize));

    // No budget: no shadows. A light the camera is inside comes first (score = priority).
    CHECK(planner.Plan(lights, glm::vec3(0.0f), LocalShadowPlanner::Settings::ForAtlas(4096, 0)).empty());
    CHECK_NEAR(LocalShadowPlanner::GetScore(lights[0], glm::vec3(0.5f)), 1.0f, 1e-6f);
    // The budget never passes MaxLights.
    CHECK(LocalShadowPlanner::Settings::ForAtlas(2048, 100).Budget == LocalShadowPlanner::MaxLights);
}

TEST(LocalShadowsPackBlocksWithoutOverlapInsideTheAtlas)
{
    std::mt19937 rng(1234);
    for (int round = 0; round < 50; round++)
    {
        const uint32_t atlas = 1024u << (round % 3);
        const uint32_t cell = atlas / 32;
        std::vector<glm::uvec2> blocks;
        const int count = 1 + int(rng() % 24);
        for (int i = 0; i < count; i++)
        {
            const uint32_t tile = cell << (rng() % 4);
            blocks.push_back(rng() % 2 ? glm::uvec2(tile * 3, tile * 2) : glm::uvec2(tile));
        }
        std::vector<LocalShadowRect> out;
        const uint32_t fitted = LocalShadowPlanner::Pack(atlas, cell, blocks, {}, out);
        CHECK(out.size() == blocks.size());
        uint32_t placed = 0;
        for (size_t i = 0; i < out.size(); i++)
        {
            if (out[i].Width == 0)
                continue;
            placed++;
            CHECK(InsideAtlas(out[i], atlas));
            CHECK(out[i].Width == blocks[i].x && out[i].Height == blocks[i].y);
            const uint32_t align = std::min(blocks[i].x, blocks[i].y);
            CHECK(out[i].X % align == 0 && out[i].Y % align == 0);
            for (size_t k = i + 1; k < out.size(); k++)
                CHECK(!out[i].Overlaps(out[k]));
        }
        CHECK(placed == fitted);
    }

    // A preferred place is kept when it is free; a taken one is not used twice.
    const std::vector<glm::uvec2> two = { { 256, 256 }, { 256, 256 } };
    const std::vector<LocalShadowRect> preferred = { { 512, 256, 256, 256 }, { 512, 256, 256, 256 } };
    std::vector<LocalShadowRect> out;
    CHECK(LocalShadowPlanner::Pack(1024, 64, two, preferred, out) == 2);
    CHECK(out[0] == preferred[0]);
    CHECK(out[1] == (LocalShadowRect{ 0, 0, 256, 256 }));
    // A block larger than the atlas does not fit.
    CHECK(LocalShadowPlanner::Pack(1024, 64, std::vector<glm::uvec2>{ { 2048, 256 } }, {}, out) == 0);
    CHECK(out[0].Width == 0);
}

TEST(LocalShadowsUseSmallerTilesWhenTheAtlasIsFull)
{
    // Sixteen point lights around the camera: at full size (a 384 x 256 block each in a 1024 atlas) only eight fit.
    std::vector<LocalShadowCandidate> lights;
    for (uint32_t i = 0; i < 16; i++)
        lights.push_back(Light(i + 1, { float(i % 4), 0.0f, float(i / 4) }, 10.0f));
    LocalShadowPlanner planner;
    const LocalShadowPlanner::Settings settings = LocalShadowPlanner::Settings::ForAtlas(1024, 16);
    CHECK(settings.MaxTile == 128 && settings.MinTile == 32);
    const std::vector<LocalShadowSlot>& slots = planner.Plan(lights, glm::vec3(1.5f, 0.0f, 1.5f), settings);
    CHECK(slots.size() == 16); // the other eight at half the size, beside them
    CHECK(TilesAreDisjoint(slots, settings.AtlasSize));
    CHECK(slots.front().TileSize == settings.MaxTile);
    bool smaller = false;
    for (const LocalShadowSlot& s : slots)
    {
        CHECK(s.TileSize >= settings.MinTile && s.TileSize <= settings.MaxTile);
        smaller |= s.TileSize < settings.MaxTile;
    }
    CHECK(smaller);
    CHECK(planner.GetStats().NoRoom == 0);

    // A tiny atlas: the lights that do not fit even at the smallest tile are counted and left out.
    LocalShadowPlanner::Settings tiny = settings;
    tiny.AtlasSize = 256;
    tiny.MaxTile = 64;
    tiny.MinTile = 64;
    const std::vector<LocalShadowSlot>& few = planner.Plan(lights, glm::vec3(1.5f, 0.0f, 1.5f), tiny);
    CHECK(few.size() == 2); // a 192 x 128 block per light in 256 x 256
    CHECK(planner.GetStats().NoRoom == 14);
    CHECK(TilesAreDisjoint(few, tiny.AtlasSize));

    // Far lights start smaller.
    const LocalShadowCandidate near = Light(1, glm::vec3(0.0f), 5.0f);
    const LocalShadowCandidate far = Light(2, glm::vec3(0.0f, 0.0f, -80.0f), 5.0f);
    CHECK(LocalShadowPlanner::GetTileSize(near, glm::vec3(0.0f), settings) == settings.MaxTile);
    CHECK(LocalShadowPlanner::GetTileSize(far, glm::vec3(0.0f), settings) == settings.MinTile);
}

TEST(LocalShadowsKeepAStaticLightsTilesUntilItChanges)
{
    LocalShadowCandidate still = Light(7, { 0.0f, 2.0f, 0.0f }, 6.0f, false);
    still.Static = true;
    still.Direction = { 0.0f, -1.0f, 0.0f };
    LocalShadowCandidate moving = Light(9, { 3.0f, 2.0f, 0.0f }, 6.0f, true);
    std::vector<LocalShadowCandidate> lights = { still, moving };
    const glm::vec3 camera(0.0f, 1.0f, 4.0f);
    const LocalShadowPlanner::Settings settings = LocalShadowPlanner::Settings::ForAtlas(2048);
    LocalShadowPlanner planner;

    auto slotOf = [&](uint64_t key) {
        for (const LocalShadowSlot& s : planner.GetSlots())
            if (lights[s.Candidate].Key == key)
                return s;
        return LocalShadowSlot{ ~0u };
    };
    planner.Plan(lights, camera, settings);
    CHECK(slotOf(7).Render && slotOf(9).Render); // the first frame draws both
    const LocalShadowRect kept = slotOf(7).Block;
    planner.Plan(lights, camera, settings);
    CHECK(!slotOf(7).Render); // static and unchanged: the atlas holds it
    CHECK(slotOf(7).Block == kept);
    CHECK(slotOf(9).Render); // not static: drawn every frame
    CHECK(planner.GetStats().Cached == 1 && planner.GetStats().Rendered == 1);

    // The other light moving does not disturb it; it moving does.
    lights[1].Position.x += 1.0f;
    planner.Plan(lights, camera, settings);
    CHECK(!slotOf(7).Render);
    lights[0].Position.y += 0.5f;
    planner.Plan(lights, camera, settings);
    CHECK(slotOf(7).Render);
    planner.Plan(lights, camera, settings);
    CHECK(!slotOf(7).Render);

    // Its cone changing, the camera moving far enough to change its tile size, or the atlas being cleared: drawn again.
    lights[0].OuterAngle += 5.0f;
    planner.Plan(lights, camera, settings);
    CHECK(slotOf(7).Render);
    planner.Plan(lights, camera + glm::vec3(0.0f, 0.0f, 100.0f), settings);
    CHECK(slotOf(7).Render);
    planner.Invalidate();
    planner.Plan(lights, camera + glm::vec3(0.0f, 0.0f, 100.0f), settings);
    CHECK(slotOf(7).Render);

    // Out of the selection for a frame while another light drew over its place: drawn again when it comes back.
    planner.Plan(lights, camera, settings);
    planner.Plan(lights, camera, settings);
    CHECK(!slotOf(7).Render);
    const LocalShadowRect place = slotOf(7).Block;
    const std::vector<LocalShadowCandidate> others = { Light(11, { 0.0f, 0.0f, 0.0f }, 5.0f, false, 10.0f) };
    planner.Plan(others, camera, settings); // a spot light of the same tile size takes the first place: light 7's
    CHECK(planner.GetSlots().size() == 1 && planner.GetSlots()[0].Block == place && planner.GetSlots()[0].Render);
    planner.Plan(lights, camera, settings);
    CHECK(slotOf(7).Render);
    planner.Plan(lights, camera, settings);
    CHECK(!slotOf(7).Render);
}

TEST(LocalShadowViewsProjectWhatTheShaderLooksUp)
{
    // A point light: the face the shader picks (the largest axis of the fragment's direction from the light, +X -X +Y
    // -Y +Z -Z) holds the point (inside its clip volume), at the depth the distance gives.
    std::mt19937 rng(77);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    LocalShadowCandidate point = Light(1, { 2.0f, 3.0f, -1.0f }, 8.0f);
    for (int i = 0; i < 500; i++)
    {
        glm::vec3 dir(u(rng), u(rng), u(rng));
        if (glm::length(dir) < 0.05f)
            continue;
        dir = glm::normalize(dir);
        const float distance = 0.2f + 7.0f * (u(rng) * 0.5f + 0.5f);
        const glm::vec3 world = point.Position + dir * distance;
        const glm::vec3 a = glm::abs(dir);
        const uint32_t face = a.x >= a.y && a.x >= a.z ? (dir.x > 0.0f ? 0u : 1u) : a.y >= a.z ? (dir.y > 0.0f ? 2u : 3u)
                                                                                               : (dir.z > 0.0f ? 4u : 5u);
        const glm::vec4 clip = LocalShadowPlanner::GetViewProjection(point, face) * glm::vec4(world, 1.0f);
        const glm::vec3 ndc = glm::vec3(clip) / clip.w;
        CHECK(clip.w > 0.0f);
        CHECK(std::abs(ndc.x) <= 1.0001f && std::abs(ndc.y) <= 1.0001f && ndc.z >= -1.0f && ndc.z <= 1.0f);
    }
    // Depth grows with distance along a face's axis.
    const glm::mat4 px = LocalShadowPlanner::GetViewProjection(point, 0);
    auto depth = [&](float d) {
        const glm::vec4 c = px * glm::vec4(point.Position + glm::vec3(d, 0.0f, 0.0f), 1.0f);
        return c.z / c.w;
    };
    CHECK(depth(1.0f) < depth(2.0f) && depth(2.0f) < depth(7.9f));

    // A spot light: its axis is the centre of its tile; the cone's edge is inside the view.
    LocalShadowCandidate spot = Light(2, { 0.0f, 5.0f, 0.0f }, 10.0f, false);
    spot.Direction = glm::normalize(glm::vec3(0.3f, -1.0f, 0.2f));
    spot.OuterAngle = 35.0f;
    const glm::mat4 vp = LocalShadowPlanner::GetViewProjection(spot, 0);
    const glm::vec4 centre = vp * glm::vec4(spot.Position + spot.Direction * 4.0f, 1.0f);
    CHECK_NEAR(centre.x / centre.w, 0.0f, 1e-4f);
    CHECK_NEAR(centre.y / centre.w, 0.0f, 1e-4f);
    // A point on the cone's edge (35 degrees off the axis) projects inside [-1, 1].
    const glm::vec3 side = glm::normalize(glm::cross(spot.Direction, glm::vec3(1.0f, 0.0f, 0.0f)));
    const float angle = glm::radians(35.0f);
    const glm::vec3 edge = spot.Position + (spot.Direction * std::cos(angle) + side * std::sin(angle)) * 5.0f;
    const glm::vec4 e = vp * glm::vec4(edge, 1.0f);
    CHECK(std::abs(e.x / e.w) < 1.0f && std::abs(e.y / e.w) < 1.0f);
    CHECK_NEAR(LocalShadowPlanner::GetFieldOfView(point), glm::radians(90.0f), 1e-6f);
    CHECK(LocalShadowPlanner::GetNear(10.0f) > 0.0f && LocalShadowPlanner::GetNear(10.0f) < 0.5f);
}

TEST(LightShadowSettingsSaveOnlyWhenSet)
{
    // A light without a shadow saves as it always did (no new keys); one with a shadow keeps its settings.
    Ref<Scene> scene = CreateRef<Scene>();
    Entity plain = scene->CreateEntity("Plain");
    plain.AddComponent<PointLightComponent>();
    Entity point = scene->CreateEntity("Shadowed point");
    auto& p = point.AddComponent<PointLightComponent>();
    p.CastShadows = true;
    p.ShadowPriority = 2.5f;
    Entity spot = scene->CreateEntity("Shadowed spot");
    auto& s = spot.AddComponent<SpotLightComponent>();
    s.CastShadows = true;
    s.StaticShadow = true;
    scene->GetSettings().Shadows.LocalLights = 3;
    SceneSerializer writer(scene);
    const std::string text = writer.SerializeToString();
    CHECK(text.find("\"CastShadows\": true") != std::string::npos);
    CHECK(text.find("\"LocalLights\": 3") != std::string::npos);
    CHECK(text.find("\"LocalAtlasSize\"") == std::string::npos); // the default: not written

    Ref<Scene> loaded = CreateRef<Scene>();
    SceneSerializer reader(loaded);
    CHECK(reader.DeserializeFromString(text));
    int found = 0;
    for (auto e : loaded->GetAllEntitiesWith<PointLightComponent>())
    {
        Entity entity(e, loaded.get());
        const auto& l = entity.GetComponent<PointLightComponent>();
        if (entity.GetName() == "Plain")
            CHECK(!l.CastShadows && l.ShadowPriority == 1.0f && !l.StaticShadow);
        else
            CHECK(l.CastShadows && l.ShadowPriority == 2.5f && !l.StaticShadow);
        found++;
    }
    for (auto e : loaded->GetAllEntitiesWith<SpotLightComponent>())
    {
        const auto& l = loaded->GetRegistry().get<SpotLightComponent>(e);
        CHECK(l.CastShadows && l.StaticShadow && l.ShadowPriority == 1.0f);
        found++;
    }
    CHECK(found == 3);
    CHECK(loaded->GetSettings().Shadows.LocalLights == 3 && loaded->GetSettings().Shadows.LocalAtlasSize == 2048);
}
