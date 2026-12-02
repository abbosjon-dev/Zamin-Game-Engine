#pragma once

#include "Zamin/Core/Base.h"
#include "Zamin/Math/Geometry.h"
#include "Zamin/Renderer/Frustum.h"
#include "Zamin/Renderer/Material.h"

#include <glm/glm.hpp>
#include <cstdint>
#include <map>
#include <vector>

namespace Zamin {
    struct HLODProxy;
    class Shader;

    // The GPU side of a world's HLOD proxies (Scene/WorldHLOD.h): every resident proxy in one vertex / index buffer and
    // its palette in one atlas texture (an 8 x 8 texel tile per proxy), drawn by Renderer3D (SubmitWorldHLOD) with the
    // lit mesh shader as one glMultiDrawElements per crossfade step (FoliageHLOD's dither: 16 steps, 16 = whole) after
    // a per-proxy frustum test. Main thread with a GL context.
    //
    // Positions are stored relative to the batch's anchor (the first proxy's corner, in world space, double) and drawn
    // with the model matrix translate(anchor - origin): the scene's floating origin moves the whole batch at once.
    // Rebase keeps that offset small when the origin travels far.
    class WorldHLODBatch
    {
    public:
        static constexpr uint32_t AtlasSize = 1024, TileSide = 8, TilesPerRow = AtlasSize / TileSide; // 16384 tiles
        static constexpr uint32_t FadeLevels = 16;
        struct Stats
        {
            uint32_t Slots = 0, Visible = 0, Drawn = 0, Triangles = 0, Draws = 0;
            uint64_t GPUBytes = 0; // vertex + index buffer capacity and the atlas
        };
        WorldHLODBatch();
        ~WorldHLODBatch();
        WorldHLODBatch(const WorldHLODBatch&) = delete;
        WorldHLODBatch& operator=(const WorldHLODBatch&) = delete;
        // The proxy's geometry at world position `corner` (its cell's minimum corner). -1 when it cannot be stored.
        int Add(const HLODProxy& proxy, const glm::dvec3& corner);
        void Remove(int slot);
        void Clear();
        // 0 hidden, 1..FadeLevels-1 the dithered crossfade, FadeLevels whole.
        void SetFade(int slot, uint32_t level);
        uint32_t GetFade(int slot) const;
        // The scene's floating origin (the world position of its (0, 0, 0)).
        void SetOrigin(const glm::dvec3& origin) { m_Origin = origin; }
        const glm::dvec3& GetAnchor() const { return m_Anchor; }
        bool HasAnchor() const { return m_Anchored; }
        glm::mat4 GetModel() const;
        // Scene-space bounds of the visible proxies (what the renderer culls the batch by).
        AABB GetBounds() const;
        // Renderer3D: the visible proxies inside the frustum (scene space), grouped by fade step.
        void Cull(const Frustum& frustum);
        // Occlusion culling (Renderer3D's second phase): drops the culled-in proxies `hidden` says are hidden (called with
        // each proxy's scene-space bounds and `context`) until the next Cull. Returns how many it dropped.
        uint32_t RemoveHidden(bool (*hidden)(const AABB& bounds, const void* context), const void* context);
        uint32_t Draw(Shader& shader);
        const Material& GetMaterial() const { return m_Material; }
        const Stats& GetStats() const { return m_Stats; }
        int EntityID = -1;
        static uint64_t GetLiveBatches();
        // Renderer3D::Shutdown: from now on a batch destroyed (one held by a scene that outlives the renderer) leaves its
        // GL objects to the dying context instead of calling GL.
        static void OnRendererShutdown();

    private:
        struct Range
        {
            uint32_t First = 0, Count = 0;
        };
        struct Allocator
        {
            std::map<uint32_t, uint32_t> Free; // first -> count
            uint32_t Capacity = 0;
            bool Allocate(uint32_t count, uint32_t& first);
            void Release(uint32_t first, uint32_t count);
            void Grow(uint32_t capacity);
        };
        // Fixed-size pages (a vertex / index buffer pair each): a new page when the others are full - nothing is ever
        // copied (a growing buffer's copy cost a frame ~10 ms on llvmpipe).
        struct Page
        {
            uint32_t VAO = 0, VBO = 0, IBO = 0;
            Allocator Vertices, Indices;
            std::vector<int> Counts[FadeLevels + 1];
            std::vector<const void*> Offsets[FadeLevels + 1];
            std::vector<uint32_t> Entries[FadeLevels + 1]; // the entry of each draw
        };
        struct Entry
        {
            bool Used = false;
            uint32_t Page = 0;
            Range Vertices, Indices;
            uint32_t Tile = 0, Fade = 0;
            AABB Bounds = AABB::Empty(); // relative to the anchor
        };
        uint32_t AddPage(uint32_t vertices, uint32_t indices);
        std::vector<Page> m_Pages;
        std::vector<Entry> m_Entries;
        std::vector<uint32_t> m_FreeEntries, m_FreeTiles;
        uint32_t m_NextTile = 0;
        Material m_Material;
        glm::dvec3 m_Anchor{ 0 }, m_Origin{ 0 };
        bool m_Anchored = false;
        Stats m_Stats;
    };
}
