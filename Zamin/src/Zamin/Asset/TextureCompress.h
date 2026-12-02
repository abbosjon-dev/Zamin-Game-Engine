#pragma once

/// @file
/// @brief Block compression of texture levels (BC1 / BC3 / BC4 / BC5 through stb_dxt) and its decoder, CPU only.

#include "Zamin/Renderer/Texture.h"

#include <cstdint>
#include <vector>

namespace Zamin {

    class TextureCompress
    {
    public:
        /// The cooked format of a texture with `channels` channels (1, 3, 4) for this setting. `opaque`: every alpha is
        /// 255. `streamable`: mip-mapped and linearly filtered - Auto compresses only those (pixel art stays exact).
        /// ImageFormat::None: stored uncompressed (R8 / RGB8 / RGBA8 by its channels).
        static ImageFormat Choose(TextureCompression setting, uint32_t channels, bool opaque, bool streamable);
        /// Whether every alpha of these 4-channel pixels is 255.
        static bool IsOpaque(const uint8_t* rgba, size_t pixels);
        /// One level of `channels`-channel 8-bit pixels (rows in any order; blocks follow the rows) into `format`.
        static std::vector<uint8_t> Encode(ImageFormat format, const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t channels);
        /// A level of `format` blocks back to `outChannels` (1..4) 8-bit pixels (missing channels: 0, alpha 255). False
        /// when `size` is not the level's size.
        static bool Decode(ImageFormat format, const uint8_t* blocks, size_t size, uint32_t width, uint32_t height, uint32_t outChannels,
                           std::vector<uint8_t>& pixels);
    };

}
