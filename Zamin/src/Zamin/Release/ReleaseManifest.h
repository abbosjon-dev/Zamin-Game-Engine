#pragma once

// A release package's manifest and its signature (docs/Release.md#the-manifest-and-the-signature).
//
// A package is a folder (what `cmake --install` writes, what the CPack .tar.gz unpacks to) with
//   release-manifest.json   the product, version, build, platform and every other file's path, size, SHA-256 and mode
//   release-manifest.sig    an Ed25519 detached signature of the manifest's exact bytes, with the signing key's id
// Verification refuses a package without a signature, one signed by a key that is not trusted, a manifest that does
// not match its signature, a file whose size or hash differ, a missing file, a file the manifest does not list, a
// symbolic link and any path that would leave the folder.

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace Zamin::Release {

    inline constexpr const char* ManifestFileName = "release-manifest.json";
    inline constexpr const char* SignatureFileName = "release-manifest.sig";

    struct ManifestFile
    {
        std::string Path;       // relative, '/'-separated
        uint64_t Size = 0;
        std::string Sha256;     // 64 hex digits
        bool Executable = false;
    };

    struct Manifest
    {
        int Format = 1;
        std::string Product = "Zamin Engine";
        std::string Version;          // "0.1.0"
        std::string Platform = "linux-x86_64";
        std::string Commit, BuildType, BuildDate;
        // What the installer runs (from the installed folder) after switching to this version; a failure rolls back.
        std::vector<std::string> HealthCheck;
        std::vector<ManifestFile> Files; // sorted by path

        std::string ToJson() const;
        static bool FromJson(const std::string& text, Manifest& out, std::string& error);
        uint64_t TotalBytes() const;
    };

    // Lists every regular file under `folder` (except the manifest and its signature) with its size, hash and mode.
    // Fails on a symbolic link or anything that is not a regular file or a folder.
    bool BuildManifest(const std::filesystem::path& folder, Manifest& manifest, std::string& error);
    // BuildManifest and writes <folder>/release-manifest.json (removes an old signature: it no longer matches).
    bool WriteManifest(const std::filesystem::path& folder, Manifest& manifest, std::string& error);

    struct TrustedKey
    {
        std::string KeyId;
        std::string PublicKey;
        std::filesystem::path File;
    };
    // Every *.pub file of a folder (an install root's trusted-keys/).
    std::vector<TrustedKey> LoadTrustedKeys(const std::filesystem::path& folder, std::string* error = nullptr);
    bool LoadTrustedKey(const std::filesystem::path& file, TrustedKey& key, std::string& error);

    // Signs <folder>/release-manifest.json with the secret key file: writes <folder>/release-manifest.sig.
    bool SignPackage(const std::filesystem::path& folder, const std::filesystem::path& secretKeyFile, std::string& error);

    struct VerifyResult
    {
        bool Ok = false;
        bool Signed = false;        // a signature file was there
        bool SignatureValid = false;
        std::string KeyId;          // the signature's key
        Manifest Contents;
        std::vector<std::string> Problems; // every reason it was refused
        uint64_t FilesChecked = 0, BytesChecked = 0;

        std::string Summary() const;
    };

    struct VerifyOptions
    {
        // Check only the signature and the manifest, not the files' hashes (a quick check before a launch).
        bool SignatureOnly = false;
        // Unsigned packages are never accepted unless this is set (a developer's own `--allow-unsigned` check of a
        // build folder; the installer never sets it).
        bool AllowUnsigned = false;
        // Revoked key ids and why (an install root's revocation lists, ReleaseTrust.h): a package signed by one is refused
        // with that reason (the trusted list given to VerifyPackage no longer has the key either).
        std::map<std::string, std::string> Revoked;
    };

    VerifyResult VerifyPackage(const std::filesystem::path& folder, const std::vector<TrustedKey>& trusted, const VerifyOptions& options = {});

    // A manifest path that stays inside the package ("a/b", not "/a", "../a", "a/../../b", "", "a//b").
    bool IsSafeRelativePath(const std::string& path);

}
