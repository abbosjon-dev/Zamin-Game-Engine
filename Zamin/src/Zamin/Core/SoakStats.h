#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Long-session measurements (Tests/soak.py, docs/Quality.md#long-sessions): the GPU objects the engine holds, the
// process's file descriptors and threads, and a recorder that samples them with the memory numbers and the frame-time
// percentiles every few seconds / frames, as a log line and a JSON line per sample. A leak shows as a slope over a
// long run, so the numbers are cheap enough to take every few seconds for hours.
namespace Zamin {

    // The OpenGL objects the engine made and has not deleted yet, by kind (each glGen* / glCreate* next to its
    // glDelete*). Thread-safe; vendor code (the ImGui backend's font texture) is not counted.
    enum class GPUObjectKind : uint8_t { Texture = 0, Buffer, VertexArray, Framebuffer, Program, Query, Sync, Count };
    constexpr size_t GPUObjectKindCount = (size_t)GPUObjectKind::Count;

    namespace GPUObjects {
        void Created(GPUObjectKind kind, uint32_t count = 1);
        void Deleted(GPUObjectKind kind, uint32_t count = 1);
        uint64_t Live(GPUObjectKind kind);
        uint64_t LiveTotal();
        // "textures", "buffers" ... (the soak report's keys)
        const char* GetName(GPUObjectKind kind);
    }

    // The process as the kernel sees it (Linux; Valid false elsewhere).
    struct ProcessResources
    {
        bool Valid = false;
        uint32_t FileDescriptors = 0; // the entries of /proc/self/fd (the directory's own descriptor not counted)
        uint32_t Threads = 0;         // "Threads:" of /proc/self/status
    };
    ProcessResources GetProcessResources();

    // One sample of a long session.
    struct SoakSample
    {
        double Seconds = 0;            // since the recorder started
        uint64_t Frame = 0;            // frames since then
        double ResidentMiB = 0, HeapMiB = 0, EngineMiB = 0;
        uint32_t FileDescriptors = 0, Threads = 0;
        uint64_t GPUObjects[GPUObjectKindCount] = {};
        uint64_t GPUObjectsTotal = 0;
        // The frame times since the previous sample (wall time between two Frame calls), ms.
        double FrameP50 = 0, FrameP95 = 0, FrameP99 = 0, FrameMax = 0;
        uint32_t FramesInWindow = 0;
        std::string Scene;
        uint64_t Entities = 0;
        std::vector<std::pair<std::string, double>> Extra; // the program's own numbers (undo steps, cycles ...)

        std::string ToJson() const;
        // "SOAK frame=.. scene=.. rss=.. entities=.. engine=.. heap=.. fds=.. threads=.. gl=.. p50=.. p95=.. p99=.. max=.."
        // (the first five fields as Tests/slice_bench.py has always read them).
        std::string ToLogLine() const;
    };

    // Samples a long session. Off unless configured:
    //   ZAMIN_SOAK_STATS=<frames>    a sample every that many frames
    //   ZAMIN_SOAK_SECONDS=<seconds> a sample every that many seconds of wall time (both: whichever comes first)
    //   ZAMIN_SOAK_FILE=<file>       every sample also appended there as one JSON line (the file is opened, written
    //                                and closed for each: the descriptor count is not changed by the recorder)
    class SoakRecorder
    {
    public:
        // From the environment (above); `application` names the samples ("player", "editor", "server" ...).
        void ConfigureFromEnvironment(std::string_view application);
        void Configure(std::string_view application, int everyFrames, double everySeconds, std::filesystem::path file);
        bool IsEnabled() const { return m_EveryFrames > 0 || m_EverySeconds > 0.0; }

        // One frame ended: true when a sample is due now (call Sample then).
        bool Frame();
        // Takes and writes a sample (log line, JSON line); returns it.
        SoakSample Sample(std::string_view scene, uint64_t entities, std::vector<std::pair<std::string, double>> extra = {});
        const std::string& GetApplication() const { return m_Application; }

        // The nearest-rank percentile (0..100) of the values (sorted in place); 0 for none.
        static double Percentile(std::vector<double>& values, double percent);

    private:
        std::string m_Application;
        int m_EveryFrames = 0;
        double m_EverySeconds = 0.0;
        std::filesystem::path m_File;
        double m_Start = -1.0, m_LastSample = 0.0, m_LastFrame = -1.0;
        uint64_t m_Frames = 0, m_FramesSinceSample = 0;
        std::vector<double> m_FrameTimes;
    };

}
