#include "Zamin/Renderer/LocalShadows.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>

namespace Zamin {

    namespace {

        // The atlas in cells (the smallest tile): which are taken.
        class OccupancyGrid
        {
        public:
            OccupancyGrid(uint32_t atlasSize, uint32_t cell) : m_Cell(std::max(1u, cell)), m_Side(std::max(1u, atlasSize / std::max(1u, cell))), m_Taken(size_t(m_Side) * m_Side, 0) {}

            bool IsFree(const LocalShadowRect& r) const
            {
                if (r.Width == 0 || r.Height == 0 || r.X % m_Cell || r.Y % m_Cell || r.Width % m_Cell || r.Height % m_Cell)
                    return false;
                const uint32_t x0 = r.X / m_Cell, y0 = r.Y / m_Cell, w = r.Width / m_Cell, h = r.Height / m_Cell;
                if (x0 + w > m_Side || y0 + h > m_Side)
                    return false;
                for (uint32_t y = y0; y < y0 + h; y++)
                    for (uint32_t x = x0; x < x0 + w; x++)
                        if (m_Taken[size_t(y) * m_Side + x])
                            return false;
                return true;
            }

            void Take(const LocalShadowRect& r)
            {
                const uint32_t x0 = r.X / m_Cell, y0 = r.Y / m_Cell, w = r.Width / m_Cell, h = r.Height / m_Cell;
                for (uint32_t y = y0; y < y0 + h; y++)
                    for (uint32_t x = x0; x < x0 + w; x++)
                        m_Taken[size_t(y) * m_Side + x] = 1;
            }

            // The first free place (rows bottom to top, left to right) aligned to `align` texels; Width 0 for none.
            LocalShadowRect Find(uint32_t width, uint32_t height, uint32_t align) const
            {
                const uint32_t atlas = m_Side * m_Cell;
                align = std::max(align, m_Cell);
                for (uint32_t y = 0; y + height <= atlas; y += align)
                    for (uint32_t x = 0; x + width <= atlas; x += align)
                    {
                        const LocalShadowRect r{ x, y, width, height };
                        if (IsFree(r))
                            return r;
                    }
                return {};
            }

        private:
            uint32_t m_Cell, m_Side;
            std::vector<uint8_t> m_Taken;
        };

        uint64_t Mix(uint64_t h, uint64_t v)
        {
            h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            return h * 0xff51afd7ed558ccdull;
        }

        uint64_t MixFloat(uint64_t h, float f) { return Mix(h, std::bit_cast<uint32_t>(f)); }

        glm::uvec2 BlockSize(bool point, uint32_t tile) { return point ? glm::uvec2(tile * 3, tile * 2) : glm::uvec2(tile); }

        uint32_t FloorPowerOfTwo(uint32_t v) { return v == 0 ? 0 : std::bit_floor(v); }
    }

    LocalShadowPlanner::Settings LocalShadowPlanner::Settings::ForAtlas(uint32_t atlasSize, uint32_t budget)
    {
        Settings s;
        s.AtlasSize = std::max(256u, FloorPowerOfTwo(atlasSize));
        s.MaxTile = std::max(32u, s.AtlasSize / 8);
        s.MinTile = std::max(16u, s.MaxTile / 4);
        s.Budget = std::min(budget, MaxLights);
        return s;
    }

    float LocalShadowPlanner::GetScore(const LocalShadowCandidate& light, const glm::vec3& camera)
    {
        if (!light.Visible || !(light.Priority > 0.0f) || !std::isfinite(light.Priority))
            return 0.0f;
        const float range = std::max(light.Range, 0.01f);
        const float outside = std::max(0.0f, glm::length(camera - light.Position) - range);
        return light.Priority / (1.0f + outside / range);
    }

    uint32_t LocalShadowPlanner::GetTileSize(const LocalShadowCandidate& light, const glm::vec3& camera, const Settings& settings)
    {
        const float range = std::max(light.Range, 0.01f);
        const float distance = glm::length(camera - light.Position);
        uint32_t tile = std::max(settings.MinTile, settings.MaxTile);
        // Within twice the range: the largest tile; each doubling of the distance beyond that halves it.
        for (float reach = 2.0f * range; distance > reach && tile > settings.MinTile; reach *= 2.0f)
            tile /= 2;
        return std::max(tile, settings.MinTile);
    }

    uint64_t LocalShadowPlanner::GetHash(const LocalShadowCandidate& light, uint32_t tileSize)
    {
        uint64_t h = Mix(0x5a17ull, light.Point ? 1u : 2u);
        h = Mix(h, tileSize);
        for (int i = 0; i < 3; i++)
            h = MixFloat(h, light.Position[i]);
        h = MixFloat(h, light.Range);
        if (!light.Point)
        {
            for (int i = 0; i < 3; i++)
                h = MixFloat(h, light.Direction[i]);
            h = MixFloat(h, light.OuterAngle);
        }
        return h;
    }

    float LocalShadowPlanner::GetNear(float range) { return std::max(0.05f, std::max(range, 0.01f) * 0.01f); }

    float LocalShadowPlanner::GetFieldOfView(const LocalShadowCandidate& light)
    {
        if (light.Point)
            return glm::radians(90.0f);
        // The cone and a margin (the filter's reach at its edge), at most 170 degrees (wider cones are lit past it).
        return glm::radians(std::clamp(2.0f * light.OuterAngle + 4.0f, 1.0f, 170.0f));
    }

    glm::mat4 LocalShadowPlanner::GetViewProjection(const LocalShadowCandidate& light, uint32_t face)
    {
        const float range = std::max(light.Range, 0.01f);
        const glm::mat4 projection = glm::perspective(GetFieldOfView(light), 1.0f, GetNear(range), range);
        if (light.Point)
        {
            static const glm::vec3 dirs[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            static const glm::vec3 ups[6] = { { 0, -1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, -1, 0 }, { 0, -1, 0 } };
            const uint32_t f = std::min(face, 5u);
            return projection * glm::lookAt(light.Position, light.Position + dirs[f], ups[f]);
        }
        const float len = glm::length(light.Direction);
        const glm::vec3 dir = len > 1e-6f ? light.Direction / len : glm::vec3(0.0f, -1.0f, 0.0f);
        const glm::vec3 up = std::abs(dir.y) > 0.99f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        return projection * glm::lookAt(light.Position, light.Position + dir, up);
    }

    uint32_t LocalShadowPlanner::Pack(uint32_t atlasSize, uint32_t cell, std::span<const glm::uvec2> blocks, std::span<const LocalShadowRect> preferred,
                                      std::vector<LocalShadowRect>& out)
    {
        OccupancyGrid grid(atlasSize, cell);
        out.assign(blocks.size(), LocalShadowRect{});
        uint32_t fitted = 0;
        for (size_t i = 0; i < blocks.size(); i++)
        {
            const glm::uvec2 size = blocks[i];
            LocalShadowRect place;
            if (i < preferred.size() && preferred[i].Width == size.x && preferred[i].Height == size.y && grid.IsFree(preferred[i]))
                place = preferred[i];
            else
                place = grid.Find(size.x, size.y, std::min(size.x, size.y));
            if (place.Width == 0)
                continue;
            grid.Take(place);
            out[i] = place;
            fitted++;
        }
        return fitted;
    }

    const std::vector<LocalShadowSlot>& LocalShadowPlanner::Plan(std::span<const LocalShadowCandidate> candidates, const glm::vec3& camera,
                                                                 const Settings& settings)
    {
        m_Slots.clear();
        m_Stats = {};
        m_Stats.Candidates = uint32_t(candidates.size());
        if (m_AtlasSize != settings.AtlasSize)
        {
            m_Content.clear();
            m_AtlasSize = settings.AtlasSize;
        }

        // The visible lights by score (the closest and most important first; ties by key, then as given).
        struct Ranked
        {
            float Score;
            uint32_t Index;
        };
        static thread_local std::vector<Ranked> ranked;
        ranked.clear();
        for (uint32_t i = 0; i < candidates.size(); i++)
        {
            const float score = GetScore(candidates[i], camera);
            if (score > 0.0f)
                ranked.push_back({ score, i });
            else
                m_Stats.Hidden++;
        }
        std::stable_sort(ranked.begin(), ranked.end(), [&](const Ranked& a, const Ranked& b) {
            if (a.Score != b.Score)
                return a.Score > b.Score;
            return candidates[a.Index].Key < candidates[b.Index].Key;
        });
        const uint32_t budget = std::min(settings.Budget, MaxLights);
        if (ranked.size() > budget)
        {
            m_Stats.OverBudget = uint32_t(ranked.size()) - budget;
            ranked.resize(budget);
        }
        if (ranked.empty())
            return m_Slots;

        // Static lights whose tiles the atlas holds (same hash at the size they would get) keep their place.
        const uint32_t cell = std::max(1u, settings.MinTile);
        OccupancyGrid grid(settings.AtlasSize, cell);
        struct Placement
        {
            uint32_t Tile = 0;
            LocalShadowRect Block;
            bool Cached = false;
        };
        static thread_local std::vector<Placement> placed;
        placed.assign(ranked.size(), Placement{});
        for (size_t r = 0; r < ranked.size(); r++)
        {
            const LocalShadowCandidate& light = candidates[ranked[r].Index];
            if (!light.Static || light.Key == 0)
                continue;
            const uint32_t tile = GetTileSize(light, camera, settings);
            const uint64_t hash = GetHash(light, tile);
            for (const Content& c : m_Content)
                if (c.Key == light.Key && c.Hash == hash && grid.IsFree(c.Block))
                {
                    grid.Take(c.Block);
                    placed[r] = { tile, c.Block, true };
                    break;
                }
        }
        // The others: the first free place, at half the size when there is none (down to the smallest tile).
        for (size_t r = 0; r < ranked.size(); r++)
        {
            if (placed[r].Cached)
                continue;
            const LocalShadowCandidate& light = candidates[ranked[r].Index];
            for (uint32_t tile = GetTileSize(light, camera, settings); tile >= settings.MinTile && tile > 0; tile /= 2)
            {
                const glm::uvec2 size = BlockSize(light.Point, tile);
                const LocalShadowRect place = grid.Find(size.x, size.y, tile);
                if (place.Width == 0)
                    continue;
                grid.Take(place);
                placed[r] = { tile, place, false };
                break;
            }
        }

        uint32_t views = 0;
        for (size_t r = 0; r < ranked.size(); r++)
        {
            if (placed[r].Block.Width == 0)
            {
                m_Stats.NoRoom++;
                continue;
            }
            const LocalShadowCandidate& light = candidates[ranked[r].Index];
            LocalShadowSlot slot;
            slot.Candidate = ranked[r].Index;
            slot.TileSize = placed[r].Tile;
            slot.FirstView = views;
            slot.ViewCount = light.Point ? 6 : 1;
            slot.Block = placed[r].Block;
            slot.Render = !placed[r].Cached;
            slot.Hash = GetHash(light, slot.TileSize);
            views += slot.ViewCount;
            m_Slots.push_back(slot);
        }

        // What the atlas holds after this frame: drawn tiles replace whatever was under them.
        for (const LocalShadowSlot& slot : m_Slots)
        {
            if (!slot.Render)
                continue;
            const LocalShadowCandidate& light = candidates[slot.Candidate];
            std::erase_if(m_Content, [&](const Content& c) { return c.Block.Overlaps(slot.Block) || (light.Key != 0 && c.Key == light.Key); });
            if (light.Static && light.Key != 0)
                m_Content.push_back({ light.Key, slot.Hash, slot.Block });
        }

        m_Stats.Selected = uint32_t(m_Slots.size());
        m_Stats.Views = views;
        for (const LocalShadowSlot& slot : m_Slots)
        {
            (slot.Render ? m_Stats.Rendered : m_Stats.Cached)++;
            if (slot.Render)
                m_Stats.RenderedViews += slot.ViewCount;
        }
        return m_Slots;
    }

}
