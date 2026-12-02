// Texture residency (CPU only): exact byte sizes, BC block compression, ZTEX 2 mip chains read level by level, mip
// sources, the streaming policy (budget fitting, hysteresis, priorities), the streamer's frames with a fake GPU side,
// screen-size feedback math, import settings and their undo history, quality budgets, the export cook's compression.
#include "TestAssertions.h"
#include <Zamin/Asset/AssetImporter.h>
#include <Zamin/Asset/AsyncLoader.h>
#include <Zamin/Asset/ImportSettingsHistory.h>
#include <Zamin/Asset/TextureCompress.h>
#include <Zamin/Asset/TextureCook.h>
#include <Zamin/Asset/TextureMipSource.h>
#include <Zamin/Project/ExportAssets.h>
#include <Zamin/Project/ExportCook.h>
#include <Zamin/Renderer/Mesh.h>
#include <Zamin/Renderer/Quality.h>
#include <Zamin/Renderer/TextureStreaming.h>
#include <Zamin/Utils/FileSystem.h>
#include <Zamin/Utils/Image.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <random>

using namespace Zamin;

namespace {
    // A smooth picture with some detail: compresses like a photo, its mips differ.
    std::vector<uint8_t> Picture(uint32_t w, uint32_t h, uint32_t channels, uint32_t seed, bool alpha = false)
    {
        std::vector<uint8_t> out(size_t(w) * h * channels);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
            {
                uint8_t* p = &out[(size_t(y) * w + x) * channels];
                const float fx = float(x) / float(w), fy = float(y) / float(h);
                const uint8_t v[4] = { uint8_t(255.0f * fx), uint8_t(255.0f * fy), uint8_t(128.0f + 100.0f * std::sin(float(x + seed) * 0.05f + fy * 3.0f)),
                                       uint8_t(alpha ? 255.0f * (0.5f + 0.5f * std::cos(fx * 6.0f)) : 255.0f) };
                for (uint32_t c = 0; c < channels; c++) p[c] = v[c];
            }
        return out;
    }

    double PSNR(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
    {
        double error = 0.0;
        for (size_t i = 0; i < a.size(); i++) error += double(int(a[i]) - int(b[i])) * double(int(a[i]) - int(b[i]));
        error /= double(std::max<size_t>(1, a.size()));
        return error <= 0.0 ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / error);
    }

    // The GPU side of a streamed texture, without a GPU: a transition takes `ReadFrames` frames to "read", then sends
    // its levels' bytes within the allowance it is given.
    class FakeTexture : public Texture2D, public TextureStreaming::Client
    {
    public:
        FakeTexture(uint32_t size, ImageFormat format, std::string name) : m_Name(std::move(name))
        {
            m_Spec.Width = m_Spec.Height = size;
            m_Spec.Format = format;
        }
        ~FakeTexture() override { TextureStreaming::Unregister(this); }
        const TextureSpecification& GetSpecification() const override { return m_Spec; }
        uint32_t GetWidth() const override { return m_Spec.Width; }
        uint32_t GetHeight() const override { return m_Spec.Height; }
        uint32_t GetRendererID() const override { return 1; }
        const std::string& GetPath() const override { return m_Name; }
        void SetData(const void*, uint32_t) override {}
        void Bind(uint32_t) const override {}
        bool IsLoaded() const override { return true; }
        bool operator==(const Texture& other) const override { return this == &other; }
        bool Reload(std::string*) override { return true; }
        bool Reimport(const TextureImportSettings&, std::string*) override { return true; }
        uint32_t GetResidentMip() const override { return Resident; }

        bool BeginTransition(uint8_t level, bool) override
        {
            if (InFlight) return false;
            InFlight = true;
            Target = level;
            Wait = ReadFrames;
            Left = level < Resident ? TextureBytes::Chain(m_Spec.Format, m_Spec.Width, m_Spec.Height, level) -
                                          TextureBytes::Chain(m_Spec.Format, m_Spec.Width, m_Spec.Height, Resident)
                                    : 0;
            Begun++;
            return true;
        }
        bool StepTransition(uint64_t allowance, bool immediate, uint64_t& used) override
        {
            used = 0;
            if (!InFlight) return true;
            if (Wait > 0 && !immediate)
            {
                Wait--;
                return false;
            }
            used = immediate ? Left : std::min(Left, allowance);
            Left -= used;
            if (Left > 0) return false;
            Resident = Target;
            InFlight = false;
            TextureStreaming::SetResident(this, Resident);
            return true;
        }
        uint64_t GetTransientBytes() const override { return InFlight ? TextureBytes::Chain(m_Spec.Format, m_Spec.Width, m_Spec.Height, Target) : 0; }
        std::string GetName() const override { return m_Name; }

        void Register(uint8_t resident, bool pinned = false)
        {
            Resident = resident;
            TextureStreaming::EntryDesc desc;
            desc.Width = m_Spec.Width;
            desc.Height = m_Spec.Height;
            desc.Format = m_Spec.Format;
            desc.Resident = resident;
            desc.Pinned = pinned;
            TextureStreaming::Register(this, this, desc);
        }

        uint8_t Resident = 0, Target = 0;
        bool InFlight = false;
        int Wait = 0, ReadFrames = 2, Begun = 0;
        uint64_t Left = 0;

    private:
        TextureSpecification m_Spec;
        std::string m_Name;
    };

    // Streaming settings and the async mode back as they were after a test.
    struct StreamingScope
    {
        TextureStreaming::Settings Saved = TextureStreaming::GetSettings();
        bool Synchronous = TextureStreaming::IsSynchronous();
        ~StreamingScope()
        {
            TextureStreaming::SetSettings(Saved);
            TextureStreaming::SetSynchronous(Synchronous);
        }
    };
}

TEST(TextureBytesAreExact)
{
    CHECK(TextureBytes::LevelCount(1, 1) == 1 && TextureBytes::LevelCount(256, 64) == 9 && TextureBytes::LevelCount(300, 5) == 9);
    CHECK(TextureBytes::Level(ImageFormat::RGBA8, 256, 64, 0) == 256 * 64 * 4);
    CHECK(TextureBytes::Level(ImageFormat::RGBA8, 256, 64, 7) == 2 * 1 * 4 && TextureBytes::Level(ImageFormat::RGBA8, 256, 64, 8) == 4);
    CHECK(TextureBytes::Level(ImageFormat::RGB8, 5, 3, 0) == 45);
    // Blocks round up: 5 x 3 is 2 x 1 blocks; every level has at least one block.
    CHECK(TextureBytes::Level(ImageFormat::BC1, 5, 3, 0) == 16 && TextureBytes::Level(ImageFormat::BC3, 5, 3, 0) == 32);
    CHECK(TextureBytes::Level(ImageFormat::BC1, 1024, 1024, 10) == 8 && TextureBytes::Level(ImageFormat::BC5, 1024, 1024, 9) == 16);
    uint64_t sum = 0;
    for (uint32_t l = 2; l < 11; l++) sum += TextureBytes::Level(ImageFormat::BC1, 1024, 1024, l);
    CHECK(TextureBytes::Chain(ImageFormat::BC1, 1024, 1024, 2) == sum);
    // A full RGBA8 chain is a little over 4/3 of its base level; BC1 is an eighth of RGBA8 for large levels.
    CHECK(TextureBytes::Chain(ImageFormat::RGBA8, 2048, 2048, 0) == 22369620ull);
    CHECK(TextureBytes::Level(ImageFormat::BC1, 2048, 2048, 0) * 8 == TextureBytes::Level(ImageFormat::RGBA8, 2048, 2048, 0));
    CHECK(std::string(TextureBytes::FormatName(ImageFormat::BC5)) == "BC5" && TextureBytes::Channels(ImageFormat::BC5) == 2);
}

TEST(TextureBlockCompressionRoundTrip)
{
    const uint32_t w = 64, h = 36; // not a multiple of 4 high: edge blocks
    for (auto [format, channels, alpha, minimum] : std::vector<std::tuple<ImageFormat, uint32_t, bool, double>>{
             { ImageFormat::BC1, 3, false, 30.0 }, { ImageFormat::BC3, 4, true, 30.0 }, { ImageFormat::BC4, 1, false, 38.0 }, { ImageFormat::BC5, 4, false, 36.0 } })
    {
        const auto pixels = Picture(w, h, channels, 3, alpha);
        const auto blocks = TextureCompress::Encode(format, pixels.data(), w, h, channels);
        CHECK(blocks.size() == TextureBytes::Level(format, w, h, 0));
        std::vector<uint8_t> back;
        const uint32_t compare = format == ImageFormat::BC5 ? 2 : channels;
        CHECK(TextureCompress::Decode(format, blocks.data(), blocks.size(), w, h, channels, back));
        std::vector<uint8_t> a, b;
        for (size_t i = 0; i < size_t(w) * h; i++)
            for (uint32_t c = 0; c < compare; c++) a.push_back(pixels[i * channels + c]), b.push_back(back[i * channels + c]);
        const double psnr = PSNR(a, b);
        std::printf("    %s: %.1f dB\n", TextureBytes::FormatName(format), psnr);
        CHECK(psnr > minimum);
        std::vector<uint8_t> wrong;
        CHECK(!TextureCompress::Decode(format, blocks.data(), blocks.size() - 1, w, h, channels, wrong));
    }
    // A flat colour that 5:6:5 holds exactly comes back exactly.
    std::vector<uint8_t> flat(16 * 16 * 4);
    for (size_t i = 0; i < 256; i++) flat[i * 4] = 247, flat[i * 4 + 1] = 251, flat[i * 4 + 2] = 0, flat[i * 4 + 3] = 255;
    std::vector<uint8_t> back;
    const auto blocks = TextureCompress::Encode(ImageFormat::BC1, flat.data(), 16, 16, 4);
    CHECK(TextureCompress::Decode(ImageFormat::BC1, blocks.data(), blocks.size(), 16, 16, 4, back) && back == flat);
    // The automatic choice.
    CHECK(TextureCompress::Choose(TextureCompression::Auto, 3, true, true) == ImageFormat::BC1);
    CHECK(TextureCompress::Choose(TextureCompression::Auto, 4, true, true) == ImageFormat::BC1);
    CHECK(TextureCompress::Choose(TextureCompression::Auto, 4, false, true) == ImageFormat::BC3);
    CHECK(TextureCompress::Choose(TextureCompression::Auto, 1, true, true) == ImageFormat::BC4);
    CHECK(TextureCompress::Choose(TextureCompression::Auto, 4, false, false) == ImageFormat::None); // pixel art stays exact
    CHECK(TextureCompress::Choose(TextureCompression::BC5, 4, false, false) == ImageFormat::BC5);
    CHECK(TextureCompress::Choose(TextureCompression::None, 4, true, true) == ImageFormat::None);
}

TEST(TextureCookChainReadsSingleLevels)
{
    TempDirectory temp("zamin-ztex2");
    for (ImageFormat format : { ImageFormat::None, ImageFormat::BC1, ImageFormat::BC3 })
        for (bool deflate : { false, true })
        {
            CookedChain chain;
            chain.SourceHash = 77;
            auto levels = TextureCook::BuildLevels(Picture(128, 64, 4, 1, true), 128, 64, 4, format, 1, true, chain);
            CHECK(chain.FirstLevel == 1 && levels.size() == 7 && chain.Width == 128); // 64x32 .. 1x1
            const auto bytes = TextureCook::EncodeChain(levels, chain, deflate);
            CHECK(TextureCook::IsCooked(bytes.data(), bytes.size()));
            CookedChain read;
            CHECK(TextureCook::ParseChain(bytes.data(), bytes.size(), bytes.size(), read));
            CHECK(read.Width == 128 && read.Height == 64 && read.FirstLevel == 1 && read.LastLevel() == 7 && read.SourceHash == 77);
            CHECK(read.Format == (format == ImageFormat::None ? ImageFormat::RGBA8 : format));
            const auto file = temp.GetPath() / ("chain" + std::to_string(int(format)) + (deflate ? "z" : "") + ".png");
            CHECK(FileSystem::WriteBinaryFile(file, bytes.data(), bytes.size()));
            // Levels 3.. only: what the file holds for them, bit for bit.
            std::vector<std::vector<uint8_t>> partial;
            CHECK(TextureCook::ReadLevels(file, read, 3, partial));
            CHECK(partial.size() == 5);
            for (size_t i = 0; i < partial.size(); i++) CHECK(partial[i] == levels[i + 2]);
            CHECK(!TextureCook::ReadLevels(file, read, 0, partial)); // removed by the size limit
            // Truncated / damaged files are refused.
            auto truncated = bytes;
            truncated.resize(bytes.size() - 3);
            std::string error;
            CHECK(!TextureCook::ParseChain(truncated.data(), truncated.size(), truncated.size(), read, &error) && !error.empty());
            if (deflate && format == ImageFormat::None)
            {
                CHECK(TextureCook::ParseChain(bytes.data(), bytes.size(), bytes.size(), read));
                auto damaged = bytes;
                damaged[read.Levels[0].Offset + 4] ^= 0x5a;
                CHECK(TextureCook::ParseChain(damaged.data(), damaged.size(), damaged.size(), read));
                CHECK(!TextureCook::ReadLevels(damaged.data(), damaged.size(), read, 1, partial, &error));
            }
            // Read as a picture (Image::Load): its first stored level.
            CookedTextureInfo info;
            std::vector<uint8_t> pixels;
            CHECK(TextureCook::DecodeFile(file, pixels, info) && info.Width == 64 && info.Height == 32 && info.SourceWidth == 128);
            CHECK(TextureCook::FileVersion(file) == TextureCook::ChainVersion);
        }
}

TEST(TextureMipSourceImagesAndChains)
{
    TempDirectory temp("zamin-mipsource");
    const auto png = temp.GetPath() / "rock.png";
    const auto pixels = Picture(200, 100, 3, 5);
    CHECK(Image::WritePNG(png.string(), 200, 100, 3, pixels.data()));
    TextureMipInfo info;
    CHECK(TextureMipSource::ReadInfo(png, true, 0, info) && !info.Cooked);
    CHECK(info.Width == 200 && info.Height == 100 && info.Format == ImageFormat::RGB8 && info.FirstLevel == 0 && info.LastLevel == 7);
    CHECK(TextureMipSource::ReadInfo(png, true, 64, info) && info.FirstLevel == 2); // 200 -> 100 -> 50
    CHECK(TextureMipSource::ReadInfo(png, false, 64, info) && info.FirstLevel == 0 && info.LastLevel == 0);
    CHECK(TextureMipSource::ReadInfo(png, true, 0, info));
    std::vector<std::vector<uint8_t>> levels;
    CHECK(TextureMipSource::ReadLevels(png, info, 5, levels) && levels.size() == 3);
    CHECK(levels[0].size() == size_t(TextureBytes::Level(ImageFormat::RGB8, 200, 100, 5)));
    // The same levels from a cooked chain of the same picture (lossless): equal.
    TextureCookOptions options;
    options.Compression = TextureCompression::None;
    auto cooked = TextureCook::CookFile(png, TextureCookSettings(), options, {});
    CHECK(cooked.Ok && cooked.Format == ImageFormat::RGB8);
    const auto ztex = temp.GetPath() / "rock-cooked.png";
    CHECK(FileSystem::WriteBinaryFile(ztex, cooked.Bytes.data(), cooked.Bytes.size()));
    TextureMipInfo chainInfo;
    CHECK(TextureMipSource::ReadInfo(ztex, true, 0, chainInfo) && chainInfo.Cooked && chainInfo.LastLevel == 7 && chainInfo.Width == 200);
    std::vector<std::vector<uint8_t>> fromChain;
    CHECK(TextureMipSource::ReadLevels(ztex, chainInfo, 5, fromChain) && fromChain == levels);
    // A file that changed since its info was read is refused.
    TextureMipInfo stale = info;
    stale.Width = 256;
    std::string error;
    CHECK(!TextureMipSource::ReadLevels(png, stale, 1, levels, &error) && !error.empty());
    CHECK(!TextureMipSource::ReadInfo(temp.GetPath() / "missing.png", true, 0, info, &error));
}

TEST(TextureStreamingFitsTheBudget)
{
    StreamingScope scope;
    TextureStreaming::Settings settings;
    settings.MinResidentSize = 64;
    TextureStreaming::SetSettings(settings);
    auto entry = [](uint32_t size, uint8_t resident, uint8_t wanted, float priority, uint64_t seen) {
        TextureStreaming::PolicyEntry e;
        e.Width = e.Height = size;
        e.Format = ImageFormat::RGBA8;
        e.MinMip = TextureStreaming::MinMipFor(size, size, 0);
        e.Resident = resident;
        e.Wanted = wanted;
        e.Priority = priority;
        e.LastSeen = seen;
        return e;
    };
    CHECK(TextureStreaming::MinMipFor(1024, 1024, 0) == 4 && TextureStreaming::MinMipFor(1024, 256, 0) == 4 && TextureStreaming::MinMipFor(32, 32, 0) == 0);
    CHECK(TextureStreaming::MinMipFor(1024, 1024, 6) == 6);
    // No budget: what is wanted, finer levels kept.
    std::vector<TextureStreaming::PolicyEntry> entries = { entry(1024, 4, 0, 1.0f, 10), entry(1024, 0, 2, 0.5f, 10), entry(1024, 2, 2, 0.1f, 10) };
    uint64_t total = 0;
    auto targets = TextureStreaming::FitBudget(entries, 0, &total);
    CHECK(targets == std::vector<uint8_t>({ 0, 0, 2 }));
    // A budget: the surplus (the second texture is finer than it needs) goes first, then the least-needed.
    const uint64_t full = TextureBytes::Chain(ImageFormat::RGBA8, 1024, 1024, 0), mip2 = TextureBytes::Chain(ImageFormat::RGBA8, 1024, 1024, 2);
    targets = TextureStreaming::FitBudget(entries, full + 2 * mip2, &total);
    CHECK(targets == std::vector<uint8_t>({ 0, 2, 2 }) && total == full + 2 * mip2);
    targets = TextureStreaming::FitBudget(entries, full + mip2, &total);
    CHECK(total <= full + mip2 && targets[0] == 0 && targets[2] > 2); // the low-priority one gives way, the most needed stays whole
    // Tight: everything goes down, but never past the minimum mip.
    targets = TextureStreaming::FitBudget(entries, 1, &total);
    CHECK(targets == std::vector<uint8_t>({ 4, 4, 4 }) && total == 3 * TextureBytes::Chain(ImageFormat::RGBA8, 1024, 1024, 4));
    // A pinned texture (streaming off) is never touched; one seen long ago gives way before a recent one.
    entries = { entry(512, 0, 0, 0.5f, 1), entry(512, 0, 0, 0.5f, 100) };
    entries.push_back(entry(512, 0, 0, 0.0f, 0));
    entries.back().Pinned = true;
    targets = TextureStreaming::FitBudget(entries, 2 * TextureBytes::Chain(ImageFormat::RGBA8, 512, 512, 0) + TextureBytes::Chain(ImageFormat::RGBA8, 512, 512, 1));
    CHECK(targets[2] == 0 && targets[1] == 0 && targets[0] == 1);
    // Texel ratio -> mip level.
    CHECK(TextureStreaming::MipForTexelRatio(0.5f) == 0.0f && TextureStreaming::MipForTexelRatio(4.0f) == 2.0f);
    CHECK_NEAR(TextureStreaming::MipForTexelRatio(6.0f), std::log2(6.0f), 1e-5f);
}

TEST(TextureStreamingHysteresis)
{
    uint32_t held = 0;
    uint8_t heldMin = 0, wanted = 3;
    wanted = TextureStreaming::ApplyHysteresis(wanted, 1, held, heldMin, 5); // more detail: at once
    CHECK(wanted == 1 && held == 0);
    for (int frame = 0; frame < 4; frame++)
    {
        wanted = TextureStreaming::ApplyHysteresis(wanted, uint8_t(frame == 2 ? 2 : 4), held, heldMin, 5);
        CHECK(wanted == 1);
    }
    wanted = TextureStreaming::ApplyHysteresis(wanted, 4, held, heldMin, 5); // the fifth coarser frame: the finest of them
    CHECK(wanted == 2 && held == 0);
    // A finer frame in between restarts the count.
    for (int frame = 0; frame < 3; frame++) wanted = TextureStreaming::ApplyHysteresis(wanted, 5, held, heldMin, 5);
    wanted = TextureStreaming::ApplyHysteresis(wanted, 2, held, heldMin, 5);
    for (int frame = 0; frame < 3; frame++) wanted = TextureStreaming::ApplyHysteresis(wanted, 5, held, heldMin, 5);
    CHECK(wanted == 2);
}

TEST(TextureStreamingScreenSizeFeedback)
{
    // A 1024 px texture on a quad 256 px wide on screen: 4 texels per pixel, mip 2.
    const glm::mat4 projection = glm::ortho(0.0f, 1024.0f, 0.0f, 512.0f);
    glm::mat4 transform = glm::translate(glm::mat4(1.0f), { 300.0f, 200.0f, 0.0f }) * glm::scale(glm::mat4(1.0f), { 256.0f, 256.0f, 1.0f });
    StreamingScope scope;
    TextureStreaming::SetSettings({});
    FakeTexture texture(1024, ImageFormat::RGBA8, "quad");
    texture.Register(4); // loaded at its minimum mip: finer levels are wanted at once
    TextureStreaming::SetSynchronous(true);
    TextureStreaming::NoteQuad(&texture, transform, projection, { 1024.0f, 512.0f }, { 1.0f, 1.0f });
    TextureStreaming::Update();
    auto info = TextureStreaming::Inspect();
    auto it = std::find_if(info.begin(), info.end(), [](const auto& t) { return t.Name == "quad"; });
    CHECK(it != info.end() && it->FrameWanted == 2 && it->Wanted == 2);
    // Half of an atlas page across the same quad: twice the texels -> mip 1 is enough.
    TextureStreaming::NoteQuad(&texture, transform, projection, { 1024.0f, 512.0f }, { 0.5f, 0.5f });
    TextureStreaming::Update();
    info = TextureStreaming::Inspect();
    it = std::find_if(info.begin(), info.end(), [](const auto& t) { return t.Name == "quad"; });
    CHECK(it != info.end() && it->FrameWanted == 1 && it->Wanted == 1);
    // A world surface: 1 UV per metre, 2048 px, 10 m away through a 90 degree lens on a 1080 px screen: about 19 texels
    // per pixel; ten times nearer, about 1.9.
    const glm::mat4 lens = glm::perspective(glm::radians(90.0f), 16.0f / 9.0f, 0.1f, 100.0f);
    const float far = TextureStreaming::WorldTexelRatio(2048, 1.0f, 10.0f, lens[1][1], 1080.0f, true);
    CHECK_NEAR(far, 2048.0f * 10.0f / 540.0f, 0.01f);
    CHECK_NEAR(TextureStreaming::WorldTexelRatio(2048, 1.0f, 1.0f, lens[1][1], 1080.0f, true), far / 10.0f, 0.01f);
    // A mesh's UV density: a 2 x 2 quad mapped once is half a UV unit per local unit.
    std::vector<MeshVertex> vertices = { { { 0, 0, 0 }, { 0, 0, 1 }, { 0, 0 } }, { { 2, 0, 0 }, { 0, 0, 1 }, { 1, 0 } },
                                         { { 2, 2, 0 }, { 0, 0, 1 }, { 1, 1 } }, { { 0, 2, 0 }, { 0, 0, 1 }, { 0, 1 } } };
    CHECK_NEAR(Mesh::ComputeUVDensity(vertices, { 0, 1, 2, 0, 2, 3 }), 0.5f, 1e-5f);
}

TEST(TextureStreamingFramesStayWithinBudget)
{
    StreamingScope scope;
    TextureStreaming::SetSynchronous(false); // transitions over several frames, as in a game
    TextureStreaming::Settings settings;
    settings.MinResidentSize = 64;
    settings.UploadBytesPerFrame = 1 << 20;
    settings.DropDelayFrames = 10;
    settings.MaxTransitions = 3;
    const uint64_t budget = 10ull << 20; // one view fits (about 7 MiB), two do not
    settings.BudgetBytes = budget;
    TextureStreaming::SetSettings(settings);
    TextureStreaming::ResetStats();
    // 12 textures of 1024 px (5.3 MiB each whole): all of them whole would be 64 MiB.
    std::deque<FakeTexture> textures;
    for (int i = 0; i < 12; i++)
    {
        textures.emplace_back(1024, ImageFormat::RGBA8, "t" + std::to_string(i));
        textures.back().Register(TextureStreaming::MinMipFor(1024, 1024, 0)); // loaded at the minimum mip
    }
    uint64_t worst = 0;
    auto frame = [&](int near, int count) {
        // `count` textures from `near` on are on screen: the first one large (mip 0 wanted), the others smaller.
        for (int i = 0; i < count; i++)
            TextureStreaming::NoteTexelRatio(&textures[size_t((near + i) % 12)], i == 0 ? 0.9f : 2.5f * float(i), 1.0f / float(i + 1));
        TextureStreaming::Update();
        const auto stats = TextureStreaming::GetStats();
        worst = std::max(worst, stats.ResidentBytes + stats.TransientBytes);
        uint64_t sum = 0;
        for (auto& t : textures) sum += TextureBytes::Chain(ImageFormat::RGBA8, 1024, 1024, t.Resident) + t.GetTransientBytes();
        CHECK(sum == stats.ResidentBytes + stats.TransientBytes);
    };
    for (int f = 0; f < 120; f++) frame(0, 4);
    CHECK(textures[0].Resident == 0); // the large one streamed in completely
    CHECK(textures[1].Resident <= 1 && textures[3].Resident <= 3);
    for (size_t i = 4; i < 12; i++) CHECK(textures[i].Resident == 4); // never wanted: still at the minimum
    // The camera turns: other textures come into view, the old ones give way under the budget.
    for (int f = 0; f < 300; f++) frame(6, 4);
    CHECK(textures[6].Resident == 0 && textures[7].Resident <= 1);
    const auto stats = TextureStreaming::GetStats();
    std::printf("    budget %.1f MiB, worst resident + transient %.1f MiB, %llu in / %llu dropped\n", double(budget) / 1048576.0, double(worst) / 1048576.0,
                (unsigned long long)stats.StreamedIn, (unsigned long long)stats.Dropped);
    CHECK(worst <= budget && stats.PeakBytes <= budget && stats.OverBudgetFrames == 0);
    CHECK(stats.StreamedIn >= 4 && stats.Dropped >= 1);
    for (auto& t : textures) CHECK(t.Resident <= 4); // never below the minimum mip: always something to draw
    // Without a budget nothing is dropped; Flush finishes every transition at once.
    settings.BudgetBytes = 0;
    TextureStreaming::SetSettings(settings);
    for (int i = 0; i < 12; i++) TextureStreaming::NoteTexelRatio(&textures[size_t(i)], 0.5f, 0.1f);
    TextureStreaming::Flush();
    for (auto& t : textures) CHECK(t.Resident == 0);
    // Pinned textures are counted but never moved.
    FakeTexture pinned(512, ImageFormat::BC1, "pinned");
    pinned.Register(0, true);
    TextureStreaming::Update();
    auto list = TextureStreaming::Inspect();
    auto it = std::find_if(list.begin(), list.end(), [](const auto& t) { return t.Name == "pinned"; });
    CHECK(it != list.end() && it->Pinned && it->ResidentBytes == TextureBytes::Chain(ImageFormat::BC1, 512, 512, 0) && pinned.Begun == 0);
    CHECK(TextureStreaming::DebugClass(&textures[0]) == 1 && TextureStreaming::DebugClass(nullptr) == 0);
}

TEST(TextureImportSettingsResidencyKeys)
{
    TextureImportSettings settings;
    AssetImportSettings import;
    AssetImporter::WriteTextureSettings(settings, import);
    CHECK(!import.Find("MaxSize") && !import.Find("Compression") && !import.Find("Streaming")); // defaults: not written
    settings.MaxSize = 512;
    settings.Compression = TextureCompression::BC5;
    settings.Streaming = false;
    settings.SRGB = false;
    AssetImporter::WriteTextureSettings(settings, import);
    CHECK(AssetImporter::ReadTextureSettings(import) == settings);
    CHECK(import.GetString("Compression") == "BC5" && import.GetNumber("MaxSize", 0) == 512);
    settings = {};
    AssetImporter::WriteTextureSettings(settings, import);
    CHECK(!import.Find("MaxSize") && AssetImporter::ReadTextureSettings(import) == settings);
    CHECK(AssetImporter::CompressionFromKey("bc3") == TextureCompression::BC3 && !AssetImporter::CompressionFromKey("ASTC"));
}

TEST(ImportSettingsHistoryUndoRedo)
{
    ImportSettingsHistory history(3);
    AssetImportSettings a, b, c, d;
    b.SetNumber("MaxSize", 512);
    c.SetNumber("MaxSize", 256);
    d.SetString("Compression", "BC1");
    CHECK(!history.Push({ "Textures/rock.png", a, a, "nothing" }) && !history.CanUndo());
    CHECK(history.Push({ "Textures/rock.png", a, b, "Max size 512" }));
    CHECK(history.Push({ "Textures/rock.png", b, c, "Max size 256" }));
    auto undone = history.Undo();
    CHECK(undone && undone->Before == b && history.CanRedo());
    auto redone = history.Redo();
    CHECK(redone && redone->After == c && !history.CanRedo());
    CHECK(history.Undo() && history.Undo() && !history.CanUndo() && !history.Undo());
    // A new change drops what was undone.
    CHECK(history.Push({ "Textures/sand.png", a, d, "BC1" }) && !history.CanRedo() && history.GetSize() == 1);
    // The limit keeps the newest steps.
    for (int i = 0; i < 5; i++)
    {
        AssetImportSettings next;
        next.SetNumber("MaxSize", 64 << i);
        history.Push({ "Textures/sand.png", a, next, "step" });
    }
    CHECK(history.GetSize() == 3 && history.PeekUndo()->After.GetNumber("MaxSize", 0) == 1024);
}

TEST(QualityLevelTextureBudget)
{
    QualitySettings settings;
    settings.Levels[0].TextureBudgetMiB = 96;
    settings.Levels[3].TextureBudgetMiB = 512;
    QualitySettings back;
    CHECK(QualitySettings::FromJson(settings.ToJson(), back) && back == settings);
    CHECK(QualitySettings().ToJson().find("TextureBudgetMiB") == std::string::npos); // none by default
    settings.Levels[1].TextureBudgetMiB = 1 << 30;
    settings.Sanitize();
    CHECK(settings.Levels[1].TextureBudgetMiB == QualityLevel::MaxTextureBudgetMiB);
    StreamingScope scope;
    Quality::SetSettings(settings);
    CHECK(Quality::SetLevel(0) && TextureStreaming::GetBudget() == 96ull << 20 && TextureStreaming::IsActive());
    CHECK(Quality::SetLevel(3) && TextureStreaming::GetBudget() == 512ull << 20);
    CHECK(Quality::SetLevel(2) && TextureStreaming::GetBudget() == 0 && !TextureStreaming::IsActive());
    Quality::Reset();
    CHECK(TextureStreaming::GetBudget() == 0);
}

TEST(TextureCookCompressesWithMipChains)
{
    TempDirectory temp("zamin-cook-bc");
    const auto opaque = temp.GetPath() / "albedo.png", cutout = temp.GetPath() / "leaves.png", mask = temp.GetPath() / "mask.png";
    CHECK(Image::WritePNG(opaque.string(), 256, 256, 3, Picture(256, 256, 3, 1).data()));
    CHECK(Image::WritePNG(cutout.string(), 128, 128, 4, Picture(128, 128, 4, 2, true).data()));
    CHECK(Image::WritePNG(mask.string(), 64, 64, 1, Picture(64, 64, 1, 3).data()));
    const auto cache = temp.GetPath() / "Cache";
    TextureCookSettings settings;
    TextureCookOptions options;
    auto rgb = TextureCook::CookFile(opaque, settings, options, cache);
    CHECK(rgb.Ok && rgb.Format == ImageFormat::BC1 && rgb.GPUBytes == TextureBytes::Chain(ImageFormat::BC1, 256, 256, 0));
    auto alpha = TextureCook::CookFile(cutout, settings, options, cache);
    CHECK(alpha.Ok && alpha.Format == ImageFormat::BC3);
    auto single = TextureCook::CookFile(mask, settings, options, cache);
    CHECK(single.Ok && single.Format == ImageFormat::BC4);
    // Pixel art (nearest filtering) and textures without mipmaps stay exact and whole.
    TextureCookOptions pixelArt;
    pixelArt.Linear = false;
    pixelArt.Mipmaps = false;
    auto exact = TextureCook::CookFile(cutout, settings, pixelArt, cache);
    CHECK(exact.Ok && exact.Format == ImageFormat::RGBA8 && exact.GPUBytes == 128 * 128 * 4);
    // The texture's own size limit: the chain starts lower; the logical size stays the source's.
    options.MaxSize = 64;
    auto limited = TextureCook::CookFile(opaque, settings, options, cache);
    CookedChain chain;
    CHECK(limited.Ok && !limited.CacheHit && TextureCook::ParseChain(limited.Bytes.data(), limited.Bytes.size(), limited.Bytes.size(), chain));
    CHECK(chain.FirstLevel == 2 && chain.Width == 256 && limited.Info.Width == 64 && limited.Resized);
    // The cache: the same input hits, a different compression misses.
    CHECK(TextureCook::CookFile(opaque, settings, options, cache).CacheHit);
    options.Compression = TextureCompression::None;
    auto lossless = TextureCook::CookFile(opaque, settings, options, cache);
    CHECK(lossless.Ok && !lossless.CacheHit && lossless.Format == ImageFormat::RGB8);
    // GPU compression off for the project: lossless whatever the texture says.
    settings.GPUCompression = false;
    options.Compression = TextureCompression::Auto;
    CHECK(TextureCook::CookFile(opaque, settings, options, cache).Format == ImageFormat::RGB8);
    // The export setting round-trips.
    ExportSettings exportSettings;
    exportSettings.Cook.GPUCompression = false;
    ExportSettings back;
    CHECK(ExportSettings::FromJson(exportSettings.ToJson(), back) && back == exportSettings && !back.Cook.GPUCompression);
    // A cooked BC1 file reads back as a picture close to its source.
    const auto cooked = temp.GetPath() / "albedo-cooked.png";
    CHECK(FileSystem::WriteBinaryFile(cooked, rgb.Bytes.data(), rgb.Bytes.size()));
    ImageData a, b;
    CHECK(Image::Load(opaque.string(), a, 3) && Image::Load(cooked.string(), b, 3) && b.Width == 256);
    CHECK(PSNR(a.Pixels, b.Pixels) > 30.0);
}
