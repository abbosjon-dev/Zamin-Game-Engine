#pragma once

// The crash folder (docs/Release.md#crash-reports-and-telemetry): every Zamin program on this computer - the editor,
// the player, exported games - also writes its crash reports there, next to the copy in its own log folder, so
// `zamin-release crashes` and the editor's Help > Crash reports window find them all in one place. Nothing is ever
// sent anywhere from it (the opt-in upload hook is Zamin/Release/CrashStore.h; no upload service is built in).

#include <cstdlib>
#include <filesystem>
#include <string>

namespace Zamin::CrashFolder {

    // ZAMIN_CRASH_DIR when set, else $XDG_DATA_HOME/zamin/crashes, else ~/.local/share/zamin/crashes ("" without a
    // HOME). Header-only: the release tools (no libZamin) use the same rule.
    inline std::filesystem::path GetDefault()
    {
        if (const char* dir = std::getenv("ZAMIN_CRASH_DIR"); dir && *dir)
            return dir;
        if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data == '/')
            return std::filesystem::path(data) / "zamin" / "crashes";
        if (const char* home = std::getenv("HOME"); home && *home)
            return std::filesystem::path(home) / ".local" / "share" / "zamin" / "crashes";
        return {};
    }

    // ---- libZamin (Core/CrashHandler.cpp)

    // Where the crash handler puts its copy of a report; set before CrashHandler::Install / Configure (which read it).
    // The default (never set) is GetDefault(); "" turns the copy off.
    void SetDirectory(const std::filesystem::path& directory);
    std::filesystem::path GetDirectory();

    // The GNU build id (hex) of the engine library (libZamin.so) and of the running program, read from their ELF notes:
    // a crash report names the exact binaries (a symbol server / debug info is looked up by it). "" when it has none.
    std::string GetEngineBuildId();
    std::string GetProgramBuildId();

}
