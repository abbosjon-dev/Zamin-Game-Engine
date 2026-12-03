#include "Zamin/Release/CrashStore.h"
#include "Zamin/Core/JsonParse.h"

#include <nlohmann/json.hpp>

#include <cxxabi.h>
#include <pwd.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>

namespace Zamin::Release {

    namespace fs = std::filesystem;

    namespace {
        std::string ReadText(const fs::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            std::ostringstream text;
            text << in.rdbuf();
            return text.str();
        }

        fs::path SubmittedMarker(const fs::path& report) { return fs::path(report.string() + ".submitted"); }

        std::mutex s_SinkMutex;
        std::shared_ptr<CrashUploadSink> s_Sink;
    }

    bool ReadCrashReport(const fs::path& file, CrashRecord& out)
    {
        const std::string text = ReadText(file);
        if (!text.starts_with("=== Zamin crash report ==="))
            return false;
        out = CrashRecord();
        out.File = file;
        std::error_code ec;
        out.Size = fs::file_size(file, ec);
        out.Submitted = fs::exists(SubmittedMarker(file), ec);
        enum class Section { Header, Backtrace, Log, Other } section = Section::Header;
        std::istringstream in(text);
        std::string line;
        auto value = [&](std::string_view key, std::string& into) {
            if (!line.starts_with(key))
                return false;
            into = line.substr(key.size());
            return true;
        };
        while (std::getline(in, line))
        {
            if (line.starts_with("=== ") || line.empty())
                continue;
            if (line.starts_with("--- "))
            {
                section = line.starts_with("--- Backtrace") ? Section::Backtrace : line.starts_with("--- Last log") ? Section::Log : Section::Other;
                continue;
            }
            if (section == Section::Backtrace)
                out.Backtrace.push_back(line);
            else if (section == Section::Log)
                out.LastLog.push_back(line);
            else if (section == Section::Header)
            {
                std::string game;
                if (value("Game: ", game))
                {
                    const size_t space = game.rfind(' ');
                    if (space != std::string::npos && space + 1 < game.size() && std::isdigit((unsigned char)game[space + 1]))
                    {
                        out.Product = game.substr(0, space);
                        out.Version = game.substr(space + 1);
                    }
                    else
                        out.Product = game;
                }
                else
                    (void)(value("Program: ", out.Program) || value("Engine: ", out.Engine) || value("Time: ", out.Time) || value("Reason: ", out.Reason) ||
                           value("Context: ", out.Context) || value("Build ID: ", out.BuildId) || value("Program build ID: ", out.ProgramBuildId) ||
                           value("System: ", out.System));
            }
        }
        return true;
    }

    std::vector<CrashRecord> ListCrashReports(const fs::path& folder)
    {
        std::vector<CrashRecord> records;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(folder, ec))
        {
            const std::string name = entry.path().filename().string();
            if (!entry.is_regular_file(ec) || !name.starts_with("crash-") || entry.path().extension() != ".txt")
                continue;
            CrashRecord record;
            if (ReadCrashReport(entry.path(), record))
                records.push_back(std::move(record));
        }
        // The file names start with the local time ("crash-2026-12-03_10-00-00..."): newest first.
        std::sort(records.begin(), records.end(), [](const CrashRecord& a, const CrashRecord& b) {
            return a.File.filename().string() > b.File.filename().string();
        });
        return records;
    }

    std::string DescribeFrame(const std::string& frame)
    {
        // backtrace_symbols: "/path/libZamin.so(_ZN5Zamin3FooEv+0x1e)[0x7f..]" or "/path/libZamin.so(+0x17ffa8c)[0x7f..]".
        const size_t open = frame.find('('), close = frame.find(')', open == std::string::npos ? 0 : open);
        if (open == std::string::npos || close == std::string::npos)
            return frame;
        const std::string module = fs::path(frame.substr(0, open)).filename().string();
        const std::string inside = frame.substr(open + 1, close - open - 1);
        const size_t plus = inside.rfind('+');
        std::string symbol = plus == std::string::npos ? inside : inside.substr(0, plus);
        const std::string offset = plus == std::string::npos ? std::string() : inside.substr(plus);
        if (!symbol.empty())
        {
            int status = 0;
            if (char* demangled = abi::__cxa_demangle(symbol.c_str(), nullptr, nullptr, &status))
            {
                if (status == 0)
                    symbol = demangled;
                std::free(demangled);
            }
            return module + ": " + symbol + offset;
        }
        return module + offset;
    }

    std::string CrashLocation(const CrashRecord& record)
    {
        // A signal: the handler's own frames, then the C library (the signal return; raise / abort for an abort), then
        // the function that crashed - the first frame after the first run of C library frames.
        for (size_t i = 0; i + 1 < record.Backtrace.size() && i < 16; i++)
            if (record.Backtrace[i].find("libc.so") != std::string::npos && record.Backtrace[i + 1].find("libc.so") == std::string::npos)
                return DescribeFrame(record.Backtrace[i + 1]);
        for (const std::string& frame : record.Backtrace)
        {
            if (frame.find("CrashHandler") != std::string::npos || frame.find("libc.so") != std::string::npos ||
                frame.find("__restore_rt") != std::string::npos || frame.find("libasan") != std::string::npos)
                continue;
            return DescribeFrame(frame);
        }
        return record.Backtrace.empty() ? std::string() : DescribeFrame(record.Backtrace.front());
    }

    fs::path GetTelemetrySettingsPath()
    {
        if (const char* file = std::getenv("ZAMIN_TELEMETRY_CONFIG"); file && *file)
            return file;
        if (const char* config = std::getenv("XDG_CONFIG_HOME"); config && *config == '/')
            return fs::path(config) / "zamin" / "crash-telemetry.json";
        if (const char* home = std::getenv("HOME"); home && *home)
            return fs::path(home) / ".config" / "zamin" / "crash-telemetry.json";
        return {};
    }

    TelemetrySettings LoadTelemetrySettings()
    {
        TelemetrySettings settings;
        const fs::path file = GetTelemetrySettingsPath();
        if (file.empty())
            return settings;
        const nlohmann::json j = ParseJson<nlohmann::json>(ReadText(file), false);
        if (j.is_object())
        {
            // Only a real `true` is consent (a damaged file means no).
            settings.UploadEnabled = j.contains("UploadEnabled") && j["UploadEnabled"].is_boolean() && j["UploadEnabled"].get<bool>();
            if (j.contains("ChangedAt") && j["ChangedAt"].is_string())
                settings.ChangedAt = j["ChangedAt"].get<std::string>();
        }
        return settings;
    }

    bool SaveTelemetrySettings(const TelemetrySettings& settings, std::string* error)
    {
        const fs::path file = GetTelemetrySettingsPath();
        if (file.empty())
        {
            if (error)
                *error = "no HOME: nowhere to keep the setting";
            return false;
        }
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        nlohmann::ordered_json j;
        j["UploadEnabled"] = settings.UploadEnabled;
        j["ChangedAt"] = settings.ChangedAt;
        j["Note"] = "Crash report upload consent (Zamin Engine). No upload service is built in: reports leave this computer only "
                    "through a sink a studio registers itself (docs/Release.md).";
        const fs::path temporary = fs::path(file.string() + ".tmp");
        {
            std::ofstream out(temporary, std::ios::trunc);
            out << j.dump(2) << "\n";
            if (!out)
            {
                if (error)
                    *error = "cannot write " + temporary.string();
                return false;
            }
        }
        fs::rename(temporary, file, ec);
        if (ec && error)
            *error = ec.message();
        return !ec;
    }

    bool LocalFolderSink::Submit(const CrashUpload& upload, std::string& error)
    {
        std::error_code ec;
        fs::create_directories(m_Folder, ec);
        std::ofstream out(m_Folder / upload.FileName, std::ios::binary | std::ios::trunc);
        out << upload.Text;
        if (!out)
        {
            error = "cannot write into " + m_Folder.string();
            return false;
        }
        return true;
    }

    void SetCrashUploadSink(std::shared_ptr<CrashUploadSink> sink)
    {
        std::lock_guard lock(s_SinkMutex);
        s_Sink = std::move(sink);
    }

    std::shared_ptr<CrashUploadSink> GetCrashUploadSink()
    {
        std::lock_guard lock(s_SinkMutex);
        return s_Sink;
    }

    std::string ScrubReport(const std::string& text, const std::string& home, const std::string& user)
    {
        std::string out = text;
        auto word = [&](size_t at) { return at < out.size() && (std::isalnum((unsigned char)out[at]) || out[at] == '_' || out[at] == '-'); };
        // `wholeWord`: only where it is not part of a longer name ("ann" in "/home/ann/x", not in "annotation").
        auto replaceAll = [&](const std::string& what, const std::string& with, bool wholeWord) {
            if (what.size() < 2)
                return;
            for (size_t at = out.find(what); at != std::string::npos;)
            {
                if (wholeWord && ((at > 0 && word(at - 1)) || word(at + what.size())))
                {
                    at = out.find(what, at + 1);
                    continue;
                }
                out.replace(at, what.size(), with);
                at = out.find(what, at + with.size());
            }
        };
        std::string trimmedHome = home;
        while (trimmedHome.size() > 1 && trimmedHome.back() == '/')
            trimmedHome.pop_back();
        if (trimmedHome != "/")
            replaceAll(trimmedHome, "~", false);
        replaceAll(user, "<user>", true);
        return out;
    }

    SubmitResult SubmitPendingCrashReports(const fs::path& folder, const TelemetrySettings& settings, CrashUploadSink* sink)
    {
        SubmitResult result;
        if (!settings.UploadEnabled || !sink)
        {
            result.Disabled = true;
            result.Message = !settings.UploadEnabled ? "crash report upload is off (opt-in)" : "no upload sink is registered - nothing is sent";
            return result;
        }
        const char* homeEnv = std::getenv("HOME");
        std::string user;
        if (const passwd* pw = ::getpwuid(::getuid()))
            user = pw->pw_name;
        for (const CrashRecord& record : ListCrashReports(folder))
        {
            if (record.Submitted)
            {
                result.AlreadySubmitted++;
                continue;
            }
            CrashUpload upload;
            upload.FileName = record.File.filename().string();
            upload.Text = ScrubReport(ReadText(record.File), homeEnv ? homeEnv : "", user);
            upload.Summary = record;
            std::string error;
            if (sink->Submit(upload, error))
            {
                std::ofstream(SubmittedMarker(record.File)) << sink->GetName() << "\n";
                result.Submitted++;
            }
            else
                result.Failed++;
        }
        result.Message = std::to_string(result.Submitted) + " submitted to " + sink->GetName() + ", " + std::to_string(result.AlreadySubmitted) +
                         " already submitted, " + std::to_string(result.Failed) + " failed";
        return result;
    }

}
