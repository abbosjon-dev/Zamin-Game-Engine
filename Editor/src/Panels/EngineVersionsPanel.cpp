#include "EngineVersionsPanel.h"
#include "VisualGraphLayout.h"
#include <Zamin/Core/BuildInfo.h>
#include <Zamin/Core/Log.h>
#include <Zamin/ImGui/Icons.h>
#include <Zamin/Release/ReleaseFeed.h>
#include <Zamin/Release/ReleaseInstaller.h>
#include <Zamin/Utils/FileSystem.h>
#include <imgui.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <future>
#include <string>
#include <vector>

namespace Zamin {
    namespace fs = std::filesystem;

    namespace {
        enum class Action { None, Switch, Rollback, Update };

        struct State
        {
            bool Open = std::getenv("ZAMIN_EDITOR_ENGINE_VERSIONS") != nullptr;
            bool Found = false;              // looked for the install root
            fs::path Root;                   // empty: not running from an install root
            std::string Running;             // the version folder this editor runs from
            Release::RootStatus Status;
            double LastScan = -100.0;
            std::string Feed;
            // background work: an update check, a switch / rollback / update
            std::future<Release::UpdateCheck> Check;
            Release::UpdateCheck LastCheck;
            bool Checked = false;
            std::future<Release::InstallResult> Job;
            Action Pending = Action::None;   // waiting for the confirmation
            std::string PendingVersion;
            std::string Message;
            bool MessageOk = true;
        } s;

        void FindRoot()
        {
            s.Found = true;
            if (const char* env = std::getenv("ZAMIN_INSTALL_ROOT"); env && *env)
                s.Root = fs::absolute(env);
            else
            {
                // <root>/versions/<version>/ZaminEditor, started through <root>/current (a symbolic link to it).
                const fs::path exe = FileSystem::GetExecutableDirectory();
                std::error_code ec;
                if (exe.parent_path().filename() == "versions" && fs::is_symlink(exe.parent_path().parent_path() / "current", ec))
                    s.Root = exe.parent_path().parent_path();
            }
            const fs::path exe = FileSystem::GetExecutableDirectory();
            s.Running = !s.Root.empty() && exe.parent_path().filename() == "versions" ? exe.filename().string() : std::string();
        }

        void StartCheck()
        {
            if (s.Root.empty() || s.Feed.empty() || s.Check.valid())
                return;
            Release::UpdateOptions options;
            options.Feed = s.Feed;
            options.Fetch.Attempts = 2;
            options.Fetch.TimeoutSeconds = 15;
            const fs::path root = s.Root;
            s.Check = std::async(std::launch::async, [root, options]() { return Release::CheckForUpdate(root, options); });
        }

        void Scan()
        {
            if (!s.Found)
                FindRoot();
            s.LastScan = ImGui::GetTime();
            if (s.Root.empty())
                return;
            s.Status = Release::GetStatus(s.Root);
            const std::string feed = Release::GetConfiguredFeed(s.Root);
            if (feed != s.Feed || !s.Checked)
            {
                s.Feed = feed;
                StartCheck();
            }
        }

        void Poll()
        {
            using namespace std::chrono_literals;
            if (s.Check.valid() && s.Check.wait_for(0s) == std::future_status::ready)
            {
                s.LastCheck = s.Check.get();
                s.Checked = true;
                ZM_INFO("Engine versions: update feed {}: {}", s.Feed, s.LastCheck.Message);
            }
            if (s.Job.valid() && s.Job.wait_for(0s) == std::future_status::ready)
            {
                const Release::InstallResult r = s.Job.get();
                s.MessageOk = r.Ok;
                s.Message = r.Message;
                if (r.Ok && !s.Running.empty() && r.Current != s.Running)
                    s.Message += " - restart the editor to use it";
                for (const std::string& p : r.Problems)
                    s.Message += "; " + p;
                if (r.Ok)
                    ZM_INFO("Engine versions: {}", s.Message);
                else
                    ZM_WARN("Engine versions: {}", s.Message);
                s.LastScan = -100.0;
                s.Checked = false; // the current version changed: "update available" is checked again
            }
            if (ImGui::GetTime() - s.LastScan > 3.0)
                Scan();
        }

        bool Busy() { return s.Job.valid(); }

        void Start(Action action, const std::string& version)
        {
            const fs::path root = s.Root;
            const std::string feed = s.Feed;
            if (action == Action::Switch)
                s.Job = std::async(std::launch::async, [root, version]() { return Release::SwitchTo(root, version); });
            else if (action == Action::Rollback)
                s.Job = std::async(std::launch::async, [root]() { return Release::Rollback(root); });
            else if (action == Action::Update)
                s.Job = std::async(std::launch::async, [root, feed, version]() {
                    Release::InstallOptions install;
                    install.Root = root;
                    Release::UpdateOptions update;
                    update.Feed = feed;
                    update.Version = version;
                    return Release::UpdateFromFeed(root, install, update);
                });
            s.Message = action == Action::Update ? "Installing " + version + "..." : "Checking " + version + "...";
            s.MessageOk = true;
        }

        void Record()
        {
            GraphLayout::RecordValue("engineversions/root", s.Root.string());
            GraphLayout::RecordValue("engineversions/current", s.Status.Current);
            GraphLayout::RecordValue("engineversions/previous", s.Status.Previous);
            GraphLayout::RecordValue("engineversions/running", s.Running);
            GraphLayout::RecordValue("engineversions/count", double(s.Status.Versions.size()));
            GraphLayout::RecordValue("engineversions/feed", s.Feed);
            GraphLayout::RecordValue("engineversions/update", s.Checked ? s.LastCheck.Message : std::string());
            GraphLayout::RecordValue("engineversions/available", s.Checked && s.LastCheck.Available ? s.LastCheck.Newest.Version : std::string());
            GraphLayout::RecordValue("engineversions/message", s.Message);
            GraphLayout::RecordValue("engineversions/busy", Busy() ? 1.0 : 0.0);
            GraphLayout::RecordValue("engineversions/confirm", s.Pending == Action::None ? std::string() : s.PendingVersion);
        }

        // The confirmation (a modal over the launcher or the window): what changes, and that this editor keeps running.
        void DrawConfirm()
        {
            if (s.Pending != Action::None && !ImGui::IsPopupOpen("Engine version###EngineVersionConfirm"))
                ImGui::OpenPopup("Engine version###EngineVersionConfirm");
            ImGui::SetNextWindowSize({ 460, 0 }, ImGuiCond_Always);
            if (!ImGui::BeginPopupModal("Engine version###EngineVersionConfirm", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize))
                return;
            GraphLayout::PushScope("engineversions/confirm");
            const std::string& v = s.PendingVersion;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 440);
            if (s.Pending == Action::Switch)
                ImGui::Text("Make %s the current engine version?", v.c_str());
            else if (s.Pending == Action::Rollback)
                ImGui::Text("Roll back from %s to %s?", s.Status.Current.c_str(), v.c_str());
            else
                ImGui::Text("Install %s from the update feed?", v.c_str());
            ImGui::Spacing();
            if (s.Pending == Action::Update)
                ImGui::TextDisabled("It is downloaded, checked against the signed feed and its own signature, and health-checked; a version that "
                                    "fails the check is rolled back by itself.");
            else
                ImGui::TextDisabled("The version's signature and files are verified first. The zamin-editor and zamin-player launchers start it "
                                    "from now on; %s is kept as the previous version.",
                                    s.Status.Current.c_str());
            if (!s.Running.empty())
                ImGui::TextDisabled("This editor keeps running %s until you restart it.", s.Running.c_str());
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            const char* yes = s.Pending == Action::Switch ? "Make current###Yes" : s.Pending == Action::Rollback ? "Roll back###Yes" : "Install###Yes";
            if (GraphLayout::Button(yes))
            {
                Start(s.Pending, v);
                s.Pending = Action::None;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (GraphLayout::Button("Cancel###Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                s.Pending = Action::None;
                ImGui::CloseCurrentPopup();
            }
            GraphLayout::PopScope();
            ImGui::EndPopup();
        }

        void DrawUpdateLine(bool compact)
        {
            if (s.Feed.empty())
            {
                ImGui::TextDisabled(compact ? "No update feed" : "No update feed is configured (zamin-release set-feed --root <root> <url>).");
                return;
            }
            if (s.Check.valid())
                ImGui::TextDisabled(ICON_FA_ARROWS_ROTATE "  Checking for updates...");
            else if (s.Checked && s.LastCheck.Ok && s.LastCheck.Available)
            {
                ImGui::TextColored(ImVec4(0.55f, 0.95f, 0.75f, 1.0f), ICON_FA_ARROW_UP "  Update available: %s", s.LastCheck.Newest.Version.c_str());
                GraphLayout::RecordKey("update-available");
                if (!s.LastCheck.Newest.Notes.empty() && ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", s.LastCheck.Newest.Notes.c_str());
                ImGui::BeginDisabled(Busy());
                if (GraphLayout::SmallButton(ICON_FA_ARROW_UP " Install###Install update"))
                {
                    s.Pending = Action::Update;
                    s.PendingVersion = s.LastCheck.Newest.Version;
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
            }
            else if (s.Checked && s.LastCheck.Ok)
            {
                ImGui::TextDisabled(ICON_FA_CIRCLE_CHECK "  Up to date");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", s.LastCheck.Message.c_str());
                ImGui::SameLine();
            }
            else if (s.Checked)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.4f, 1.0f), ICON_FA_TRIANGLE_EXCLAMATION "  Update check failed");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", s.LastCheck.Message.c_str());
                if (!compact)
                    ImGui::TextWrapped("%s", s.LastCheck.Message.c_str());
                ImGui::SameLine();
            }
            ImGui::BeginDisabled(s.Check.valid());
            if (GraphLayout::SmallButton(ICON_FA_ARROWS_ROTATE " Check###Check"))
            {
                s.Checked = false;
                StartCheck();
            }
            ImGui::EndDisabled();
        }

        // The list: one row per version, its marks and a "Make current" button; then Roll back and the update line.
        void DrawVersions(bool compact)
        {
            GraphLayout::PushScope("engineversions");
            if (s.Root.empty())
            {
                const BuildInfo& build = BuildInfo::Get();
                ImGui::TextDisabled("Engine %s", build.EngineVersion.c_str());
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextDisabled(compact ? "Not installed with zamin-release: versions are not managed here."
                                            : "This editor does not run from a zamin-release install root (a build folder, the Debian package or the "
                                              "AppImage): there are no versions to switch between here. See docs/Release.md.");
                ImGui::PopTextWrapPos();
                GraphLayout::PopScope();
                return;
            }
            if (!compact)
                ImGui::TextDisabled("%s", s.Root.string().c_str());
            for (const Release::InstalledVersion& v : s.Status.Versions)
            {
                ImGui::PushID(v.Version.c_str());
                const bool running = v.Version == s.Running;
                std::string marks;
                if (v.Current)
                    marks += "current";
                if (v.Previous)
                    marks += marks.empty() ? "previous" : ", previous";
                if (running)
                    marks += marks.empty() ? "this editor" : ", this editor";
                if (v.Failed)
                    marks = "failed its health check";
                const std::string name = v.Failed ? v.Version.substr(0, v.Version.find(".failed-")) : v.Version;
                if (v.Current)
                    ImGui::TextColored(ImVec4(0.6f, 1.0f, 0.85f, 1.0f), ICON_FA_CIRCLE_CHECK " %s", name.c_str());
                else
                    ImGui::TextUnformatted(("    " + name).c_str());
                GraphLayout::RecordKey("row/" + v.Version);
                if (!marks.empty())
                {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", marks.c_str());
                }
                if (!v.Current && !v.Failed)
                {
                    const char* label = compact ? "Use###switch" : "Make current###switch";
                    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - GraphLayout::ButtonWidth(label, true)));
                    ImGui::BeginDisabled(Busy());
                    if (ImGui::SmallButton(label))
                    {
                        s.Pending = Action::Switch;
                        s.PendingVersion = v.Version;
                    }
                    GraphLayout::RecordKey("switch/" + v.Version);
                    ImGui::EndDisabled();
                }
                ImGui::PopID();
            }
            if (s.Status.Versions.empty())
                ImGui::TextDisabled("Nothing is installed in this root.");
            ImGui::BeginDisabled(Busy() || s.Status.Previous.empty());
            const std::string rollback = s.Status.Previous.empty() ? std::string(ICON_FA_ROTATE_LEFT " Roll back###Roll back")
                                                                   : std::format(ICON_FA_ROTATE_LEFT " Roll back to {}###Roll back", s.Status.Previous);
            if (GraphLayout::SmallButton(rollback.c_str()))
            {
                s.Pending = Action::Rollback;
                s.PendingVersion = s.Status.Previous;
            }
            ImGui::EndDisabled();
            ImGui::Spacing();
            DrawUpdateLine(compact);
            if (!s.Message.empty())
            {
                ImGui::PushTextWrapPos(0.0f);
                if (s.MessageOk)
                    ImGui::TextDisabled("%s", s.Message.c_str());
                else
                    ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.45f, 1.0f), "%s", s.Message.c_str());
                ImGui::PopTextWrapPos();
            }
            if (!compact && !s.Status.Keys.empty())
            {
                ImGui::Spacing();
                ImGui::TextDisabled("Trusted release keys: %zu%s", s.Status.Keys.size(),
                                    s.Status.Revoked.empty() ? "" : std::format(" ({} revoked)", s.Status.Revoked.size()).c_str());
            }
            GraphLayout::PopScope();
            DrawConfirm();
        }
    }

    bool* EngineVersionsPanelOpen() { return &s.Open; }

    void DrawEngineVersionsSection(float width, float height)
    {
        Poll();
        Record();
        ImGui::BeginChild("##engineVersions", ImVec2(width, height), false, ImGuiWindowFlags_NoBackground);
        ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.85f, 1.0f), ICON_FA_LAYER_GROUP "  Engine versions");
        ImGui::Spacing();
        DrawVersions(true);
        ImGui::EndChild();
    }

    void DrawEngineVersionsPanel()
    {
        if (!s.Open)
            return;
        Poll();
        Record();
        ImGui::SetNextWindowSize({ 560, 380 }, ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(ICON_FA_LAYER_GROUP "  Engine Versions###EngineVersions", &s.Open))
        {
            ImGui::End();
            return;
        }
        DrawVersions(false);
        ImGui::End();
    }
}
