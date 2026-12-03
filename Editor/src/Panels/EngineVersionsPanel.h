#pragma once
// The installed engine versions (docs/Release.md#the-editors-engine-versions): when the editor runs from a zamin-release
// install root (<root>/versions/<version>/ZaminEditor, started through <root>/current), the launcher's sidebar and
// Help > Engine versions list the versions installed there - current, previous, failed health checks, which one this
// editor is - and let the user make another one current or roll back (each after a confirmation; the version is verified
// first, the switch is the atomic `current` link). With an update feed configured (zamin-release set-feed, or
// ZAMIN_UPDATE_FEED) it checks the feed in the background and shows "Update available", with a button that installs it
// (the same download, checks, health check and automatic rollback as `zamin-release update`).
//
// Automation: ZAMIN_INSTALL_ROOT names the root (tests); ZAMIN_EDITOR_ENGINE_VERSIONS=1 opens the window at start.
namespace Zamin {
    bool* EngineVersionsPanelOpen();
    // The window (Help > Engine versions).
    void DrawEngineVersionsPanel();
    // The launcher's compact block (inside its sidebar, `width` wide, at most `height` tall).
    void DrawEngineVersionsSection(float width, float height);
}
