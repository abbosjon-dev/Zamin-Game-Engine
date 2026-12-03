// zamin-release: the release tool of Zamin Engine (docs/Release.md) - signing keys, the package manifest and its
// signature, verification, installing / updating into versioned folders with an atomic `current` link, rollback, and
// the local crash folder with its opt-in (never built-in) upload hook. Linux only; nothing here uses the network.
#include "Zamin/Core/CrashFolder.h"
#include "Zamin/Release/CrashStore.h"
#include "Zamin/Release/ReleaseCrypto.h"
#include "Zamin/Release/ReleaseInstaller.h"
#include "Zamin/Release/ReleaseManifest.h"

#include "ZaminBuildInfo.inc"

#include <nlohmann/json.hpp>

#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace Zamin::Release;

namespace {

    const char* Usage = R"(zamin-release - Zamin Engine release tool (Linux)

  zamin-release keygen <base>                       new Ed25519 key: <base>.key (secret, 0600) and <base>.pub
  zamin-release manifest <folder> [--version V] [--commit C] [--build-type T] [--build-date D]
                         [--health-check "ZaminPlayer --version" | --no-health-check]
                                                    writes <folder>/release-manifest.json (every file's size and SHA-256)
  zamin-release sign --key <base>.key <folder>       writes <folder>/release-manifest.sig (Ed25519, detached)
  zamin-release verify --key <base>.pub... [--keys-dir D] [--signature-only] [--allow-unsigned] <folder|.tar.gz>
  zamin-release install --root R [--trust <base>.pub] [--no-health-check] [--keep N] [--replace] <folder|.tar.gz>
                                                    verify, unpack to R/versions/<version>, switch R/current atomically,
                                                    health check; a failed check rolls back automatically
  zamin-release rollback --root R                   switch R/current back to R/previous
  zamin-release status --root R [--json]            installed versions, current, previous, trusted keys
  zamin-release verify-installed --root R [--signature-only]
  zamin-release crashes [--dir D] [--json]          the crash folder's reports, newest first
  zamin-release crashes show <N|file> [--dir D]     one report
  zamin-release crashes upload-status|enable-upload|disable-upload
                                                    the opt-in consent (off by default; no upload service is built in)
  zamin-release crashes submit --sink-dir D [--dir D]  offer pending reports to the local test sink (needs consent)
  zamin-release version

Exit codes: 0 done / verified, 1 refused or failed, 2 wrong usage.
)";

    struct Args
    {
        std::vector<std::string> Positional;
        std::multimap<std::string, std::string> Options;
        std::vector<std::string> Flags;

        bool Has(const std::string& flag) const
        {
            for (const std::string& f : Flags)
                if (f == flag)
                    return true;
            return false;
        }
        std::string Get(const std::string& option, const std::string& fallback = {}) const
        {
            const auto it = Options.find(option);
            return it == Options.end() ? fallback : it->second;
        }
        std::vector<std::string> All(const std::string& option) const
        {
            std::vector<std::string> values;
            for (auto [it, end] = Options.equal_range(option); it != end; ++it)
                values.push_back(it->second);
            return values;
        }
    };

    Args Parse(int argc, char** argv, int from, const std::vector<std::string>& valued)
    {
        Args args;
        for (int i = from; i < argc; i++)
        {
            const std::string a = argv[i];
            bool isValued = false;
            for (const std::string& v : valued)
                isValued |= a == v;
            if (isValued && i + 1 < argc)
                args.Options.emplace(a, argv[++i]);
            else if (a.starts_with("--"))
                args.Flags.push_back(a);
            else
                args.Positional.push_back(a);
        }
        return args;
    }

    int Fail(const std::string& message)
    {
        std::cerr << "zamin-release: " << message << "\n";
        return 1;
    }

    int Wrong(const std::string& usage)
    {
        std::cerr << "usage: zamin-release " << usage << " (zamin-release --help)\n";
        return 2;
    }

    std::vector<std::string> SplitWords(const std::string& text)
    {
        std::istringstream in(text);
        std::vector<std::string> words;
        for (std::string w; in >> w;)
            words.push_back(w);
        return words;
    }

    bool IsArchive(const fs::path& path) { return path.string().ends_with(".tar.gz") || path.extension() == ".tgz"; }

    void PrintInstall(const InstallResult& r)
    {
        std::cout << (r.Ok ? "OK: " : r.Refused ? "REFUSED: " : r.RolledBack ? "ROLLED BACK: " : "FAILED: ") << r.Message << "\n";
        for (const std::string& p : r.Problems)
            std::cout << "  - " << p << "\n";
        std::cout << "current: " << (r.Current.empty() ? "(none)" : r.Current) << "\n";
    }

    // ---- commands

    int Keygen(const Args& args)
    {
        if (args.Positional.size() != 1)
            return Wrong("keygen <base>");
        if (!InitCrypto())
            return Fail("libsodium is not usable");
        const KeyPair keys = GenerateKeyPair();
        std::string error;
        if (!WriteKeyFiles(args.Positional[0], keys, error))
            return Fail(error);
        std::cout << "key " << keys.KeyId << ": " << args.Positional[0] << ".key (secret - keep it out of any package and repository), "
                  << args.Positional[0] << ".pub (give it to installers: --trust)\n";
        return 0;
    }

    int MakeManifest(const Args& args)
    {
        if (args.Positional.size() != 1)
            return Wrong("manifest <folder>");
        const fs::path folder = args.Positional[0];
        Manifest manifest;
        manifest.Version = args.Get("--version", ZAMIN_RELEASE_ENGINE_VERSION);
        manifest.Commit = args.Get("--commit", std::string(ZM_BUILD_COMMIT) + (ZM_BUILD_DIRTY ? "-dirty" : ""));
        manifest.BuildType = args.Get("--build-type", ZM_BUILD_TYPE);
        manifest.BuildDate = args.Get("--build-date", ZM_BUILD_DATE);
        std::error_code ec;
        if (args.Has("--no-health-check"))
            manifest.HealthCheck.clear();
        else if (const std::string check = args.Get("--health-check"); !check.empty())
            manifest.HealthCheck = SplitWords(check);
        else if (fs::exists(folder / "ZaminPlayer", ec))
            manifest.HealthCheck = { "ZaminPlayer", "--version" };
        std::string error;
        if (!WriteManifest(folder, manifest, error))
            return Fail(error);
        std::cout << "manifest: " << (folder / ManifestFileName).string() << " - " << manifest.Product << " " << manifest.Version << ", "
                  << manifest.Files.size() << " files, " << manifest.TotalBytes() << " bytes\n";
        return 0;
    }

    int Sign(const Args& args)
    {
        if (args.Positional.size() != 1 || args.Get("--key").empty())
            return Wrong("sign --key <base>.key <folder>");
        std::string error;
        if (!SignPackage(args.Positional[0], args.Get("--key"), error))
            return Fail(error);
        std::cout << "signed: " << (fs::path(args.Positional[0]) / SignatureFileName).string() << "\n";
        return 0;
    }

    int Verify(const Args& args)
    {
        if (args.Positional.size() != 1)
            return Wrong("verify --key <base>.pub <folder|.tar.gz>");
        std::vector<TrustedKey> keys;
        for (const std::string& file : args.All("--key"))
        {
            TrustedKey key;
            std::string error;
            if (!LoadTrustedKey(file, key, error))
                return Fail(error);
            keys.push_back(key);
        }
        if (const std::string dir = args.Get("--keys-dir"); !dir.empty())
            for (TrustedKey& k : LoadTrustedKeys(dir))
                keys.push_back(std::move(k));
        VerifyOptions options;
        options.SignatureOnly = args.Has("--signature-only");
        options.AllowUnsigned = args.Has("--allow-unsigned");
        fs::path folder = args.Positional[0];
        fs::path scratch;
        if (IsArchive(folder))
        {
            std::string pattern = (fs::temp_directory_path() / "zamin-release-verify.XXXXXX").string();
            if (const char* dir = ::mkdtemp(pattern.data()))
                scratch = dir;
            std::string error;
            if (scratch.empty() || !UnpackPackage(args.Positional[0], scratch, folder, error))
            {
                std::error_code ec;
                fs::remove_all(scratch, ec);
                std::cout << "REFUSED: " << error << "\n";
                return 1;
            }
        }
        const VerifyResult result = VerifyPackage(folder, keys, options);
        std::cout << (result.Ok ? "OK: " : "REFUSED: ") << result.Summary() << "\n";
        std::error_code ec;
        if (!scratch.empty())
            fs::remove_all(scratch, ec);
        return result.Ok ? 0 : 1;
    }

    int InstallCommand(const Args& args)
    {
        if (args.Positional.size() != 1 || args.Get("--root").empty())
            return Wrong("install --root R [--trust key.pub] <folder|.tar.gz>");
        InstallOptions options;
        options.Root = fs::absolute(args.Get("--root"));
        options.TrustKey = args.Get("--trust");
        options.HealthCheck = !args.Has("--no-health-check");
        options.Replace = args.Has("--replace");
        options.Keep = std::max(2, std::atoi(args.Get("--keep", "3").c_str()));
        const InstallResult result = Install(fs::absolute(args.Positional[0]), options);
        PrintInstall(result);
        return result.Ok ? 0 : 1;
    }

    int RollbackCommand(const Args& args)
    {
        if (args.Get("--root").empty())
            return Wrong("rollback --root R");
        const InstallResult result = Rollback(fs::absolute(args.Get("--root")));
        PrintInstall(result);
        return result.Ok ? 0 : 1;
    }

    int Status(const Args& args)
    {
        if (args.Get("--root").empty())
            return Wrong("status --root R");
        const RootStatus status = GetStatus(args.Get("--root"));
        if (args.Has("--json"))
        {
            nlohmann::ordered_json j;
            j["Current"] = status.Current;
            j["Previous"] = status.Previous;
            nlohmann::ordered_json versions = nlohmann::ordered_json::array();
            for (const InstalledVersion& v : status.Versions)
                versions.push_back({ { "Version", v.Version }, { "Current", v.Current }, { "Previous", v.Previous }, { "Failed", v.Failed } });
            j["Versions"] = versions;
            nlohmann::ordered_json keys = nlohmann::ordered_json::array();
            for (const TrustedKey& k : status.Keys)
                keys.push_back(k.KeyId);
            j["TrustedKeys"] = keys;
            j["StaleStaging"] = status.StaleStaging;
            std::cout << j.dump(2) << "\n";
            return status.Valid ? 0 : 1;
        }
        std::cout << "current:  " << (status.Current.empty() ? "(none)" : status.Current) << "\n"
                  << "previous: " << (status.Previous.empty() ? "(none)" : status.Previous) << "\n";
        for (const InstalledVersion& v : status.Versions)
            std::cout << "  " << v.Version << (v.Current ? "  [current]" : "") << (v.Previous ? "  [previous]" : "") << (v.Failed ? "  [failed health check]" : "")
                      << "\n";
        for (const TrustedKey& k : status.Keys)
            std::cout << "trusted key " << k.KeyId << "\n";
        for (const std::string& s : status.StaleStaging)
            std::cout << "leftover of an interrupted update: versions/" << s << " (removed by the next install)\n";
        return status.Valid ? 0 : 1;
    }

    int VerifyInstalledCommand(const Args& args)
    {
        if (args.Get("--root").empty())
            return Wrong("verify-installed --root R");
        VerifyOptions options;
        options.SignatureOnly = args.Has("--signature-only");
        const VerifyResult result = VerifyInstalled(args.Get("--root"), options);
        std::cout << (result.Ok ? "OK: " : "REFUSED: ") << result.Summary() << "\n";
        return result.Ok ? 0 : 1;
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

    int Crashes(const Args& args)
    {
        const fs::path dir = args.Get("--dir", Zamin::CrashFolder::GetDefault().string());
        const std::string sub = args.Positional.empty() ? "list" : args.Positional[0];
        if (sub == "upload-status" || sub == "enable-upload" || sub == "disable-upload")
        {
            TelemetrySettings settings = LoadTelemetrySettings();
            if (sub != "upload-status")
            {
                settings.UploadEnabled = sub == "enable-upload";
                settings.ChangedAt = Now();
                std::string error;
                if (!SaveTelemetrySettings(settings, &error))
                    return Fail(error);
            }
            std::cout << "crash report upload: " << (settings.UploadEnabled ? "allowed by the user" : "off (the default)") << " - "
                      << GetTelemetrySettingsPath().string() << "\n"
                      << "This build has no upload service: reports leave this computer only through a sink a studio registers in its own code.\n";
            return 0;
        }
        if (sub == "submit")
        {
            const std::string sinkDir = args.Get("--sink-dir");
            if (sinkDir.empty())
                return Wrong("crashes submit --sink-dir D (the local test sink; there is no network sink)");
            LocalFolderSink sink(sinkDir);
            const SubmitResult result = SubmitPendingCrashReports(dir, LoadTelemetrySettings(), &sink);
            std::cout << result.Message << "\n";
            return 0;
        }
        const std::vector<CrashRecord> records = ListCrashReports(dir);
        if (sub == "show")
        {
            if (args.Positional.size() < 2)
                return Wrong("crashes show <N|file>");
            fs::path file = args.Positional[1];
            if (!fs::exists(file))
            {
                const int index = std::atoi(args.Positional[1].c_str());
                if (index < 1 || index > (int)records.size())
                    return Fail("no report " + args.Positional[1] + " (zamin-release crashes lists them)");
                file = records[(size_t)index - 1].File;
            }
            std::FILE* in = std::fopen(file.c_str(), "rb");
            if (!in)
                return Fail("cannot read " + file.string());
            char buffer[4096];
            for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), in)) > 0;)
                std::fwrite(buffer, 1, n, stdout);
            std::fclose(in);
            return 0;
        }
        if (sub != "list")
            return Wrong("crashes [list|show|upload-status|enable-upload|disable-upload|submit] - not " + sub);
        if (args.Has("--json"))
        {
            nlohmann::ordered_json list = nlohmann::ordered_json::array();
            for (const CrashRecord& r : records)
                list.push_back({ { "File", r.File.string() }, { "Time", r.Time }, { "Program", r.Program }, { "Product", r.Product }, { "Version", r.Version },
                                 { "Engine", r.Engine }, { "BuildId", r.BuildId }, { "Reason", r.Reason }, { "Location", CrashLocation(r) },
                                 { "Submitted", r.Submitted } });
            std::cout << list.dump(2) << "\n";
            return 0;
        }
        std::cout << records.size() << " crash report" << (records.size() == 1 ? "" : "s") << " in " << dir.string() << "\n";
        int n = 0;
        for (const CrashRecord& r : records)
        {
            std::cout << ++n << ". " << r.Time << "  " << (r.Product.empty() ? r.Program : r.Product) << (r.Version.empty() ? "" : " " + r.Version) << "\n"
                      << "   " << r.Reason << "\n"
                      << "   at " << CrashLocation(r) << "\n"
                      << "   build " << (r.BuildId.empty() ? "(unknown)" : r.BuildId) << (r.Submitted ? ", submitted" : "") << " - " << r.File.string() << "\n";
        }
        return 0;
    }

}

int main(int argc, char** argv)
{
    if (argc < 2 || std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h" || std::string(argv[1]) == "help")
    {
        std::cout << Usage;
        return argc < 2 ? 2 : 0;
    }
    const std::string command = argv[1];
    const std::vector<std::string> valued = { "--key", "--keys-dir", "--root", "--trust", "--keep", "--version", "--commit", "--build-type",
                                              "--build-date", "--health-check", "--dir", "--sink-dir" };
    const Args args = Parse(argc, argv, 2, valued);
    if (command == "version" || command == "--version")
    {
        std::cout << "zamin-release " << ZAMIN_RELEASE_ENGINE_VERSION << " (Zamin Engine, commit " << (ZM_BUILD_COMMIT[0] ? ZM_BUILD_COMMIT : "unknown")
                  << (ZM_BUILD_DIRTY ? "-dirty" : "") << ", " << ZM_BUILD_TYPE << ")\n";
        return 0;
    }
    if (command == "keygen")
        return Keygen(args);
    if (command == "manifest")
        return MakeManifest(args);
    if (command == "sign")
        return Sign(args);
    if (command == "verify")
        return Verify(args);
    if (command == "install" || command == "update")
        return InstallCommand(args);
    if (command == "rollback")
        return RollbackCommand(args);
    if (command == "status")
        return Status(args);
    if (command == "verify-installed")
        return VerifyInstalledCommand(args);
    if (command == "crashes")
        return Crashes(args);
    std::cerr << "zamin-release: unknown command " << command << "\n\n" << Usage;
    return 2;
}
