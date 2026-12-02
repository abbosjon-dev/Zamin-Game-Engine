// ZaminBench --textures: texture residency under a camera that flies over a field of large textures, with a real GL
// context (xvfb-run without a display; Mesa llvmpipe in Tests/texture_bench.sh, so the numbers compare across machines -
// they are not a physical GPU's).
//
//   ZaminBench --textures [--count N] [--px S] [--frames N] [--budget MiB] [--case <part of a name>] [--size WxH] [--json <file>]
//
// N textures (32 by default) of S x S px (1024), each a picture of its own, written as PNGs and cooked to BC1 mip chains
// (ZTEX 2) into a temporary folder, laid out as a grid of quads; a perspective camera looks down on the grid and moves
// over it while it rises and falls, so every texture is wanted at many mip levels. Cases:
//   png       source PNGs, a 64 MiB budget (--budget): worker reads, 4 MiB of uploads a frame
//   bc1       the cooked BC1 chains, the same budget
//   tight     the PNGs with a quarter of the budget (most textures at their minimum mips)
//   whole     no budget: every texture loaded whole (what the engine did before texture residency)
// Measured per frame: the frame (glFinish), the residency update on the main thread, uploaded bytes, resident +
// transient bytes against the budget, textures below their wanted level; the initial load of every texture. Exit code 1
// when a case went over its budget or drew a texture that had no mip resident (a hole).
#include <Zamin/Zamin.h>
#include <Zamin/Asset/AsyncLoader.h>
#include <Zamin/Asset/TextureCook.h>
#include <Zamin/Renderer/TextureStreaming.h>
#include <Zamin/Utils/FileSystem.h>
#include <Zamin/Utils/Image.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace Zamin;

namespace {
    struct BenchCase
    {
        const char* Name;
        bool Cooked;
        double BudgetScale; // x --budget (0: no budget)
    };
    struct BenchResult
    {
        std::string Name;
        double LoadMs = 0, FrameAverage = 0, FrameP95 = 0, UpdateAverage = 0, UpdateMax = 0;
        uint64_t Budget = 0, Peak = 0, Whole = 0, Uploaded = 0, MaxUpload = 0, In = 0, Dropped = 0, Holes = 0, Over = 0;
        double BelowAverage = 0;
        bool Failed = false;
    };
    double Percentile(std::vector<double> v, double p)
    {
        if (v.empty()) return 0;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, size_t(std::ceil(p * double(v.size()))) - (p > 0 ? 1 : 0))];
    }
    double Average(const std::vector<double>& v)
    {
        double s = 0;
        for (double x : v) s += x;
        return v.empty() ? 0 : s / double(v.size());
    }
    // A picture with a number-like block pattern of its own, rows top first, RGB.
    std::vector<uint8_t> Picture(uint32_t size, uint32_t index)
    {
        std::vector<uint8_t> rgb(size_t(size) * size * 3);
        for (uint32_t y = 0; y < size; y++)
            for (uint32_t x = 0; x < size; x++)
            {
                uint8_t* p = &rgb[(size_t(y) * size + x) * 3];
                const bool grid = x % 16 == 0 || y % 16 == 0, block = ((x * 8 / size) ^ (y * 8 / size) ^ index) & 1;
                p[0] = uint8_t((x * 255 / size + index * 37) & 255);
                p[1] = uint8_t((y * 255 / size + index * 91) & 255);
                p[2] = uint8_t(block ? 200 : 60);
                if (grid) p[0] /= 2, p[1] /= 2, p[2] /= 2;
            }
        return rgb;
    }
    class TextureBenchApp : public Application
    {
    public:
        explicit TextureBenchApp(const ApplicationSpecification& spec) : Application(spec) {}
    };
}

int RunTextureBench(int argc, char** argv)
{
    uint32_t count = 32, px = 1024, width = 1280, height = 720, budgetMiB = 64;
    int frames = 300;
    std::string only, json;
    for (int i = 1; i < argc; i++)
    {
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        if (!std::strcmp(argv[i], "--textures")) continue;
        else if (!std::strcmp(argv[i], "--count")) count = uint32_t(std::clamp(std::atoi(next()), 4, 256));
        else if (!std::strcmp(argv[i], "--px")) px = uint32_t(std::clamp(std::atoi(next()), 64, 4096));
        else if (!std::strcmp(argv[i], "--frames")) frames = std::max(1, std::atoi(next()));
        else if (!std::strcmp(argv[i], "--budget")) budgetMiB = uint32_t(std::clamp(std::atoi(next()), 1, 65536));
        else if (!std::strcmp(argv[i], "--case")) only = next();
        else if (!std::strcmp(argv[i], "--json")) json = next();
        else if (!std::strcmp(argv[i], "--size"))
        {
            if (std::sscanf(next(), "%ux%u", &width, &height) != 2 || width == 0 || height == 0) width = 1280, height = 720;
        }
        else
        {
            std::printf("ZaminBench --textures [--count N] [--px S] [--frames N] [--budget MiB] [--case <part of a name>] [--size WxH] [--json <file>] "
                        "[--shots <folder>]\n");
            return 1;
        }
    }
    ApplicationSpecification spec;
    spec.Name = "Zamin Texture Residency Bench";
    spec.EnableImGui = false;
    spec.Window.Title = spec.Name;
    spec.Window.Width = width;
    spec.Window.Height = height;
    spec.Window.VSync = false;
    spec.CommandLineArgs = { argc, argv };
    auto* app = new TextureBenchApp(spec);
    Window& window = app->GetWindow();
    const uint32_t w = window.GetFramebufferWidth(), h = window.GetFramebufferHeight();
    const GraphicsContextInfo& gl = GraphicsContext::GetInfo();
#if defined(NDEBUG)
    const char* build = "Release";
#else
    const char* build = "Debug";
#endif
    // The textures, made once for every case: PNGs and their cooked BC1 chains.
    TempDirectory temp("zamin-texture-bench");
    std::vector<std::filesystem::path> pngs, cooked;
    const auto made = std::chrono::steady_clock::now();
    uint64_t pngBytes = 0, cookedBytes = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        pngs.push_back(temp.GetPath() / std::format("t{:03}.png", i));
        const auto rgb = Picture(px, i);
        Image::WritePNG(pngs.back().string(), px, px, 3, rgb.data());
        pngBytes += std::filesystem::file_size(pngs.back());
        const auto result = TextureCook::CookFile(pngs.back(), TextureCookSettings(), TextureCookOptions(), {});
        cooked.push_back(temp.GetPath() / std::format("c{:03}.png", i));
        FileSystem::WriteBinaryFile(cooked.back(), result.Bytes.data(), result.Bytes.size());
        cookedBytes += result.Bytes.size();
    }
    std::printf("Zamin texture residency benchmark: %u textures of %u px, %d frames, %ux%u, budget %u MiB, %s\nGL: %s / %s / %s\n"
                "Textures: %.1f MiB of PNG, %.1f MiB cooked (BC1 chains), made in %.0f ms\n\n",
                count, px, frames, w, h, budgetMiB, build, gl.Vendor.c_str(), gl.Renderer.c_str(), gl.Version.c_str(), double(pngBytes) / 1048576.0,
                double(cookedBytes) / 1048576.0, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - made).count());

    FramebufferSpecification targetSpec;
    targetSpec.Width = w;
    targetSpec.Height = h;
    targetSpec.Attachments = { FramebufferTextureFormat::RGBA8, FramebufferTextureFormat::Depth };
    Ref<Framebuffer> target = Framebuffer::Create(targetSpec);
    const BenchCase cases[] = { { "png", false, 1.0 }, { "bc1", true, 1.0 }, { "tight", false, 0.25 }, { "whole", false, 0.0 } };
    const uint32_t columns = uint32_t(std::ceil(std::sqrt(double(count))));
    std::vector<BenchResult> results;
    int failures = 0;
    for (const BenchCase& c : cases)
    {
        if (!only.empty() && std::string(c.Name).find(only) == std::string::npos) continue;
        BenchResult r;
        r.Name = c.Name;
        TextureLibrary::Clear();
        TextureStreaming::Settings settings;
        settings.BudgetBytes = uint64_t(double(budgetMiB) * c.BudgetScale * 1048576.0);
        TextureStreaming::SetSettings(settings);
        TextureStreaming::SetSynchronous(false);
        TextureStreaming::ResetStats();
        r.Budget = settings.BudgetBytes;
        // The initial load (a scene's textures): minimum mips with a budget, whole without one.
        const auto loadStart = std::chrono::steady_clock::now();
        std::vector<Ref<Texture2D>> textures;
        for (uint32_t i = 0; i < count; i++) textures.push_back(TextureLibrary::Load(c.Cooked ? cooked[i] : pngs[i]));
        r.LoadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - loadStart).count();
        std::vector<double> frameMs, updateMs, below;
        const uint64_t holes = TextureStreaming::GetStats().Holes;
        for (int f = 0; f < frames; f++)
        {
            const auto start = std::chrono::steady_clock::now();
            const auto updateStart = start;
            TextureStreaming::Update();
            updateMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - updateStart).count());
            // The camera: over the grid in a slow circle, rising from 1.5 to 24 units above it and back.
            const double t = double(f) / 30.0;
            const float span = float(columns) * 1.1f;
            const glm::vec3 eye(span * 0.5f + span * 0.35f * float(std::cos(t * 0.35)), span * 0.5f + span * 0.35f * float(std::sin(t * 0.35)),
                                1.5f + 22.5f * float(0.5 - 0.5 * std::cos(t * 0.9)));
            const glm::mat4 view = glm::lookAt(eye, glm::vec3(eye.x, eye.y, 0.0f), glm::vec3(0, 1, 0));
            const glm::mat4 projection = glm::perspective(glm::radians(60.0f), float(w) / float(h), 0.1f, 200.0f);
            target->Bind();
            RenderCommand::SetClearColor({ 0.05f, 0.05f, 0.07f, 1.0f });
            RenderCommand::Clear();
            Renderer2D::BeginScene(projection * view);
            for (uint32_t i = 0; i < count; i++)
            {
                const glm::mat4 transform = glm::translate(glm::mat4(1.0f), { float(i % columns) * 1.1f + 0.5f, float(i / columns) * 1.1f + 0.5f, 0.0f });
                Renderer2D::DrawQuad(transform, textures[i], 1.0f, glm::vec4(1.0f));
            }
            Renderer2D::EndScene();
            RenderCommand::Finish();
            target->Unbind();
            frameMs.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            const auto stats = TextureStreaming::GetStats();
            // (from the second frame: until the first draw the 2D batch still holds the previous case's textures)
            if (f > 0)
                r.Peak = std::max(r.Peak, stats.ResidentBytes + stats.TransientBytes);
            r.MaxUpload = std::max(r.MaxUpload, stats.LastFrameUploadBytes);
            r.Whole = stats.WholeBytes;
            below.push_back(double(stats.BelowWanted));
            std::this_thread::sleep_for(std::chrono::microseconds(500)); // (the workers read meanwhile, as between real frames)
        }
        const auto stats = TextureStreaming::GetStats();
        r.FrameAverage = Average(frameMs);
        r.FrameP95 = Percentile(frameMs, .95);
        r.UpdateAverage = Average(updateMs);
        r.UpdateMax = updateMs.empty() ? 0 : *std::max_element(updateMs.begin(), updateMs.end());
        r.Uploaded = stats.UploadedBytes;
        r.In = stats.StreamedIn;
        r.Dropped = stats.Dropped;
        r.Holes = stats.Holes - holes;
        r.Over = stats.OverBudgetFrames;
        r.BelowAverage = Average(below);
        if (r.Budget && (r.Peak > r.Budget || r.Over))
        {
            std::printf("FAILED %s: resident bytes over the budget\n", c.Name);
            r.Failed = true;
        }
        if (r.Holes)
        {
            std::printf("FAILED %s: %llu draws of a texture with no mip resident\n", c.Name, (unsigned long long)r.Holes);
            r.Failed = true;
        }
        failures += r.Failed ? 1 : 0;
        std::printf("%-6s | load %8.1f ms | frame %7.2f ms (p95 %7.2f) | update %6.3f ms (max %6.3f) | peak %7.1f / %s MiB (whole %.0f MiB) | uploads %.1f MiB "
                    "(max %.2f MiB/frame) | %llu in, %llu dropped | below wanted %.1f on average | holes %llu\n",
                    c.Name, r.LoadMs, r.FrameAverage, r.FrameP95, r.UpdateAverage, r.UpdateMax, double(r.Peak) / 1048576.0,
                    r.Budget ? std::format("{:.0f}", double(r.Budget) / 1048576.0).c_str() : "-", double(r.Whole) / 1048576.0, double(r.Uploaded) / 1048576.0,
                    double(r.MaxUpload) / 1048576.0, (unsigned long long)r.In, (unsigned long long)r.Dropped, r.BelowAverage, (unsigned long long)r.Holes);
        results.push_back(r);
        textures.clear();
        TextureLibrary::Clear();
    }
    TextureStreaming::SetSettings({});
    if (!json.empty())
    {
        std::ofstream out(json);
        out << "{\n  \"Build\": \"" << build << "\",\n  \"Renderer\": \"" << gl.Renderer << "\",\n  \"Size\": [" << w << ", " << h << "],\n  \"Frames\": " << frames
            << ",\n  \"Textures\": " << count << ",\n  \"TexturePx\": " << px << ",\n  \"BudgetMiB\": " << budgetMiB << ",\n  \"Results\": {\n";
        std::vector<std::string> rows;
        for (const auto& r : results)
        {
            rows.push_back(std::format("    \"{}.LoadMs\": {{ \"Ms\": {:.3f}, \"Noisy\": true }}", r.Name, r.LoadMs));
            rows.push_back(std::format("    \"{}.FrameMs\": {{ \"Ms\": {:.3f}, \"PerFrame\": true }}", r.Name, r.FrameAverage));
            rows.push_back(std::format("    \"{}.UpdateMs\": {{ \"Ms\": {:.3f}, \"PerFrame\": true }}", r.Name, r.UpdateAverage));
            rows.push_back(std::format("    \"{}.UpdateMaxMs\": {{ \"Ms\": {:.3f}, \"PerFrame\": true }}", r.Name, r.UpdateMax));
            rows.push_back(std::format("    \"{}.PeakResidentMiB\": {{ \"Value\": {:.2f}, \"Unit\": \"MB\" }}", r.Name, double(r.Peak) / 1048576.0));
        }
        for (size_t i = 0; i < rows.size(); ++i) out << rows[i] << (i + 1 < rows.size() ? ",\n" : "\n");
        out << "  },\n  \"Cases\": [\n";
        for (size_t i = 0; i < results.size(); ++i)
        {
            const auto& r = results[i];
            out << std::format("    {{ \"Name\": \"{}\", \"LoadMs\": {:.1f}, \"FrameMs\": {{ \"Average\": {:.3f}, \"P95\": {:.3f} }}, \"UpdateMs\": {{ \"Average\": {:.3f}, "
                               "\"Max\": {:.3f} }}, \"BudgetBytes\": {}, \"PeakBytes\": {}, \"WholeBytes\": {}, \"UploadedBytes\": {}, \"MaxUploadBytesPerFrame\": {}, "
                               "\"StreamedIn\": {}, \"Dropped\": {}, \"BelowWantedAverage\": {:.2f}, \"Holes\": {}, \"OverBudgetFrames\": {} }}{}\n",
                               r.Name, r.LoadMs, r.FrameAverage, r.FrameP95, r.UpdateAverage, r.UpdateMax, r.Budget, r.Peak, r.Whole, r.Uploaded, r.MaxUpload,
                               r.In, r.Dropped, r.BelowAverage, r.Holes, r.Over, i + 1 < results.size() ? "," : "");
        }
        out << "  ]\n}\n";
        std::printf("\nResult: %s\n", json.c_str());
    }
    target.reset();
    delete app;
    return results.empty() || failures ? 1 : 0;
}
