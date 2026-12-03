#include "Zamin/Asset/TextureCook.h"
#include "Zamin/Core/JsonParse.h"

#include "Zamin/Asset/TextureAtlas.h"
#include "Zamin/Asset/TextureCompress.h"
#include "Zamin/Renderer/TextureStreaming.h"
#include "Zamin/Utils/FileSystem.h"

#include <stb_image.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace Zamin {

    namespace fs = std::filesystem;

    namespace {
        constexpr size_t HeaderSize = 48;
        constexpr uint8_t FlagCompressed = 1;

        template<typename T> void Put(std::vector<uint8_t>& out, size_t at, T value) { std::memcpy(out.data() + at, &value, sizeof(T)); }
        template<typename T> T Get(const uint8_t* data, size_t at)
        {
            T value;
            std::memcpy(&value, data + at, sizeof(T));
            return value;
        }

        // Per-row prediction (like PNG's filters): 0 none, 1 left, 2 up, 3 average; the row whose residuals are
        // smallest in sum is chosen.
        std::vector<uint8_t> Filter(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t channels)
        {
            const size_t stride = size_t(width) * channels;
            std::vector<uint8_t> out(height * (stride + 1));
            std::vector<uint8_t> candidate(stride), best(stride);
            for (uint32_t y = 0; y < height; y++)
            {
                const uint8_t* row = pixels + y * stride;
                const uint8_t* up = y ? row - stride : nullptr;
                uint64_t bestScore = ~0ull;
                uint8_t bestType = 0;
                for (uint8_t type = 0; type < 4; type++)
                {
                    uint64_t score = 0;
                    for (size_t i = 0; i < stride; i++)
                    {
                        const int left = i >= channels ? row[i - channels] : 0, above = up ? up[i] : 0;
                        const int predicted = type == 0 ? 0 : type == 1 ? left : type == 2 ? above : (left + above) / 2;
                        const uint8_t residual = uint8_t(row[i] - predicted);
                        candidate[i] = residual;
                        score += residual < 128 ? residual : 256 - residual;
                    }
                    if (score < bestScore)
                    {
                        bestScore = score;
                        bestType = type;
                        best.swap(candidate);
                    }
                }
                out[y * (stride + 1)] = bestType;
                std::copy(best.begin(), best.end(), out.begin() + std::ptrdiff_t(y * (stride + 1) + 1));
            }
            return out;
        }

        bool Unfilter(const uint8_t* filtered, uint32_t width, uint32_t height, uint32_t channels, std::vector<uint8_t>& pixels)
        {
            const size_t stride = size_t(width) * channels;
            pixels.resize(stride * height);
            for (uint32_t y = 0; y < height; y++)
            {
                const uint8_t type = filtered[y * (stride + 1)];
                if (type > 3) return false;
                const uint8_t* in = filtered + y * (stride + 1) + 1;
                uint8_t* row = pixels.data() + y * stride;
                const uint8_t* up = y ? row - stride : nullptr;
                for (size_t i = 0; i < stride; i++)
                {
                    const int left = i >= channels ? row[i - channels] : 0, above = up ? up[i] : 0;
                    const int predicted = type == 0 ? 0 : type == 1 ? left : type == 2 ? above : (left + above) / 2;
                    row[i] = uint8_t(in[i] + predicted);
                }
            }
            return true;
        }
    }

    fs::path TextureCook::DefaultCacheDirectory(const fs::path& projectDirectory) { return projectDirectory / "Build" / "CookCache"; }

    bool TextureCook::IsCooked(const void* data, size_t size) { return size >= HeaderSize && std::memcmp(data, "ZTEX", 4) == 0; }

    bool TextureCook::IsCookedFile(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        char magic[4] = {};
        return in.read(magic, 4) && std::memcmp(magic, "ZTEX", 4) == 0;
    }

    std::vector<uint8_t> TextureCook::Encode(const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t channels, bool compress,
                                             const CookedTextureInfo& source)
    {
        std::vector<uint8_t> filtered = Filter(pixels, width, height, channels);
        std::vector<uint8_t> payload;
        bool compressed = false;
        if (compress)
        {
            int length = 0;
            if (unsigned char* z = stbi_zlib_compress(filtered.data(), int(filtered.size()), &length, 8))
            {
                if (length > 0 && size_t(length) < filtered.size())
                {
                    payload.assign(z, z + length);
                    compressed = true;
                }
                std::free(z);
            }
        }
        if (!compressed) payload = std::move(filtered);
        std::vector<uint8_t> out(HeaderSize + payload.size(), 0);
        std::memcpy(out.data(), "ZTEX", 4);
        Put<uint32_t>(out, 4, FormatVersion);
        Put<uint32_t>(out, 8, width);
        Put<uint32_t>(out, 12, height);
        out[16] = uint8_t(channels);
        out[17] = compressed ? FlagCompressed : 0;
        out[18] = uint8_t(std::min(source.BakedSkips, 15u));
        Put<uint32_t>(out, 20, source.SourceWidth ? source.SourceWidth : width);
        Put<uint32_t>(out, 24, source.SourceHeight ? source.SourceHeight : height);
        Put<uint64_t>(out, 32, source.SourceHash);
        Put<uint64_t>(out, 40, payload.size());
        std::copy(payload.begin(), payload.end(), out.begin() + HeaderSize);
        return out;
    }

    static bool ParseHeader(const uint8_t* data, size_t size, CookedTextureInfo& info, uint64_t& payload, std::string* error)
    {
        auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };
        if (!TextureCook::IsCooked(data, size)) return fail("not a cooked texture");
        if (Get<uint32_t>(data, 4) != TextureCook::FormatVersion) return fail("cooked by another engine version");
        info.Width = Get<uint32_t>(data, 8);
        info.Height = Get<uint32_t>(data, 12);
        info.Channels = data[16];
        info.Compressed = (data[17] & FlagCompressed) != 0;
        info.BakedSkips = data[18];
        info.SourceWidth = Get<uint32_t>(data, 20);
        info.SourceHeight = Get<uint32_t>(data, 24);
        info.SourceHash = Get<uint64_t>(data, 32);
        payload = Get<uint64_t>(data, 40);
        if (!info.Width || !info.Height || info.Width > 16384 || info.Height > 16384) return fail("bad size in the cooked header");
        if (info.Channels != 1 && info.Channels != 3 && info.Channels != 4) return fail("bad channel count in the cooked header");
        if (payload > size - HeaderSize) return fail("the cooked file is truncated");
        return true;
    }

    bool TextureCook::Decode(const uint8_t* data, size_t size, std::vector<uint8_t>& pixels, CookedTextureInfo& info, std::string* error)
    {
        uint64_t payload = 0;
        if (!ParseHeader(data, size, info, payload, error)) return false;
        const size_t raw = size_t(info.Height) * (size_t(info.Width) * info.Channels + 1);
        std::vector<uint8_t> filtered;
        const uint8_t* source = data + HeaderSize;
        if (info.Compressed)
        {
            filtered.resize(raw);
            const int written = stbi_zlib_decode_buffer(reinterpret_cast<char*>(filtered.data()), int(raw), reinterpret_cast<const char*>(source), int(payload));
            if (written != int(raw))
            {
                if (error) *error = "the cooked pixels are damaged";
                return false;
            }
            source = filtered.data();
        }
        else if (payload != raw)
        {
            if (error) *error = "the cooked file has the wrong size";
            return false;
        }
        if (!Unfilter(source, info.Width, info.Height, info.Channels, pixels))
        {
            if (error) *error = "the cooked pixels are damaged";
            return false;
        }
        return true;
    }

    bool TextureCook::DecodeFile(const fs::path& file, std::vector<uint8_t>& pixels, CookedTextureInfo& info, std::string* error)
    {
        const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(file);
        if (bytes.empty())
        {
            if (error) *error = "file not found";
            return false;
        }
        if (bytes.size() >= 8 && Get<uint32_t>(bytes.data(), 4) == ChainVersion)
        {
            // A mip chain: its first stored level, uncompressed (block formats decoded).
            CookedChain chain;
            std::vector<std::vector<uint8_t>> levels;
            if (!ParseChain(bytes.data(), bytes.size(), bytes.size(), chain, error) || !ReadLevels(bytes.data(), bytes.size(), chain, chain.FirstLevel, levels, error))
                return false;
            info = ChainInfo(chain);
            if (TextureBytes::IsBlockCompressed(chain.Format))
            {
                if (!TextureCompress::Decode(chain.Format, levels[0].data(), levels[0].size(), info.Width, info.Height, info.Channels, pixels))
                {
                    if (error) *error = "the cooked blocks are damaged";
                    return false;
                }
            }
            else
                pixels = std::move(levels[0]);
            return true;
        }
        return Decode(bytes.data(), bytes.size(), pixels, info, error);
    }

    bool TextureCook::ReadInfo(const fs::path& file, CookedTextureInfo& info)
    {
        if (FileVersion(file) == ChainVersion)
        {
            CookedChain chain;
            if (!ReadChain(file, chain)) return false;
            info = ChainInfo(chain);
            return true;
        }
        std::ifstream in(file, std::ios::binary);
        uint8_t header[HeaderSize];
        if (!in.read(reinterpret_cast<char*>(header), HeaderSize)) return false;
        std::error_code ec;
        const uint64_t size = fs::file_size(file, ec);
        uint64_t payload = 0;
        return !ec && ParseHeader(header, size_t(std::min<uint64_t>(size, ~size_t(0))), info, payload, nullptr);
    }

    uint32_t TextureCook::FileVersion(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        uint8_t header[8] = {};
        if (!in.read(reinterpret_cast<char*>(header), 8) || std::memcmp(header, "ZTEX", 4) != 0) return 0;
        return Get<uint32_t>(header, 4);
    }

    // ------------------------------------------------------------------ version 2: mip chains
    namespace {
        constexpr size_t LevelEntrySize = 24;
        constexpr uint8_t LevelDeflated = 1;

        bool ValidFormat(uint8_t format)
        {
            switch (ImageFormat(format))
            {
                case ImageFormat::R8: case ImageFormat::RGB8: case ImageFormat::RGBA8:
                case ImageFormat::BC1: case ImageFormat::BC3: case ImageFormat::BC4: case ImageFormat::BC5: return true;
                default: return false;
            }
        }
    }

    CookedTextureInfo TextureCook::ChainInfo(const CookedChain& chain)
    {
        CookedTextureInfo info;
        info.Width = TextureBytes::LevelSize(chain.Width, chain.FirstLevel);
        info.Height = TextureBytes::LevelSize(chain.Height, chain.FirstLevel);
        const uint32_t channels = TextureBytes::Channels(chain.Format);
        info.Channels = channels == 2 ? 4 : channels;
        info.SourceWidth = chain.Width;
        info.SourceHeight = chain.Height;
        info.BakedSkips = chain.QualitySkips;
        info.SourceHash = chain.SourceHash;
        for (const auto& level : chain.Levels) info.Compressed = info.Compressed || level.Deflated;
        return info;
    }

    ImageFormat TextureCook::PlainFormat(uint32_t channels) { return channels == 1 ? ImageFormat::R8 : channels == 3 ? ImageFormat::RGB8 : ImageFormat::RGBA8; }

    std::vector<uint8_t> TextureCook::EncodeChain(const std::vector<std::vector<uint8_t>>& levels, CookedChain chain, bool deflate)
    {
        const size_t table = HeaderSize + levels.size() * LevelEntrySize;
        std::vector<std::vector<uint8_t>> stored(levels.size());
        chain.Levels.assign(levels.size(), {});
        uint64_t offset = table;
        const bool plain = !TextureBytes::IsBlockCompressed(chain.Format);
        for (size_t i = 0; i < levels.size(); i++)
        {
            const uint32_t level = chain.FirstLevel + uint32_t(i);
            bool deflated = false;
            if (deflate)
            {
                // Uncompressed levels with per-row prediction first (as version 1); blocks as they are.
                std::vector<uint8_t> input = plain ? Filter(levels[i].data(), TextureBytes::LevelSize(chain.Width, level), TextureBytes::LevelSize(chain.Height, level),
                                                            TextureBytes::UnitBytes(chain.Format))
                                                   : std::vector<uint8_t>();
                const std::vector<uint8_t>& source = plain ? input : levels[i];
                int length = 0;
                if (unsigned char* z = stbi_zlib_compress(const_cast<unsigned char*>(source.data()), int(source.size()), &length, 8))
                {
                    if (length > 0 && size_t(length) < levels[i].size())
                    {
                        stored[i].assign(z, z + length);
                        deflated = true;
                    }
                    std::free(z);
                }
            }
            if (!deflated) stored[i] = levels[i];
            chain.Levels[i].Offset = offset;
            chain.Levels[i].Size = stored[i].size();
            chain.Levels[i].Deflated = deflated;
            offset += stored[i].size();
        }
        std::vector<uint8_t> out(size_t(offset), 0);
        std::memcpy(out.data(), "ZTEX", 4);
        Put<uint32_t>(out, 4, ChainVersion);
        Put<uint32_t>(out, 8, chain.Width);
        Put<uint32_t>(out, 12, chain.Height);
        out[16] = uint8_t(chain.Format);
        out[17] = uint8_t(chain.Channels);
        out[18] = uint8_t(chain.FirstLevel);
        out[19] = uint8_t(levels.size());
        out[20] = uint8_t(std::min(chain.QualitySkips, 255u));
        Put<uint64_t>(out, 24, chain.SourceHash);
        Put<uint64_t>(out, 32, HeaderSize);
        Put<uint64_t>(out, 40, offset);
        for (size_t i = 0; i < levels.size(); i++)
        {
            const size_t at = HeaderSize + i * LevelEntrySize;
            Put<uint64_t>(out, at, chain.Levels[i].Offset);
            Put<uint64_t>(out, at + 8, chain.Levels[i].Size);
            out[at + 16] = chain.Levels[i].Deflated ? LevelDeflated : 0;
            std::copy(stored[i].begin(), stored[i].end(), out.begin() + std::ptrdiff_t(chain.Levels[i].Offset));
        }
        return out;
    }

    bool TextureCook::ParseChain(const uint8_t* data, size_t available, uint64_t size, CookedChain& chain, std::string* error)
    {
        auto fail = [&](const char* why) {
            if (error) *error = why;
            return false;
        };
        if (available < HeaderSize || std::memcmp(data, "ZTEX", 4) != 0) return fail("not a cooked texture");
        if (Get<uint32_t>(data, 4) != ChainVersion) return fail("not a cooked mip chain");
        chain = {};
        chain.Width = Get<uint32_t>(data, 8);
        chain.Height = Get<uint32_t>(data, 12);
        if (!ValidFormat(data[16])) return fail("unknown format in the cooked header");
        chain.Format = ImageFormat(data[16]);
        chain.Channels = data[17];
        chain.FirstLevel = data[18];
        const uint32_t count = data[19];
        chain.QualitySkips = data[20];
        chain.SourceHash = Get<uint64_t>(data, 24);
        const uint64_t end = Get<uint64_t>(data, 40);
        if (!chain.Width || !chain.Height || chain.Width > 16384 || chain.Height > 16384) return fail("bad size in the cooked header");
        if (chain.Channels < 1 || chain.Channels > 4) return fail("bad channel count in the cooked header");
        const uint32_t levels = TextureBytes::LevelCount(chain.Width, chain.Height);
        if (count == 0 || chain.FirstLevel + count > levels) return fail("bad level table in the cooked header");
        if (end != size) return fail("the cooked file is truncated");
        if (available < HeaderSize + count * LevelEntrySize) return fail("the cooked file is truncated");
        for (uint32_t i = 0; i < count; i++)
        {
            const size_t at = HeaderSize + i * LevelEntrySize;
            CookedChain::Level level;
            level.Offset = Get<uint64_t>(data, at);
            level.Size = Get<uint64_t>(data, at + 8);
            level.Deflated = (data[at + 16] & LevelDeflated) != 0;
            const uint64_t raw = TextureBytes::Level(chain.Format, chain.Width, chain.Height, chain.FirstLevel + i);
            if (level.Offset < HeaderSize + count * LevelEntrySize || level.Offset > size || level.Size > size - level.Offset) return fail("the cooked file is truncated");
            if (!level.Deflated && level.Size != raw) return fail("the cooked file has the wrong size");
            chain.Levels.push_back(level);
        }
        return true;
    }

    bool TextureCook::ReadChain(const fs::path& file, CookedChain& chain, std::string* error)
    {
        std::ifstream in(file, std::ios::binary);
        std::error_code ec;
        const uint64_t size = fs::file_size(file, ec);
        if (!in || ec)
        {
            if (error) *error = "file not found";
            return false;
        }
        std::vector<uint8_t> head(size_t(std::min<uint64_t>(size, HeaderSize + 32 * LevelEntrySize)));
        if (!in.read(reinterpret_cast<char*>(head.data()), std::streamsize(head.size())))
        {
            if (error) *error = "the cooked file is truncated";
            return false;
        }
        return ParseChain(head.data(), head.size(), size, chain, error);
    }

    // One stored level back to its raw bytes.
    static bool UnpackLevel(const CookedChain& chain, size_t index, const uint8_t* stored, std::vector<uint8_t>& out,
                            std::string* error);

    bool TextureCook::ReadLevels(const fs::path& file, const CookedChain& chain, uint32_t first, std::vector<std::vector<uint8_t>>& levels, std::string* error)
    {
        levels.clear();
        if (first < chain.FirstLevel || first > chain.LastLevel())
        {
            if (error) *error = "the level is not in the cooked file";
            return false;
        }
        std::ifstream in(file, std::ios::binary);
        if (!in)
        {
            if (error) *error = "file not found";
            return false;
        }
        const size_t begin = first - chain.FirstLevel;
        const uint64_t from = chain.Levels[begin].Offset;
        uint64_t to = from;
        for (size_t i = begin; i < chain.Levels.size(); i++) to = std::max(to, chain.Levels[i].Offset + chain.Levels[i].Size);
        std::vector<uint8_t> bytes(size_t(to - from));
        in.seekg(std::streamoff(from));
        if (!in.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())))
        {
            if (error) *error = "the cooked file is truncated";
            return false;
        }
        for (size_t i = begin; i < chain.Levels.size(); i++)
        {
            levels.emplace_back();
            if (!UnpackLevel(chain, i, bytes.data() + (chain.Levels[i].Offset - from), levels.back(), error)) return false;
        }
        return true;
    }

    bool TextureCook::ReadLevels(const uint8_t* data, size_t size, const CookedChain& chain, uint32_t first, std::vector<std::vector<uint8_t>>& levels,
                                 std::string* error)
    {
        levels.clear();
        if (first < chain.FirstLevel || first > chain.LastLevel())
        {
            if (error) *error = "the level is not in the cooked file";
            return false;
        }
        for (size_t i = first - chain.FirstLevel; i < chain.Levels.size(); i++)
        {
            if (chain.Levels[i].Offset + chain.Levels[i].Size > size)
            {
                if (error) *error = "the cooked file is truncated";
                return false;
            }
            levels.emplace_back();
            if (!UnpackLevel(chain, i, data + chain.Levels[i].Offset, levels.back(), error)) return false;
        }
        return true;
    }

    static bool UnpackLevel(const CookedChain& chain, size_t index, const uint8_t* stored, std::vector<uint8_t>& out,
                            std::string* error)
    {
        const CookedChain::Level& level = chain.Levels[index];
        const uint32_t mip = chain.FirstLevel + uint32_t(index);
        const uint64_t raw = TextureBytes::Level(chain.Format, chain.Width, chain.Height, mip);
        if (!level.Deflated)
        {
            out.assign(stored, stored + raw);
            return true;
        }
        const bool plain = !TextureBytes::IsBlockCompressed(chain.Format);
        const uint32_t w = TextureBytes::LevelSize(chain.Width, mip), h = TextureBytes::LevelSize(chain.Height, mip);
        const uint32_t unit = TextureBytes::UnitBytes(chain.Format);
        const size_t inflated = plain ? size_t(h) * (size_t(w) * unit + 1) : size_t(raw);
        std::vector<uint8_t> buffer(inflated);
        const int written = stbi_zlib_decode_buffer(reinterpret_cast<char*>(buffer.data()), int(inflated), reinterpret_cast<const char*>(stored), int(level.Size));
        if (written != int(inflated) || (plain && !Unfilter(buffer.data(), w, h, unit, out)))
        {
            if (error) *error = "the cooked pixels are damaged";
            return false;
        }
        if (!plain) out = std::move(buffer);
        return true;
    }

    std::vector<std::vector<uint8_t>> TextureCook::BuildLevels(std::vector<uint8_t> pixels, uint32_t width, uint32_t height, uint32_t channels, ImageFormat format,
                                                                uint32_t firstLevel, bool mipmaps, CookedChain& chain)
    {
        if (channels == 2)
        {
            // Grey + alpha: widened to RGBA (as the texture loader does).
            std::vector<uint8_t> rgba(size_t(width) * height * 4);
            for (size_t i = 0, n = size_t(width) * height; i < n; i++)
                rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = pixels[i * 2], rgba[i * 4 + 3] = pixels[i * 2 + 1];
            pixels = std::move(rgba);
            channels = 4;
        }
        if (format == ImageFormat::None) format = PlainFormat(channels);
        chain.Width = width;
        chain.Height = height;
        chain.Channels = channels;
        chain.Format = format;
        const uint32_t count = TextureBytes::LevelCount(width, height);
        chain.FirstLevel = std::min(firstLevel, count - 1);
        const uint32_t last = mipmaps ? count - 1 : chain.FirstLevel;
        std::vector<std::vector<uint8_t>> levels;
        uint32_t w = width, h = height;
        for (uint32_t level = 0; level <= last; level++)
        {
            if (level > 0) Halve(pixels, w, h, channels);
            if (level < chain.FirstLevel) continue;
            if (TextureBytes::IsBlockCompressed(format))
                levels.push_back(TextureCompress::Encode(format, pixels.data(), w, h, channels));
            else if (TextureBytes::UnitBytes(format) == channels)
                levels.push_back(pixels);
            else
            {
                // A plain format with other channels than the source (an explicit choice): converted per pixel.
                const uint32_t out = TextureBytes::UnitBytes(format);
                std::vector<uint8_t> converted(size_t(w) * h * out);
                for (size_t i = 0, n = size_t(w) * h; i < n; i++)
                    for (uint32_t c = 0; c < out; c++)
                        converted[i * out + c] = c < channels ? pixels[i * channels + c] : channels == 1 && c < 3 ? pixels[i] : 255;
                levels.push_back(std::move(converted));
            }
        }
        return levels;
    }

    void TextureCook::Halve(std::vector<uint8_t>& pixels, uint32_t& width, uint32_t& height, uint32_t channels)
    {
        const uint32_t w = std::max(1u, width / 2), h = std::max(1u, height / 2);
        std::vector<uint8_t> out(size_t(w) * h * channels);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                for (uint32_t c = 0; c < channels; c++)
                {
                    auto at = [&](uint32_t sx, uint32_t sy) { return uint32_t(pixels[(size_t(std::min(sy, height - 1)) * width + std::min(sx, width - 1)) * channels + c]); };
                    out[(size_t(y) * w + x) * channels + c] = uint8_t((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
                }
        pixels = std::move(out);
        width = w;
        height = h;
    }

    uint64_t TextureCook::CacheKey(const std::vector<uint8_t>& sourceBytes, const TextureCookSettings& settings, bool resizable)
    {
        TextureCookOptions options;
        options.Resizable = resizable;
        options.Compression = TextureCompression::None;
        return CacheKey(sourceBytes, settings, options);
    }

    uint64_t TextureCook::CacheKey(const std::vector<uint8_t>& sourceBytes, const TextureCookSettings& settings, const TextureCookOptions& options)
    {
        uint64_t hash = HashBytes(sourceBytes.data(), sourceBytes.size());
        // Everything that changes the output, with the format version.
        const uint32_t values[11] = { ChainVersion, settings.Compress ? 1u : 0u, options.Resizable ? settings.MaxTextureSize : 0u,
                                      options.Resizable ? settings.QualitySkips : 0u, options.Resizable ? 1u : 0u, settings.GPUCompression ? 1u : 0u,
                                      options.Mipmaps ? 1u : 0u, options.Linear ? 1u : 0u, options.MaxSize, uint32_t(options.Compression), 0x5a544558u };
        return HashBytes(values, sizeof(values), hash);
    }

    uint32_t TextureCook::FirstLevelFor(uint32_t width, uint32_t height, const TextureCookSettings& settings, const TextureCookOptions& options,
                                        uint32_t* qualitySkips)
    {
        const uint32_t levels = TextureBytes::LevelCount(width, height);
        uint32_t first = 0, skips = 0;
        auto fits = [&](uint32_t level, uint32_t limit) {
            return std::max(TextureBytes::LevelSize(width, level), TextureBytes::LevelSize(height, level)) <= limit;
        };
        if (options.Mipmaps)
        {
            if (options.Resizable)
            {
                // Quality levels that all skip mips: those levels never show, so they are left out.
                skips = std::min(settings.QualitySkips, levels - 1);
                first = skips;
                while (settings.MaxTextureSize && first + 1 < levels && !fits(first, settings.MaxTextureSize)) first++;
            }
            while (options.MaxSize && first + 1 < levels && !fits(first, options.MaxSize)) first++;
        }
        if (qualitySkips) *qualitySkips = skips;
        return first;
    }

    static TextureCook::Result FromCache(const fs::path& cacheDirectory, uint64_t key)
    {
        TextureCook::Result r;
        if (cacheDirectory.empty()) return r;
        const fs::path file = cacheDirectory / std::format("{:016x}.ztex", key);
        std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(file);
        CookedChain chain;
        std::vector<std::vector<uint8_t>> levels;
        // (every level read back: a damaged entry is a miss and is written again)
        if (bytes.empty() || !TextureCook::ParseChain(bytes.data(), bytes.size(), bytes.size(), chain) ||
            !TextureCook::ReadLevels(bytes.data(), bytes.size(), chain, chain.FirstLevel, levels))
            return r;
        r.Info = TextureCook::ChainInfo(chain);
        r.Format = chain.Format;
        r.GPUBytes = TextureBytes::Chain(chain.Format, chain.Width, chain.Height, chain.FirstLevel) -
                     TextureBytes::Chain(chain.Format, chain.Width, chain.Height, chain.LastLevel() + 1);
        r.Bytes = std::move(bytes);
        r.Ok = r.CacheHit = true;
        return r;
    }

    static void ToCache(const fs::path& cacheDirectory, uint64_t key, const std::vector<uint8_t>& bytes)
    {
        if (cacheDirectory.empty()) return;
        std::error_code ec;
        fs::create_directories(cacheDirectory, ec);
        const fs::path file = cacheDirectory / std::format("{:016x}.ztex", key);
        const fs::path temporary = file.string() + ".tmp";
        if (FileSystem::WriteBinaryFile(temporary, bytes.data(), bytes.size())) fs::rename(temporary, file, ec);
    }

    static TextureCook::Result CookDecoded(std::vector<uint8_t> pixels, uint32_t width, uint32_t height, uint32_t channels, const TextureCookSettings& settings,
                                           const TextureCookOptions& options, uint64_t sourceHash)
    {
        TextureCook::Result r;
        CookedChain chain;
        chain.SourceHash = sourceHash;
        uint32_t skips = 0;
        const uint32_t first = TextureCook::FirstLevelFor(width, height, settings, options, &skips);
        chain.QualitySkips = skips;
        r.Resized = first > 0;
        const bool opaque = channels != 4 || TextureCompress::IsOpaque(pixels.data(), size_t(width) * height);
        const ImageFormat format = settings.GPUCompression || options.Compression == TextureCompression::None
                                       ? TextureCompress::Choose(options.Compression, channels == 2 ? 4 : channels, opaque, options.Mipmaps && options.Linear)
                                       : ImageFormat::None;
        auto levels = TextureCook::BuildLevels(std::move(pixels), width, height, channels, format, first, options.Mipmaps, chain);
        r.Bytes = TextureCook::EncodeChain(levels, chain, settings.Compress);
        CookedChain stored;
        TextureCook::ParseChain(r.Bytes.data(), r.Bytes.size(), r.Bytes.size(), stored);
        r.Info = TextureCook::ChainInfo(stored);
        r.Format = chain.Format;
        r.GPUBytes = 0;
        for (const auto& level : levels) r.GPUBytes += level.size();
        r.Ok = true;
        return r;
    }

    TextureCook::Result TextureCook::CookFile(const fs::path& source, const TextureCookSettings& settings, bool resizable, const fs::path& cacheDirectory)
    {
        TextureCookOptions options;
        options.Resizable = resizable;
        options.Compression = TextureCompression::None; // (lossless: what this older entry point always made)
        return CookFile(source, settings, options, cacheDirectory);
    }

    TextureCook::Result TextureCook::CookFile(const fs::path& source, const TextureCookSettings& settings, const TextureCookOptions& options,
                                              const fs::path& cacheDirectory)
    {
        Result r;
        const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(source);
        if (bytes.empty())
        {
            r.Error = "unreadable";
            return r;
        }
        const uint64_t key = CacheKey(bytes, settings, options);
        if (Result cached = FromCache(cacheDirectory, key); cached.Ok)
        {
            cached.SourceBytes = bytes.size();
            cached.Resized = cached.Info.Width != cached.Info.SourceWidth || cached.Info.Height != cached.Info.SourceHeight;
            return cached;
        }
        if (IsCooked(bytes.data(), bytes.size()))
        {
            r.Error = "already cooked";
            return r;
        }
        int width = 0, height = 0, channels = 0;
        stbi_set_flip_vertically_on_load_thread(1); // rows bottom first, as the texture loader keeps them
        stbi_uc* decoded = stbi_load_from_memory(bytes.data(), int(bytes.size()), &width, &height, &channels, 0);
        stbi_set_flip_vertically_on_load_thread(0);
        if (!decoded)
        {
            r.Error = stbi_failure_reason() ? stbi_failure_reason() : "undecodable";
            return r;
        }
        std::vector<uint8_t> pixels(decoded, decoded + size_t(width) * height * channels);
        stbi_image_free(decoded);
        r = CookDecoded(std::move(pixels), uint32_t(width), uint32_t(height), uint32_t(channels), settings, options, HashBytes(bytes.data(), bytes.size()));
        r.SourceBytes = bytes.size();
        ToCache(cacheDirectory, key, r.Bytes);
        return r;
    }

    TextureCook::Result TextureCook::CookPixels(const std::vector<uint8_t>& rgba, uint32_t width, uint32_t height, const TextureCookSettings& settings,
                                                const fs::path& cacheDirectory)
    {
        const uint64_t key = CacheKey(rgba, settings, false) ^ (uint64_t(width) << 32 | height);
        if (Result cached = FromCache(cacheDirectory, key); cached.Ok) return cached;
        std::vector<uint8_t> flipped(rgba.size());
        const size_t stride = size_t(width) * 4;
        for (uint32_t y = 0; y < height; y++) std::copy_n(rgba.data() + (height - 1 - y) * stride, stride, flipped.data() + y * stride);
        TextureCookOptions options;
        options.Compression = TextureCompression::None;
        Result r = CookDecoded(std::move(flipped), width, height, 4, settings, options, HashBytes(rgba.data(), rgba.size()));
        ToCache(cacheDirectory, key, r.Bytes);
        return r;
    }

    std::string TextureCook::ManifestToJson(const TextureCookSettings& settings, const std::vector<CookedAsset>& assets, const std::string& atlasTable)
    {
        nlohmann::ordered_json j;
        j["Version"] = ChainVersion;
        j["Settings"] = { { "Compress", settings.Compress }, { "MaxTextureSize", settings.MaxTextureSize }, { "QualitySkips", settings.QualitySkips },
                          { "Always", settings.Always }, { "GPUCompression", settings.GPUCompression } };
        auto& list = j["Textures"] = nlohmann::ordered_json::array();
        for (const CookedAsset& a : assets)
            list.push_back({ { "Path", a.Path }, { "Action", a.Action }, { "SourceBytes", a.SourceBytes }, { "CookedBytes", a.CookedBytes },
                             { "Size", { a.Width, a.Height } }, { "SourceSize", { a.SourceWidth, a.SourceHeight } }, { "CacheHit", a.CacheHit }, { "Note", a.Note },
                             { "Format", a.Format }, { "GPUBytes", a.GPUBytes }, { "Levels", a.Levels } });
        j["Atlases"] = atlasTable.empty() ? nlohmann::ordered_json::array() : ParseJson<nlohmann::ordered_json>(atlasTable, false);
        return j.dump(2) + "\n";
    }

    bool TextureCook::ManifestFromJson(const std::string& text, std::vector<CookedAsset>& assets)
    {
        const auto j = ParseJson<nlohmann::json>(text, false);
        if (!j.is_object() || !j.contains("Textures") || !j["Textures"].is_array()) return false;
        assets.clear();
        for (const auto& e : j["Textures"])
        {
            CookedAsset a;
            a.Path = e.value("Path", std::string());
            a.Action = e.value("Action", std::string());
            a.SourceBytes = e.value("SourceBytes", uint64_t(0));
            a.CookedBytes = e.value("CookedBytes", uint64_t(0));
            if (e.contains("Size") && e["Size"].size() == 2)
            {
                a.Width = e["Size"][0];
                a.Height = e["Size"][1];
            }
            if (e.contains("SourceSize") && e["SourceSize"].size() == 2)
            {
                a.SourceWidth = e["SourceSize"][0];
                a.SourceHeight = e["SourceSize"][1];
            }
            a.CacheHit = e.value("CacheHit", false);
            a.Note = e.value("Note", std::string());
            a.Format = e.value("Format", std::string());
            a.GPUBytes = e.value("GPUBytes", uint64_t(0));
            a.Levels = e.value("Levels", 0u);
            assets.push_back(std::move(a));
        }
        return true;
    }

}
