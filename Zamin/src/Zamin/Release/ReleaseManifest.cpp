#include "Zamin/Release/ReleaseManifest.h"

#include "Zamin/Release/ReleaseCrypto.h"

#include <nlohmann/json.hpp>

#include <sys/stat.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace Zamin::Release {

    namespace fs = std::filesystem;
    using json = nlohmann::ordered_json;

    namespace {
        std::string ReadFile(const fs::path& file, bool& ok)
        {
            std::ifstream in(file, std::ios::binary);
            ok = (bool)in;
            std::ostringstream text;
            text << in.rdbuf();
            return text.str();
        }

        bool IsExecutable(const fs::path& file)
        {
            struct stat st{};
            return ::stat(file.c_str(), &st) == 0 && (st.st_mode & S_IXUSR) != 0;
        }

        std::string Relative(const fs::path& file, const fs::path& root) { return file.lexically_relative(root).generic_string(); }

        bool IsPackageMetadata(const std::string& relative) { return relative == ManifestFileName || relative == SignatureFileName; }
    }

    bool IsSafeRelativePath(const std::string& path)
    {
        if (path.empty() || path.front() == '/' || path.back() == '/' || path.find('\0') != std::string::npos || path.find('\\') != std::string::npos)
            return false;
        size_t start = 0;
        while (start <= path.size())
        {
            const size_t slash = path.find('/', start);
            const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (part.empty() || part == "." || part == "..")
                return false;
            if (slash == std::string::npos)
                break;
            start = slash + 1;
        }
        return true;
    }

    std::string Manifest::ToJson() const
    {
        json j;
        j["Format"] = Format;
        j["Product"] = Product;
        j["Version"] = Version;
        j["Platform"] = Platform;
        j["Build"] = { { "Commit", Commit }, { "BuildType", BuildType }, { "BuildDate", BuildDate } };
        j["HealthCheck"] = HealthCheck;
        json files = json::array();
        for (const ManifestFile& f : Files)
            files.push_back({ { "Path", f.Path }, { "Size", f.Size }, { "Sha256", f.Sha256 }, { "Executable", f.Executable } });
        j["Files"] = std::move(files);
        return j.dump(2) + "\n";
    }

    bool Manifest::FromJson(const std::string& text, Manifest& out, std::string& error)
    {
        const json j = json::parse(text, nullptr, false);
        if (j.is_discarded() || !j.is_object())
        {
            error = "the manifest is not valid JSON";
            return false;
        }
        try
        {
            out = Manifest();
            out.Format = j.at("Format").get<int>();
            if (out.Format != 1)
            {
                error = "unknown manifest format " + std::to_string(out.Format);
                return false;
            }
            out.Product = j.at("Product").get<std::string>();
            out.Version = j.at("Version").get<std::string>();
            out.Platform = j.at("Platform").get<std::string>();
            if (j.contains("Build"))
            {
                const json& b = j["Build"];
                out.Commit = b.value("Commit", "");
                out.BuildType = b.value("BuildType", "");
                out.BuildDate = b.value("BuildDate", "");
            }
            if (j.contains("HealthCheck"))
                out.HealthCheck = j["HealthCheck"].get<std::vector<std::string>>();
            std::set<std::string> seen;
            for (const json& f : j.at("Files"))
            {
                ManifestFile file;
                file.Path = f.at("Path").get<std::string>();
                file.Size = f.at("Size").get<uint64_t>();
                file.Sha256 = f.at("Sha256").get<std::string>();
                file.Executable = f.value("Executable", false);
                if (!IsSafeRelativePath(file.Path) || IsPackageMetadata(file.Path))
                {
                    error = "unsafe path in the manifest: " + file.Path;
                    return false;
                }
                if (file.Sha256.size() != 64 || !seen.insert(file.Path).second)
                {
                    error = "bad or repeated entry in the manifest: " + file.Path;
                    return false;
                }
                out.Files.push_back(std::move(file));
            }
        }
        catch (const std::exception& e)
        {
            error = std::string("the manifest is incomplete: ") + e.what();
            return false;
        }
        if (out.Version.empty() || out.Version.find('/') != std::string::npos || out.Version.starts_with("."))
        {
            error = "the manifest has no usable version";
            return false;
        }
        return true;
    }

    uint64_t Manifest::TotalBytes() const
    {
        uint64_t total = 0;
        for (const ManifestFile& f : Files)
            total += f.Size;
        return total;
    }

    bool BuildManifest(const fs::path& folder, Manifest& manifest, std::string& error)
    {
        std::error_code ec;
        if (!fs::is_directory(folder, ec))
        {
            error = "not a folder: " + folder.string();
            return false;
        }
        manifest.Files.clear();
        for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            const fs::path& path = it->path();
            const std::string rel = Relative(path, folder);
            if (it->is_symlink(ec))
            {
                error = "symbolic links are not allowed in a package: " + rel;
                return false;
            }
            if (it->is_directory(ec))
                continue;
            if (!it->is_regular_file(ec))
            {
                error = "not a regular file: " + rel;
                return false;
            }
            if (IsPackageMetadata(rel))
                continue;
            ManifestFile file;
            file.Path = rel;
            if (!Sha256File(path, file.Sha256, &file.Size, &error))
                return false;
            file.Executable = IsExecutable(path);
            manifest.Files.push_back(std::move(file));
        }
        if (ec)
        {
            error = "cannot list " + folder.string() + ": " + ec.message();
            return false;
        }
        std::sort(manifest.Files.begin(), manifest.Files.end(), [](const ManifestFile& a, const ManifestFile& b) { return a.Path < b.Path; });
        return true;
    }

    bool WriteManifest(const fs::path& folder, Manifest& manifest, std::string& error)
    {
        if (!BuildManifest(folder, manifest, error))
            return false;
        std::error_code ec;
        fs::remove(folder / SignatureFileName, ec);
        std::ofstream out(folder / ManifestFileName, std::ios::binary | std::ios::trunc);
        out << manifest.ToJson();
        if (!out)
        {
            error = "cannot write " + (folder / ManifestFileName).string();
            return false;
        }
        return true;
    }

    bool LoadTrustedKey(const fs::path& file, TrustedKey& key, std::string& error)
    {
        key.File = file;
        return ReadPublicKey(file, key.PublicKey, key.KeyId, error);
    }

    std::vector<TrustedKey> LoadTrustedKeys(const fs::path& folder, std::string* error)
    {
        std::vector<TrustedKey> keys;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(folder, ec))
        {
            if (entry.path().extension() != ".pub")
                continue;
            TrustedKey key;
            std::string problem;
            if (LoadTrustedKey(entry.path(), key, problem))
                keys.push_back(std::move(key));
            else if (error)
                *error = problem;
        }
        std::sort(keys.begin(), keys.end(), [](const TrustedKey& a, const TrustedKey& b) { return a.KeyId < b.KeyId; });
        return keys;
    }

    bool SignPackage(const fs::path& folder, const fs::path& secretKeyFile, std::string& error)
    {
        KeyPair keys;
        if (!ReadSecretKey(secretKeyFile, keys, error))
            return false;
        bool ok = false;
        const std::string manifestText = ReadFile(folder / ManifestFileName, ok);
        if (!ok)
        {
            error = "no manifest in " + folder.string() + " (zamin-release manifest first)";
            return false;
        }
        Manifest manifest;
        if (!Manifest::FromJson(manifestText, manifest, error))
            return false;
        const std::string signature = SignDetached(manifestText, keys);
        std::ofstream out(folder / SignatureFileName, std::ios::binary | std::ios::trunc);
        out << "zamin-release-signature 1\nkey " << keys.KeyId << "\ned25519 " << ToHex(signature) << "\n";
        if (!out)
        {
            error = "cannot write " + (folder / SignatureFileName).string();
            return false;
        }
        return true;
    }

    std::string VerifyResult::Summary() const
    {
        if (Ok)
            return std::string(Signed ? "verified" : "UNSIGNED, files checked") + ": " + Contents.Product + " " + Contents.Version + " (" +
                   std::to_string(FilesChecked) + " files, " + std::to_string(BytesChecked) + " bytes" + (KeyId.empty() ? "" : ", key " + KeyId) + ")";
        std::string text = "refused:";
        for (const std::string& p : Problems)
            text += "\n  - " + p;
        return text;
    }

    VerifyResult VerifyPackage(const fs::path& folder, const std::vector<TrustedKey>& trusted, const VerifyOptions& options)
    {
        VerifyResult result;
        auto problem = [&](std::string text) { result.Problems.push_back(std::move(text)); };
        bool ok = false;
        const std::string manifestText = ReadFile(folder / ManifestFileName, ok);
        if (!ok)
        {
            problem("no " + std::string(ManifestFileName) + " - not a release package");
            return result;
        }
        std::string error;
        if (!Manifest::FromJson(manifestText, result.Contents, error))
        {
            problem(error);
            return result;
        }

        // The signature over the manifest's exact bytes.
        std::error_code ec;
        if (fs::exists(folder / SignatureFileName, ec))
        {
            result.Signed = true;
            const std::string sigText = ReadFile(folder / SignatureFileName, ok);
            std::istringstream in(sigText);
            std::string line, hex;
            bool header = false;
            while (std::getline(in, line))
            {
                if (line == "zamin-release-signature 1")
                    header = true;
                else if (line.starts_with("key "))
                    result.KeyId = line.substr(4);
                else if (line.starts_with("ed25519 "))
                    hex = line.substr(8);
            }
            std::string signature;
            if (!header || !FromHex(hex, signature))
                problem("the signature file is damaged");
            else
            {
                const auto key = std::find_if(trusted.begin(), trusted.end(), [&](const TrustedKey& k) { return k.KeyId == result.KeyId; });
                if (key == trusted.end())
                    problem("signed by a key that is not trusted (" + (result.KeyId.empty() ? std::string("no key id") : result.KeyId) + ")");
                else if (!VerifyDetached(manifestText, signature, key->PublicKey))
                    problem("the signature does not match the manifest (the manifest was changed after signing)");
                else
                    result.SignatureValid = true;
            }
        }
        else if (!options.AllowUnsigned)
            problem("the package is not signed (no " + std::string(SignatureFileName) + ")");

        if (!options.SignatureOnly)
        {
            // Every listed file as listed.
            std::set<std::string> listed;
            for (const ManifestFile& f : result.Contents.Files)
            {
                listed.insert(f.Path);
                const fs::path path = folder / f.Path;
                if (fs::is_symlink(path, ec))
                {
                    problem("a symbolic link where a file is expected: " + f.Path);
                    continue;
                }
                if (!fs::is_regular_file(path, ec))
                {
                    problem("missing: " + f.Path);
                    continue;
                }
                std::string hex;
                uint64_t size = 0;
                if (!Sha256File(path, hex, &size, &error))
                {
                    problem(error);
                    continue;
                }
                result.FilesChecked++;
                result.BytesChecked += size;
                if (size != f.Size || hex != f.Sha256)
                    problem("changed: " + f.Path + (size != f.Size ? " (size " + std::to_string(size) + ", expected " + std::to_string(f.Size) + ")" : " (SHA-256 differs)"));
                else if (f.Executable && !IsExecutable(path))
                    problem("not executable: " + f.Path);
            }
            // Nothing else in the folder.
            for (auto it = fs::recursive_directory_iterator(folder, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            {
                const std::string rel = Relative(it->path(), folder);
                if (it->is_symlink(ec))
                    problem("a symbolic link that is not part of the release: " + rel);
                else if (!it->is_directory(ec) && !IsPackageMetadata(rel) && !listed.contains(rel))
                    problem("a file that is not part of the release: " + rel);
            }
        }
        result.Ok = result.Problems.empty() && (result.SignatureValid || (!result.Signed && options.AllowUnsigned));
        return result;
    }

}
