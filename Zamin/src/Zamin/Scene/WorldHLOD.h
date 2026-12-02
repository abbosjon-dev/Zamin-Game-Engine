#pragma once

#include "Zamin/Core/UUID.h"
#include "Zamin/Math/Geometry.h"
#include "Zamin/Renderer/Mesh.h"
#include "Zamin/Scene/WorldManifest.h"

#include <glm/glm.hpp>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Zamin {
    class WorldHLODBatch;

    // HLOD for a partitioned world (docs/Terrain.md#hlod-proxies-for-unloaded-cells): every cell of a .zworld gets one
    // proxy - its terrain, meshes and foliage merged into a single simplified mesh in cell-local coordinates with a
    // baked palette (one colour per source material: an 8 x 8 tile of the runtime's atlas). The editor bakes them
    // (WorldPartition panel: Bake HLOD), the export cooks the missing / stale ones, the runtime (WorldStreaming)
    // draws them for the cells that are not loaded within the policy's HLODDistance and hides one only once its real
    // cell has been imported (then dithers it out over HLODFadeSeconds).
    //
    // A proxy file (<world>.hlod/<cell id>.zhlod) is versioned (FormatVersion) and records the hash of what it was
    // baked from (SourceHash: the cell's scene text, the files it references - textures, models, materials - the bake
    // settings and the format version): a proxy whose hash differs from the cell's current one is stale.
    // Deterministic: the same inputs give the same bytes.
    struct HLODSettings
    {
        float ClusterSize = 8.0f;     // the coarsest vertex clustering (metres): large meshes; terrain spacing at most this
        float RelativeDetail = 0.5f;  // a mesh's clusters per axis: its extent on that axis x this (at most ClusterSize): ~2 per side
        float MinObjectSize = 1.0f;   // meshes whose largest extent is smaller are left out (sub-pixel at HLOD distances)
        uint32_t MaxTriangles = 4096; // per proxy: the clustering coarsens until it fits, then the smallest meshes go
        float FoliageCellSize = 16.0f; // packed foliage becomes one clump per square of this size (FoliageHLOD)
        bool operator==(const HLODSettings&) const = default;
    };

    struct HLODProxy
    {
        static constexpr uint32_t PaletteSide = 8, MaxPalette = PaletteSide * PaletteSide;
        UUID Cell{ 0 };
        glm::ivec3 Coordinate{ 0 };
        uint64_t SourceHash = 0; // everything the bake read (see above)
        uint64_t SceneHash = 0;  // the cell's scene text alone (the runtime's cheap staleness check)
        glm::vec3 BoundsMin{ 0 }, BoundsMax{ 0 }; // cell-local
        // Cell-local vertices; TexCoord is the palette texel's centre inside the 8 x 8 tile (0..1).
        std::vector<MeshVertex> Vertices;
        std::vector<uint32_t> Indices;
        std::vector<uint32_t> Palette; // RGBA8 (sRGB-encoded, R in the low byte), at most MaxPalette
        uint32_t SourceTriangles = 0, SourceObjects = 0, SkippedObjects = 0;
        uint32_t GetTriangleCount() const { return uint32_t(Indices.size() / 3); }
        uint64_t GetByteSize() const { return Vertices.size() * sizeof(MeshVertex) + Indices.size() * 4 + Palette.size() * 4; }
        bool IsEmpty() const { return Indices.empty(); }
    };

    namespace WorldHLOD {
        constexpr uint32_t FormatVersion = 1;
        constexpr uint32_t MaxVertices = 1u << 20, MaxIndices = 3u << 20;
        // A glTF / glb model's parts as boxes: (bounds in the model's space, linear albedo). The editor supplies one that
        // loads the model; without it (headless tools, tests) .gltf / .glb meshes are left out (SkippedObjects). .obj
        // models are read on the CPU (MeshLibrary::ReadOBJ).
        using ModelPartsFn = std::function<bool(const std::filesystem::path& model, std::vector<std::pair<AABB, glm::vec4>>& parts)>;
        struct BakeInput
        {
            std::string SceneText;        // the cell's .zscene (JSON)
            std::filesystem::path Assets; // the asset directory the scene's paths are relative to
            HLODSettings Settings;
            ModelPartsFn ModelParts;
            UUID Cell{ 0 };
            glm::ivec3 Coordinate{ 0 };
        };
        uint64_t Hash(const void* data, size_t size, uint64_t seed = 1469598103934665603ull);
        // What the bake would read: the scene text, every referenced file's content, the settings, the format.
        uint64_t SourceHash(const std::string& sceneText, const std::filesystem::path& assets, const HLODSettings& settings);
        bool Bake(const BakeInput& input, HLODProxy& out, std::string& error);

        // Vertex clustering of one mesh (the simplification): positions snapped to a `cell`-sized grid (per axis), every cluster
        // one vertex (the average position and normal), degenerate / repeated triangles dropped.
        void Cluster(std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, float cell);
        void Cluster(std::vector<MeshVertex>& vertices, std::vector<uint32_t>& indices, const glm::vec3& cell); // per axis

        // <world>.hlod next to the .zworld, <world>.hlod/<16 hex digits of the cell id>.zhlod.
        std::filesystem::path Directory(const std::filesystem::path& worldFile);
        std::filesystem::path FileOf(const std::filesystem::path& worldFile, UUID cell);
        // Written atomically (a temporary file renamed over it).
        bool Write(const std::filesystem::path& file, const HLODProxy& proxy, std::string& error);
        // headerOnly: the hashes, the counts and the bounds (no geometry). Another format version is refused.
        bool Read(const std::filesystem::path& file, HLODProxy& proxy, std::string& error, bool headerOnly = false);

        enum class ProxyState
        {
            Missing,
            Stale,   // baked from other inputs (or by another format version)
            Current,
            Invalid  // unreadable
        };
        const char* StateName(ProxyState state);
        // The state of one cell's proxy against its scene file (sourceHash: SourceHash of what it is now).
        ProxyState Inspect(const std::filesystem::path& worldFile, UUID cell, uint64_t sourceHash, HLODProxy* header = nullptr);

        // Bakes the cells (all when `cells` is empty; only missing / stale ones with onlyStale) of a world definition
        // from their files on disk: the export's cook and the headless tools. Returns the proxies written.
        struct CookReport
        {
            size_t Baked = 0, UpToDate = 0, Failed = 0, Triangles = 0;
            uint64_t Bytes = 0;
            double Milliseconds = 0;
            std::string FirstError;
        };
        CookReport Cook(const std::filesystem::path& assets, const std::filesystem::path& worldFile, const WorldManifest& manifest,
                        const HLODSettings& settings, bool onlyStale, const std::vector<UUID>& cells = {}, const ModelPartsFn& modelParts = {});
    }

    // The runtime side (owned by WorldStreaming; owner thread): which proxies are resident and which are drawn.
    // Proxies within Distance of a source are read on a background thread (the nearest first), kept up to MaxBytes
    // (the farthest go first) and uploaded to the GPU batch at most MaxUploadsPerFrame per tick. A resident proxy is
    // drawn while its cell is not active; when the cell becomes active (imported) the proxy fades out over
    // FadeSeconds (a dither crossfade, FoliageHLOD's 16 steps) and is then hidden; when the cell unloads the proxy is
    // drawn whole in the same tick. Without a GL context (tests, servers) everything but the GPU batch runs.
    class WorldHLODRuntime
    {
    public:
        struct Settings
        {
            double Distance = 0, FadeSeconds = 0.25;
            uint64_t MaxBytes = 64ull << 20;
            uint32_t MaxUploadsPerFrame = 4;
        };
        struct CellView
        {
            glm::dvec3 Min{ 0 };   // the cell's world-space corner (its proxy's origin)
            double Distance = 0;   // to the nearest source
            bool Active = false;   // imported (drawn for real)
            bool Selected = false; // in the streamed layers
        };
        struct Stats
        {
            size_t Available = 0;      // proxy files found for the world's cells
            size_t Resident = 0, Visible = 0, Fading = 0, Reading = 0;
            uint64_t ResidentBytes = 0, PeakResidentBytes = 0;
            uint64_t Reads = 0, Uploads = 0, Evictions = 0, Reanchors = 0;
            uint64_t Swaps = 0;        // proxies hidden after their cell was imported
            uint64_t Shows = 0;        // proxies drawn again when their cell unloaded
            uint64_t GapFrames = 0;    // ticks where a cell drawn last tick (for real or as a proxy) was drawn by neither
            uint64_t GapCells = 0;
            size_t StaleProxies = 0, FailedProxies = 0;
            uint32_t VisibleTriangles = 0;
            double LastMilliseconds = 0, PeakMilliseconds = 0; // the tick's main-thread time (wall)
        };
        WorldHLODRuntime(const std::filesystem::path& worldFile, const std::filesystem::path& assets, const WorldManifest& manifest, Settings settings);
        ~WorldHLODRuntime();
        WorldHLODRuntime(const WorldHLODRuntime&) = delete;
        WorldHLODRuntime& operator=(const WorldHLODRuntime&) = delete;
        // One tick: `cells` in manifest order, `origin` the world position of the scene's (0, 0, 0).
        void Update(const std::vector<CellView>& cells, double dt, const glm::dvec3& origin);
        const Stats& GetStats() const { return m_Stats; }
        // Per cell: resident, drawn (fade level 1..16; 16 whole, 0 hidden).
        bool IsResident(size_t cell) const;
        uint32_t GetFadeLevel(size_t cell) const;
        const Ref<WorldHLODBatch>& GetBatch() const { return m_Batch; }
        const Settings& GetSettings() const { return m_Settings; }

    private:
        struct Slot
        {
            enum class State : uint8_t { None, Queued, Ready, Resident } Stage = State::None;
            std::unique_ptr<HLODProxy> Proxy; // Ready: read, waiting for its upload; Resident: kept without a GPU batch only
            int GPUSlot = -1;
            uint64_t Bytes = 0;
            uint32_t Triangles = 0;
            float Fade = 0;          // 0 hidden .. 1 whole
            bool WasDrawn = false;   // last tick: for real or as a proxy
            bool Missing = false;    // no file / unreadable
            uint64_t Generation = 0; // of its queued read
        };
        void Worker();
        std::filesystem::path m_World, m_Assets;
        WorldManifest m_Manifest;
        Settings m_Settings;
        std::vector<Slot> m_Slots;
        Ref<WorldHLODBatch> m_Batch;
        Stats m_Stats;
        // the reader thread
        std::mutex m_Mutex;
        std::condition_variable m_Wake;
        std::deque<std::pair<size_t, uint64_t>> m_Requests;
        std::vector<std::tuple<size_t, uint64_t, std::unique_ptr<HLODProxy>, bool>> m_Done; // cell, generation, proxy, stale
        bool m_Quit = false;
        std::thread m_Thread;
        uint64_t m_Generation = 0;
    };
}
