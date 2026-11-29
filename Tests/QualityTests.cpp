// Long sessions and crash recovery (docs/Quality.md): the soak recorder's numbers, the GPU object counters, the atomic
// writers and the clean-up of the temporary files a crash leaves, the crash report's context line.
#include "TestAssertions.h"
#include <Zamin/Core/CrashHandler.h>
#include <Zamin/Core/SoakStats.h>
#include <Zamin/Editor/EditorAutosave.h>
#include <Zamin/Utils/FileSystem.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <unistd.h>

using namespace Zamin;
namespace fs = std::filesystem;

// ------------------------------------------------------------------ long sessions: the soak recorder
TEST(SoakPercentileNearestRank)
{
    std::vector<double> none;
    CHECK(SoakRecorder::Percentile(none, 50.0) == 0.0);
    std::vector<double> v{ 5, 1, 4, 2, 3, 10, 9, 8, 7, 6 };
    CHECK(SoakRecorder::Percentile(v, 50.0) == 5.0);
    CHECK(SoakRecorder::Percentile(v, 95.0) == 10.0);
    CHECK(SoakRecorder::Percentile(v, 0.0) == 1.0);
    CHECK(SoakRecorder::Percentile(v, 100.0) == 10.0);
}

TEST(SoakGPUObjectCountsAddUpAndNeverGoNegative)
{
    const uint64_t textures = GPUObjects::Live(GPUObjectKind::Texture), total = GPUObjects::LiveTotal();
    GPUObjects::Created(GPUObjectKind::Texture, 3);
    GPUObjects::Created(GPUObjectKind::Buffer);
    CHECK(GPUObjects::Live(GPUObjectKind::Texture) == textures + 3);
    CHECK(GPUObjects::LiveTotal() == total + 4);
    GPUObjects::Deleted(GPUObjectKind::Texture, 3);
    GPUObjects::Deleted(GPUObjectKind::Buffer);
    CHECK(GPUObjects::LiveTotal() == total);
    CHECK(std::string(GPUObjects::GetName(GPUObjectKind::Framebuffer)) == "framebuffers");
}

TEST(SoakProcessResourcesSeeANewDescriptor)
{
    const ProcessResources before = GetProcessResources();
    CHECK(before.Valid && before.Threads >= 1 && before.FileDescriptors >= 3);
    int fds[2];
    CHECK(pipe(fds) == 0);
    CHECK(GetProcessResources().FileDescriptors == before.FileDescriptors + 2);
    close(fds[0]);
    close(fds[1]);
    CHECK(GetProcessResources().FileDescriptors == before.FileDescriptors);
}

TEST(SoakSampleWritesJsonLinesAndTheLogLine)
{
    TempDirectory temp("zamin-soak");
    const fs::path file = temp.GetPath() / "samples.jsonl";
    SoakRecorder recorder;
    recorder.Configure("test", 2, 0.0, file);
    CHECK(recorder.IsEnabled());
    CHECK(!recorder.Frame()); // the first frame starts the clock
    CHECK(!recorder.Frame());
    CHECK(recorder.Frame()); // every 2 frames
    const SoakSample s = recorder.Sample("Level \"1\"", 42, { { "cycle", 3 } });
    CHECK(s.FramesInWindow == 2 && s.Entities == 42 && s.ResidentMiB > 0.0 && s.Threads >= 1);
    CHECK(s.ToLogLine().starts_with("SOAK frame=2 scene=Level_\"1\" rss="));
    const nlohmann::json j = nlohmann::json::parse(FileSystem::ReadTextFile(file));
    CHECK(j["app"] == "test" && j["scene"] == "Level \"1\"" && j["entities"] == 42 && j["cycle"] == 3.0);
    CHECK(j["frame_ms"]["n"] == 2 && j.contains("gl_kinds") && j["fds"].get<int>() > 0);
    SoakRecorder off;
    CHECK(!off.IsEnabled() && !off.Frame());
}

// ------------------------------------------------------------------ crash recovery: atomic writes and leftovers
TEST(AtomicBinaryWriteReplacesWholeOrNotAtAll)
{
    TempDirectory temp("zamin-atomic");
    const fs::path file = temp.GetPath() / "cache.bin";
    const std::string first = "first version", second(100000, 'x');
    CHECK(FileSystem::WriteBinaryFileAtomic(file, first.data(), first.size()));
    CHECK(FileSystem::WriteBinaryFileAtomic(file, second.data(), second.size()));
    CHECK(fs::file_size(file) == second.size());
    // A folder in the way of the rename: the write fails and the folder's contents are untouched, no temporary left.
    const fs::path dir = temp.GetPath() / "dir";
    fs::create_directories(dir / "inside");
    CHECK(!FileSystem::WriteBinaryFileAtomic(dir, first.data(), first.size()));
    CHECK(fs::is_directory(dir / "inside"));
    size_t files = 0;
    for (const auto& e : fs::directory_iterator(temp.GetPath()))
        files += e.is_regular_file();
    CHECK(files == 1);
    CHECK(EditorAutosave::WriteFileAtomic(temp.GetPath() / "a/b.zscene", "{}"));
    CHECK(FileSystem::ReadTextFile(temp.GetPath() / "a/b.zscene") == "{}");
}

TEST(InterruptedWriteLeftoversAreFoundAndOnlyNextToTheirFile)
{
    CHECK(EditorAutosave::InterruptedWriteTarget("Main.zscene.tmp-1a2b3c") == "Main.zscene");
    CHECK(EditorAutosave::InterruptedWriteTarget("Main.zscene.tmp") == "Main.zscene");
    CHECK(EditorAutosave::InterruptedWriteTarget("font.bin.123456.tmp") == "font.bin");
    CHECK(EditorAutosave::InterruptedWriteTarget("Main.zscene") == "");
    CHECK(EditorAutosave::InterruptedWriteTarget("x.tmp-zz") == "");
    CHECK(EditorAutosave::InterruptedWriteTarget(".tmp") == "");
    TempDirectory temp("zamin-leftovers");
    const fs::path assets = temp.GetPath() / "Assets/Scenes";
    fs::create_directories(assets);
    fs::create_directories(temp.GetPath() / "Build");
    FileSystem::WriteTextFile(assets / "Main.zscene", "{}");
    FileSystem::WriteTextFile(assets / "Main.zscene.tmp-ab12", "{\"half");
    FileSystem::WriteTextFile(assets / "notes.tmp", "the user's");             // no "notes" next to it: kept
    FileSystem::WriteTextFile(temp.GetPath() / "Build/a.o", "x");
    FileSystem::WriteTextFile(temp.GetPath() / "Build/a.o.tmp", "x");           // Build is not looked into
    CHECK(EditorAutosave::RemoveInterruptedWrites(temp.GetPath()) == 1);
    CHECK(!fs::exists(assets / "Main.zscene.tmp-ab12") && fs::exists(assets / "Main.zscene"));
    CHECK(fs::exists(assets / "notes.tmp") && fs::exists(temp.GetPath() / "Build/a.o.tmp"));
}

TEST(CrashReportContextLine)
{
    CrashHandlerSettings settings;
    settings.Application = "Zamin Editor";
    settings.Product = "Zamin Editor";
    settings.Version = "0.1.0";
    settings.ShowDialog = false;
    CrashHandler::Configure(settings);
    CrashHandler::SetContext("Play mode: the game's code was running\nsecond line");
    CHECK(CrashHandler::GetContext() == "Play mode: the game's code was running second line");
    TempDirectory temp("zamin-crash-context");
    const fs::path report = temp.GetPath() / "crash.txt";
    FILE* out = std::fopen(report.c_str(), "w");
    CHECK(out != nullptr);
    CrashHandler::WriteReport(fileno(out), 11, 1, nullptr, nullptr);
    std::fclose(out);
    CrashReportSummary summary;
    CHECK(CrashHandler::ReadReport(report, summary));
    CHECK(summary.Context == "Play mode: the game's code was running second line");
    CHECK(summary.Reason.starts_with("SIGSEGV"));
    CrashHandler::SetContext("");
    CHECK(CrashHandler::GetContext().empty());
}
