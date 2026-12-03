#pragma once

// The installer / updater side of a release (docs/Release.md#installing-updating-and-rolling-back): an install root
// holds every installed version in a folder of its own and a `current` symbolic link that is switched atomically
// (rename(2) of a new link over the old one), so a launcher only ever sees a whole version:
//
//   <root>/versions/<version>/    an installed, verified package (never changed after it was installed)
//   <root>/current  -> versions/<version>
//   <root>/previous -> versions/<version>    what `rollback` goes back to
//   <root>/trusted-keys/<id>.pub  the public keys packages must be signed with
//   <root>/bin/zamin-editor, zamin-player, zamin-release   launchers that run current/
//   <root>/install.log            one line per install / update / rollback / refusal
//
// An update is: unpack into versions/.staging-*, verify the signature and every file against the trusted keys
// (refused: nothing changes), move it to versions/<version>, verify it there again, switch `current` (the old one
// becomes `previous`), run the manifest's health check from `current`; when that fails `current` is switched back
// at once (automatic rollback) and the broken version is moved aside to versions/<version>.failed-<time>.

#include "Zamin/Release/ReleaseManifest.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Zamin::Release {

    struct InstallOptions
    {
        std::filesystem::path Root;
        // A public key file to trust (copied into <root>/trusted-keys/); needed for the first install.
        std::filesystem::path TrustKey;
        bool HealthCheck = true;
        int HealthCheckTimeoutSeconds = 120;
        // How many versions to keep (current and previous always stay).
        int Keep = 3;
        // Reinstall a version that is already there (not the current one).
        bool Replace = false;
    };

    struct InstallResult
    {
        bool Ok = false;
        bool Refused = false;        // the package did not verify: nothing was changed
        bool RolledBack = false;     // installed and switched to, but the health check failed: back on Previous
        std::string Version;         // the package's version
        std::string Previous;        // the version `current` pointed to before
        std::string Current;         // the version `current` points to now
        std::string Message;
        std::vector<std::string> Problems;
    };

    // Installs or updates from a package folder or a .tar.gz (the CPack archive).
    InstallResult Install(const std::filesystem::path& package, const InstallOptions& options);

    // Switches `current` back to `previous` (verified first) - the two links swap, so a second rollback undoes it.
    InstallResult Rollback(const std::filesystem::path& root);

    // Makes an installed version current (verified first: trusted keys, revocations, every file); the old current becomes
    // `previous`. The launcher's "Make current" (docs/Release.md#the-editors-engine-versions).
    InstallResult SwitchTo(const std::filesystem::path& root, const std::string& version);

    struct InstalledVersion
    {
        std::string Version;
        bool Current = false, Previous = false, Failed = false;
    };
    struct RootStatus
    {
        bool Valid = false;          // a `current` link into versions/
        std::string Current, Previous;
        std::vector<InstalledVersion> Versions;
        std::vector<TrustedKey> Keys;           // the keys that may sign (revoked ones left out)
        std::map<std::string, std::string> Revoked; // revoked key id -> reason
        int RevocationSerial = 0;
        std::vector<std::string> Rotations;     // "old -> new" for every accepted rotation statement
        std::vector<std::string> StaleStaging; // leftovers of an interrupted update (removed by the next install)
    };
    RootStatus GetStatus(const std::filesystem::path& root);

    // Verifies the version `current` points to (a launcher's check before it starts it).
    VerifyResult VerifyInstalled(const std::filesystem::path& root, const VerifyOptions& options = {});

    // Runs a command without a shell with a minimal environment (HOME, PATH, LANG, DISPLAY / WAYLAND_DISPLAY / XAUTHORITY
    // when set); its output goes to `log`. The exit code, -1 when it could not start, -2 when it timed out (killed).
    int RunCommand(const std::vector<std::string>& arguments, const std::filesystem::path& workingDirectory, const std::filesystem::path& log,
                   int timeoutSeconds);

    // Lists, checks (regular files and folders only, no path that leaves the folder) and unpacks a .tar.gz into `into`;
    // `packageFolder` is the package inside it (a CPack archive's single top folder, or `into` itself).
    bool UnpackPackage(const std::filesystem::path& archive, const std::filesystem::path& into, std::filesystem::path& packageFolder, std::string& error);

    // Points `link` at `target` atomically (a new link renamed over the old one).
    bool SwitchLink(const std::filesystem::path& link, const std::filesystem::path& target, std::string& error);

}
