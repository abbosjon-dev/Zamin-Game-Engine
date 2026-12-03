#pragma once

// Reading the crash folder (Zamin/Core/CrashFolder.h) and the opt-in crash telemetry hook (docs/Release.md#crash-reports-and-telemetry).
//
// Telemetry is local and off by default: nothing in the engine, the editor or the release tools sends a report anywhere.
// What exists is an interface - a CrashUploadSink - that a studio can implement and register, and a consent setting the
// user turns on (zamin-release crashes enable-upload, the editor's Help > Crash reports window). Only when both are
// there does SubmitPendingCrashReports hand the reports the sink has not had yet to it, each with the user's home folder
// and name taken out of the text. The only sink that ships is LocalFolderSink, which copies them into a folder (tests,
// or a studio's own collection step that runs elsewhere).

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace Zamin::Release {

    struct CrashRecord
    {
        std::filesystem::path File;
        uintmax_t Size = 0;
        std::string Time, Program, Product, Version, Engine, BuildId, ProgramBuildId, Reason, Context, System;
        std::vector<std::string> Backtrace, LastLog;
        bool Submitted = false; // a sink has had it (a "<report>.submitted" marker next to it)
    };

    // A Zamin crash report (crash-*.txt) read back; false when the file is not one.
    bool ReadCrashReport(const std::filesystem::path& file, CrashRecord& out);
    // Every report in the folder, the newest first.
    std::vector<CrashRecord> ListCrashReports(const std::filesystem::path& folder);
    // A backtrace line as "<module>: <demangled function>+<offset>" ("<module>+<offset>" without a symbol).
    std::string DescribeFrame(const std::string& frame);
    // The report's first frame that is not the crash handler or the C library's signal return - "where it crashed".
    std::string CrashLocation(const CrashRecord& record);

    // ---- telemetry

    struct TelemetrySettings
    {
        bool UploadEnabled = false;    // the user's consent; off until they turn it on
        std::string ChangedAt;         // when they last changed it (UTC)
    };
    // $XDG_CONFIG_HOME/zamin/crash-telemetry.json (~/.config/... without it; ZAMIN_TELEMETRY_CONFIG overrides).
    std::filesystem::path GetTelemetrySettingsPath();
    TelemetrySettings LoadTelemetrySettings();
    bool SaveTelemetrySettings(const TelemetrySettings& settings, std::string* error = nullptr);

    struct CrashUpload
    {
        std::string FileName;   // the report's file name
        std::string Text;       // the report, scrubbed (ScrubReport)
        CrashRecord Summary;
    };

    // Where reports go when the user opted in. Implementations must not block for long (it runs on the caller's thread).
    class CrashUploadSink
    {
    public:
        virtual ~CrashUploadSink() = default;
        virtual std::string GetName() const = 0;
        // True when the sink has the report (it is then marked submitted and never offered again).
        virtual bool Submit(const CrashUpload& upload, std::string& error) = 0;
    };

    // The test sink: writes each report into a folder.
    class LocalFolderSink final : public CrashUploadSink
    {
    public:
        explicit LocalFolderSink(std::filesystem::path folder) : m_Folder(std::move(folder)) {}
        std::string GetName() const override { return "local folder " + m_Folder.string(); }
        bool Submit(const CrashUpload& upload, std::string& error) override;

    private:
        std::filesystem::path m_Folder;
    };

    // The process's sink (none by default): set by a studio's own code; nullptr removes it.
    void SetCrashUploadSink(std::shared_ptr<CrashUploadSink> sink);
    std::shared_ptr<CrashUploadSink> GetCrashUploadSink();

    // The home folder ("/home/ann" -> "~") and the user name ("ann" -> "<user>") replaced in a report's text.
    std::string ScrubReport(const std::string& text, const std::string& home, const std::string& user);

    struct SubmitResult
    {
        bool Disabled = false;  // no consent or no sink: nothing was looked at
        size_t Submitted = 0, AlreadySubmitted = 0, Failed = 0;
        std::string Message;
    };
    // Offers every report of the folder that the sink has not had to it - only when `settings` allow it and a sink is given.
    SubmitResult SubmitPendingCrashReports(const std::filesystem::path& folder, const TelemetrySettings& settings, CrashUploadSink* sink);

}
