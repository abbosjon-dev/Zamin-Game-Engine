#pragma once
#include "Zamin/Asset/CacheResidency.h"

#include "Zamin/Core/Base.h"

#include <filesystem>
#include <vector>
#include <string>

namespace Zamin {

    // GPU storage of a texture. BC1 / BC3 / BC4 / BC5: block-compressed (4x4 texel blocks of 8 or 16 bytes), made by the
    // export's cook (TextureCook); the editor uploads source images uncompressed.
    enum class ImageFormat { None = 0, R8, RGB8, RGBA8, RGBA32F, BC1, BC3, BC4, BC5 };
    // How a texture is compressed when an export cooks it (import setting). Auto: BC1 for opaque colour, BC3 with alpha,
    // BC4 for one channel - only for mip-mapped, linearly filtered textures (pixel art stays exact); None: lossless.
    // BC5 keeps two channels (red, green) and is chosen only explicitly.
    enum class TextureCompression : uint8_t { Auto = 0, None, BC1, BC3, BC4, BC5 };
    enum class TextureFilter { Linear, Nearest };
    enum class TextureWrap { Repeat, ClampToEdge, MirroredRepeat };

    struct TextureSpecification
    {
        uint32_t Width = 1;
        uint32_t Height = 1;
        ImageFormat Format = ImageFormat::RGBA8;
        TextureFilter Filter = TextureFilter::Linear;
        TextureWrap Wrap = TextureWrap::Repeat;
        bool GenerateMips = true;
        // The texels are sRGB-encoded colors (photos, sprites, albedo / emissive maps): shaders
        // turn them into linear light. false = linear data (masks, lookup tables) used as stored.
        bool SRGB = true;
        // Import settings of a texture read from a file (TextureImportSettings): the largest size it is ever
        // resident at (0: no limit), its cooked compression and whether its mips stream (TextureStreaming).
        uint32_t MaxSize = 0;
        TextureCompression Compression = TextureCompression::Auto;
        bool Streaming = true;
    };

    // How a texture file is imported: the "Import" object of its .zmeta file (see AssetImporter).
    struct TextureImportSettings
    {
        TextureFilter Filter = TextureFilter::Linear;
        TextureWrap Wrap = TextureWrap::Repeat;
        bool Mipmaps = true;
        bool SRGB = true;
        // The largest size (px, the longer side) the texture is resident at and cooked at: larger mip levels are
        // never loaded. 0: no limit. Rounded down to a mip level of the source (powers of two of the source size).
        uint32_t MaxSize = 0;
        // What the export's cook stores (TextureCompression).
        TextureCompression Compression = TextureCompression::Auto;
        // Mip streaming (TextureStreaming): small mips first, larger ones as the texture's on-screen size asks for
        // them, dropped again under the project's texture budget. Off: always whole (a UI image read by code).
        bool Streaming = true;

        bool operator==(const TextureImportSettings&) const = default;
    };

    class Texture
    {
    public:
        virtual ~Texture() = default;

        virtual const TextureSpecification& GetSpecification() const = 0;
        virtual uint32_t GetWidth() const = 0;
        virtual uint32_t GetHeight() const = 0;
        virtual uint32_t GetRendererID() const = 0;
        virtual const std::string& GetPath() const = 0;

        virtual void SetData(const void* data, uint32_t size) = 0;
        virtual void Bind(uint32_t slot = 0) const = 0;
        virtual bool IsLoaded() const = 0;

        virtual bool operator==(const Texture& other) const = 0;
    };

    class Texture2D : public Texture
    {
    public:
        static Ref<Texture2D> Create(const TextureSpecification& specification);
        static Ref<Texture2D> Create(const std::string& path, TextureFilter filter = TextureFilter::Linear);
        static Ref<Texture2D> Create(const std::string& path, const TextureImportSettings& settings);
        // Decode an encoded image (png/jpg/...) from memory, e.g. textures embedded in .glb files.
        static Ref<Texture2D> CreateFromMemory(const void* data, size_t size, const std::string& debugName = {});

        // false while it is being loaded in the background (TextureLibrary::LoadAsync, a model loaded by
        // a worker): it draws as a transparent placeholder pixel, its size is 1 x 1 until the upload.
        virtual bool IsReady() const { return true; }
        // Main thread: a texture still loading finishes now (its decode waited for, its upload done);
        // false when it could not be read. Nothing to do (true) for a ready one.
        virtual bool FinishLoading() { return true; }

        // Reads the file again into this texture (same GPU object, so everything that holds it
        // shows the new pixels; the size may change). False - and the old pixels stay - when the
        // file cannot be read or the texture was not made from a file: the reason goes to `error`,
        // or to the log without one.
        virtual bool Reload(std::string* error = nullptr) = 0;
        // Applies new import settings (sampling, mipmaps, color space) and reads the file again,
        // in place like Reload. On failure the old pixels stay but the new settings are kept.
        virtual bool Reimport(const TextureImportSettings& settings, std::string* error = nullptr) = 0;

        // ---- mip streaming (TextureStreaming): the streamer's entry of this texture (-1: not streamed), the mip level
        // its GPU object starts at (0: full size; the logical size - GetWidth / GetHeight - never changes) and the bytes
        // its GPU object holds now (every resident level in its format, exactly).
        int32_t GetStreamIndex() const { return m_StreamIndex; }
        virtual uint32_t GetResidentMip() const { return 0; }
        virtual uint64_t GetResidentBytes() const { return 0; }

        // The settings this texture was imported with (from its specification).
        TextureImportSettings GetImportSettings() const
        {
            const TextureSpecification& spec = GetSpecification();
            return { spec.Filter, spec.Wrap, spec.GenerateMips, spec.SRGB, spec.MaxSize, spec.Compression, spec.Streaming };
        }

        // Sampling quality of every texture read from an image that has mipmaps (the quality level):
        // anisotropic filtering samples (1 = off; as many as the GPU allows at most) and how many of
        // the largest mip levels are skipped (0 = full resolution, 1 = half ...). Applied to the
        // textures that exist and to every later one; nothing touches the GPU while none exists.
        static void SetSamplingQuality(int anisotropy, int skippedMips);
        static int GetAnisotropy();
        static int GetSkippedMips();

    protected:
        int32_t m_StreamIndex = -1;
        friend class TextureStreaming;
    };

    // Caches textures by absolute path so the same file is only uploaded once. Files are imported
    // with their .zmeta import settings (AssetImporter::GetTextureSettings).
    class TextureLibrary
    {
    public:
        // filter = Linear: exactly as the import settings say. Nearest: the crisp-pixel copy that
        // pixel-art sprites and tilemaps ask for (nearest filtering, no mipmaps; wrap and color
        // space still from the import settings).
        static Ref<Texture2D> Load(const std::filesystem::path& path, TextureFilter filter = TextureFilter::Linear);
        // The same in the background (AsyncLoader on; off: Load): the texture is returned at once - a
        // placeholder (IsReady false) - and decoded on a worker, uploaded by the main thread's
        // AsyncLoader::Update. A Load of the file meanwhile finishes it first. nullptr for a file
        // that failed before (and did not change); one that turns out unreadable reports it then.
        static Ref<Texture2D> LoadAsync(const std::filesystem::path& path, TextureFilter filter = TextureFilter::Linear);
        // Textures of LoadAsync still loading.
        static size_t GetLoadingCount();
        // Grows each time a texture of LoadAsync turns out unreadable. What holds such a texture (a
        // sprite, a tilemap) lets go of it when it sees this change (Scene, before it draws): as if Load
        // had given nullptr - the sprite draws its colour alone, the tilemap asks for its tileset again.
        static uint64_t GetFailedLoadSerial();
        // Settings a file is loaded with (its import settings, adjusted for the pixel-art copy).
        static TextureImportSettings GetLoadSettings(const std::filesystem::path& path, bool pixelArt = false);
        // Re-reads a file into every cached texture made from it (each filter variant), in place,
        // with its current import settings. Returns how many were updated; `failed` is set when
        // one could not be read.
        static size_t Reload(const std::filesystem::path& path, bool* failed = nullptr);
        // Whether a texture of this file is in the cache.
        static bool IsLoaded(const std::filesystem::path& path);
        // Grows with every texture the cache takes in. ReleaseUnused(since) drops the ones taken
        // in after GetLoadSerial() returned `since` that nothing else holds any more (loaded for
        // a moment only - a model drawn into a thumbnail); returns how many.
        static uint64_t GetLoadSerial();
        // ---- decoding ahead (SceneManager's async scene loading): Predecode reads and decodes the
        // file's pixels on the calling thread - any thread, nothing of the GPU - and keeps them until
        // the next Load of the file only uploads them. DropPredecoded lets go of pixels no Load took.
        static bool Predecode(const std::filesystem::path& path);
        static void DropPredecoded(const std::vector<std::filesystem::path>& paths);
        static size_t GetPredecodedCount();
        static uint64_t GetPredecodedBytes(); // decoded pixels waiting for their upload (Predecode and Stage)
        // ---- staging (world streaming's WorldAssetStager): like Predecode with a budget, kept per cache
        // entry (a pixel-art copy is its own). Stage: any thread, no GPU - true when the file is in the cache
        // already (Cached) or its pixels are decoded and kept, with the mip chain made there too (2x2
        // averages; DecodedBytes counts it), so the upload only copies rows; false with Error when it cannot be read
        // (reported once, never decoded again until the file changes) or when its header says the decoded
        // pixels exceed `maxDecodedBytes` (OverBudget: nothing was decoded).
        struct StagedTexture
        {
            uint64_t DecodedBytes = 0;
            uint32_t Width = 0, Height = 0;
            bool Cached = false, OverBudget = false;
            std::string Error;
        };
        static bool Stage(const std::filesystem::path& path, bool pixelArt, uint64_t maxDecodedBytes, StagedTexture& info);
        static void DropStaged(const std::filesystem::path& path, bool pixelArt);
        // Main thread, no decoding and no GPU call: the cached texture, or one made from the staged pixels
        // - still loading (IsReady false) until AsyncLoader::Update has uploaded it within its upload
        // budget, a few rows a frame. nullptr when the file is neither cached nor staged.
        static Ref<Texture2D> LoadStaged(const std::filesystem::path& path, bool pixelArt);
        // Main thread: a texture still loading that only the caller, the cache and its queued upload hold
        // leaves the cache with its upload cancelled (`texture` is reset; a streaming cell cancelled before
        // its activation). False - nothing changes - when it is ready or something else took it.
        static bool ReleasePending(Ref<Texture2D>& texture);
        // Image files the calling thread has decoded so far (a streaming world checks that its main
        // thread decodes none).
        static uint64_t GetThreadDecodeCount();
        static size_t ReleaseUnused(uint64_t since);
        static CacheResidencyStats GetResidencyStats();
        // Main thread, current GL context: never evicts a live or loading resource.
        static size_t TrimUnused(size_t targetEntries, size_t maxEvictions);
        static void Clear();
    };

}
