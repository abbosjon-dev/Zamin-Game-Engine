#pragma once
// Help > Crash reports (docs/Release.md#crash-reports-and-telemetry): the reports in the local crash folder that every
// Zamin program on this computer writes to (the editor, the player, exported games) - when, which program and version,
// why, where, the build id - with one report's details (the backtrace, the last log lines), its file, and the opt-in
// upload setting. No upload service is built in: the window says so, and its "Submit" button only works when a studio's
// own code registered a sink (Zamin/Release/CrashStore.h) and the user turned the setting on.
//
// Automation: ZAMIN_EDITOR_CRASH_REPORTS=1 opens it at start; ZAMIN_CRASH_DIR names the folder (tests).
namespace Zamin {
    bool* CrashReportsPanelOpen();
    void DrawCrashReportsPanel();
}
