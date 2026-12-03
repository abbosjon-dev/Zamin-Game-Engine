#pragma once

// Update feeds (docs/Release.md#update-feeds): a channel file that lists the released versions of the engine, signed
// with the release key, and the updater side that reads one, picks a version, downloads it (resuming a cut-off
// download, retrying, checking its size and SHA-256) and installs it through Install() - the package's own signature,
// the health check and the automatic rollback are the ones of every update.
//
//   feed.json       {"Format": 1, "Product": "Zamin Engine", "Channel": "stable", "Serial": 7, "Published": "...",
//                    "MinimumUpdaterVersion": "0.1.0",
//                    "Releases": [{"Version": "0.2.0", "Platform": "linux-x86_64", "Url": "Zamin-0.2.0-linux-x86_64.tar.gz",
//                                  "Size": 31457280, "Sha256": "...", "Published": "...", "Notes": "..."}],
//                    "KeyRotations": [<rotation statements>], "Revocations": [<revocation lists>]}
//   feed.json.sig   the detached Ed25519 signature (the manifest's format) of "zamin-release:feed:1\n" + feed.json
//
// A Url is absolute (http://, https://, file://) or relative to the feed's own location. The feed's key rotations and
// revocation lists are self-authenticating statements (ReleaseTrust.h): they are applied before the feed's signature is
// checked, so a feed can be signed by a key it introduces.
//
// Transport: http:// with a small built-in HTTP/1.1 client (Range requests for resuming), local paths and file://;
// https:// through the system's curl program when it is installed. There is no other network code in the engine.

#include "Zamin/Release/ReleaseInstaller.h"
#include "Zamin/Release/ReleaseTrust.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Zamin::Release {

    inline constexpr const char* FeedSignatureSuffix = ".sig";

    // "0.10.2" > "0.9.11"; numeric parts compare as numbers, other parts as text; a "-rc1" suffix sorts before the release.
    int CompareVersions(const std::string& a, const std::string& b);
    // The version of the zamin-release program / release kit that runs (the engine version it was built with).
    const char* GetUpdaterVersion();

    struct FeedRelease
    {
        std::string Version, Platform = "linux-x86_64", Url, Sha256, Published, Notes, MinimumUpdaterVersion;
        uint64_t Size = 0;
    };

    struct Feed
    {
        int Format = 1;
        std::string Product = "Zamin Engine";
        std::string Channel = "stable";
        int64_t Serial = 0;           // grows with every published feed: an older one is a replay (refused)
        std::string Published;
        std::string MinimumUpdaterVersion;
        std::vector<FeedRelease> Releases;
        std::vector<nlohmann::json> KeyRotations, Revocations;

        std::string ToJson() const;
        static bool FromJson(const std::string& text, Feed& out, std::string& error);
        // The newest release for this platform (nullptr: none).
        const FeedRelease* Newest(const std::string& platform = "linux-x86_64") const;
        const FeedRelease* Find(const std::string& version, const std::string& platform = "linux-x86_64") const;
    };

    // Writes <out> and <out>.sig: the feed signed with the secret key file.
    bool WriteSignedFeed(const Feed& feed, const std::filesystem::path& secretKeyFile, const std::filesystem::path& out, std::string& error);
    // A release entry for a package (.tar.gz or folder... only archives are downloadable): its version from the manifest
    // inside, its size and SHA-256; Url = urlPrefix + the file name.
    bool DescribePackage(const std::filesystem::path& archive, const std::string& urlPrefix, FeedRelease& release, std::string& error);

    // ---- transport
    struct FetchOptions
    {
        uint64_t ExpectedSize = 0;     // 0: unknown; more bytes than this is an error
        int Attempts = 4;              // tries for a cut-off or failed transfer (resumed from what is there)
        int TimeoutSeconds = 30;       // per connection, for each read
        bool Resume = true;            // keep / continue a partial download in <destination>.part
        std::function<void(uint64_t done, uint64_t total)> Progress;
    };
    struct FetchResult
    {
        bool Ok = false;
        std::string Error;
        uint64_t Bytes = 0;
        int Attempts = 0;
        int Resumed = 0;               // how many requests continued a partial file (Range)
        std::string FinalUrl;          // after redirects (relative URLs found in the file resolve against it)
    };
    // Fetches a URL (http://, https:// via curl, file://, or a path) into `destination` (written as <destination>.part,
    // renamed when complete).
    FetchResult Fetch(const std::string& url, const std::filesystem::path& destination, const FetchOptions& options = {});
    // `relative` resolved against the URL / path of the file it was found in.
    std::string ResolveUrl(const std::string& base, const std::string& relative);

    // ---- the updater
    struct UpdateCheck
    {
        bool Ok = false;               // the feed was fetched and verified
        bool Available = false;        // a newer version than the current one is offered
        std::string Current;           // the installed current version ("" when nothing is installed)
        std::string FeedKeyId;
        std::string FeedUrl;           // where the feed was read from, after redirects
        Feed Contents;
        FeedRelease Newest;
        std::string Message;
        std::vector<std::string> Problems;
        std::vector<std::string> TrustChanges; // rotations / revocations the feed brought
    };

    struct UpdateOptions
    {
        std::string Feed;              // URL or path; empty: the root's configured feed (update.json)
        std::string Version;           // a given version instead of the newest
        bool AllowDowngrade = false;   // install an older version than current / accept an older feed
        bool PersistTrust = true;      // write the feed's rotations / revocations into the root's trust store
        std::filesystem::path ExtraTrustKey; // a public key to trust as well (the first install from a feed: --trust)
        FetchOptions Fetch;
    };

    // The feed configured for an install root: $ZAMIN_UPDATE_FEED, else <root>/update.json {"Feed": "..."}.
    std::string GetConfiguredFeed(const std::filesystem::path& root);
    bool SetConfiguredFeed(const std::filesystem::path& root, const std::string& feed, std::string& error);

    // Fetches and verifies the feed with the root's trust store (statements from the feed applied in memory only).
    UpdateCheck CheckForUpdate(const std::filesystem::path& root, const UpdateOptions& options);
    // CheckForUpdate, then the chosen version is downloaded into <root>/downloads, checked (size, SHA-256) and installed
    // with Install(). Refused: a downgrade without AllowDowngrade, a feed older than the last one used, a feed or release
    // that needs a newer updater, a download that does not match the feed.
    InstallResult UpdateFromFeed(const std::filesystem::path& root, const InstallOptions& install, const UpdateOptions& options, UpdateCheck* check = nullptr);

}
