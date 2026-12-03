// P7 release and product (docs/Release.md): SHA-256 and Ed25519 signatures, the package manifest and its verification
// (tampered, unsigned, untrusted, extra and missing files, links, unsafe paths), the versioned installer (install,
// update, explicit rollback, automatic rollback after a failed health check, a refused tampered update, an interrupted
// update's leftovers, .tar.gz packages), key rotation / revocation, update feeds (versions, signatures, downgrades,
// replays, the minimum updater version), the crash folder copy with build ids / registers / stack memory, and the
// opt-in crash upload hook with its local test sink.
#include "TestAssertions.h"
#include <Zamin/Core/CrashFolder.h>
#include <Zamin/Core/CrashHandler.h>
#include <Zamin/Core/Log.h>
#include <Zamin/Core/UUID.h>
#include <Zamin/Release/CrashStore.h>
#include <Zamin/Release/ReleaseCrypto.h>
#include <Zamin/Release/ReleaseFeed.h>
#include <Zamin/Release/ReleaseInstaller.h>
#include <Zamin/Release/ReleaseManifest.h>
#include <Zamin/Release/ReleaseTrust.h>

#include <fcntl.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>

using namespace Zamin;
using namespace Zamin::Release;
namespace fs = std::filesystem;

namespace {
    fs::path TempFolder(const char* name)
    {
        const fs::path dir = fs::temp_directory_path() / (std::string("zamin-") + name + "-" + std::to_string((uint64_t)UUID()));
        fs::create_directories(dir);
        return dir;
    }

    void WriteText(const fs::path& file, const std::string& text, bool executable = false)
    {
        fs::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        if (executable)
            ::chmod(file.c_str(), 0755);
    }

    std::string ReadText(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        return text.str();
    }

    bool HasProblem(const VerifyResult& r, const std::string& part)
    {
        return std::any_of(r.Problems.begin(), r.Problems.end(), [&](const std::string& p) { return p.find(part) != std::string::npos; });
    }

    // A small package: a program, a library-like file, a resource; its health check is a script that exits `checkCode`.
    fs::path MakePackage(const fs::path& where, const std::string& version, const fs::path& secretKey, int checkCode = 0)
    {
        const fs::path folder = where / ("pkg-" + version);
        WriteText(folder / "ZaminPlayer", "#!/bin/sh\necho player " + version + "\n", true);
        WriteText(folder / "libZamin.so", "engine " + version);
        WriteText(folder / "Resources/fonts/a.txt", "font");
        WriteText(folder / "health-check.sh", "#!/bin/sh\nexit " + std::to_string(checkCode) + "\n", true);
        Manifest manifest;
        manifest.Version = version;
        manifest.HealthCheck = { "health-check.sh" };
        std::string error;
        CHECK(WriteManifest(folder, manifest, error));
        if (!secretKey.empty())
            CHECK(SignPackage(folder, secretKey, error));
        return folder;
    }

    int RunChild(const std::function<void()>& body)
    {
        std::fflush(stdout);
        std::fflush(stderr);
        const pid_t child = fork();
        if (child == 0)
        {
            rlimit noCore{ 0, 0 };
            setrlimit(RLIMIT_CORE, &noCore);
            const int null = open("/dev/null", O_WRONLY);
            dup2(null, STDERR_FILENO);
            dup2(null, STDOUT_FILENO);
            body();
            _exit(0);
        }
        int status = 0;
        if (child < 0 || waitpid(child, &status, 0) != child)
            return -1;
        return status;
    }

    std::vector<fs::path> FilesIn(const fs::path& dir, const std::string& prefix)
    {
        std::vector<fs::path> files;
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.path().filename().string().starts_with(prefix))
                files.push_back(e.path());
        return files;
    }
}

// ------------------------------------------------------------------ P7 release: signatures, manifest, verification
TEST(ReleaseSha256AndEd25519)
{
    CHECK(InitCrypto());
    // FIPS 180-2 test vectors.
    CHECK(Sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const fs::path dir = TempFolder("release-crypto");
    WriteText(dir / "big.bin", std::string(3 * 1024 * 1024 + 7, 'x'));
    std::string hex;
    uint64_t size = 0;
    CHECK(Sha256File(dir / "big.bin", hex, &size) && size == 3 * 1024 * 1024 + 7 && hex == Sha256Hex(ReadText(dir / "big.bin")));
    CHECK(!Sha256File(dir / "missing", hex));

    const KeyPair keys = GenerateKeyPair();
    CHECK(keys.PublicKey.size() == 32 && keys.SecretKey.size() == 64 && keys.KeyId.size() == 16);
    const std::string signature = SignDetached("the manifest", keys);
    CHECK(signature.size() == 64 && VerifyDetached("the manifest", signature, keys.PublicKey));
    CHECK(!VerifyDetached("the manifesT", signature, keys.PublicKey));
    CHECK(!VerifyDetached("the manifest", signature, GenerateKeyPair().PublicKey));
    std::string flipped = signature;
    flipped[5] ^= 1;
    CHECK(!VerifyDetached("the manifest", flipped, keys.PublicKey));

    // Key files: the secret one 0600 and never overwritten; both read back to the same keys.
    std::string error;
    CHECK(WriteKeyFiles(dir / "keys/release", keys, error));
    struct stat st{};
    CHECK(::stat((dir / "keys/release.key").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(!WriteKeyFiles(dir / "keys/release", GenerateKeyPair(), error) && error.find("refusing") != std::string::npos);
    KeyPair read;
    CHECK(ReadSecretKey(dir / "keys/release.key", read, error) && read.SecretKey == keys.SecretKey && read.PublicKey == keys.PublicKey);
    std::string pub, id;
    CHECK(ReadPublicKey(dir / "keys/release.pub", pub, id, error) && pub == keys.PublicKey && id == keys.KeyId);
    CHECK(!ReadPublicKey(dir / "keys/release.key", pub, id, error)); // a secret key is not a public key file
    std::string bytes;
    CHECK(FromHex("00ff10", bytes) && bytes == std::string("\x00\xff\x10", 3) && ToHex(bytes) == "00ff10" && !FromHex("0g", bytes) && !FromHex("abc", bytes));
    fs::remove_all(dir);
}

TEST(ReleaseManifestVerification)
{
    const fs::path dir = TempFolder("release-manifest");
    std::string error;
    CHECK(WriteKeyFiles(dir / "release", GenerateKeyPair(), error));
    CHECK(WriteKeyFiles(dir / "other", GenerateKeyPair(), error));
    TrustedKey trusted, other;
    CHECK(LoadTrustedKey(dir / "release.pub", trusted, error) && LoadTrustedKey(dir / "other.pub", other, error));

    const fs::path pkg = MakePackage(dir, "1.2.0", dir / "release.key");
    Manifest manifest;
    CHECK(Manifest::FromJson(ReadText(pkg / ManifestFileName), manifest, error));
    CHECK(manifest.Version == "1.2.0" && manifest.Files.size() == 4 && manifest.Files[0].Path == "Resources/fonts/a.txt");
    CHECK(std::any_of(manifest.Files.begin(), manifest.Files.end(), [](const ManifestFile& f) { return f.Path == "ZaminPlayer" && f.Executable; }));
    VerifyResult ok = VerifyPackage(pkg, { trusted });
    CHECK(ok.Ok && ok.Signed && ok.SignatureValid && ok.KeyId == trusted.KeyId && ok.FilesChecked == 4);

    // Not trusted / no keys at all.
    CHECK(!VerifyPackage(pkg, { other }).Ok && HasProblem(VerifyPackage(pkg, { other }), "not trusted"));
    CHECK(!VerifyPackage(pkg, {}).Ok);
    // A changed file, an extra file, a missing file, a lost execute bit.
    WriteText(pkg / "libZamin.so", "engine 1.2.0 patched");
    VerifyResult r = VerifyPackage(pkg, { trusted });
    CHECK(!r.Ok && r.SignatureValid && HasProblem(r, "changed: libZamin.so"));
    CHECK(VerifyPackage(pkg, { trusted }, { .SignatureOnly = true }).Ok); // the quick launch check sees the signature only
    WriteText(pkg / "libZamin.so", "engine 1.2.0");
    WriteText(pkg / "Resources/evil.sh", "rm -rf ~");
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "not part of the release: Resources/evil.sh"));
    fs::remove(pkg / "Resources/evil.sh");
    fs::rename(pkg / "Resources/fonts/a.txt", dir / "a.txt");
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "missing: Resources/fonts/a.txt"));
    fs::rename(dir / "a.txt", pkg / "Resources/fonts/a.txt");
    ::chmod((pkg / "ZaminPlayer").c_str(), 0644);
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "not executable: ZaminPlayer"));
    ::chmod((pkg / "ZaminPlayer").c_str(), 0755);
    fs::create_symlink("/etc/passwd", pkg / "Resources/link");
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "symbolic link"));
    Manifest withLink;
    CHECK(!BuildManifest(pkg, withLink, error) && error.find("symbolic links") != std::string::npos);
    fs::remove(pkg / "Resources/link");
    CHECK(VerifyPackage(pkg, { trusted }).Ok);

    // The manifest edited after signing (a hash swapped in for a changed file): the signature no longer matches.
    std::string text = ReadText(pkg / ManifestFileName);
    const std::string original = text;
    text.replace(text.find("\"1.2.0\""), 7, "\"1.2.1\"");
    WriteText(pkg / ManifestFileName, text);
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "does not match the manifest"));
    WriteText(pkg / ManifestFileName, original);
    // Unsigned: refused unless explicitly allowed (a developer's look at a build folder; never the installer).
    fs::rename(pkg / SignatureFileName, dir / "sig");
    CHECK(!VerifyPackage(pkg, { trusted }).Ok && HasProblem(VerifyPackage(pkg, { trusted }), "not signed"));
    CHECK(VerifyPackage(pkg, { trusted }, { .AllowUnsigned = true }).Ok);
    fs::rename(dir / "sig", pkg / SignatureFileName);
    WriteText(pkg / SignatureFileName, "garbage");
    CHECK(HasProblem(VerifyPackage(pkg, { trusted }), "damaged"));

    // Paths that would leave the package.
    for (const char* bad : { "", "/etc/passwd", "../x", "a/../../b", "a//b", "a/./b", "a/", "a\\b" })
        CHECK(!IsSafeRelativePath(bad));
    for (const char* good : { "a", "a/b", "Resources/fonts/x.ttf", "..a", "a..b" })
        CHECK(IsSafeRelativePath(good));
    Manifest parsed;
    CHECK(!Manifest::FromJson(R"({"Format":1,"Product":"Zamin Engine","Version":"1","Platform":"linux-x86_64","Files":[{"Path":"../x","Size":1,"Sha256":"00"}]})", parsed, error));
    CHECK(!Manifest::FromJson(R"({"Format":2,"Product":"Zamin Engine","Version":"1","Platform":"linux-x86_64","Files":[]})", parsed, error));
    CHECK(!Manifest::FromJson("{not json", parsed, error));
    fs::remove_all(dir);
}

// ------------------------------------------------------------------ P7 release: install, update, rollback
TEST(ReleaseInstallUpdateRollback)
{
    const fs::path dir = TempFolder("release-install");
    const fs::path root = dir / "root";
    std::string error;
    CHECK(WriteKeyFiles(dir / "release", GenerateKeyPair(), error));
    CHECK(WriteKeyFiles(dir / "attacker", GenerateKeyPair(), error));
    InstallOptions options;
    options.Root = root;

    // No trusted key yet: refused, nothing written as current.
    const fs::path v1 = MakePackage(dir, "1.0.0", dir / "release.key");
    InstallResult r = Install(v1, options);
    CHECK(!r.Ok && r.Refused && !fs::exists(root / "current"));
    // The first install with --trust.
    options.TrustKey = dir / "release.pub";
    r = Install(v1, options);
    CHECK(r.Ok && r.Current == "1.0.0" && r.Previous.empty());
    CHECK(fs::is_symlink(root / "current") && fs::read_symlink(root / "current") == fs::path("versions/1.0.0"));
    CHECK(ReadText(root / "current/libZamin.so") == "engine 1.0.0" && fs::exists(root / "bin/zamin-player"));
    CHECK(VerifyInstalled(root).Ok);
    options.TrustKey.clear();

    // Update to 2.0.0: current moves, previous keeps 1.0.0.
    r = Install(MakePackage(dir, "2.0.0", dir / "release.key"), options);
    CHECK(r.Ok && r.Previous == "1.0.0" && r.Current == "2.0.0");
    RootStatus status = GetStatus(root);
    CHECK(status.Current == "2.0.0" && status.Previous == "1.0.0" && status.Versions.size() == 2 && status.Keys.size() == 1);

    // Explicit rollback, and rolling back again returns.
    r = Rollback(root);
    CHECK(r.Ok && r.Current == "1.0.0" && GetStatus(root).Previous == "2.0.0" && ReadText(root / "current/libZamin.so") == "engine 1.0.0");
    r = Rollback(root);
    CHECK(r.Ok && r.Current == "2.0.0");

    // A signed update whose health check fails: switched to, then rolled back at once; the broken version moved aside.
    r = Install(MakePackage(dir, "3.0.0", dir / "release.key", 7), options);
    CHECK(!r.Ok && r.RolledBack && r.Current == "2.0.0" && r.Message.find("rolled back to 2.0.0") != std::string::npos);
    CHECK(fs::read_symlink(root / "current") == fs::path("versions/2.0.0") && !fs::exists(root / "versions/3.0.0"));
    CHECK(FilesIn(root / "versions", "3.0.0.failed-").size() == 1);
    status = GetStatus(root);
    CHECK(status.Current == "2.0.0" && std::any_of(status.Versions.begin(), status.Versions.end(), [](const InstalledVersion& v) { return v.Failed; }));

    // A tampered update (a file changed after signing), an unsigned one, one signed by another key: refused, nothing changes.
    const fs::path v4 = MakePackage(dir, "4.0.0", dir / "release.key");
    WriteText(v4 / "libZamin.so", "trojan");
    r = Install(v4, options);
    CHECK(!r.Ok && r.Refused && r.Current == "2.0.0" && !fs::exists(root / "versions/4.0.0"));
    CHECK(Install(MakePackage(dir, "5.0.0", {}), options).Refused);
    CHECK(Install(MakePackage(dir, "6.0.0", dir / "attacker.key"), options).Refused);
    CHECK(GetStatus(root).Current == "2.0.0" && FilesIn(root / "versions", ".staging-").empty());
    CHECK(ReadText(root / "install.log").find("REFUSED") != std::string::npos && ReadText(root / "install.log").find("ROLLBACK 3.0.0") != std::string::npos);

    // An installed version changed on disk afterwards: VerifyInstalled and a rollback to it refuse it.
    WriteText(root / "versions/1.0.0/libZamin.so", "changed later");
    CHECK(!VerifyPackage(root / "versions/1.0.0", LoadTrustedKeys(root / "trusted-keys")).Ok);
    CHECK(GetStatus(root).Previous == "1.0.0" && Rollback(root).Refused && GetStatus(root).Current == "2.0.0");

    // An interrupted update's staging folder is removed by the next install; a .tar.gz package with a top folder works.
    fs::create_directories(root / "versions/.staging-123-x/package");
    CHECK(GetStatus(root).StaleStaging.size() == 1);
    const fs::path v7 = MakePackage(dir, "7.0.0", dir / "release.key");
    const fs::path archive = dir / "Zamin-7.0.0.tar.gz";
    CHECK(std::system(("tar -czf '" + archive.string() + "' -C '" + dir.string() + "' pkg-7.0.0").c_str()) == 0);
    r = Install(archive, options);
    CHECK(r.Ok && r.Current == "7.0.0" && GetStatus(root).StaleStaging.empty());
    // An archive with a symbolic link (that could point the unpack outside): refused before unpacking.
    fs::create_symlink("/etc", v7 / "escape");
    CHECK(std::system(("tar -czf '" + (dir / "evil.tar.gz").string() + "' -C '" + dir.string() + "' pkg-7.0.0").c_str()) == 0);
    r = Install(dir / "evil.tar.gz", options);
    CHECK(r.Refused && r.Message.find("other than files and folders") != std::string::npos && GetStatus(root).Current == "7.0.0");
    // The same version again: nothing to do.
    CHECK(Install(archive, options).Ok);
    // Only `Keep` versions stay (current and previous always).
    options.Keep = 2;
    CHECK(Install(MakePackage(dir, "8.0.0", dir / "release.key"), options).Ok);
    status = GetStatus(root);
    size_t kept = 0;
    for (const InstalledVersion& v : status.Versions)
        kept += v.Failed ? 0 : 1;
    CHECK(kept == 2 && status.Current == "8.0.0" && status.Previous == "7.0.0");
    fs::remove_all(dir);
}

// ------------------------------------------------------------------ P7 release: the crash folder and the opt-in upload hook
TEST(CrashFolderReportsWithBuildIdAndRegisters)
{
    const fs::path dir = TempFolder("crash-folder");
    const std::string engineId = CrashFolder::GetEngineBuildId();
    CHECK(engineId.size() == 40 && engineId.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(!CrashFolder::GetProgramBuildId().empty());
    {
        // The default folder rule.
        const char* old = std::getenv("ZAMIN_CRASH_DIR");
        const std::string saved = old ? old : "";
        ::setenv("ZAMIN_CRASH_DIR", (dir / "env").c_str(), 1);
        CHECK(CrashFolder::GetDefault() == dir / "env");
        ::unsetenv("ZAMIN_CRASH_DIR");
        CHECK(CrashFolder::GetDefault().string().ends_with("zamin/crashes"));
        if (old)
            ::setenv("ZAMIN_CRASH_DIR", saved.c_str(), 1);
    }

    const int status = RunChild([&] {
        CrashFolder::SetDirectory(dir / "crashes");
        CrashHandlerSettings settings;
        settings.ReportDirectory = dir / "logs";
        settings.Application = "Release Test";
        settings.Product = "Crashing Game";
        settings.Version = "3.1.4";
        settings.ShowDialog = false;
        Log::SetMinLevel(LogLevel::Trace);
        Log::SetTerminalOutput(false);
        CrashHandler::Install(settings);
        ZM_INFO("release crash marker");
        volatile int* volatile invalid = reinterpret_cast<volatile int*>((uintptr_t)16);
        *invalid = 1;
    });
    CHECK(status != -1 && WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    const std::vector<fs::path> logs = FilesIn(dir / "logs", "crash-");
    const std::vector<fs::path> copies = FilesIn(dir / "crashes", "crash-");
    CHECK(logs.size() == 1 && copies.size() == 1);
    if (logs.size() != 1 || copies.size() != 1)
        return;
    CHECK(copies[0].filename().string().ends_with("-release-test.txt"));
    const std::string text = ReadText(copies[0]);
    CHECK(text == ReadText(logs[0]));
    CHECK(text.find("Report format: 2\n") != std::string::npos && text.find("Build ID: " + engineId + "\n") != std::string::npos);
    CHECK(text.find("Program build ID: ") != std::string::npos && text.find("System: ") != std::string::npos && text.find("glibc ") != std::string::npos);
    CHECK(text.find("--- Registers (x86-64) ---\nrip 0x") != std::string::npos);
    CHECK(text.find("--- Stack memory (256 bytes at rsp) ---\n0x") != std::string::npos && text.find("--- Code at rip (32 bytes) ---") != std::string::npos);
    CHECK(text.find("release crash marker") != std::string::npos);
    if (text.find("release crash marker") == std::string::npos)
        std::printf("%s\n", text.c_str());

    const std::vector<CrashRecord> records = ListCrashReports(dir / "crashes");
    CHECK(records.size() == 1);
    if (records.size() == 1)
    {
        const CrashRecord& c = records[0];
        CHECK(c.Program == "Release Test" && c.Product == "Crashing Game" && c.Version == "3.1.4" && c.BuildId == engineId);
        CHECK(c.Reason.starts_with("SIGSEGV") && !c.Backtrace.empty() && !c.LastLog.empty() && !c.Submitted && !c.System.empty());
        CHECK(!CrashLocation(c).empty() && CrashLocation(c).find("CrashHandler") == std::string::npos);
    }
    // Not a report / an empty folder.
    WriteText(dir / "crashes/crash-not-a-report.txt", "hello");
    CHECK(ListCrashReports(dir / "crashes").size() == 1 && ListCrashReports(dir / "nothing").empty());
    fs::remove_all(dir);
}

TEST(CrashUploadIsOptInWithLocalSink)
{
    const fs::path dir = TempFolder("crash-upload");
    ::setenv("ZAMIN_TELEMETRY_CONFIG", (dir / "config/crash-telemetry.json").c_str(), 1);
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "/nonexistent-home";
    WriteText(dir / "crashes/crash-2026-12-03_10-00-00-zamin-editor.txt",
              "=== Zamin crash report ===\nProgram: Zamin Editor\nEngine: Zamin Engine 0.1.0\nReason: SIGSEGV - x\nLog file: " + home +
                  "/.local/share/zamin/editor/logs/latest.log\n\n--- Backtrace ---\nZaminEditor(main+0x1) [0x1]\n");
    WriteText(dir / "crashes/crash-2026-12-02_10-00-00-zamin-player.txt", "=== Zamin crash report ===\nProgram: Zamin Player\nReason: SIGABRT\n");

    // Off by default: nothing is offered, not even with a sink.
    TelemetrySettings settings = LoadTelemetrySettings();
    CHECK(!settings.UploadEnabled);
    LocalFolderSink sink(dir / "sink");
    SubmitResult result = SubmitPendingCrashReports(dir / "crashes", settings, &sink);
    CHECK(result.Disabled && result.Submitted == 0 && !fs::exists(dir / "sink"));
    // Consent saved and read back; without a sink still nothing.
    settings.UploadEnabled = true;
    settings.ChangedAt = "2026-12-03T10:00:00Z";
    CHECK(SaveTelemetrySettings(settings));
    CHECK(LoadTelemetrySettings().UploadEnabled && LoadTelemetrySettings().ChangedAt == "2026-12-03T10:00:00Z");
    CHECK(SubmitPendingCrashReports(dir / "crashes", LoadTelemetrySettings(), nullptr).Disabled);
    CHECK(GetCrashUploadSink() == nullptr); // no sink is registered by the engine itself
    // With consent and the local sink: both offered once, the home folder scrubbed, marked submitted.
    result = SubmitPendingCrashReports(dir / "crashes", LoadTelemetrySettings(), &sink);
    CHECK(!result.Disabled && result.Submitted == 2 && result.Failed == 0);
    const std::string sent = ReadText(dir / "sink/crash-2026-12-03_10-00-00-zamin-editor.txt");
    CHECK(sent.find("Log file: ~/.local/share/zamin/editor/logs/latest.log") != std::string::npos);
    CHECK(home.size() < 2 || sent.find(home + "/") == std::string::npos);
    result = SubmitPendingCrashReports(dir / "crashes", LoadTelemetrySettings(), &sink);
    CHECK(result.Submitted == 0 && result.AlreadySubmitted == 2 && ListCrashReports(dir / "crashes")[0].Submitted);
    // A damaged settings file is no consent.
    WriteText(dir / "config/crash-telemetry.json", "{ \"UploadEnabled\": \"yes\" }");
    CHECK(!LoadTelemetrySettings().UploadEnabled);
    WriteText(dir / "config/crash-telemetry.json", "{ broken");
    CHECK(!LoadTelemetrySettings().UploadEnabled);
    // Scrubbing: the home folder anywhere, the user name only as a whole word.
    CHECK(ScrubReport("/home/ann/x and /home/ann", "/home/ann/", "ann") == "~/x and ~");
    CHECK(ScrubReport("user ann, annotation, ann-b, joann", "/nowhere", "ann") == "user <user>, annotation, ann-b, joann");
    ::unsetenv("ZAMIN_TELEMETRY_CONFIG");
    fs::remove_all(dir);
}

// ------------------------------------------------------------------ P7 v2: key rotation / revocation, update feeds
TEST(ReleaseKeyRotationAndRevocation)
{
    const fs::path dir = TempFolder("release-keys");
    std::string error, message;
    for (const char* name : { "a", "b", "x" })
        CHECK(WriteKeyFiles(dir / name, GenerateKeyPair(), error));
    TrustedKey a, b, x;
    CHECK(LoadTrustedKey(dir / "a.pub", a, error) && LoadTrustedKey(dir / "b.pub", b, error) && LoadTrustedKey(dir / "x.pub", x, error));
    const fs::path store = dir / "root/trusted-keys";
    fs::create_directories(store);
    fs::copy_file(dir / "a.pub", store / (a.KeyId + ".pub"));

    // A -> B, signed by A: accepted and kept; signed by X claiming A: refused.
    CHECK(MakeKeyRotation(dir / "a.key", dir / "b.pub", "rotation", dir / "a-b.json", error));
    nlohmann::json statement;
    CHECK(ReadJsonFile(dir / "a-b.json", statement, error));
    TrustStore trust = LoadTrustStore(store);
    CHECK(trust.Active().size() == 1);
    nlohmann::json forged = statement;
    forged["Statement"]["NewPublicKey"] = ToHex(x.PublicKey);
    forged["Statement"]["NewKey"] = x.KeyId;
    CHECK(!ApplyKeyRotation(trust, forged, true, message) && message.find("does not match") != std::string::npos);
    CHECK(ApplyKeyRotation(trust, statement, true, message) && trust.IsActive(b.KeyId));
    trust = LoadTrustStore(store);
    CHECK(trust.Active().size() == 2 && trust.Rotations.size() == 1 && trust.Rotations[0].OldKeyId == a.KeyId);
    CHECK(MakeKeyRotation(dir / "x.key", dir / "a.pub", "", dir / "x-a.json", error));
    CHECK(ReadJsonFile(dir / "x-a.json", statement, error));
    CHECK(!ApplyKeyRotation(trust, statement, true, message) && message.find("not trusted") != std::string::npos);
    // A signature made for one kind of file is not valid for another (the context line).
    CHECK(SigningMessage("feed", "{}") != SigningMessage("key-rotation", "{}"));

    // B revokes A: a package signed by A is refused with the reason; a lower serial later is refused.
    RevocationList list;
    list.Serial = 3;
    list.Keys.push_back({ a.KeyId, "compromised", {} });
    CHECK(MakeRevocationList(dir / "b.key", list, dir / "revoke-3.json", error));
    CHECK(ReadJsonFile(dir / "revoke-3.json", statement, error));
    CHECK(ApplyRevocationList(trust, statement, true, message) && !trust.IsActive(a.KeyId) && trust.IsActive(b.KeyId));
    trust = LoadTrustStore(store);
    CHECK(trust.RevocationSerial == 3 && trust.Revoked.at(a.KeyId) == "compromised" && trust.Active().size() == 1);
    const fs::path pkg = MakePackage(dir, "1.0.0", dir / "a.key");
    VerifyResult verified = VerifyPackage(pkg, trust.Active(), trust.MakeVerifyOptions());
    CHECK(!verified.Ok && HasProblem(verified, "signed by the revoked key " + a.KeyId + " (compromised)"));
    list.Serial = 2;
    list.Keys = { { x.KeyId, "", {} } };
    CHECK(MakeRevocationList(dir / "b.key", list, dir / "revoke-2.json", error));
    CHECK(ReadJsonFile(dir / "revoke-2.json", statement, error));
    CHECK(!ApplyRevocationList(trust, statement, true, message) && message.find("older") != std::string::npos);
    // A revoked key's rotation statements are refused too.
    CHECK(MakeKeyRotation(dir / "a.key", dir / "x.pub", "", dir / "a-x.json", error));
    CHECK(ReadJsonFile(dir / "a-x.json", statement, error));
    CHECK(!ApplyKeyRotation(trust, statement, true, message) && message.find("revoked") != std::string::npos);
    fs::remove_all(dir);
}

TEST(ReleaseUpdateFeedFromFile)
{
    CHECK(CompareVersions("0.10.0", "0.9.9") > 0 && CompareVersions("1.0", "1.0.0") == 0 && CompareVersions("1.0.0-rc1", "1.0.0") < 0);
    CHECK(CompareVersions("0.1.2", "0.1.10") < 0 && CompareVersions("2.0.0", "10.0.0") < 0);
    CHECK(ResolveUrl("http://h:8/a/feed.json", "p.tar.gz") == "http://h:8/a/p.tar.gz");
    CHECK(ResolveUrl("http://h:8/a/feed.json", "/b/p.tar.gz") == "http://h:8/b/p.tar.gz");
    CHECK(ResolveUrl("/srv/feed.json", "p.tar.gz") == "/srv/p.tar.gz" && ResolveUrl("/srv/feed.json", "https://x/p") == "https://x/p");

    const fs::path dir = TempFolder("release-feed");
    std::string error;
    CHECK(WriteKeyFiles(dir / "release", GenerateKeyPair(), error));
    CHECK(WriteKeyFiles(dir / "attacker", GenerateKeyPair(), error));
    const fs::path root = dir / "root";
    InstallOptions options;
    options.Root = root;
    options.TrustKey = dir / "release.pub";
    CHECK(Install(MakePackage(dir, "1.0.0", dir / "release.key"), options).Ok);
    options.TrustKey.clear();
    // Packages as .tar.gz next to the feed.
    auto archive = [&](const std::string& version) {
        const fs::path folder = MakePackage(dir / "src", version, dir / "release.key");
        const fs::path out = dir / "site" / ("Zamin-" + version + ".tar.gz");
        fs::create_directories(out.parent_path());
        CHECK(RunCommand({ "tar", "-czf", out.string(), "-C", folder.parent_path().string(), folder.filename().string() }, dir, dir / "tar.log", 60) == 0);
        return out;
    };
    const fs::path feedFile = dir / "site/feed.json";
    auto publish = [&](int serial, const std::vector<std::string>& versions, const fs::path& key, const std::string& minimum = {}) {
        Feed feed;
        feed.Serial = serial;
        feed.MinimumUpdaterVersion = minimum;
        for (const std::string& v : versions)
        {
            FeedRelease r;
            CHECK(DescribePackage(archive(v), "", r, error));
            CHECK(r.Version == v && r.Size > 0 && r.Sha256.size() == 64);
            feed.Releases.push_back(r);
        }
        CHECK(WriteSignedFeed(feed, key, feedFile, error));
    };
    UpdateOptions update;
    update.Feed = feedFile.string();

    publish(2, { "1.0.0", "2.0.0" }, dir / "release.key");
    UpdateCheck check = CheckForUpdate(root, update);
    CHECK(check.Ok && check.Available && check.Newest.Version == "2.0.0" && check.Current == "1.0.0");
    Feed parsed;
    std::ifstream in(feedFile);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(Feed::FromJson(text.str(), parsed, error) && parsed.Serial == 2 && parsed.Releases.size() == 2 && parsed.Newest()->Version == "2.0.0");
    InstallResult r = UpdateFromFeed(root, options, update);
    CHECK(r.Ok && r.Current == "2.0.0" && GetStatus(root).Current == "2.0.0");

    // A wrong key; a downgrade; a replayed (older) feed; a feed for a newer updater: refused, nothing changed.
    publish(3, { "3.0.0" }, dir / "attacker.key");
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Refused && r.Message.find("not trusted") != std::string::npos && GetStatus(root).Current == "2.0.0");
    publish(3, { "1.0.0" }, dir / "release.key");
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Refused && r.Message.find("downgrade") != std::string::npos);
    update.AllowDowngrade = true;
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Ok && GetStatus(root).Current == "1.0.0");
    update.AllowDowngrade = false;
    publish(1, { "2.0.0" }, dir / "release.key");
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Refused && r.Message.find("older than the one used last") != std::string::npos);
    publish(4, { "2.0.0" }, dir / "release.key", "999.0");
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Refused && r.Message.find("older than the feed needs") != std::string::npos && GetStatus(root).Current == "1.0.0");
    // A release whose file does not match the feed: refused before anything is installed.
    publish(5, { "4.0.0" }, dir / "release.key");
    WriteText(dir / "site/Zamin-4.0.0.tar.gz", "not the package");
    r = UpdateFromFeed(root, options, update);
    CHECK(r.Refused && !fs::exists(root / "versions/4.0.0"));
    fs::remove_all(dir);
}
