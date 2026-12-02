#pragma once

/// @file
/// @brief Texture residency: mip streaming driven by on-screen size within a texture memory budget.

#include "Zamin/Renderer/Texture.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace Zamin {

    /// Exact sizes of texture data (CPU, any thread). Block-compressed levels are rounded up to whole 4x4 blocks.
    namespace TextureBytes {
        bool IsBlockCompressed(ImageFormat format);
        /// Bytes of one pixel (uncompressed) or of one 4x4 block (BC1 / BC4: 8, BC3 / BC5: 16).
        uint32_t UnitBytes(ImageFormat format);
        /// Channels the format keeps (BC1 3, BC3 4, BC4 1, BC5 2).
        uint32_t Channels(ImageFormat format);
        /// Mip levels of a texture of this size, the 1 x 1 level included.
        uint32_t LevelCount(uint32_t width, uint32_t height);
        /// Width / height of mip `level` (at least 1).
        uint32_t LevelSize(uint32_t size, uint32_t level);
        /// Bytes of mip `level` of a `width` x `height` texture.
        uint64_t Level(ImageFormat format, uint32_t width, uint32_t height, uint32_t level);
        /// Bytes of the levels `first` .. the last (1 x 1): a texture whose GPU object starts at `first`.
        uint64_t Chain(ImageFormat format, uint32_t width, uint32_t height, uint32_t first);
        /// "RGBA8", "BC1" ...
        const char* FormatName(ImageFormat format);
    }

    /// Texture residency (2D and 3D): textures read from files with mipmaps keep only the mip levels their on-screen size
    /// asks for, within the project's texture budget (QualityLevel::TextureBudgetMiB).
    ///
    /// - Renderers report how many texels of a texture fall on one screen pixel (NoteTexelRatio: sprites and tilemap
    ///   tiles from their projected quad, meshes from the mesh's UV density and their distance, terrain layers from
    ///   their metre tiling). The level that ratio needs is the texture's wanted mip this frame.
    /// - Hysteresis: more detail is wanted at once; less only after it was wanted for DropDelayFrames frames.
    /// - The budget: the textures' resident levels plus every transition under way stay within it. Over it, mips of
    ///   the least-needed textures are dropped first (detail nothing wants any more, then the textures seen least
    ///   recently and smallest on screen); a texture never goes coarser than its minimum mip (the levels no larger than
    ///   MinResidentSize: there is always something to draw, never a hole).
    /// - Never a stall: levels are read and decoded on job system workers, uploaded by the main thread a few MiB a
    ///   frame (UploadBytesPerFrame) into a new GPU object that replaces the old one when it is complete. Synchronous
    ///   (automated captures, tests) each Update finishes its transitions at once.
    /// - With no budget (0, the default) textures load whole as they always did; they are still listed (Inspect).
    class TextureStreaming
    {
    public:
        struct Settings
        {
            uint64_t BudgetBytes = 0;                    ///< 0: no budget (textures load whole, nothing is dropped)
            uint32_t MinResidentSize = 64;               ///< levels at most this large (longer side) are always resident
            uint64_t UploadBytesPerFrame = 4ull << 20;   ///< what the main thread sends to the GPU per Update
            uint32_t MaxTransitions = 4;                 ///< transitions under way at once (worker reads + uploads)
            uint32_t DropDelayFrames = 60;               ///< frames a texture must want less detail before it counts
            float MipBias = 0.0f;                        ///< added to every wanted mip (+1: half the resolution)

            bool operator==(const Settings&) const = default;
        };
        static void SetSettings(const Settings& settings);
        static const Settings& GetSettings();
        /// The budget alone (Quality levels set it; 0: none).
        static void SetBudget(uint64_t bytes);
        static uint64_t GetBudget();
        /// A budget is set: textures loaded from now on start at their minimum mip and stream the rest.
        static bool IsActive();
        /// Synchronous: every Update finishes its transitions at once on the main thread (frame-exact captures and tests).
        /// The default follows AsyncLoader::GetStartupMode: off, except for automated captures (ZAMIN_SCREENSHOT /
        /// ZAMIN_MAX_FRAMES) - ZAMIN_ASYNC_LOAD=1 / 0 decides over both.
        static void SetSynchronous(bool synchronous);
        static bool IsSynchronous();

        // ------------------------------------------------------------------ the policy (pure; tested without a GPU)
        struct PolicyEntry
        {
            uint32_t Width = 1, Height = 1;
            ImageFormat Format = ImageFormat::RGBA8;
            uint8_t TopMip = 0;      ///< the finest level it may have (its import size limit)
            uint8_t MinMip = 0;      ///< the coarsest level it may go to (always resident)
            uint8_t Resident = 0;    ///< the level its GPU object starts at now
            uint8_t Wanted = 0;      ///< the level its on-screen size asks for (after the hysteresis)
            float Priority = 0.0f;   ///< how much it is needed (screen coverage, aged when not seen)
            uint64_t LastSeen = 0;   ///< the frame it was last drawn
            bool Pinned = false;     ///< streaming off: always at TopMip
        };
        /// The level each entry should have: what it wants (keeping finer levels it already has while there is room),
        /// then - over `budget` (0: none) - one level at a time off the least-needed entry, never past its MinMip.
        /// `total`: the bytes of the result.
        static std::vector<uint8_t> FitBudget(std::span<const PolicyEntry> entries, uint64_t budget, uint64_t* total = nullptr);
        /// The mip level `texelsPerPixel` texels across one screen pixel ask for: log2 of the ratio (0 below 1).
        static float MipForTexelRatio(float texelsPerPixel);
        /// Hysteresis of one entry: `held` counts the frames `frameWanted` stayed coarser than `wanted`, `heldMin` the
        /// finest level wanted during them. Returns the new wanted level.
        static uint8_t ApplyHysteresis(uint8_t wanted, uint8_t frameWanted, uint32_t& held, uint8_t& heldMin, uint32_t delayFrames);

        // ------------------------------------------------------------------ feedback (renderers, main thread)
        /// `texelsPerPixel` texels of `texture` (along its denser axis) fall on one screen pixel where it was drawn this
        /// frame; `coverage` is its share of the screen (priority). Nothing for a texture that does not stream.
        static void NoteTexelRatio(const Texture2D* texture, float texelsPerPixel, float coverage);
        /// A streamed texture was bound for drawing (Texture2D::Bind): one no renderer gave a size for this frame
        /// (particles, foliage, an HLOD proxy, a custom shader) wants its finest level - as it would without streaming.
        static void NoteBound(const Texture2D* texture);
        /// The same for a quad (sprite, tile) drawn with `transform` (a unit quad) through `viewProjection` into a
        /// viewport of `viewportSize` pixels, showing `uvSpan` of the texture (its frame's share; x tiling).
        static void NoteQuad(const Texture2D* texture, const glm::mat4& transform, const glm::mat4& viewProjection, const glm::vec2& viewportSize,
                             const glm::vec2& uvSpan);
        /// Texels per pixel of a surface whose texture coordinates change by `uvPerWorldUnit` per world unit, seen at
        /// `distance` (perspective) through a projection whose [1][1] is `projectionScaleY` in a viewport `viewportHeight`
        /// pixels tall (orthographic: distance is ignored, projectionScaleY = 2 / visible height).
        static float WorldTexelRatio(uint32_t textureSize, float uvPerWorldUnit, float distance, float projectionScaleY, float viewportHeight,
                                     bool perspective);

        // ------------------------------------------------------------------ textures that stream (the GPU side)
        /// What the GPU side of a streamed texture does for the streamer (OpenGLTexture2D implements it).
        class Client
        {
        public:
            virtual ~Client() = default;
            /// Starts moving the GPU object to start at `level` (a worker reads what it needs; `immediate`: on the calling
            /// thread now). False when it cannot start (nothing changed).
            virtual bool BeginTransition(uint8_t level, bool immediate) = 0;
            /// Main thread: the next piece of the transition under way within `allowance` bytes (`immediate`: all of it).
            /// Sets `used`; true once it is over (done or failed).
            virtual bool StepTransition(uint64_t allowance, bool immediate, uint64_t& used) = 0;
            /// Bytes the transition under way holds on the GPU besides the resident object (its new object).
            virtual uint64_t GetTransientBytes() const = 0;
            virtual std::string GetName() const = 0;
        };
        struct EntryDesc
        {
            uint32_t Width = 1, Height = 1;  ///< the logical size (mip 0)
            ImageFormat Format = ImageFormat::RGBA8;
            uint8_t TopMip = 0, Resident = 0;
            bool Pinned = false;
        };
        /// Main thread. Returns the entry (also set as the texture's stream index).
        static int32_t Register(Texture2D* texture, Client* client, const EntryDesc& desc);
        /// The texture's format / size / limits changed (a reimport): its levels are what `desc` says now.
        static void Update(Texture2D* texture, const EntryDesc& desc);
        /// The texture's GPU object starts at `level` now (a transition finished; `failed`: it stays and is not retried).
        static void SetResident(Texture2D* texture, uint8_t level, bool failed = false);
        static void Unregister(Texture2D* texture);
        /// The minimum mip of a texture of this size (levels no larger than MinResidentSize, not finer than `topMip`).
        static uint8_t MinMipFor(uint32_t width, uint32_t height, uint8_t topMip);

        /// Main thread, once a frame (Application, after the background loads): wanted levels, the budget, transitions.
        static void Update();
        /// Every wanted level reached now, on this thread (tests, a capture, a thumbnail): Update until nothing changes.
        static void Flush(int maxRounds = 64);

        struct Stats
        {
            uint64_t Budget = 0;
            uint64_t ResidentBytes = 0;      ///< every streamed texture's GPU object
            uint64_t TransientBytes = 0;     ///< new objects of transitions under way
            uint64_t WantedBytes = 0;        ///< what the wanted levels would take
            uint64_t WholeBytes = 0;         ///< every texture with all of its levels (what no budget would hold)
            uint64_t TargetBytes = 0;        ///< what FitBudget allows
            uint64_t PeakBytes = 0;          ///< the most resident + transient seen at the end of an Update
            uint64_t UploadedBytes = 0;      ///< sent to the GPU by transitions (since ResetStats)
            uint64_t LastFrameUploadBytes = 0;
            uint64_t StreamedIn = 0, Dropped = 0, Failed = 0; ///< finished transitions (finer / coarser), failures
            uint32_t Textures = 0, Pinned = 0, InFlight = 0, BelowWanted = 0, AtMinimum = 0;
            uint64_t OverBudgetFrames = 0;   ///< Updates that ended above the budget (minimum mips alone over it)
            uint64_t Holes = 0;              ///< draws of a file texture still loading (its placeholder pixel shown)
            double LastUpdateMilliseconds = 0.0, MaxUpdateMilliseconds = 0.0;
            uint64_t Frame = 0;
        };
        static Stats GetStats();
        static void ResetStats();
        /// A file texture was bound for drawing before any of its levels arrived (TextureLibrary::LoadAsync's
        /// placeholder): counted in Stats::Holes. Once a texture has its minimum mip it never shows a hole again.
        static void NoteHole();
        /// One line of key=value statistics ("Texture residency: frame=... resident=..."): ZAMIN_TEXTURE_STATS=<N> logs
        /// it every N frames and at exit (Application); the residency tests read it.
        static std::string FormatStats(uint64_t frame);

        struct TextureInfo
        {
            std::string Name;
            uint32_t Width = 0, Height = 0;
            ImageFormat Format = ImageFormat::RGBA8;
            uint8_t Levels = 1, TopMip = 0, MinMip = 0, Resident = 0, Wanted = 0, FrameWanted = 0, Target = 0;
            uint64_t ResidentBytes = 0, WantedBytes = 0, FullBytes = 0;
            float Priority = 0.0f;
            uint64_t FramesSinceSeen = 0;
            bool Pinned = false, InFlight = false, Failed = false;
        };
        /// Every streamed texture now (the editor's Texture Residency panel).
        static std::vector<TextureInfo> Inspect();

        /// The mip debug view: streamed textures draw as a colour saying how their resident level compares with the
        /// wanted one (green: equal, blue: finer, yellow: one level coarser, red: two or more, grey: not streamed).
        static void SetDebugView(bool enabled);
        static bool IsDebugView();
        /// The colour of a texture in the debug view (RGBA, 0..1).
        static glm::vec4 DebugColor(int residentMinusWanted, bool streamed);
        /// The debug view's colour for this texture: 0 not streamed, 1 equal, 2 finer, 3 one coarser, 4 coarser.
        static int DebugClass(const Texture2D* texture);
    };

}
