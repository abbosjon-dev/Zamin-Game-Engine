#include "CrashReportsPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Core/CrashFolder.h>
#include <Zamin/Core/Log.h>
#include <Zamin/ImGui/Icons.h>
#include <Zamin/Release/CrashStore.h>
#include <Zamin/Utils/PlatformUtils.h>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace Zamin {
    namespace fs = std::filesystem;

    namespace {
        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_CRASH_REPORTS") != nullptr;
            fs::path Folder;
            std::vector<Release::CrashRecord> Reports;
            Release::TelemetrySettings Telemetry;
            int Selected = 0;
            double LastScan = -100.0;
            std::string Message;
        } s;

        void Scan()
        {
            s.Folder = CrashFolder::GetDirectory();
            const fs::path selected = s.Selected >= 0 && s.Selected < (int)s.Reports.size() ? s.Reports[(size_t)s.Selected].File : fs::path();
            s.Reports = s.Folder.empty() ? std::vector<Release::CrashRecord>() : Release::ListCrashReports(s.Folder);
            s.Selected = s.Reports.empty() ? -1 : 0;
            for (size_t i = 0; i < s.Reports.size(); i++)
                if (s.Reports[i].File == selected)
                    s.Selected = (int)i;
            s.Telemetry = Release::LoadTelemetrySettings();
            s.LastScan = ImGui::GetTime();
        }

        std::string Now()
        {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            gmtime_r(&t, &tm);
            char text[32];
            std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);
            return text;
        }

        // The backtrace / log box: what is left above the upload section (about four lines), never less than 6 lines.
        float DetailsHeight()
        {
            const float below = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() * 3.0f + ImGui::GetStyle().ItemSpacing.y * 4.0f;
            return std::max(ImGui::GetTextLineHeightWithSpacing() * 6.0f, ImGui::GetContentRegionAvail().y - below);
        }

        void Field(const char* label, const std::string& value)
        {
            ImGui::TextDisabled("%s", label);
            ImGui::SameLine(120);
            GraphLayout::FitText(value.empty() ? "-" : value.c_str());
        }
    }

    bool* CrashReportsPanelOpen() { return &s.Open; }

    void DrawCrashReportsPanel()
    {
        if (!s.Open)
            return;
        // Re-read every few seconds (a game running next to the editor may crash meanwhile).
        if (ImGui::GetTime() - s.LastScan > 3.0)
            Scan();
        GraphLayout::RecordValue("crashreports/count", double(s.Reports.size()));
        GraphLayout::RecordValue("crashreports/upload-enabled", s.Telemetry.UploadEnabled ? 1.0 : 0.0);
        GraphLayout::RecordValue("crashreports/message", s.Message);
        const auto sink = Release::GetCrashUploadSink();
        GraphLayout::RecordValue("crashreports/sink", sink ? sink->GetName() : std::string());

        ImGui::SetNextWindowSize({ 1000, 760 }, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(ICON_FA_TRIANGLE_EXCLAMATION "  Crash Reports###CrashReports", &s.Open))
        {
            ImGui::End();
            return;
        }
        GraphLayout::PushScope("crashreports");
        ImGui::TextDisabled("%zu report%s in %s", s.Reports.size(), s.Reports.size() == 1 ? "" : "s", s.Folder.empty() ? "(no crash folder: HOME is not set)" : s.Folder.string().c_str());
        ImGui::SameLine();
        if (GraphLayout::SmallButton(ICON_FA_ARROWS_ROTATE " Refresh###Refresh"))
            Scan();
        ImGui::SameLine();
        if (GraphLayout::SmallButton(ICON_FA_FOLDER_OPEN " Open folder###Open folder") && !s.Folder.empty())
        {
            std::error_code ec;
            fs::create_directories(s.Folder, ec);
            Platform::OpenInFileBrowser(s.Folder);
        }

        // ---- the list
        // The list: as tall as its rows, at most a third of the window (the details and the backtrace below need the room).
        const float rowsHeight = ImGui::GetTextLineHeightWithSpacing() * (float(s.Reports.size()) + 1.6f);
        const float listHeight = std::clamp(rowsHeight, ImGui::GetTextLineHeightWithSpacing() * 3.0f, ImGui::GetContentRegionAvail().y * 0.34f);
        if (s.Reports.empty())
            ImGui::TextDisabled("No crash reports. When the editor, the player or an exported game crashes, its report appears here.");
        else if (ImGui::BeginTable("crashes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit,
                                   { 0, listHeight }))
        {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Time");
            ImGui::TableSetupColumn("Program");
            ImGui::TableSetupColumn("Reason", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Build");
            ImGui::TableSetupColumn("Sent");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < s.Reports.size(); i++)
            {
                const Release::CrashRecord& r = s.Reports[i];
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const std::string label = std::format("{}###row{}", r.Time.empty() ? r.File.filename().string() : r.Time, i);
                if (ImGui::Selectable(label.c_str(), s.Selected == (int)i, ImGuiSelectableFlags_SpanAllColumns))
                    s.Selected = (int)i;
                GraphLayout::RecordKey(std::format("row/{}", i));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted((r.Product.empty() ? r.Program : r.Product + (r.Version.empty() ? "" : " " + r.Version)).c_str());
                ImGui::TableNextColumn();
                GraphLayout::FitText(r.Reason.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(r.BuildId.empty() ? "-" : r.BuildId.substr(0, 12).c_str());
                if (!r.BuildId.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("Build ID %s", r.BuildId.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(r.Submitted ? "yes" : "no");
            }
            ImGui::EndTable();
        }

        // ---- the selected report
        if (s.Selected >= 0 && s.Selected < (int)s.Reports.size())
        {
            const Release::CrashRecord& r = s.Reports[(size_t)s.Selected];
            GraphLayout::RecordValue("crashreports/selected/reason", r.Reason);
            GraphLayout::RecordValue("crashreports/selected/program", r.Program);
            GraphLayout::RecordValue("crashreports/selected/build-id", r.BuildId);
            GraphLayout::RecordValue("crashreports/selected/location", Release::CrashLocation(r));
            ImGui::Separator();
            Field("Program", r.Program + (r.Product.empty() || r.Product == r.Program ? "" : " - " + r.Product + " " + r.Version));
            Field("Time", r.Time);
            Field("Reason", r.Reason);
            Field("Where", Release::CrashLocation(r));
            Field("Engine", r.Engine);
            Field("Build ID", r.BuildId);
            Field("System", r.System);
            if (!r.Context.empty())
                Field("Context", r.Context);
            Field("File", r.File.string());
            if (GraphLayout::SmallButton(ICON_FA_COPY " Copy path###Copy path"))
                ImGui::SetClipboardText(r.File.string().c_str());
            ImGui::SameLine();
            if (GraphLayout::SmallButton(ICON_FA_TRASH " Delete###Delete"))
            {
                std::error_code ec;
                fs::remove(r.File, ec);
                fs::remove(fs::path(r.File.string() + ".submitted"), ec);
                s.Message = ec ? "Could not delete " + r.File.filename().string() : "Deleted " + r.File.filename().string();
                Scan();
            }
            if (s.Selected >= 0 && s.Selected < (int)s.Reports.size() && ImGui::BeginTabBar("details"))
            {
                const Release::CrashRecord& d = s.Reports[(size_t)s.Selected];
                if (ImGui::BeginTabItem("Backtrace"))
                {
                    ImGui::BeginChild("backtrace", { 0, DetailsHeight() }, true, ImGuiWindowFlags_HorizontalScrollbar);
                    for (const std::string& frame : d.Backtrace)
                    {
                        ImGui::TextUnformatted(Release::DescribeFrame(frame).c_str());
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("%s", frame.c_str());
                    }
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Last log lines"))
                {
                    ImGui::BeginChild("log", { 0, DetailsHeight() }, true, ImGuiWindowFlags_HorizontalScrollbar);
                    for (const std::string& line : d.LastLog)
                        ImGui::TextUnformatted(line.c_str());
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
        }

        // ---- the opt-in upload setting
        ImGui::Separator();
        bool allow = s.Telemetry.UploadEnabled;
        if (ImGui::Checkbox("Allow sending crash reports (opt-in)###Allow upload", &allow))
        {
            s.Telemetry.UploadEnabled = allow;
            s.Telemetry.ChangedAt = Now();
            std::string error;
            s.Message = Release::SaveTelemetrySettings(s.Telemetry, &error) ? (allow ? "Crash report upload allowed" : "Crash report upload turned off")
                                                                             : "Could not save the setting: " + error;
            ZM_INFO("Crash reports: {}", s.Message);
        }
        GraphLayout::Record("Allow sending crash reports (opt-in)###Allow upload");
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", Release::GetTelemetrySettingsPath().string().c_str());
        if (sink)
            ImGui::TextWrapped("Upload sink: %s. Reports are sent with your home folder and user name removed.", sink->GetName().c_str());
        else
            ImGui::TextWrapped("No upload service is configured in this build: crash reports stay on this computer whatever this setting says. "
                               "A studio can register its own sink in code (docs/Release.md).");
        ImGui::BeginDisabled(!sink || !s.Telemetry.UploadEnabled);
        if (GraphLayout::SmallButton(ICON_FA_UPLOAD " Submit pending###Submit"))
        {
            const Release::SubmitResult result = Release::SubmitPendingCrashReports(s.Folder, s.Telemetry, sink.get());
            s.Message = result.Message;
            Scan();
        }
        ImGui::EndDisabled();
        if (!s.Message.empty())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", s.Message.c_str());
        }
        GraphLayout::PopScope();
        ImGui::End();
    }
}
