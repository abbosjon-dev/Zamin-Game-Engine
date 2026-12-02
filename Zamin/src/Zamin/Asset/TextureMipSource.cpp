#include "Zamin/Asset/TextureMipSource.h"

#include "Zamin/Asset/AssetImportLog.h"
#include "Zamin/Asset/TextureCook.h"
#include "Zamin/Renderer/TextureStreaming.h"

#include <stb_image.h>

#include <algorithm>
#include <atomic>

namespace Zamin {

    static std::atomic<uint64_t> s_Reads{ 0 };

    uint64_t TextureMipSource::GetReadCount() { return s_Reads.load(); }

    uint32_t TextureMipSource::LevelForMaxSize(uint32_t width, uint32_t height, uint32_t maxSize)
    {
        uint32_t level = 0;
        const uint32_t levels = TextureBytes::LevelCount(width, height);
        while (maxSize && level + 1 < levels && std::max(TextureBytes::LevelSize(width, level), TextureBytes::LevelSize(height, level)) > maxSize)
            level++;
        return level;
    }

    bool TextureMipSource::ReadInfo(const std::filesystem::path& file, bool mipmaps, uint32_t maxSize, TextureMipInfo& info, std::string* error)
    {
        info = {};
        if (std::string unreadable = AssetImportLog::CheckReadable(file.string()); !unreadable.empty())
        {
            if (error) *error = unreadable;
            return false;
        }
        const uint32_t version = TextureCook::FileVersion(file);
        if (version == TextureCook::ChainVersion)
        {
            CookedChain chain;
            if (!TextureCook::ReadChain(file, chain, error))
                return false;
            info.Width = chain.Width;
            info.Height = chain.Height;
            info.Format = chain.Format;
            info.FirstLevel = std::max(chain.FirstLevel, std::min(LevelForMaxSize(chain.Width, chain.Height, maxSize), chain.LastLevel()));
            info.LastLevel = chain.LastLevel();
            info.Cooked = true;
            return true;
        }
        if (version != 0)
        {
            // A version 1 cooked file: one level, decoded whole (no chain to read from).
            CookedTextureInfo cooked;
            if (!TextureCook::ReadInfo(file, cooked))
            {
                if (error) *error = "damaged cooked texture";
                return false;
            }
            info.Width = cooked.Width;
            info.Height = cooked.Height;
            info.Format = TextureCook::PlainFormat(cooked.Channels);
        }
        else
        {
            int width = 0, height = 0, channels = 0;
            if (!stbi_info(file.string().c_str(), &width, &height, &channels) || width <= 0 || height <= 0)
            {
                if (error) *error = AssetImportLog::DescribeImageError(stbi_failure_reason());
                return false;
            }
            info.Width = uint32_t(width);
            info.Height = uint32_t(height);
            info.Format = TextureCook::PlainFormat(channels == 2 ? 4 : uint32_t(channels));
        }
        const uint32_t levels = TextureBytes::LevelCount(info.Width, info.Height);
        info.LastLevel = mipmaps ? levels - 1 : 0;
        info.FirstLevel = mipmaps ? LevelForMaxSize(info.Width, info.Height, maxSize) : 0;
        return true;
    }

    bool TextureMipSource::ReadLevels(const std::filesystem::path& file, const TextureMipInfo& info, uint32_t first, std::vector<std::vector<uint8_t>>& levels,
                                      std::string* error)
    {
        levels.clear();
        s_Reads++;
        if (first > info.LastLevel)
        {
            if (error) *error = "no such mip level";
            return false;
        }
        if (info.Cooked)
        {
            CookedChain chain;
            if (!TextureCook::ReadChain(file, chain, error))
                return false;
            if (chain.Width != info.Width || chain.Height != info.Height || chain.Format != info.Format || first < chain.FirstLevel)
            {
                if (error) *error = "the cooked texture changed";
                return false;
            }
            return TextureCook::ReadLevels(file, chain, first, levels, error);
        }
        // A whole image (or a version 1 cooked file), its chain made here.
        std::vector<uint8_t> pixels;
        uint32_t width = 0, height = 0, channels = 0;
        if (TextureCook::IsCookedFile(file))
        {
            CookedTextureInfo cooked;
            if (!TextureCook::DecodeFile(file, pixels, cooked, error))
                return false;
            width = cooked.Width, height = cooked.Height, channels = cooked.Channels;
        }
        else
        {
            int w = 0, h = 0, c = 0;
            stbi_set_flip_vertically_on_load_thread(1); // rows bottom first, as the texture loader keeps them
            stbi_uc* decoded = stbi_load(file.string().c_str(), &w, &h, &c, 0);
            if (decoded && c == 2)
            {
                stbi_image_free(decoded);
                decoded = stbi_load(file.string().c_str(), &w, &h, &c, 4);
                c = 4;
            }
            if (!decoded)
            {
                if (error) *error = AssetImportLog::DescribeImageError(stbi_failure_reason());
                return false;
            }
            pixels.assign(decoded, decoded + size_t(w) * h * c);
            stbi_image_free(decoded);
            width = uint32_t(w), height = uint32_t(h), channels = uint32_t(c);
        }
        if (width != info.Width || height != info.Height || TextureCook::PlainFormat(channels) != info.Format)
        {
            if (error) *error = "the image changed";
            return false;
        }
        for (uint32_t level = 0; level <= info.LastLevel; level++)
        {
            if (level > 0)
                TextureCook::Halve(pixels, width, height, channels);
            if (level >= first)
                levels.push_back(pixels);
        }
        return true;
    }

}
