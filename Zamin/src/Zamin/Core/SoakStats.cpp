#include "Zamin/Core/SoakStats.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Core/MemoryStats.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>

#if defined(__linux__)
    #include <dirent.h>
#endif

namespace Zamin {

    namespace {
        std::array<std::atomic<int64_t>, GPUObjectKindCount> s_GPUObjects{};

        double Now()
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // JSON string contents: the names the programs give are plain, but a scene name can hold anything.
        std::string Escape(std::string_view text)
        {
            std::string out;
            out.reserve(text.size());
            for (char c : text)
            {
                if (c == '"' || c == '\\')
                {
                    out += '\\';
                    out += c;
                }
                else if ((unsigned char)c < 0x20)
                    out += std::format("\\u{:04x}", (unsigned)(unsigned char)c);
                else
                    out += c;
            }
            return out;
        }

        // A log line's value: no spaces (the parsers split on them).
        std::string Token(std::string_view text)
        {
            std::string out(text.empty() ? std::string_view("-") : text);
            std::replace(out.begin(), out.end(), ' ', '_');
            return out;
        }

        std::string Number(double value)
        {
            if (!std::isfinite(value))
                return "0";
            return std::format("{:.3f}", value);
        }
    }

    namespace GPUObjects {
        void Created(GPUObjectKind kind, uint32_t count)
        {
            if ((size_t)kind < GPUObjectKindCount)
                s_GPUObjects[(size_t)kind].fetch_add(count, std::memory_order_relaxed);
        }

        void Deleted(GPUObjectKind kind, uint32_t count)
        {
            if ((size_t)kind < GPUObjectKindCount)
                s_GPUObjects[(size_t)kind].fetch_sub(count, std::memory_order_relaxed);
        }

        uint64_t Live(GPUObjectKind kind)
        {
            if ((size_t)kind >= GPUObjectKindCount)
                return 0;
            const int64_t value = s_GPUObjects[(size_t)kind].load(std::memory_order_relaxed);
            return value > 0 ? (uint64_t)value : 0;
        }

        uint64_t LiveTotal()
        {
            uint64_t total = 0;
            for (size_t i = 0; i < GPUObjectKindCount; i++)
                total += Live((GPUObjectKind)i);
            return total;
        }

        const char* GetName(GPUObjectKind kind)
        {
            switch (kind)
            {
                case GPUObjectKind::Texture: return "textures";
                case GPUObjectKind::Buffer: return "buffers";
                case GPUObjectKind::VertexArray: return "vertex_arrays";
                case GPUObjectKind::Framebuffer: return "framebuffers";
                case GPUObjectKind::Program: return "programs";
                case GPUObjectKind::Query: return "queries";
                case GPUObjectKind::Sync: return "syncs";
                default: return "other";
            }
        }
    }

    ProcessResources GetProcessResources()
    {
        ProcessResources out;
#if defined(__linux__)
        if (DIR* dir = opendir("/proc/self/fd"))
        {
            uint32_t entries = 0;
            while (const dirent* entry = readdir(dir))
                if (entry->d_name[0] != '.')
                    entries++;
            closedir(dir);
            out.FileDescriptors = entries > 0 ? entries - 1 : 0; // opendir's own descriptor
            out.Valid = true;
        }
        if (FILE* status = std::fopen("/proc/self/status", "r"))
        {
            char line[256];
            while (std::fgets(line, sizeof(line), status))
                if (std::strncmp(line, "Threads:", 8) == 0)
                {
                    out.Threads = (uint32_t)std::strtoul(line + 8, nullptr, 10);
                    break;
                }
            std::fclose(status);
        }
#endif
        return out;
    }

    std::string SoakSample::ToJson() const
    {
        std::string gpu;
        for (size_t i = 0; i < GPUObjectKindCount; i++)
            gpu += std::format("{}\"{}\":{}", i ? "," : "", GPUObjects::GetName((GPUObjectKind)i), GPUObjects[i]);
        std::string extra;
        for (const auto& [key, value] : Extra)
            extra += std::format(",\"{}\":{}", Escape(key), Number(value));
        return std::format("{{\"t\":{},\"frame\":{},\"rss_mib\":{},\"heap_mib\":{},\"engine_mib\":{},\"fds\":{},\"threads\":{},\"gl\":{},"
                           "\"gl_kinds\":{{{}}},\"frame_ms\":{{\"p50\":{},\"p95\":{},\"p99\":{},\"max\":{},\"n\":{}}},\"scene\":\"{}\",\"entities\":{}{}}}",
                           Number(Seconds), Frame, Number(ResidentMiB), Number(HeapMiB), Number(EngineMiB), FileDescriptors, Threads,
                           GPUObjectsTotal, gpu, Number(FrameP50), Number(FrameP95), Number(FrameP99), Number(FrameMax), FramesInWindow,
                           Escape(Scene), Entities, extra);
    }

    std::string SoakSample::ToLogLine() const
    {
        std::string extra;
        for (const auto& [key, value] : Extra)
            extra += std::format(" {}={}", Token(key), Number(value));
        return std::format("SOAK frame={} scene={} rss={:.1f} entities={} engine={:.1f} heap={:.1f} fds={} threads={} gl={} p50={:.2f} p95={:.2f} "
                           "p99={:.2f} max={:.2f} t={:.1f}{}",
                           Frame, Token(Scene), ResidentMiB, Entities, EngineMiB, HeapMiB, FileDescriptors, Threads, GPUObjectsTotal, FrameP50,
                           FrameP95, FrameP99, FrameMax, Seconds, extra);
    }

    void SoakRecorder::ConfigureFromEnvironment(std::string_view application)
    {
        const char* frames = std::getenv("ZAMIN_SOAK_STATS");
        const char* seconds = std::getenv("ZAMIN_SOAK_SECONDS");
        const char* file = std::getenv("ZAMIN_SOAK_FILE");
        Configure(application, frames ? std::clamp(std::atoi(frames), 0, 1000000) : 0, seconds ? std::clamp(std::atof(seconds), 0.0, 86400.0) : 0.0,
                  file ? std::filesystem::path(file) : std::filesystem::path());
    }

    void SoakRecorder::Configure(std::string_view application, int everyFrames, double everySeconds, std::filesystem::path file)
    {
        m_Application = application;
        m_EveryFrames = std::max(everyFrames, 0);
        m_EverySeconds = std::max(everySeconds, 0.0);
        m_File = std::move(file);
        m_Start = -1.0;
        m_Frames = m_FramesSinceSample = 0;
        m_FrameTimes.clear();
        if (IsEnabled())
            m_FrameTimes.reserve(4096);
    }

    bool SoakRecorder::Frame()
    {
        if (!IsEnabled())
            return false;
        const double now = Now();
        if (m_Start < 0.0)
        {
            m_Start = m_LastSample = m_LastFrame = now;
            return false;
        }
        // (Bounded: a sample every few seconds empties it; a run that never samples keeps the latest frames.)
        if (m_FrameTimes.size() < 200000)
            m_FrameTimes.push_back((now - m_LastFrame) * 1000.0);
        m_LastFrame = now;
        m_Frames++;
        m_FramesSinceSample++;
        return (m_EveryFrames > 0 && m_Frames % (uint64_t)m_EveryFrames == 0) || (m_EverySeconds > 0.0 && now - m_LastSample >= m_EverySeconds);
    }

    double SoakRecorder::Percentile(std::vector<double>& values, double percent)
    {
        if (values.empty())
            return 0.0;
        std::sort(values.begin(), values.end());
        const double rank = std::ceil(std::clamp(percent, 0.0, 100.0) / 100.0 * double(values.size()));
        const size_t index = (size_t)std::clamp(rank, 1.0, double(values.size())) - 1;
        return values[index];
    }

    SoakSample SoakRecorder::Sample(std::string_view scene, uint64_t entities, std::vector<std::pair<std::string, double>> extra)
    {
        constexpr double MiB = 1024.0 * 1024.0;
        const double now = Now();
        SoakSample s;
        s.Seconds = m_Start < 0.0 ? 0.0 : now - m_Start;
        s.Frame = m_Frames;
        const MemoryStats::ProcessMemory process = MemoryStats::GetProcessMemory(0.0);
        s.ResidentMiB = double(process.Resident) / MiB;
        s.HeapMiB = double(MemoryStats::GetHeapInUse()) / MiB;
        s.EngineMiB = double(MemoryStats::GetTrackedTotal()) / MiB;
        const ProcessResources resources = GetProcessResources();
        s.FileDescriptors = resources.FileDescriptors;
        s.Threads = resources.Threads;
        for (size_t i = 0; i < GPUObjectKindCount; i++)
            s.GPUObjects[i] = GPUObjects::Live((GPUObjectKind)i);
        s.GPUObjectsTotal = GPUObjects::LiveTotal();
        s.FramesInWindow = (uint32_t)m_FrameTimes.size();
        s.FrameMax = m_FrameTimes.empty() ? 0.0 : *std::max_element(m_FrameTimes.begin(), m_FrameTimes.end());
        s.FrameP50 = Percentile(m_FrameTimes, 50.0);
        s.FrameP95 = Percentile(m_FrameTimes, 95.0);
        s.FrameP99 = Percentile(m_FrameTimes, 99.0);
        m_FrameTimes.clear();
        m_FramesSinceSample = 0;
        m_LastSample = now;
        s.Scene = scene;
        s.Entities = entities;
        s.Extra = std::move(extra);
        ZM_INFO("{}", s.ToLogLine());
        if (!m_File.empty())
        {
            std::string line = s.ToJson();
            line.insert(1, std::format("\"app\":\"{}\",", Escape(m_Application)));
            line += '\n';
            if (FILE* out = std::fopen(m_File.c_str(), "a"))
            {
                std::fwrite(line.data(), 1, line.size(), out);
                std::fclose(out);
            }
        }
        return s;
    }

}
