#pragma once

/// @file
/// @brief Cooked textures (ZTEX): export-time decoded/resized/compressed texture data with an incremental cache.

#include "Zamin/Renderer/Texture.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Zamin {

    // How an export cooks its textures (the .zproject's "Export" section).
    struct TextureCookSettings
    {
        bool Enabled = true;
        bool Compress = true;          // deflate with per-row prediction (lossless)
        uint32_t MaxTextureSize = 0;   // px: larger mip-mapped, linear, frameless textures are halved down to it (0: keep)
        // Mip levels every quality level skips (Quality: TextureQuality): those are baked out of mip-mapped,
        // linear, frameless textures and the runtime samples the cooked texture as if they were still there.
        uint32_t QualitySkips = 0;     // (set by the export from the project's quality levels when MatchQuality)
        bool MatchQuality = true;
        bool Always = false;           // replace the source even when the cooked file is not smaller
        // Block compression on the GPU (BC1 / BC3 / BC4 / BC5) as each texture's import setting says (Auto: mip-mapped,
        // linearly filtered textures). Off: every texture is stored lossless.
        bool GPUCompression = true;

        bool operator==(const TextureCookSettings&) const = default;
    };

    // How one texture is cooked (its import settings).
    struct TextureCookOptions
    {
        bool Resizable = false;        // the size limits and quality skips may remove its largest levels (UV-sampled)
        bool Mipmaps = true;           // a mip chain is stored (else the one level)
        bool Linear = true;            // linear filtering (Auto compresses only these)
        uint32_t MaxSize = 0;          // the texture's own size limit (import MaxSize; 0: none)
        TextureCompression Compression = TextureCompression::Auto;

        bool operator==(const TextureCookOptions&) const = default;
    };

    // The level table of a ZTEX version 2 file: a texture's mip chain, the levels a size limit removed left out.
    // Levels are stored rows bottom first (blocks of 4 rows for BC formats), each raw or deflated (with per-row
    // prediction for uncompressed formats), so a reader takes only the levels it needs (TextureMipSource).
    struct CookedChain
    {
        uint32_t Width = 0, Height = 0;  // the source's size: logical mip 0 (what the texture reports)
        ImageFormat Format = ImageFormat::RGBA8;
        uint32_t Channels = 4;           // the decoded source's channels (1, 3, 4)
        uint32_t FirstLevel = 0;         // the first level stored
        uint32_t QualitySkips = 0;       // of FirstLevel: levels removed because every quality level skips them
        uint64_t SourceHash = 0;
        struct Level
        {
            uint64_t Offset = 0, Size = 0;
            bool Deflated = false;
        };
        std::vector<Level> Levels;       // FirstLevel, FirstLevel + 1 ... (to 1 x 1 with mipmaps)
        uint32_t LastLevel() const { return FirstLevel + uint32_t(Levels.size()) - 1; }
    };

    // What a cooked file says about itself (its header).
    struct CookedTextureInfo
    {
        uint32_t Width = 0, Height = 0, Channels = 0;
        uint32_t SourceWidth = 0, SourceHeight = 0;
        uint32_t BakedSkips = 0;       // mip levels removed at cook time (the runtime skips that many fewer)
        uint64_t SourceHash = 0;
        bool Compressed = false;
    };

    // One texture of an export's cook (the report, cook-manifest.json).
    struct CookedAsset
    {
        std::string Path;              // asset-relative
        std::string Action;            // "cooked" (ZTEX written), "kept" (source smaller), "failed"
        uint64_t SourceBytes = 0, CookedBytes = 0;
        uint32_t Width = 0, Height = 0, SourceWidth = 0, SourceHeight = 0;
        bool CacheHit = false;
        std::string Note;              // why it was kept / resized / what failed
        std::string Format;            // the GPU format of the cooked texture ("BC1", "RGBA8" ...; empty when kept)
        uint64_t GPUBytes = 0;         // its GPU bytes with every stored mip level
        uint32_t Levels = 0;           // mip levels stored
        bool operator==(const CookedAsset&) const = default;
    };

    class TextureCook
    {
    public:
        static constexpr uint32_t FormatVersion = 1;   // single level, lossless (Encode / Decode)
        static constexpr uint32_t ChainVersion = 2;    // a mip chain in any ImageFormat (EncodeChain / ReadLevels)
        static constexpr const char* ManifestFileName = "cook-manifest.json";
        // The cache folder of a project's cooks (<project>/Build/CookCache).
        static std::filesystem::path DefaultCacheDirectory(const std::filesystem::path& projectDirectory);

        // The data / file starts with the ZTEX header (a cooked texture keeps its source's path in an export).
        static bool IsCooked(const void* data, size_t size);
        static bool IsCookedFile(const std::filesystem::path& file);
        // Pixels: 8-bit, `channels` (1, 3 or 4), rows bottom first (as OpenGL and the texture loader keep them).
        static std::vector<uint8_t> Encode(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t channels, bool compress,
                                           const CookedTextureInfo& source);
        static bool Decode(const uint8_t* data, size_t size, std::vector<uint8_t>& pixels, CookedTextureInfo& info, std::string* error = nullptr);
        static bool DecodeFile(const std::filesystem::path& file, std::vector<uint8_t>& pixels, CookedTextureInfo& info, std::string* error = nullptr);
        static bool ReadInfo(const std::filesystem::path& file, CookedTextureInfo& info);
        // The version of a cooked file (0: not one).
        static uint32_t FileVersion(const std::filesystem::path& file);

        // ---- version 2: mip chains
        // `levels`: the chain's levels from chain.FirstLevel, raw (rows bottom first / blocks); the table is filled here.
        static std::vector<uint8_t> EncodeChain(const std::vector<std::vector<uint8_t>>& levels, CookedChain chain, bool deflate);
        // Header and level table (`size`: the whole file's size; `data` holds at least the header and the table).
        static bool ParseChain(const uint8_t* data, size_t available, uint64_t size, CookedChain& chain, std::string* error = nullptr);
        static bool ReadChain(const std::filesystem::path& file, CookedChain& chain, std::string* error = nullptr);
        // Levels `first` .. the last, raw: only their bytes are read from the file (any thread).
        static bool ReadLevels(const std::filesystem::path& file, const CookedChain& chain, uint32_t first, std::vector<std::vector<uint8_t>>& levels,
                               std::string* error = nullptr);
        static bool ReadLevels(const uint8_t* data, size_t size, const CookedChain& chain, uint32_t first, std::vector<std::vector<uint8_t>>& levels,
                               std::string* error = nullptr);
        // The levels of decoded pixels (rows bottom first, `channels` 1..4; 2 is widened to 4) from `firstLevel`: 2x2 box
        // averages of the full image, each stored in `format` (None: R8 / RGB8 / RGBA8 by channels). One level without
        // `mipmaps`. Sets chain.Format / Channels.
        static std::vector<std::vector<uint8_t>> BuildLevels(std::vector<uint8_t> pixels, uint32_t width, uint32_t height, uint32_t channels,
                                                             ImageFormat format, uint32_t firstLevel, bool mipmaps, CookedChain& chain);
        // What a chain's header says in version 1 terms (its first stored level's size, the source size).
        static CookedTextureInfo ChainInfo(const CookedChain& chain);
        // The uncompressed format of decoded pixels with `channels` channels.
        static ImageFormat PlainFormat(uint32_t channels);
        // 2x2 box halving of 8-bit pixels (any channel count, odd sizes clamp).
        static void Halve(std::vector<uint8_t>& pixels, uint32_t& width, uint32_t& height, uint32_t channels);

        // The cache key: the source bytes, the settings that change the output and the format version.
        static uint64_t CacheKey(const std::vector<uint8_t>& sourceBytes, const TextureCookSettings& settings, bool resizable);
        static uint64_t CacheKey(const std::vector<uint8_t>& sourceBytes, const TextureCookSettings& settings, const TextureCookOptions& options);
        // The first level a cook keeps of a `width` x `height` texture (size limits, quality skips; only when resizable /
        // the texture's own MaxSize); `qualitySkips` gets how many of those came from the quality skips.
        static uint32_t FirstLevelFor(uint32_t width, uint32_t height, const TextureCookSettings& settings, const TextureCookOptions& options,
                                      uint32_t* qualitySkips = nullptr);

        struct Result
        {
            bool Ok = false, CacheHit = false, Resized = false;
            std::vector<uint8_t> Bytes;   // the ZTEX file
            CookedTextureInfo Info;
            ImageFormat Format = ImageFormat::RGBA8; // what the GPU keeps
            uint64_t GPUBytes = 0;        // its resident bytes with every stored level
            uint64_t SourceBytes = 0;
            std::string Error;
        };
        // Cooks one image file (any thread): from `cacheDirectory` when a valid entry for its key is there, else
        // decoded, resized (only when `resizable`), encoded and stored there. An empty cache folder: no cache.
        static Result CookFile(const std::filesystem::path& source, const TextureCookSettings& settings, bool resizable,
                               const std::filesystem::path& cacheDirectory);
        // The same with the texture's own options (the export: from its .zmeta). The result is a ZTEX 2 mip chain.
        static Result CookFile(const std::filesystem::path& source, const TextureCookSettings& settings, const TextureCookOptions& options,
                               const std::filesystem::path& cacheDirectory);
        // The same for pixels made in memory (an atlas page re-packed by the cook), rows top first, RGBA8.
        static Result CookPixels(const std::vector<uint8_t>& rgbaTopFirst, uint32_t width, uint32_t height, const TextureCookSettings& settings,
                                 const std::filesystem::path& cacheDirectory);

        // cook-manifest.json (next to the exported project): the settings, every texture and the atlas pages.
        static std::string ManifestToJson(const TextureCookSettings& settings, const std::vector<CookedAsset>& assets,
                                          const std::string& atlasTable);
        static bool ManifestFromJson(const std::string& text, std::vector<CookedAsset>& assets);
    };

}
