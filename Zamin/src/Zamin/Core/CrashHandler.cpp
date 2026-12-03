#include "Zamin/Core/CrashHandler.h"

#include "Zamin/Core/BuildInfo.h"
#include "Zamin/Core/CrashFolder.h"

#include "Zamin/Core/Log.h"
#include "Zamin/Core/Version.h"
#include "Zamin/Utils/FileSystem.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>
#include <exception>
#include <format>
#include <fstream>
#include <sstream>
#include <thread>
#include <typeinfo>

#if defined(__linux__)
    #include <csignal>
    #include <elf.h>
    #include <execinfo.h>
    #include <fcntl.h>
    #include <gnu/libc-version.h>
    #include <link.h>
    #include <sys/uio.h>
    #include <sys/utsname.h>
    #include <ucontext.h>
    #include <sys/stat.h>
    #include <sys/syscall.h>
    #include <sys/wait.h>
    #include <time.h>
    #include <unistd.h>
    #define ZM_CRASH_HANDLER_SUPPORTED 1
extern char** environ;
#else
    #define ZM_CRASH_HANDLER_SUPPORTED 0
#endif

namespace Zamin {

    namespace fs = std::filesystem;

    namespace {

        constexpr size_t PathSize = 1024;
        constexpr size_t HeaderSize = 4096;
        constexpr size_t ArgSize = 2048;
        constexpr int MaxDialogs = 4;
        constexpr int MaxArgs = 12;

        // An argument of a dialog command: text, then (Append) the report's path or the whole message.
        enum class ArgAppend : uint8_t { None = 0, Report, Message };
        struct DialogArg
        {
            char Text[ArgSize] = {};
            ArgAppend Append = ArgAppend::None;
        };
        struct DialogCommand
        {
            char Path[PathSize] = {};
            DialogArg Args[MaxArgs];
            int Count = 0;
        };

        // ---- prepared by Configure (read by the signal handler)
        CrashHandlerSettings s_Settings;
        char s_ReportDirectory[PathSize] = "/tmp";
        char s_FallbackDirectory[PathSize] = "/tmp";
        char s_Header[HeaderSize] = {};
        char s_Program[256] = "Zamin";
        char s_MessagePrefix[ArgSize] = {};
        char s_MessageSuffix[ArgSize] = {};
        DialogCommand s_Dialogs[MaxDialogs];
        int s_DialogCount = 0;
        bool s_ShowDialog = false;
        long s_UtcOffset = 0; // seconds east of UTC (local time in the report)

        // ---- the crash
        char s_LastReport[PathSize] = {};
        std::atomic<int> s_Reporting{ 0 };      // 1 while (or after) a report is written
        std::atomic<long> s_ReporterThread{ 0 };
        std::atomic<int> s_ReportDone{ 0 };
        // Why the program is about to abort (SetAbortReason: a failed assert), named in the report.
        char s_AbortReason[ArgSize] = {};
        std::atomic<int> s_AbortReasonSet{ 0 };
        // The crash folder (CrashFolder.h): a second copy of every report, named with the program ("crash-<time>-zamin-player.txt").
        char s_CrashFolder[PathSize] = {};
        char s_ProgramSlug[64] = "zamin";
        fs::path s_CrashFolderSetting;
        bool s_CrashFolderSet = false;
        // What the program is doing (SetContext): two buffers, the handler reads the one s_Context names.
        char s_ContextText[2][ArgSize] = {};
        std::atomic<int> s_Context{ -1 };

#if ZM_CRASH_HANDLER_SUPPORTED
        constexpr int s_Signals[] = { SIGSEGV, SIGABRT, SIGFPE, SIGILL, SIGBUS };
        struct sigaction s_OldActions[sizeof(s_Signals) / sizeof(s_Signals[0])];
        std::terminate_handler s_OldTerminate = nullptr;
        bool s_Installed = false;
        alignas(16) char s_AltStack[64 * 1024];

        // ---------------------------------------------------------- async-signal-safe text helpers
        size_t Length(const char* text)
        {
            size_t n = 0;
            while (text[n])
                n++;
            return n;
        }

        void Append(char* out, size_t capacity, const char* text)
        {
            size_t at = Length(out);
            for (size_t i = 0; text[i] && at + 1 < capacity; i++)
                out[at++] = text[i];
            out[at] = '\0';
        }

        void AppendNumber(char* out, size_t capacity, long long value, int width = 0)
        {
            char digits[24];
            int n = 0;
            const bool negative = value < 0;
            unsigned long long v = negative ? (unsigned long long)(-(value + 1)) + 1 : (unsigned long long)value;
            do
            {
                digits[n++] = (char)('0' + v % 10);
                v /= 10;
            } while (v && n < 22);
            while (n < width && n < 22)
                digits[n++] = '0';
            char text[26];
            int at = 0;
            if (negative)
                text[at++] = '-';
            while (n)
                text[at++] = digits[--n];
            text[at] = '\0';
            Append(out, capacity, text);
        }

        void AppendHex(char* out, size_t capacity, uintptr_t value)
        {
            char text[2 + sizeof(uintptr_t) * 2 + 1];
            text[0] = '0';
            text[1] = 'x';
            for (size_t i = 0; i < sizeof(uintptr_t) * 2; i++)
                text[2 + i] = "0123456789abcdef"[(value >> ((sizeof(uintptr_t) * 2 - 1 - i) * 4)) & 0xF];
            text[2 + sizeof(uintptr_t) * 2] = '\0';
            Append(out, capacity, text);
        }

        void Write(int fd, const char* text, size_t length)
        {
            while (length > 0)
            {
                const ssize_t written = ::write(fd, text, length);
                if (written <= 0)
                {
                    if (written < 0 && errno == EINTR)
                        continue;
                    return;
                }
                text += written;
                length -= (size_t)written;
            }
        }

        void Write(int fd, const char* text) { Write(fd, text, Length(text)); }

        // Local time as "2026-11-07 14:03:12" (file: "2026-11-07_14-03-12"): days since the epoch to a
        // civil date (H. Hinnant's algorithm) - localtime_r is not async-signal-safe.
        void AppendTime(char* out, size_t capacity, time_t time, bool forFile)
        {
            const long long local = (long long)time + s_UtcOffset;
            long long days = local / 86400, seconds = local % 86400;
            if (seconds < 0)
            {
                seconds += 86400;
                days--;
            }
            const long long z = days + 719468;
            const long long era = (z >= 0 ? z : z - 146096) / 146097;
            const long long doe = z - era * 146097;
            const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
            long long year = yoe + era * 400;
            const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
            const long long mp = (5 * doy + 2) / 153;
            const long long day = doy - (153 * mp + 2) / 5 + 1;
            const long long month = mp < 10 ? mp + 3 : mp - 9;
            if (month <= 2)
                year++;
            AppendNumber(out, capacity, year, 4);
            Append(out, capacity, "-");
            AppendNumber(out, capacity, month, 2);
            Append(out, capacity, "-");
            AppendNumber(out, capacity, day, 2);
            Append(out, capacity, forFile ? "_" : " ");
            AppendNumber(out, capacity, seconds / 3600, 2);
            Append(out, capacity, forFile ? "-" : ":");
            AppendNumber(out, capacity, seconds / 60 % 60, 2);
            Append(out, capacity, forFile ? "-" : ":");
            AppendNumber(out, capacity, seconds % 60, 2);
        }

        long CurrentThreadId() { return (long)::syscall(SYS_gettid); }

        // fork() without the atfork handlers (glibc's take malloc's locks: a crash inside malloc would
        // hang there). The child only calls setsid / execve / waitpid / _exit.
        pid_t RawFork() { return (pid_t)::syscall(SYS_clone, SIGCHLD, 0, 0, 0, 0); }

        void EmitLogLine(const char* line, size_t length, void* user)
        {
            const int fd = *(const int*)user;
            Write(fd, line, length);
            Write(fd, "\n");
        }

        // The executable mappings of the process (the modules the backtrace's addresses are in).
        void WriteModules(int fd)
        {
            const int maps = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
            if (maps < 0)
                return;
            char buffer[4096];
            char line[512];
            size_t lineLength = 0, total = 0;
            ssize_t got = 0;
            while ((got = ::read(maps, buffer, sizeof(buffer))) > 0 && total < 16 * 1024)
                for (ssize_t i = 0; i < got; i++)
                {
                    const char c = buffer[i];
                    if (c != '\n')
                    {
                        if (lineLength + 1 < sizeof(line))
                            line[lineLength++] = c;
                        continue;
                    }
                    line[lineLength] = '\0';
                    // "start-end r-xp offset dev inode path": the code of a file.
                    bool code = false, file = false;
                    for (size_t k = 0; k + 4 < lineLength; k++)
                        if (line[k] == ' ' && line[k + 1] == 'r' && line[k + 3] == 'x' && line[k + 4] == 'p')
                        {
                            code = true;
                            break;
                        }
                    for (size_t k = 0; k < lineLength; k++)
                        if (line[k] == '/')
                        {
                            file = true;
                            break;
                        }
                    if (code && file)
                    {
                        Write(fd, line, lineLength);
                        Write(fd, "\n");
                        total += lineLength + 1;
                    }
                    lineLength = 0;
                }
            ::close(maps);
        }

        // "<directory>/crash-<time>[-<slug>][_<attempt>].txt"
        void MakeReportPath(char* out, const char* directory, time_t now, const char* slug, int attempt)
        {
            out[0] = '\0';
            Append(out, PathSize, directory);
            Append(out, PathSize, "/crash-");
            AppendTime(out, PathSize, now, true);
            if (slug)
            {
                Append(out, PathSize, "-");
                Append(out, PathSize, slug);
            }
            if (attempt > 1)
            {
                Append(out, PathSize, "_");
                AppendNumber(out, PathSize, attempt);
            }
            Append(out, PathSize, ".txt");
        }

        // Opens a new report file in `directory` (made when it is not there); -1 when it cannot.
        int OpenReport(const char* directory, time_t now)
        {
            ::mkdir(directory, 0755);
            for (int attempt = 1; attempt < 20; attempt++)
            {
                MakeReportPath(s_LastReport, directory, now, nullptr, attempt);
                const int fd = ::open(s_LastReport, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
                if (fd >= 0)
                    return fd;
                if (errno != EEXIST)
                    break;
            }
            s_LastReport[0] = '\0';
            return -1;
        }

        // The dialog: a detached grandchild tries the commands in order (the crashed program exits
        // meanwhile; its frozen window does not cover the dialog).
        void StartDialog(const char* report)
        {
            if (!s_ShowDialog || s_DialogCount == 0)
                return;
            const pid_t child = RawFork();
            if (child < 0)
                return;
            if (child > 0)
            {
                int status = 0;
                while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
                return;
            }
            // ---- the child: a session of its own, then the grandchild does the work.
            ::setsid();
            const pid_t grandchild = RawFork();
            if (grandchild != 0)
                ::_exit(0);
            static char message[ArgSize * 2];
            message[0] = '\0';
            Append(message, sizeof(message), s_MessagePrefix);
            Append(message, sizeof(message), report);
            Append(message, sizeof(message), s_MessageSuffix);
            static char args[MaxArgs][ArgSize * 2];
            char* argv[MaxArgs + 1];
            for (int d = 0; d < s_DialogCount; d++)
            {
                const DialogCommand& command = s_Dialogs[d];
                for (int a = 0; a < command.Count; a++)
                {
                    args[a][0] = '\0';
                    Append(args[a], sizeof(args[a]), command.Args[a].Text);
                    if (command.Args[a].Append == ArgAppend::Report)
                        Append(args[a], sizeof(args[a]), report);
                    else if (command.Args[a].Append == ArgAppend::Message)
                        Append(args[a], sizeof(args[a]), message);
                    argv[a] = args[a];
                }
                argv[command.Count] = nullptr;
                const pid_t tool = RawFork();
                if (tool < 0)
                    continue;
                if (tool == 0)
                {
                    ::execve(command.Path, argv, environ);
                    ::_exit(127);
                }
                int status = 0;
                while (::waitpid(tool, &status, 0) < 0 && errno == EINTR) {}
                // Shown (0, or 1: zenity's "closed"); anything else (no display, not started): the next one.
                if (WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 1))
                    ::_exit(0);
            }
            ::_exit(1);
        }

        void WriteReportImpl(int fd, int signal, int code, const void* address, const char* exception, const void* context);

        // The crash folder's copy: a hard link to the report when both are on one file system (link is
        // async-signal-safe), else the report written once more.
        char s_CrashCopy[PathSize] = {};
        void CopyToCrashFolder(time_t now, int signal, int code, const void* address, const char* exception, const void* context)
        {
            s_CrashCopy[0] = '\0';
            if (!s_CrashFolder[0])
                return;
            ::mkdir(s_CrashFolder, 0755);
            for (int attempt = 1; attempt < 20; attempt++)
            {
                MakeReportPath(s_CrashCopy, s_CrashFolder, now, s_ProgramSlug, attempt);
                if (s_LastReport[0] && ::link(s_LastReport, s_CrashCopy) == 0)
                    return;
                if (errno == EEXIST)
                    continue;
                const int fd = ::open(s_CrashCopy, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
                if (fd >= 0)
                {
                    WriteReportImpl(fd, signal, code, address, exception, context);
                    ::fsync(fd);
                    ::close(fd);
                    return;
                }
                if (errno != EEXIST)
                    break;
            }
            s_CrashCopy[0] = '\0';
        }

        // Everything after the cause is known: the report, the notes in the terminal and the log, the dialog.
        void HandleCrash(int signal, int code, const void* address, const char* exception, const void* context)
        {
            const time_t now = ::time(nullptr);
            int fd = OpenReport(s_ReportDirectory, now);
            if (fd < 0)
                fd = OpenReport(s_FallbackDirectory, now);
            if (fd >= 0)
            {
                WriteReportImpl(fd, signal, code, address, exception, context);
                ::fsync(fd);
                ::close(fd);
            }
            CopyToCrashFolder(now, signal, code, address, exception, context);
            // The terminal and the log file.
            static char note[PathSize * 2];
            note[0] = '\0';
            Append(note, sizeof(note), "[");
            {
                char stamp[32] = {};
                AppendTime(stamp, sizeof(stamp), now, false);
                Append(note, sizeof(note), stamp + 11); // the time of day
            }
            Append(note, sizeof(note), "] CRASH ZAMIN: ");
            Append(note, sizeof(note), s_Program);
            Append(note, sizeof(note), " stopped unexpectedly: ");
            if (exception)
            {
                Append(note, sizeof(note), "unhandled exception - ");
                Append(note, sizeof(note), exception);
            }
            else if (signal == SIGABRT && s_AbortReasonSet.load() == 1)
            {
                Append(note, sizeof(note), "assert failed - ");
                Append(note, sizeof(note), s_AbortReason);
            }
            else
            {
                Append(note, sizeof(note), CrashHandler::GetSignalName(signal));
                Append(note, sizeof(note), " - ");
                Append(note, sizeof(note), CrashHandler::DescribeSignal(signal));
            }
            Append(note, sizeof(note), s_LastReport[0] ? ". Report: " : ". The report could not be written.");
            Append(note, sizeof(note), s_LastReport);
            Append(note, sizeof(note), "\n");
            Write(STDERR_FILENO, "\n");
            Write(STDERR_FILENO, note);
            int logs[2] = { -1, -1 };
            Log::GetFileDescriptorsUnsafe(&logs[0], &logs[1]);
            for (int log : logs)
                if (log >= 0)
                    Write(log, note);
            if (s_LastReport[0])
                StartDialog(s_LastReport);
            s_ReportDone = 1;
        }

        // A second crash: another thread waits for the first report (up to 10 s); the reporting thread
        // itself (a crash inside the handler) ends at once.
        bool WaitForOtherReport()
        {
            if (s_ReporterThread.load() == CurrentThreadId())
                return false;
            for (int i = 0; i < 1000 && !s_ReportDone.load(); i++)
            {
                timespec pause{ 0, 10 * 1000 * 1000 };
                ::nanosleep(&pause, nullptr);
            }
            return true;
        }

        void RaiseDefault(int signal)
        {
            struct sigaction action{};
            action.sa_handler = SIG_DFL;
            sigemptyset(&action.sa_mask);
            ::sigaction(signal, &action, nullptr);
            // Pending until this handler returns (the signal is blocked in it), then the default action;
            // a hardware fault happens again when the instruction runs again.
            ::raise(signal);
        }

        void OnSignal(int signal, siginfo_t* info, void* context)
        {
            const int savedErrno = errno;
            if (s_Reporting.exchange(1) != 0)
            {
                WaitForOtherReport();
                RaiseDefault(signal);
                errno = savedErrno;
                return;
            }
            s_ReporterThread = CurrentThreadId();
            HandleCrash(signal, info ? info->si_code : 0, info ? info->si_addr : nullptr, nullptr, context);
            RaiseDefault(signal);
            errno = savedErrno;
        }

        // An uncaught C++ exception (or std::terminate): what it was, then abort() - without a second report.
        [[noreturn]] void OnTerminate()
        {
            if (s_Reporting.exchange(1) == 0)
            {
                s_ReporterThread = CurrentThreadId();
                std::string what = "std::terminate (no exception)";
                if (std::exception_ptr current = std::current_exception())
                {
                    std::string type = "unknown type";
                    if (const std::type_info* info = abi::__cxa_current_exception_type())
                    {
                        int status = 0;
                        char* demangled = abi::__cxa_demangle(info->name(), nullptr, nullptr, &status);
                        type = status == 0 && demangled ? demangled : info->name();
                        std::free(demangled);
                    }
                    try
                    {
                        std::rethrow_exception(current);
                    }
                    catch (const std::exception& e)
                    {
                        what = type + ": " + e.what();
                    }
                    catch (...)
                    {
                        what = type;
                    }
                }
                HandleCrash(SIGABRT, 0, nullptr, what.c_str(), nullptr);
            }
            struct sigaction action{};
            action.sa_handler = SIG_DFL;
            sigemptyset(&action.sa_mask);
            ::sigaction(SIGABRT, &action, nullptr);
            std::abort();
        }

        // A program in PATH ("" when not found).
        std::string FindInPath(std::string_view name)
        {
            const char* path = std::getenv("PATH");
            if (!path)
                return {};
            std::string_view rest = path;
            while (!rest.empty())
            {
                const size_t colon = rest.find(':');
                const std::string_view dir = rest.substr(0, colon);
                rest = colon == std::string_view::npos ? std::string_view() : rest.substr(colon + 1);
                if (dir.empty())
                    continue;
                const fs::path candidate = fs::path(std::string(dir)) / std::string(name);
                if (::access(candidate.c_str(), X_OK) == 0)
                    return candidate.string();
            }
            return {};
        }
#endif

        void CopyText(char* out, size_t capacity, std::string_view text)
        {
            const size_t n = std::min(text.size(), capacity - 1);
            std::memcpy(out, text.data(), n);
            out[n] = '\0';
        }

    }

    namespace {
#if ZM_CRASH_HANDLER_SUPPORTED
        struct BuildIds
        {
            std::string Engine, Program;
        };

        std::string NoteBuildId(const dl_phdr_info* info)
        {
            for (int i = 0; i < info->dlpi_phnum; i++)
            {
                const ElfW(Phdr)& ph = info->dlpi_phdr[i];
                if (ph.p_type != PT_NOTE)
                    continue;
                const char* at = reinterpret_cast<const char*>(info->dlpi_addr + ph.p_vaddr);
                const char* end = at + ph.p_memsz;
                while (at + sizeof(ElfW(Nhdr)) <= end)
                {
                    const auto* note = reinterpret_cast<const ElfW(Nhdr)*>(at);
                    const char* name = at + sizeof(ElfW(Nhdr));
                    const char* desc = name + ((note->n_namesz + 3) & ~3u);
                    if (desc + note->n_descsz > end)
                        break;
                    if (note->n_type == NT_GNU_BUILD_ID && note->n_namesz == 4 && std::memcmp(name, "GNU", 4) == 0)
                    {
                        std::string hex;
                        for (unsigned k = 0; k < note->n_descsz; k++)
                            hex += std::format("{:02x}", (unsigned char)desc[k]);
                        return hex;
                    }
                    at = desc + ((note->n_descsz + 3) & ~3u);
                }
            }
            return {};
        }

        const BuildIds& GetBuildIds()
        {
            static const BuildIds ids = [] {
                BuildIds found;
                ::dl_iterate_phdr(
                    [](dl_phdr_info* info, size_t, void* data) {
                        BuildIds& out = *static_cast<BuildIds*>(data);
                        const std::string_view name = info->dlpi_name ? info->dlpi_name : "";
                        if (name.empty() && out.Program.empty())
                            out.Program = NoteBuildId(info);
                        else if ((name == "libZamin.so" || name.ends_with("/libZamin.so")) && out.Engine.empty())
                            out.Engine = NoteBuildId(info);
                        return 0;
                    },
                    &found);
                return found;
            }();
            return ids;
        }
#endif

        std::string ReadFirstMatch(const char* file, std::string_view key)
        {
            std::ifstream in(file);
            for (std::string line; std::getline(in, line);)
                if (line.starts_with(key))
                {
                    std::string value = line.substr(key.size());
                    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == ':' || value.front() == '=' || value.front() == '"'))
                        value.erase(value.begin());
                    while (!value.empty() && (value.back() == '"' || value.back() == ' '))
                        value.pop_back();
                    return value;
                }
            return {};
        }

        // "Ubuntu 24.04.1 LTS, Linux 6.8.0 x86_64, glibc 2.39, 8 CPU threads (AMD Ryzen ...), 15.5 GiB RAM" - read once
        // when the handler is configured (the handler itself cannot read files this way).
        std::string DescribeSystem()
        {
            std::string text = ReadFirstMatch("/etc/os-release", "PRETTY_NAME");
            if (text.empty())
                text = "Linux";
#if ZM_CRASH_HANDLER_SUPPORTED
            utsname uts{};
            if (::uname(&uts) == 0)
                text += std::format(", {} {} {}", uts.sysname, uts.release, uts.machine);
            text += std::format(", glibc {}", gnu_get_libc_version());
            const long pages = ::sysconf(_SC_PHYS_PAGES), pageSize = ::sysconf(_SC_PAGESIZE);
            const std::string cpu = ReadFirstMatch("/proc/cpuinfo", "model name");
            text += std::format(", {} CPU threads{}", std::thread::hardware_concurrency(), cpu.empty() ? std::string() : " (" + cpu + ")");
            if (pages > 0 && pageSize > 0)
                text += std::format(", {:.1f} GiB RAM", double(pages) * double(pageSize) / (1024.0 * 1024.0 * 1024.0));
#endif
            return text;
        }
    }

    void CrashFolder::SetDirectory(const fs::path& directory)
    {
        s_CrashFolderSetting = directory;
        s_CrashFolderSet = true;
    }

    fs::path CrashFolder::GetDirectory() { return s_CrashFolderSet ? s_CrashFolderSetting : GetDefault(); }

    std::string CrashFolder::GetEngineBuildId()
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        return GetBuildIds().Engine;
#else
        return {};
#endif
    }

    std::string CrashFolder::GetProgramBuildId()
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        return GetBuildIds().Program;
#else
        return {};
#endif
    }

    // ------------------------------------------------------------------ setup
    void CrashHandler::Configure(const CrashHandlerSettings& settings)
    {
        s_Settings = settings;
        std::error_code ec;
        CopyText(s_FallbackDirectory, PathSize, FileSystem::GetTempDirectory().string());
        CopyText(s_ReportDirectory, PathSize, settings.ReportDirectory.empty() ? std::string(s_FallbackDirectory) : settings.ReportDirectory.string());
        if (!settings.ReportDirectory.empty())
            fs::create_directories(settings.ReportDirectory, ec);
        const std::string product = settings.Product.empty() ? settings.Application : settings.Product;
        CopyText(s_Program, sizeof(s_Program), product.empty() ? std::string("Zamin") : product);

        std::string header = "=== Zamin crash report ===\n";
        header += std::format("Program: {}\n", settings.Application);
        if (!settings.Product.empty())
            header += std::format("Game: {}{}\n", settings.Product, settings.Version.empty() ? "" : " " + settings.Version);
        header += std::format("Engine: {}\n", BuildInfo::Get().Describe());
        // (Report format 2, 2026-12-03: build ids, the system, registers and stack memory, the crash folder copy.)
        header += "Report format: 2\n";
        if (const std::string id = CrashFolder::GetEngineBuildId(); !id.empty())
            header += std::format("Build ID: {}\n", id);
        if (const std::string id = CrashFolder::GetProgramBuildId(); !id.empty())
            header += std::format("Program build ID: {}\n", id);
        header += std::format("System: {}\n", DescribeSystem());
        if (!settings.LogFile.empty())
            header += std::format("Log file: {}\n", settings.LogFile.string());
        CopyText(s_Header, HeaderSize, header);

        // The crash folder (made now: the handler only makes its last level).
        const fs::path crashFolder = CrashFolder::GetDirectory();
        if (!crashFolder.empty())
            fs::create_directories(crashFolder, ec);
        CopyText(s_CrashFolder, PathSize, crashFolder.empty() || fs::path(s_ReportDirectory) == crashFolder ? std::string() : crashFolder.string());
        std::string slug;
        for (const char c : settings.Application.empty() ? std::string("zamin") : settings.Application)
            if (std::isalnum((unsigned char)c))
                slug += (char)std::tolower((unsigned char)c);
            else if (!slug.empty() && slug.back() != '-')
                slug += '-';
        while (!slug.empty() && slug.back() == '-')
            slug.pop_back();
        CopyText(s_ProgramSlug, sizeof(s_ProgramSlug), slug.empty() ? std::string("zamin") : slug);

        CopyText(s_MessagePrefix, ArgSize, std::format("{} stopped unexpectedly.\n\nA report about the error was saved:\n", s_Program));
        CopyText(s_MessageSuffix, ArgSize, "\n\nPlease send this file to the game's author.");

        s_ShowDialog = settings.ShowDialog;
        s_DialogCount = 0;
#if ZM_CRASH_HANDLER_SUPPORTED
        auto add = [](const std::string& path, std::initializer_list<std::pair<std::string, ArgAppend>> args) -> DialogCommand* {
            if (path.empty() || s_DialogCount >= MaxDialogs)
                return nullptr;
            DialogCommand& command = s_Dialogs[s_DialogCount++];
            command = DialogCommand();
            CopyText(command.Path, PathSize, path);
            for (const auto& [text, append] : args)
            {
                if (command.Count >= MaxArgs)
                    break;
                CopyText(command.Args[command.Count].Text, ArgSize, text);
                command.Args[command.Count++].Append = append;
            }
            return &command;
        };
        const std::string title = std::format("{} - error", s_Program);
        add(FindInPath("zenity"), { { "zenity", ArgAppend::None }, { "--error", ArgAppend::None }, { "--title=" + title, ArgAppend::None },
                                    { "--width=560", ArgAppend::None }, { "--text=", ArgAppend::Message } });
        add(FindInPath("kdialog"), { { "kdialog", ArgAppend::None }, { "--title", ArgAppend::None }, { title, ArgAppend::None },
                                     { "--error", ArgAppend::None }, { "", ArgAppend::Message } });
        if (!settings.DialogProgram.empty())
            if (DialogCommand* command = add(settings.DialogProgram.string(), { { settings.DialogProgram.filename().string(), ArgAppend::None } }))
            {
                for (const std::string& arg : settings.DialogArguments)
                    if (command->Count < MaxArgs - 1)
                    {
                        CopyText(command->Args[command->Count].Text, ArgSize, arg);
                        command->Args[command->Count++].Append = ArgAppend::None;
                    }
                command->Args[command->Count].Text[0] = '\0';
                command->Args[command->Count++].Append = ArgAppend::Report;
            }
        add(FindInPath("xmessage"), { { "xmessage", ArgAppend::None }, { "-center", ArgAppend::None }, { "-buttons", ArgAppend::None },
                                      { "OK:0", ArgAppend::None }, { "", ArgAppend::Message } });

        // Local time in the report (the handler cannot call localtime_r).
        const time_t now = ::time(nullptr);
        std::tm tm{};
        localtime_r(&now, &tm);
        s_UtcOffset = tm.tm_gmtoff;
        // backtrace() loads libgcc on its first call (it allocates): not in the handler.
        void* frames[4];
        ::backtrace(frames, 4);
#endif
        s_LastReport[0] = '\0';
    }

    const CrashHandlerSettings& CrashHandler::GetSettings() { return s_Settings; }

    bool CrashHandler::Install(const CrashHandlerSettings& settings)
    {
        Configure(settings);
#if ZM_CRASH_HANDLER_SUPPORTED
        if (s_Installed)
            return true;
        // A stack of its own: a stack overflow can be reported too (the main thread's).
        stack_t stack{};
        stack.ss_sp = s_AltStack;
        stack.ss_size = sizeof(s_AltStack);
        stack.ss_flags = 0;
        ::sigaltstack(&stack, nullptr);
        for (size_t i = 0; i < std::size(s_Signals); i++)
        {
            struct sigaction action{};
            action.sa_sigaction = OnSignal;
            sigemptyset(&action.sa_mask);
            action.sa_flags = SA_SIGINFO | SA_ONSTACK;
            ::sigaction(s_Signals[i], &action, &s_OldActions[i]);
        }
        s_OldTerminate = std::set_terminate(OnTerminate);
        s_Reporting = 0;
        s_ReportDone = 0;
        s_Installed = true;
        return true;
#else
        return false;
#endif
    }

    void CrashHandler::Uninstall()
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        if (!s_Installed)
            return;
        for (size_t i = 0; i < std::size(s_Signals); i++)
            ::sigaction(s_Signals[i], &s_OldActions[i], nullptr);
        std::set_terminate(s_OldTerminate);
        s_Installed = false;
#endif
    }

    bool CrashHandler::IsInstalled()
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        return s_Installed;
#else
        return false;
#endif
    }

    void CrashHandler::SetAbortReason(std::string_view reason)
    {
        // The first reason stays (another thread failing at the same moment does not overwrite it).
        int expected = 0;
        if (reason.empty() || !s_AbortReasonSet.compare_exchange_strong(expected, 2))
            return;
        const size_t length = std::min(reason.size(), sizeof(s_AbortReason) - 1);
        std::memcpy(s_AbortReason, reason.data(), length);
        s_AbortReason[length] = '\0';
        // (One line in the report.)
        for (size_t i = 0; i < length; i++)
            if (s_AbortReason[i] == '\n' || s_AbortReason[i] == '\r')
                s_AbortReason[i] = ' ';
        s_AbortReasonSet.store(1);
    }

    void CrashHandler::SetContext(std::string_view context)
    {
        if (context.empty())
        {
            s_Context.store(-1);
            return;
        }
        // The buffer the handler is not reading: the other one (a crash while this runs reads the old text).
        const int next = s_Context.load() == 0 ? 1 : 0;
        char* out = s_ContextText[next];
        const size_t length = std::min(context.size(), sizeof(s_ContextText[next]) - 1);
        std::memcpy(out, context.data(), length);
        out[length] = '\0';
        for (size_t i = 0; i < length; i++)
            if (out[i] == '\n' || out[i] == '\r')
                out[i] = ' ';
        s_Context.store(next);
    }

    std::string CrashHandler::GetContext()
    {
        const int at = s_Context.load();
        return at < 0 ? std::string() : std::string(s_ContextText[at]);
    }

    std::string CrashHandler::GetAbortReason()
    {
        return s_AbortReasonSet.load() == 1 ? std::string(s_AbortReason) : std::string();
    }

    void CrashHandler::ClearAbortReason()
    {
        s_AbortReason[0] = '\0';
        s_AbortReasonSet.store(0);
    }

    fs::path CrashHandler::GetLastReportPath() { return s_LastReport[0] ? fs::path(s_LastReport) : fs::path(); }

    // ------------------------------------------------------------------ the report
    void CrashHandler::WriteReport(int fd, int signal, int code, const void* address, const char* exception)
    {
        WriteReportImpl(fd, signal, code, address, exception, nullptr);
    }

    namespace {
#if ZM_CRASH_HANDLER_SUPPORTED
        // A minidump's worth of the faulting thread, as text: the x86-64 registers from the signal's context, the stack
        // memory at rsp and the code bytes at rip - read with process_vm_readv (a bad address is an error, not a
        // second fault). Async-signal-safe.
        void WriteMachineState(int fd, const void* context)
        {
    #if defined(__x86_64__)
            if (!context)
                return;
            const greg_t* g = static_cast<const ucontext_t*>(context)->uc_mcontext.gregs;
            static const struct { const char* Name; int Index; } registers[] = {
                { "rip", REG_RIP }, { "rsp", REG_RSP }, { "rbp", REG_RBP }, { "efl", REG_EFL }, { "rax", REG_RAX }, { "rbx", REG_RBX },
                { "rcx", REG_RCX }, { "rdx", REG_RDX }, { "rsi", REG_RSI }, { "rdi", REG_RDI }, { "r8 ", REG_R8 },  { "r9 ", REG_R9 },
                { "r10", REG_R10 }, { "r11", REG_R11 }, { "r12", REG_R12 }, { "r13", REG_R13 }, { "r14", REG_R14 }, { "r15", REG_R15 },
            };
            static char line[256];
            Write(fd, "\n--- Registers (x86-64) ---\n");
            for (size_t i = 0; i < std::size(registers); i++)
            {
                if (i % 4 == 0)
                    line[0] = '\0';
                Append(line, sizeof(line), registers[i].Name);
                Append(line, sizeof(line), " ");
                AppendHex(line, sizeof(line), (uintptr_t)g[registers[i].Index]);
                Append(line, sizeof(line), (i % 4 == 3 || i + 1 == std::size(registers)) ? "\n" : "  ");
                if (i % 4 == 3 || i + 1 == std::size(registers))
                    Write(fd, line);
            }
            auto dump = [&](const char* title, uintptr_t start, size_t bytes) {
                static unsigned char memory[512];
                bytes = std::min(bytes, sizeof(memory));
                iovec local{ memory, bytes };
                iovec remote{ reinterpret_cast<void*>(start), bytes };
                const ssize_t got = ::syscall(SYS_process_vm_readv, ::getpid(), &local, 1, &remote, 1, 0);
                Write(fd, title);
                if (got <= 0)
                {
                    Write(fd, "(not readable)\n");
                    return;
                }
                for (ssize_t row = 0; row < got; row += 16)
                {
                    line[0] = '\0';
                    AppendHex(line, sizeof(line), start + (uintptr_t)row);
                    Append(line, sizeof(line), ":");
                    for (ssize_t k = row; k < row + 16 && k < got; k++)
                    {
                        const char digits[4] = { ' ', "0123456789abcdef"[memory[k] >> 4], "0123456789abcdef"[memory[k] & 15], '\0' };
                        Append(line, sizeof(line), digits);
                    }
                    Append(line, sizeof(line), "\n");
                    Write(fd, line);
                }
            };
            dump("\n--- Stack memory (256 bytes at rsp) ---\n", (uintptr_t)g[REG_RSP], 256);
            dump("\n--- Code at rip (32 bytes) ---\n", (uintptr_t)g[REG_RIP], 32);
    #else
            (void)fd;
            (void)context;
    #endif
        }
#endif

    void WriteReportImpl(int fd, int signal, int code, const void* address, const char* exception, const void* context)
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        static char line[PathSize * 2];
        Write(fd, s_Header);
        line[0] = '\0';
        Append(line, sizeof(line), "Time: ");
        AppendTime(line, sizeof(line), ::time(nullptr), false);
        Append(line, sizeof(line), "\n");
        Write(fd, line);

        line[0] = '\0';
        Append(line, sizeof(line), "Reason: ");
        if (exception)
        {
            Append(line, sizeof(line), "unhandled C++ exception - ");
            Write(fd, line);
            Write(fd, exception);
            Write(fd, "\n");
        }
        else if (signal == SIGABRT && s_AbortReasonSet.load() == 1)
        {
            // abort() after a failed ZM_ASSERT: what failed (the expression, the message, file:line).
            Append(line, sizeof(line), "assert failed - ");
            Write(fd, line);
            Write(fd, s_AbortReason);
            Write(fd, "\n");
        }
        else
        {
            Append(line, sizeof(line), CrashHandler::GetSignalName(signal));
            Append(line, sizeof(line), " - ");
            Append(line, sizeof(line), CrashHandler::DescribeSignal(signal));
            Append(line, sizeof(line), "\n");
            Write(fd, line);
        }
        if (const int context = s_Context.load(); context >= 0)
        {
            Write(fd, "Context: ");
            Write(fd, s_ContextText[context]);
            Write(fd, "\n");
        }
        line[0] = '\0';
        Append(line, sizeof(line), "Signal: ");
        AppendNumber(line, sizeof(line), signal);
        Append(line, sizeof(line), ", code ");
        AppendNumber(line, sizeof(line), code);
        Append(line, sizeof(line), ", address ");
        AppendHex(line, sizeof(line), (uintptr_t)address);
        Append(line, sizeof(line), "\nPID: ");
        AppendNumber(line, sizeof(line), (long long)::getpid());
        Append(line, sizeof(line), ", thread: ");
        AppendNumber(line, sizeof(line), CurrentThreadId());
        Append(line, sizeof(line), "\n");
        Write(fd, line);

        Write(fd, "\n--- Backtrace (the first lines are the crash handler itself) ---\n");
        void* frames[64];
        const int count = ::backtrace(frames, 64);
        ::backtrace_symbols_fd(frames, count, fd);

        WriteMachineState(fd, context);

        Write(fd, "\n--- Last log lines ---\n");
        Log::ForEachRecentLineUnsafe(EmitLogLine, &fd);

        Write(fd, "\n--- Loaded modules (/proc/self/maps) ---\n");
        WriteModules(fd);
        Write(fd, "=== End of report ===\n");
#else
        (void)fd; (void)signal; (void)code; (void)address; (void)exception; (void)context;
#endif
    }
    }

    const char* CrashHandler::GetSignalName(int signal)
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        switch (signal)
        {
            case SIGSEGV: return "SIGSEGV";
            case SIGABRT: return "SIGABRT";
            case SIGFPE:  return "SIGFPE";
            case SIGILL:  return "SIGILL";
            case SIGBUS:  return "SIGBUS";
            default:      break;
        }
#endif
        (void)signal;
        return "signal";
    }

    const char* CrashHandler::DescribeSignal(int signal)
    {
#if ZM_CRASH_HANDLER_SUPPORTED
        switch (signal)
        {
            case SIGSEGV: return "invalid memory access (segmentation fault)";
            case SIGABRT: return "the program was aborted (abort: an assert or an internal error)";
            case SIGFPE:  return "arithmetic error (division by zero)";
            case SIGILL:  return "illegal processor instruction";
            case SIGBUS:  return "memory bus error (bus error)";
            default:      break;
        }
#endif
        (void)signal;
        return "unexpected signal";
    }

    std::string CrashHandler::MakeReportFileName(std::time_t time)
    {
        std::tm tm{};
        localtime_r(&time, &tm);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", &tm);
        return std::format("crash-{}.txt", stamp);
    }

    // ------------------------------------------------------------------ reading it back
    std::string CrashHandler::DemangleBacktraceLine(std::string_view line)
    {
        // "<module>(<symbol>+0x1a) [0x...]"
        const size_t open = line.find('(');
        if (open == std::string_view::npos)
            return std::string(line);
        const size_t end = line.find_first_of("+)", open + 1);
        if (end == std::string_view::npos || end == open + 1)
            return std::string(line);
        const std::string symbol(line.substr(open + 1, end - open - 1));
        if (!symbol.starts_with("_Z"))
            return std::string(line);
        int status = 0;
        char* demangled = abi::__cxa_demangle(symbol.c_str(), nullptr, nullptr, &status);
        if (status != 0 || !demangled)
        {
            std::free(demangled);
            return std::string(line);
        }
        std::string out = std::string(line.substr(0, open + 1)) + demangled + std::string(line.substr(end));
        std::free(demangled);
        return out;
    }

    size_t CrashHandler::DemangleReport(const fs::path& report)
    {
        std::string text = FileSystem::ReadTextFile(report);
        if (text.empty())
            return 0;
        std::istringstream in(text);
        std::string out, line;
        size_t changed = 0;
        bool inBacktrace = false;
        while (std::getline(in, line))
        {
            if (line.starts_with("--- "))
                inBacktrace = line.starts_with("--- Backtrace");
            else if (inBacktrace)
            {
                std::string readable = DemangleBacktraceLine(line);
                if (readable != line)
                {
                    changed++;
                    line = std::move(readable);
                }
            }
            out += line;
            out += '\n';
        }
        if (changed > 0)
            FileSystem::WriteTextFile(report, out);
        return changed;
    }

    bool CrashHandler::ReadReport(const fs::path& report, CrashReportSummary& out)
    {
        const std::string text = FileSystem::ReadTextFile(report);
        if (text.find("=== Zamin crash report ===") == std::string::npos)
            return false;
        out = CrashReportSummary();
        std::istringstream in(text);
        std::string line;
        enum class Section { Header, Backtrace, Log, Other } section = Section::Header;
        auto value = [&](std::string_view key, std::string& into) {
            if (line.starts_with(key))
            {
                into = line.substr(key.size());
                return true;
            }
            return false;
        };
        while (std::getline(in, line))
        {
            if (line.starts_with("=== "))
                continue;
            if (line.starts_with("--- "))
            {
                section = line.starts_with("--- Backtrace") ? Section::Backtrace : line.starts_with("--- Last log") ? Section::Log : Section::Other;
                continue;
            }
            if (line.empty())
                continue;
            switch (section)
            {
                case Section::Header:
                {
                    std::string game;
                    if (value("Program: ", out.Application) || value("Engine: ", out.Engine) || value("Time: ", out.Time) ||
                        value("Reason: ", out.Reason) || value("Log file: ", out.LogFile) || value("Context: ", out.Context))
                        break;
                    if (value("Game: ", game))
                    {
                        // "<product> <version>": the version is the last word.
                        const size_t space = game.rfind(' ');
                        if (space != std::string::npos && space + 1 < game.size() && std::isdigit((unsigned char)game[space + 1]))
                        {
                            out.Product = game.substr(0, space);
                            out.Version = game.substr(space + 1);
                        }
                        else
                            out.Product = game;
                    }
                    break;
                }
                case Section::Backtrace: out.Backtrace.push_back(line); break;
                case Section::Log:       out.LastLog.push_back(line); break;
                case Section::Other:     break;
            }
        }
        return true;
    }

    std::vector<std::vector<std::string>> CrashHandler::GetDialogCommands(const fs::path& report)
    {
        std::vector<std::vector<std::string>> commands;
        const std::string message = MakeDialogMessage(report);
        for (int d = 0; d < s_DialogCount; d++)
        {
            std::vector<std::string> command;
            command.push_back(s_Dialogs[d].Path);
            for (int a = 1; a < s_Dialogs[d].Count; a++)
            {
                std::string arg = s_Dialogs[d].Args[a].Text;
                if (s_Dialogs[d].Args[a].Append == ArgAppend::Report)
                    arg += report.string();
                else if (s_Dialogs[d].Args[a].Append == ArgAppend::Message)
                    arg += message;
                command.push_back(std::move(arg));
            }
            commands.push_back(std::move(command));
        }
        return commands;
    }

    std::string CrashHandler::MakeDialogMessage(const fs::path& report)
    {
        return std::string(s_MessagePrefix) + report.string() + s_MessageSuffix;
    }

}
