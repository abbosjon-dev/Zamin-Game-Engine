#pragma once

/// @file
/// @brief LocalShadowPlanner: shadows of point and spot lights - which lights get one this frame (a budget, by
/// priority and distance), where their views go in the local shadow atlas (packing), which tiles the atlas still holds
/// from an earlier frame (static lights), and the views' matrices. The CPU side only: no GPU needed.

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace Zamin {

    /// A point or spot light whose "Cast shadows" is on, as the planner sees it.
    struct LocalShadowCandidate
    {
        uint64_t Key = 0;                         ///< the same light from frame to frame (the scene: its entity); 0: never kept
        bool Point = false;                       ///< six views (a cube) instead of one
        glm::vec3 Position{ 0.0f };
        glm::vec3 Direction{ 0.0f, -1.0f, 0.0f }; ///< a spot light's axis (the direction it shines)
        float Range = 10.0f;                      ///< a point light's radius, a spot light's range
        float OuterAngle = 30.0f;                 ///< a spot light's cone (degrees from the axis)
        float Priority = 1.0f;                    ///< x the light's score (0: never shadowed)
        bool Static = false;                      ///< its tile is kept (not drawn again) while the light does not change
        bool Visible = true;                      ///< its sphere touches the view (else it lights nothing on screen)
        uint32_t Light = 0;                       ///< the light's index in the renderer's list (its cluster record)
    };

    /// A rectangle of the atlas in texels.
    struct LocalShadowRect
    {
        uint32_t X = 0, Y = 0, Width = 0, Height = 0;

        bool Overlaps(const LocalShadowRect& o) const
        {
            return X < o.X + o.Width && o.X < X + Width && Y < o.Y + o.Height && o.Y < Y + Height;
        }
        bool operator==(const LocalShadowRect&) const = default;
    };

    /// One shadowed light of the frame.
    struct LocalShadowSlot
    {
        uint32_t Candidate = 0; ///< index into the candidates given to Plan
        uint32_t TileSize = 0;  ///< texels per side of each view's tile
        uint32_t FirstView = 0; ///< its first view (the shader's matrices: views FirstView .. FirstView + ViewCount - 1)
        uint32_t ViewCount = 1; ///< 1 (spot) or 6 (point: +X -X +Y -Y +Z -Z)
        LocalShadowRect Block;  ///< its tiles: a spot light one, a point light 3 x 2 (faces left to right, then the row above)
        bool Render = true;     ///< false: the atlas still holds these tiles (a static light that has not changed)
        uint64_t Hash = 0;      ///< what the tiles show (the light's position, direction, range, cone and tile size)

        /// View `face`'s tile (0 for a spot light, 0 .. 5 for a point light's faces).
        LocalShadowRect GetTile(uint32_t face) const
        {
            return { Block.X + (face % 3) * TileSize, Block.Y + (face / 3) * TileSize, TileSize, TileSize };
        }
    };

    /// What one Plan did (the render statistics).
    struct LocalShadowStats
    {
        uint32_t Candidates = 0; ///< lights that asked for a shadow
        uint32_t Hidden = 0;     ///< of them lighting nothing the view sees (or priority 0): not considered
        uint32_t Selected = 0;   ///< lights with a shadow this frame
        uint32_t OverBudget = 0; ///< visible lights left without one: past the budget
        uint32_t NoRoom = 0;     ///< visible lights left without one: the atlas had no room even at the smallest tile
        uint32_t Rendered = 0;   ///< selected lights whose tiles are drawn this frame
        uint32_t Cached = 0;     ///< selected lights whose tiles the atlas still holds (static, unchanged)
        uint32_t Views = 0;      ///< views of the selected lights (1 a spot light, 6 a point light)
        uint32_t RenderedViews = 0;
    };

    /// Local light shadows: the budget, the atlas packing and the static cache.
    ///
    /// - Selection: every visible candidate with a priority above zero gets a score, priority / (1 + d / range) with d
    ///   the camera's distance to the light's sphere (0 inside it): the closest and the most important lights first,
    ///   ties by key. The best Budget of them get a shadow.
    /// - Tile size: MaxTile while the camera is within twice the range, then halved as it gets farther (MinTile at
    ///   least). A light whose tiles do not fit is tried at half the size, down to MinTile, then left without a shadow.
    /// - Packing: tiles are squares aligned to their size; a point light's six faces form one 3 x 2 block. A static light
    ///   whose tiles the atlas still holds keeps its place (placed first); the others take the first free place (rows
    ///   bottom to top, left to right).
    /// - Cache: the planner remembers what each part of the atlas holds. A static light keeps its tiles (Render false)
    ///   while its hash (position, direction, range, cone, tile size) is the same and nothing has been drawn over them.
    ///   Things that move in a static light's range do not update its shadow; a light that moves or changes does.
    class LocalShadowPlanner
    {
    public:
        static constexpr uint32_t MaxLights = 16;           ///< the largest budget
        static constexpr uint32_t MaxViews = MaxLights * 6; ///< the shader's view arrays
        static constexpr uint32_t DefaultBudget = 8;

        struct Settings
        {
            uint32_t Budget = DefaultBudget; ///< the most shadowed lights a frame (0 .. MaxLights)
            uint32_t AtlasSize = 2048;       ///< texels per side
            uint32_t MaxTile = 256;          ///< the largest tile (texels per side, a power of two)
            uint32_t MinTile = 64;           ///< the smallest

            /// The tile sizes of an atlas: an eighth of it at most, a quarter of that at least.
            static Settings ForAtlas(uint32_t atlasSize, uint32_t budget = DefaultBudget);
        };

        /// The light's score (larger first; 0 for a hidden light or one with no priority).
        static float GetScore(const LocalShadowCandidate& light, const glm::vec3& camera);
        /// The tile size the light starts with.
        static uint32_t GetTileSize(const LocalShadowCandidate& light, const glm::vec3& camera, const Settings& settings);
        /// The hash of what a light's tiles show at this size.
        static uint64_t GetHash(const LocalShadowCandidate& light, uint32_t tileSize);

        /// The near plane of a light's views.
        static float GetNear(float range);
        /// View `face`'s view-projection (a spot light's is its cone, a point light's the cube faces +X -X +Y -Y +Z -Z).
        static glm::mat4 GetViewProjection(const LocalShadowCandidate& light, uint32_t face);
        /// A view's field of view (radians): 90 degrees for a point light's face, the cone plus a margin for a spot light.
        static float GetFieldOfView(const LocalShadowCandidate& light);

        /// Places blocks (width, height in texels; each aligned to `align`, the smaller side) in the atlas. `preferred`
        /// (optional, the same length): a place to try first (Width 0: none). Blocks are placed in the order given; one
        /// that does not fit gets an empty rect. Returns how many fitted.
        static uint32_t Pack(uint32_t atlasSize, uint32_t cell, std::span<const glm::uvec2> blocks, std::span<const LocalShadowRect> preferred,
                             std::vector<LocalShadowRect>& out);

        /// This frame's shadowed lights (best score first), with their tiles and whether they are drawn.
        const std::vector<LocalShadowSlot>& Plan(std::span<const LocalShadowCandidate> candidates, const glm::vec3& camera, const Settings& settings);
        const std::vector<LocalShadowSlot>& GetSlots() const { return m_Slots; }
        const LocalShadowStats& GetStats() const { return m_Stats; }
        /// Forgets what the atlas holds (it was created again or cleared): every light is drawn next time.
        void Invalidate() { m_Content.clear(); }
        /// Tiles the atlas holds for static lights (the cache).
        size_t GetCachedCount() const { return m_Content.size(); }

    private:
        struct Content
        {
            uint64_t Key = 0, Hash = 0;
            LocalShadowRect Block;
        };
        std::vector<Content> m_Content; // what the atlas holds for static lights
        std::vector<LocalShadowSlot> m_Slots;
        LocalShadowStats m_Stats;
        uint32_t m_AtlasSize = 0;
    };

}
