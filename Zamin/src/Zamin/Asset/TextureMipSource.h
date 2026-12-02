#pragma once

/// @file
/// @brief Mip levels of a texture file read on any thread: a cooked ZTEX 2 chain level by level, a source image decoded
/// with its 2x2 box mip chain made on the CPU (TextureStreaming's transitions, the first load of a streamed texture).

#include "Zamin/Renderer/Texture.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Zamin {

    struct TextureMipInfo
    {
        uint32_t Width = 0, Height = 0;       ///< the logical size (mip 0: the source's)
        ImageFormat Format = ImageFormat::RGBA8;
        uint32_t FirstLevel = 0, LastLevel = 0; ///< the levels the file can give
        bool Cooked = false;                  ///< a ZTEX 2 chain (levels read on their own)
    };

    class TextureMipSource
    {
    public:
        /// The file's header only: a cooked chain's table, an image's size and channels. `mipmaps`: the whole chain
        /// (else level 0 alone; a cooked chain says itself). `maxSize`: an image's levels larger than this are not given
        /// (FirstLevel; 0: no limit). False with `error` when it cannot be read.
        static bool ReadInfo(const std::filesystem::path& file, bool mipmaps, uint32_t maxSize, TextureMipInfo& info, std::string* error = nullptr);
        /// Levels `first` .. info.LastLevel, raw in info.Format (rows bottom first). An image is decoded whole and halved
        /// down; only the asked levels are kept. Any thread.
        static bool ReadLevels(const std::filesystem::path& file, const TextureMipInfo& info, uint32_t first, std::vector<std::vector<uint8_t>>& levels,
                               std::string* error = nullptr);
        /// The first level of a `width` x `height` texture no larger than `maxSize` (0: 0).
        static uint32_t LevelForMaxSize(uint32_t width, uint32_t height, uint32_t maxSize);
        /// Files read by ReadLevels so far (all threads) and their bytes decoded.
        static uint64_t GetReadCount();
    };

}
