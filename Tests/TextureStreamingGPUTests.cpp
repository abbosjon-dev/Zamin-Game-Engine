// Texture residency on a real GL context (Mesa llvmpipe under xvfb in ctest TextureStreamingGPU): streamed textures load
// their minimum mip first, stream finer levels in over several frames from worker reads and time-sliced uploads, stay
// within the budget with exact byte accounting, drop the least-needed mips under pressure (GPU copies, no reads), never
// draw a hole, upload cooked BC chains as compressed blocks, reload in place, and leave no GL memory behind.
#include <Zamin/Zamin.h>
#include <Zamin/Asset/AsyncLoader.h>
#include <Zamin/Asset/TextureCompress.h>
#include <Zamin/Asset/TextureCook.h>
#include <Zamin/Asset/TextureMipSource.h>
#include <Zamin/Core/MemoryStats.h>
#include <Zamin/Renderer/TextureStreaming.h>
#include <Zamin/Utils/FileSystem.h>
#include <Zamin/Utils/Image.h>
#include <glad/glad.h>
#include <glm/gtc/matrix_transform.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <thread>

using namespace Zamin;

namespace {
    int s_Checks = 0;
    void Check(bool ok, const std::string& what)
    {
        s_Checks++;
        if (!ok) throw std::runtime_error(what);
    }

    class TestApp : public Application
    {
    public:
        using Application::Application;
    };

    // A picture whose mips differ (a gradient with a seed-dependent stripe pattern), rows bottom first as the loader keeps them.
    std::vector<uint8_t> Picture(uint32_t size, uint32_t seed)
    {
        std::vector<uint8_t> rgb(size_t(size) * size * 3);
        for (uint32_t y = 0; y < size; y++)
            for (uint32_t x = 0; x < size; x++)
            {
                uint8_t* p = &rgb[(size_t(y) * size + x) * 3];
                p[0] = uint8_t(x * 255 / size);
                p[1] = uint8_t(y * 255 / size);
                p[2] = uint8_t(((x / (4 + seed)) ^ (y / 8)) & 1 ? 200 : 40 + seed * 10);
            }
        return rgb;
    }

    void WritePicture(const std::filesystem::path& file, uint32_t size, uint32_t seed)
    {
        // Written top row first; the loader flips, so the GPU's level 0 equals Picture() flipped - compared through the
        // same decode (TextureMipSource) below.
        const auto rgb = Picture(size, seed);
        Check(Image::WritePNG(file.string(), size, size, 3, rgb.data()), "write " + file.string());
    }

    // GL level `level` of the texture's object.
    std::vector<uint8_t> ReadLevel(const Ref<Texture2D>& texture, int level, GLenum format, uint32_t channels, uint32_t& width, uint32_t& height)
    {
        glBindTexture(GL_TEXTURE_2D, texture->GetRendererID());
        GLint w = 0, h = 0;
        glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_WIDTH, &w);
        glGetTexLevelParameteriv(GL_TEXTURE_2D, level, GL_TEXTURE_HEIGHT, &h);
        width = uint32_t(w), height = uint32_t(h);
        std::vector<uint8_t> pixels(size_t(w) * h * channels);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, level, format, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

    // The level the GPU object starts with equals the source's mip `mip` (decoded and halved on the CPU).
    void CheckLevel(const Ref<Texture2D>& texture, const std::filesystem::path& file, uint32_t mip, const std::string& what)
    {
        TextureMipInfo info;
        std::vector<std::vector<uint8_t>> levels;
        Check(TextureMipSource::ReadInfo(file, true, 0, info) && TextureMipSource::ReadLevels(file, info, mip, levels), what + ": source levels");
        uint32_t w = 0, h = 0;
        const auto gpu = ReadLevel(texture, 0, GL_RGB, 3, w, h);
        Check(w == TextureBytes::LevelSize(info.Width, mip) && h == TextureBytes::LevelSize(info.Height, mip), what + ": level size");
        Check(gpu == levels[0], what + ": level pixels");
    }

    TextureStreaming::Stats Frame(int& frames)
    {
        frames++;
        TextureStreaming::Update();
        AsyncLoader::Update(4.0);
        return TextureStreaming::GetStats();
    }
}

int main(int argc, char** argv)
{
    ApplicationSpecification spec;
    spec.Name = "Texture streaming GPU";
    spec.EnableImGui = false;
    spec.Window.Width = 320;
    spec.Window.Height = 240;
    spec.Window.VSync = false;
    spec.CommandLineArgs = { argc, argv };
    TestApp app(spec);
    try
    {
        TempDirectory temp("zamin-texture-streaming-gpu");
        TextureLibrary::Clear();
        const uint64_t baseline = MemoryStats::Get(MemoryCategory::Textures).Bytes;
        constexpr uint32_t Size = 512, Count = 8;
        std::vector<std::filesystem::path> files;
        for (uint32_t i = 0; i < Count; i++)
        {
            files.push_back(temp.GetPath() / std::format("t{}.png", i));
            WritePicture(files.back(), Size, i);
        }
        // ---- 1. a budget: loads start at the minimum mip (64 px of 512: mip 3), the logical size stays 512.
        TextureStreaming::Settings settings;
        settings.MinResidentSize = 64;
        settings.UploadBytesPerFrame = 256 * 1024; // a few frames per texture
        settings.DropDelayFrames = 5;
        const uint64_t full = TextureBytes::Chain(ImageFormat::RGB8, Size, Size, 0), minimum = TextureBytes::Chain(ImageFormat::RGB8, Size, Size, 3);
        settings.BudgetBytes = 2 * full + 3 * TextureBytes::Chain(ImageFormat::RGB8, Size, Size, 1) + Count * minimum;
        TextureStreaming::SetSettings(settings);
        TextureStreaming::ResetStats();
        TextureStreaming::SetSynchronous(false); // worker reads, time-sliced uploads (as in the editor and the Player)
        std::vector<Ref<Texture2D>> textures;
        for (const auto& file : files)
        {
            textures.push_back(TextureLibrary::Load(file));
            Check(textures.back() && textures.back()->IsReady(), "load " + file.filename().string());
        }
        for (uint32_t i = 0; i < Count; i++)
        {
            Check(textures[i]->GetWidth() == Size && textures[i]->GetResidentMip() == 3 && textures[i]->GetStreamIndex() >= 0, "minimum mip first");
            Check(textures[i]->GetResidentBytes() == minimum, "exact bytes of the minimum chain");
            CheckLevel(textures[i], files[i], 3, "minimum mip");
        }
        Check(MemoryStats::Get(MemoryCategory::Textures).Bytes - baseline == Count * minimum, "tracked texture memory is exact");
        std::puts("  [ OK ] 8 textures of 512 px loaded at mip 3 (64 px), exact bytes, pixels equal to the source's mip");

        // ---- 2. on screen: two large (mip 0), two at half size (mip 1); streamed in over frames, on workers.
        const uint64_t decodes = TextureLibrary::GetThreadDecodeCount(), reads = TextureMipSource::GetReadCount();
        int frames = 0;
        uint64_t worst = 0, maxUpload = 0;
        auto view = [&](uint32_t first) {
            TextureStreaming::NoteTexelRatio(textures[first % Count].get(), 0.8f, 0.5f);
            TextureStreaming::NoteTexelRatio(textures[(first + 1) % Count].get(), 0.9f, 0.4f);
            TextureStreaming::NoteTexelRatio(textures[(first + 2) % Count].get(), 2.5f, 0.2f);
            TextureStreaming::NoteTexelRatio(textures[(first + 3) % Count].get(), 2.2f, 0.1f);
            const auto stats = Frame(frames);
            worst = std::max(worst, stats.ResidentBytes + stats.TransientBytes);
            maxUpload = std::max(maxUpload, stats.LastFrameUploadBytes);
            Check(stats.ResidentBytes + stats.TransientBytes <= settings.BudgetBytes, std::format("frame {}: within the budget", frames));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        for (int i = 0; i < 400 && !(textures[0]->GetResidentMip() == 0 && textures[1]->GetResidentMip() == 0 && textures[2]->GetResidentMip() == 1 &&
                                     textures[3]->GetResidentMip() == 1); i++)
            view(0);
        Check(textures[0]->GetResidentMip() == 0 && textures[1]->GetResidentMip() == 0, "the large ones whole");
        Check(textures[2]->GetResidentMip() == 1 && textures[3]->GetResidentMip() == 1, "the half-size ones at mip 1");
        Check(frames > 3, "streamed in over several frames");
        Check(TextureLibrary::GetThreadDecodeCount() == decodes, "the main thread decoded nothing");
        Check(TextureMipSource::GetReadCount() > reads, "levels were read by the transitions");
        Check(maxUpload <= settings.UploadBytesPerFrame + TextureBytes::Level(ImageFormat::RGB8, Size, Size, 0) / Size, "uploads time-sliced");
        CheckLevel(textures[0], files[0], 0, "streamed in to mip 0");
        CheckLevel(textures[2], files[2], 1, "streamed in to mip 1");
        Check(textures[0]->GetResidentBytes() == full, "exact bytes of the whole chain");
        std::printf("  [ OK ] streamed in within %d frames, at most %llu bytes uploaded a frame, peak %.2f of %.2f MiB\n", frames,
                    (unsigned long long)maxUpload, double(worst) / 1048576.0, double(settings.BudgetBytes) / 1048576.0);

        // ---- 3. the camera turns: four other textures wanted; the old ones give way (dropped by GPU copies).
        const auto before = TextureStreaming::GetStats();
        frames = 0;
        for (int i = 0; i < 600 && !(textures[4]->GetResidentMip() == 0 && textures[5]->GetResidentMip() == 0 && textures[6]->GetResidentMip() == 1); i++)
            view(4);
        const auto after = TextureStreaming::GetStats();
        Check(textures[4]->GetResidentMip() == 0 && textures[5]->GetResidentMip() == 0 && textures[6]->GetResidentMip() == 1, "the new view streamed in");
        Check(after.Dropped > before.Dropped, "mips of the old view dropped");
        uint64_t sum = 0;
        for (auto& t : textures)
        {
            Check(t->GetResidentMip() <= 3, "never past the minimum mip");
            sum += t->GetResidentBytes();
        }
        Check(sum == after.ResidentBytes, "the streamer's bytes are the textures' bytes");
        Check(after.PeakBytes <= settings.BudgetBytes && after.OverBudgetFrames == 0, "never over the budget");
        for (uint32_t i : { 0u, 1u })
            CheckLevel(textures[i], files[i], textures[i]->GetResidentMip(), "a dropped texture's level");
        std::printf("  [ OK ] view change in %d frames: %llu drops, resident %.2f MiB of %.2f, peak %.2f\n", frames,
                    (unsigned long long)(after.Dropped - before.Dropped), double(after.ResidentBytes) / 1048576.0,
                    double(settings.BudgetBytes) / 1048576.0, double(after.PeakBytes) / 1048576.0);

        // ---- 4. no holes: a texture at its minimum mip draws its picture (not the transparent placeholder).
        {
            const auto freshFile = temp.GetPath() / "fresh.png";
            WritePicture(freshFile, Size, 5);
            auto fresh = TextureLibrary::Load(freshFile);
            FramebufferSpecification fb;
            fb.Width = fb.Height = 32;
            fb.Attachments = { FramebufferTextureFormat::RGBA8 };
            auto target = Framebuffer::Create(fb);
            target->Bind();
            RenderCommand::SetClearColor({ 0, 0, 0, 0 });
            RenderCommand::Clear();
            Renderer2D::BeginScene(glm::ortho(-0.5f, 0.5f, -0.5f, 0.5f));
            Renderer2D::DrawQuad(glm::mat4(1.0f), fresh, 1.0f, glm::vec4(1.0f));
            Renderer2D::EndScene();
            uint8_t pixel[4] = {};
            glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            target->Unbind();
            Check(fresh->GetResidentMip() == 3, "a fresh load at its minimum mip");
            Check(pixel[3] == 255 && (pixel[0] | pixel[1] | pixel[2]) != 0, std::format("the minimum mip draws ({} {} {} {})", pixel[0], pixel[1], pixel[2], pixel[3]));
        }
        std::puts("  [ OK ] a texture at its minimum mip draws its picture (no hole)");

        // ---- 5. a cooked BC1 chain: uploaded as blocks, streamed level by level from the file.
        {
            TextureCookOptions options;
            const auto cooked = TextureCook::CookFile(files[0], TextureCookSettings(), options, {});
            Check(cooked.Ok && cooked.Format == ImageFormat::BC1, "cook to BC1");
            const auto file = temp.GetPath() / "cooked.png";
            Check(FileSystem::WriteBinaryFile(file, cooked.Bytes.data(), cooked.Bytes.size()), "write the cooked file");
            auto bc = TextureLibrary::Load(file);
            Check(bc && bc->GetSpecification().Format == ImageFormat::BC1 && bc->GetResidentMip() == 3 && bc->GetWidth() == Size, "a BC1 chain at its minimum");
            Check(bc->GetResidentBytes() == TextureBytes::Chain(ImageFormat::BC1, Size, Size, 3), "BC1 bytes exact");
            frames = 0;
            for (int i = 0; i < 300 && bc->GetResidentMip() != 0; i++)
            {
                TextureStreaming::NoteTexelRatio(bc.get(), 0.5f, 1.0f);
                const auto st = Frame(frames);
                std::this_thread::sleep_for(std::chrono::milliseconds(1)); // (a frame's time: the worker reads meanwhile)
                if (std::getenv("ZAMIN_TEST_VERBOSE"))
                    for (const auto& t : TextureStreaming::Inspect())
                        if (t.Name.find("cooked") != std::string::npos)
                            std::printf("    frame %d: resident %u wanted %u target %u inflight %d | %llu + %llu of %llu\n", frames, t.Resident, t.Wanted, t.Target,
                                        int(t.InFlight), (unsigned long long)st.ResidentBytes, (unsigned long long)st.TransientBytes,
                                        (unsigned long long)st.Budget);
            }
            Check(bc->GetResidentMip() == 0 && bc->GetResidentBytes() == TextureBytes::Chain(ImageFormat::BC1, Size, Size, 0), "BC1 streamed in");
            CookedChain chain;
            std::vector<std::vector<uint8_t>> levels;
            Check(TextureCook::ReadChain(file, chain) && TextureCook::ReadLevels(file, chain, 0, levels), "the cooked levels");
            glBindTexture(GL_TEXTURE_2D, bc->GetRendererID());
            GLint compressed = 0, size = 0;
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED, &compressed);
            glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, &size);
            Check(compressed && size_t(size) == levels[0].size(), "compressed on the GPU");
            std::vector<uint8_t> blocks(static_cast<size_t>(size));
            glGetCompressedTexImage(GL_TEXTURE_2D, 0, blocks.data());
            Check(blocks == levels[0], "the GPU's blocks are the file's");
            std::printf("  [ OK ] cooked BC1 chain: %.1f KiB on the GPU whole (RGB8 would be %.1f KiB), streamed in %d frames\n",
                        double(bc->GetResidentBytes()) / 1024.0, double(full) / 1024.0, frames);
        }

        // ---- 6. a reload keeps the level it had, with the new pixels.
        {
            const uint32_t level = textures[0]->GetResidentMip();
            WritePicture(files[0], Size, 9);
            Check(TextureLibrary::Reload(files[0]) >= 1, "reload");
            Check(textures[0]->GetResidentMip() == level, std::format("the level stays ({} -> {})", level, textures[0]->GetResidentMip()));
            CheckLevel(textures[0], files[0], level, "reloaded pixels");
        }
        std::puts("  [ OK ] a streamed texture reloads at the level it had");

        // ---- 7. no budget: new loads come whole, nothing is dropped; everything freed at the end.
        settings.BudgetBytes = 0;
        TextureStreaming::SetSettings(settings);
        const auto whole = temp.GetPath() / "whole.png";
        WritePicture(whole, 256, 3);
        auto plain = TextureLibrary::Load(whole);
        Check(plain->GetResidentMip() == 0 && plain->GetResidentBytes() == TextureBytes::Chain(ImageFormat::RGB8, 256, 256, 0), "whole without a budget");
        plain.reset();
        textures.clear();
        TextureLibrary::TrimUnused(0, 64);
        TextureLibrary::Clear();
        // (Renderer2D keeps the textures of its last batch until it draws others: the fresh texture of check 4.)
        const uint64_t left = MemoryStats::Get(MemoryCategory::Textures).Bytes - baseline;
        Check(left == 0 || left == minimum, std::format("every GPU allocation returned ({} bytes left)", left));
        Check(TextureStreaming::Inspect().size() == (left ? 1u : 0u), "every streamed texture unregistered");
        std::printf("PASS texture streaming GPU: %d checks\n", s_Checks);
        return 0;
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "FAIL texture streaming GPU: %s\n", e.what());
        return 1;
    }
}
