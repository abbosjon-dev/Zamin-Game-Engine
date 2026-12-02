#include "Zamin/Asset/TextureCompress.h"

#include "Zamin/Renderer/TextureStreaming.h"

#include <algorithm>
#include <cstring>

#define STB_DXT_IMPLEMENTATION
#include <stb_dxt.h>

namespace Zamin {

    ImageFormat TextureCompress::Choose(TextureCompression setting, uint32_t channels, bool opaque, bool streamable)
    {
        switch (setting)
        {
            case TextureCompression::None: return ImageFormat::None;
            case TextureCompression::BC1: return ImageFormat::BC1;
            case TextureCompression::BC3: return ImageFormat::BC3;
            case TextureCompression::BC4: return ImageFormat::BC4;
            case TextureCompression::BC5: return ImageFormat::BC5;
            case TextureCompression::Auto: break;
        }
        if (!streamable)
            return ImageFormat::None;
        if (channels == 1)
            return ImageFormat::BC4;
        return channels == 4 && !opaque ? ImageFormat::BC3 : ImageFormat::BC1;
    }

    bool TextureCompress::IsOpaque(const uint8_t* rgba, size_t pixels)
    {
        for (size_t i = 0; i < pixels; i++)
            if (rgba[i * 4 + 3] != 255)
                return false;
        return true;
    }

    std::vector<uint8_t> TextureCompress::Encode(ImageFormat format, const uint8_t* pixels, uint32_t width, uint32_t height, uint32_t channels)
    {
        const uint32_t bx = (width + 3) / 4, by = (height + 3) / 4, unit = TextureBytes::UnitBytes(format);
        std::vector<uint8_t> out(size_t(bx) * by * unit);
        uint8_t block[16 * 4];
        for (uint32_t y = 0; y < by; y++)
            for (uint32_t x = 0; x < bx; x++)
            {
                // The 4x4 texels of the block (edges clamped), as RGBA.
                for (uint32_t j = 0; j < 4; j++)
                    for (uint32_t i = 0; i < 4; i++)
                    {
                        const uint32_t sx = std::min(x * 4 + i, width - 1), sy = std::min(y * 4 + j, height - 1);
                        const uint8_t* p = pixels + (size_t(sy) * width + sx) * channels;
                        uint8_t* q = block + (j * 4 + i) * 4;
                        if (channels == 1)
                            q[0] = q[1] = q[2] = p[0], q[3] = 255;
                        else if (channels == 2)
                            q[0] = p[0], q[1] = p[1], q[2] = 0, q[3] = 255;
                        else
                            q[0] = p[0], q[1] = p[1], q[2] = p[2], q[3] = channels == 4 ? p[3] : 255;
                    }
                uint8_t* dest = out.data() + (size_t(y) * bx + x) * unit;
                if (format == ImageFormat::BC4)
                {
                    uint8_t r[16];
                    for (int k = 0; k < 16; k++) r[k] = block[k * 4];
                    stb_compress_bc4_block(dest, r);
                }
                else if (format == ImageFormat::BC5)
                {
                    uint8_t rg[32];
                    for (int k = 0; k < 16; k++) rg[k * 2] = block[k * 4], rg[k * 2 + 1] = block[k * 4 + 1];
                    stb_compress_bc5_block(dest, rg);
                }
                else
                    stb_compress_dxt_block(dest, block, format == ImageFormat::BC3 ? 1 : 0, STB_DXT_HIGHQUAL);
            }
        return out;
    }

    namespace {
        void Color565(uint16_t c, uint8_t out[3])
        {
            const uint32_t r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            out[0] = uint8_t((r << 3) | (r >> 2));
            out[1] = uint8_t((g << 2) | (g >> 4));
            out[2] = uint8_t((b << 3) | (b >> 2));
        }

        // A BC1 colour block into 16 RGBA texels (`alphaBlock`: BC3's colour half, always four colours).
        void DecodeColor(const uint8_t* b, uint8_t texels[16][4], bool alphaBlock)
        {
            const uint16_t c0 = uint16_t(b[0] | (b[1] << 8)), c1 = uint16_t(b[2] | (b[3] << 8));
            uint8_t palette[4][4];
            Color565(c0, palette[0]);
            Color565(c1, palette[1]);
            palette[0][3] = palette[1][3] = palette[2][3] = 255;
            if (c0 > c1 || alphaBlock)
            {
                for (int k = 0; k < 3; k++)
                {
                    palette[2][k] = uint8_t((2 * palette[0][k] + palette[1][k] + 1) / 3);
                    palette[3][k] = uint8_t((palette[0][k] + 2 * palette[1][k] + 1) / 3);
                }
                palette[3][3] = 255;
            }
            else
            {
                for (int k = 0; k < 3; k++)
                {
                    palette[2][k] = uint8_t((palette[0][k] + palette[1][k]) / 2);
                    palette[3][k] = 0;
                }
                palette[3][3] = 0;
            }
            const uint32_t bits = uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24);
            for (int i = 0; i < 16; i++)
                std::memcpy(texels[i], palette[(bits >> (2 * i)) & 3], 4);
        }

        // A BC4 block (one 8-bit channel) into 16 values.
        void DecodeSingle(const uint8_t* b, uint8_t values[16])
        {
            uint8_t palette[8];
            palette[0] = b[0];
            palette[1] = b[1];
            if (b[0] > b[1])
                for (int i = 1; i < 7; i++)
                    palette[i + 1] = uint8_t(((7 - i) * b[0] + i * b[1] + 3) / 7);
            else
            {
                for (int i = 1; i < 5; i++)
                    palette[i + 1] = uint8_t(((5 - i) * b[0] + i * b[1] + 2) / 5);
                palette[6] = 0;
                palette[7] = 255;
            }
            uint64_t bits = 0;
            for (int i = 0; i < 6; i++)
                bits |= uint64_t(b[2 + i]) << (8 * i);
            for (int i = 0; i < 16; i++)
                values[i] = palette[(bits >> (3 * i)) & 7];
        }
    }

    bool TextureCompress::Decode(ImageFormat format, const uint8_t* blocks, size_t size, uint32_t width, uint32_t height, uint32_t outChannels,
                                 std::vector<uint8_t>& pixels)
    {
        if (!TextureBytes::IsBlockCompressed(format) || size != TextureBytes::Level(format, width, height, 0) || outChannels < 1 || outChannels > 4)
            return false;
        const uint32_t bx = (width + 3) / 4, by = (height + 3) / 4, unit = TextureBytes::UnitBytes(format);
        pixels.assign(size_t(width) * height * outChannels, 0);
        uint8_t texels[16][4];
        for (uint32_t y = 0; y < by; y++)
            for (uint32_t x = 0; x < bx; x++)
            {
                const uint8_t* b = blocks + (size_t(y) * bx + x) * unit;
                switch (format)
                {
                    case ImageFormat::BC1: DecodeColor(b, texels, false); break;
                    case ImageFormat::BC3:
                    {
                        uint8_t alpha[16];
                        DecodeSingle(b, alpha);
                        DecodeColor(b + 8, texels, true);
                        for (int i = 0; i < 16; i++) texels[i][3] = alpha[i];
                        break;
                    }
                    case ImageFormat::BC4:
                    {
                        uint8_t r[16];
                        DecodeSingle(b, r);
                        for (int i = 0; i < 16; i++) texels[i][0] = texels[i][1] = texels[i][2] = r[i], texels[i][3] = 255;
                        break;
                    }
                    default: // BC5
                    {
                        uint8_t r[16], g[16];
                        DecodeSingle(b, r);
                        DecodeSingle(b + 8, g);
                        for (int i = 0; i < 16; i++) texels[i][0] = r[i], texels[i][1] = g[i], texels[i][2] = 0, texels[i][3] = 255;
                        break;
                    }
                }
                for (uint32_t j = 0; j < 4; j++)
                    for (uint32_t i = 0; i < 4; i++)
                    {
                        const uint32_t px = x * 4 + i, py = y * 4 + j;
                        if (px >= width || py >= height)
                            continue;
                        uint8_t* p = pixels.data() + (size_t(py) * width + px) * outChannels;
                        for (uint32_t c = 0; c < outChannels; c++)
                            p[c] = texels[j * 4 + i][c];
                    }
            }
        return true;
    }

}
