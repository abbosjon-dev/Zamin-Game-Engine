#include "Zamin/Release/ReleaseInstaller.h"

#include "Zamin/Release/ReleaseTrust.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

extern char** environ;

namespace Zamin::Release {

    namespace fs = std::filesystem;

    namespace {
        std::string Now(bool forFile)
        {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            gmtime_r(&t, &tm);
            char text[32];
            std::strftime(text, sizeof(text), forFile ? "%Y%m%d-%H%M%S" : "%Y-%m-%dT%H:%M:%SZ", &tm);
            return text;
        }

        void Log(const fs::path& root, const std::string& line)
        {
            std::ofstream out(root / "install.log", std::ios::app);
            out << Now(false) << " " << line << "\n";
        }

        // An exclusive lock on the root for the whole operation (two updaters never interleave).
        struct RootLock
        {
            int Fd = -1;
            explicit RootLock(const fs::path& root)
            {
                Fd = ::open((root / ".lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
                if (Fd >= 0 && ::flock(Fd, LOCK_EX) != 0)
                {
                    ::close(Fd);
                    Fd = -1;
                }
            }
            ~RootLock()
            {
                if (Fd >= 0)
                    ::close(Fd);
            }
        };

        // "versions/0.1.0" -> "0.1.0"; "" when the link is missing or does not point into versions/.
        std::string LinkVersion(const fs::path& link)
        {
            std::error_code ec;
            if (!fs::is_symlink(link, ec))
                return {};
            const fs::path target = fs::read_symlink(link, ec);
            if (ec || target.parent_path() != "versions" || !fs::is_directory(link.parent_path() / target, ec))
                return {};
            return target.filename().string();
        }

        bool ValidVersionName(const std::string& v)
        {
            return !v.empty() && v.front() != '.' && v.find('/') == std::string::npos && v.find(".failed-") == std::string::npos && v.size() < 128;
        }

        std::string ReadText(const fs::path& file)
        {
            std::ifstream in(file);
            std::ostringstream text;
            text << in.rdbuf();
            return text.str();
        }

        // Unpacks a .tar.gz into `into` after listing it: only regular files and folders, no path that leaves the folder.
        bool Unpack(const fs::path& archive, const fs::path& into, const fs::path& scratch, std::string& error)
        {
            const fs::path listing = scratch / "tar-list.txt";
            if (RunCommand({ "tar", "-tvzf", archive.string() }, into, listing, 600) != 0)
            {
                error = "cannot read the archive " + archive.string() + ": " + ReadText(listing);
                return false;
            }
            std::istringstream types(ReadText(listing));
            std::string line;
            while (std::getline(types, line))
                if (!line.empty() && line[0] != '-' && line[0] != 'd')
                {
                    error = "the archive holds something other than files and folders (links, devices): " + line;
                    return false;
                }
            if (RunCommand({ "tar", "-tzf", archive.string() }, into, listing, 600) != 0)
            {
                error = "cannot read the archive " + archive.string();
                return false;
            }
            std::istringstream names(ReadText(listing));
            while (std::getline(names, line))
            {
                std::string name = line;
                while (name.starts_with("./"))
                    name = name.substr(2);
                while (!name.empty() && name.back() == '/')
                    name.pop_back();
                if (!name.empty() && !IsSafeRelativePath(name))
                {
                    error = "the archive has a path that leaves its folder: " + line;
                    return false;
                }
            }
            if (RunCommand({ "tar", "-xzf", archive.string(), "--no-same-owner", "-C", into.string() }, into, listing, 1800) != 0)
            {
                error = "cannot unpack " + archive.string() + ": " + ReadText(listing);
                return false;
            }
            fs::remove(listing);
            return true;
        }

        // A CPack archive has one top folder ("Zamin-0.1.0-Linux/"): the package is inside it.
        fs::path PackageFolder(const fs::path& unpacked)
        {
            std::error_code ec;
            if (fs::exists(unpacked / ManifestFileName, ec))
                return unpacked;
            std::vector<fs::path> entries;
            for (const auto& e : fs::directory_iterator(unpacked, ec))
                if (e.path().filename() != "tar-list.txt")
                    entries.push_back(e.path());
            if (entries.size() == 1 && fs::is_directory(entries[0], ec) && !fs::is_symlink(entries[0], ec))
                return entries[0];
            return unpacked;
        }

        void WriteLauncher(const fs::path& file, const std::string& program)
        {
            const std::string text = "#!/bin/sh\n"
                                     "# Written by zamin-release: runs " + program + " of the current Zamin Engine version (../current).\n"
                                     "root=\"$(dirname \"$(readlink -f \"$0\")\")/..\"\n"
                                     "exec \"$root/current/" + program + "\" \"$@\"\n";
            if (ReadText(file) == text)
                return;
            std::ofstream out(file, std::ios::trunc);
            out << text;
            out.close();
            ::chmod(file.c_str(), 0755);
        }

        void Prune(const fs::path& root, int keep)
        {
            const std::string current = LinkVersion(root / "current"), previous = LinkVersion(root / "previous");
            std::vector<std::pair<fs::file_time_type, fs::path>> installed, failed;
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(root / "versions", ec))
            {
                const std::string name = e.path().filename().string();
                if (!e.is_directory(ec) || name.starts_with("."))
                    continue;
                if (name.find(".failed-") != std::string::npos)
                    failed.emplace_back(fs::last_write_time(e.path(), ec), e.path());
                else if (name != current && name != previous)
                    installed.emplace_back(fs::last_write_time(e.path(), ec), e.path());
            }
            std::sort(installed.begin(), installed.end());
            std::sort(failed.begin(), failed.end());
            const int others = std::max(0, keep - (current.empty() ? 0 : 1) - (previous.empty() ? 0 : 1));
            while ((int)installed.size() > others)
            {
                fs::remove_all(installed.front().second, ec);
                Log(root, "pruned " + installed.front().second.filename().string());
                installed.erase(installed.begin());
            }
            // The newest failed version stays for a look; older ones go.
            while (failed.size() > 1)
            {
                fs::remove_all(failed.front().second, ec);
                failed.erase(failed.begin());
            }
        }

        void RemoveStaleStaging(const fs::path& root)
        {
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(root / "versions", ec))
                if (e.path().filename().string().starts_with(".staging-"))
                {
                    fs::remove_all(e.path(), ec);
                    Log(root, "removed the leftover of an interrupted update: " + e.path().filename().string());
                }
        }
    }

    bool UnpackPackage(const fs::path& archive, const fs::path& into, fs::path& packageFolder, std::string& error)
    {
        std::error_code ec;
        fs::create_directories(into, ec);
        if (!Unpack(archive, into, into, error))
            return false;
        packageFolder = PackageFolder(into);
        return true;
    }

    bool SwitchLink(const fs::path& link, const fs::path& target, std::string& error)
    {
        const fs::path temporary = link.parent_path() / ("." + link.filename().string() + ".new-" + std::to_string(::getpid()));
        std::error_code ec;
        fs::remove(temporary, ec);
        fs::create_symlink(target, temporary, ec);
        if (ec)
        {
            error = "cannot create the link " + temporary.string() + ": " + ec.message();
            return false;
        }
        if (::rename(temporary.c_str(), link.c_str()) != 0)
        {
            error = "cannot switch " + link.string();
            fs::remove(temporary, ec);
            return false;
        }
        // The rename itself on disk.
        const int dir = ::open(link.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dir >= 0)
        {
            ::fsync(dir);
            ::close(dir);
        }
        return true;
    }

    int RunCommand(const std::vector<std::string>& arguments, const fs::path& workingDirectory, const fs::path& log, int timeoutSeconds)
    {
        if (arguments.empty())
            return -1;
        std::vector<std::string> env;
        auto keep = [&](const char* name, const char* fallback) {
            const char* value = std::getenv(name);
            if (value || fallback)
                env.push_back(std::string(name) + "=" + (value ? value : fallback));
        };
        keep("HOME", "/tmp");
        keep("PATH", "/usr/bin:/bin");
        env.push_back("LANG=C.UTF-8");
        for (const char* name : { "DISPLAY", "WAYLAND_DISPLAY", "XAUTHORITY", "XDG_RUNTIME_DIR", "LIBGL_ALWAYS_SOFTWARE", "GALLIUM_DRIVER" })
            keep(name, nullptr);
        std::vector<char*> argv, envp;
        for (const std::string& a : arguments)
            argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        for (const std::string& e : env)
            envp.push_back(const_cast<char*>(e.c_str()));
        envp.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, log.empty() ? "/dev/null" : log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO);
        posix_spawn_file_actions_addchdir_np(&actions, workingDirectory.c_str());
        pid_t pid = 0;
        // A name without '/' is looked up in PATH (tar); a path is run as it is.
        const int spawned = arguments[0].find('/') == std::string::npos ? posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), envp.data())
                                                                         : posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), envp.data());
        posix_spawn_file_actions_destroy(&actions);
        if (spawned != 0)
            return -1;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        int status = 0;
        while (true)
        {
            const pid_t done = ::waitpid(pid, &status, WNOHANG);
            if (done == pid)
                break;
            if (done < 0 && errno != EINTR)
                return -1;
            if (std::chrono::steady_clock::now() > deadline)
            {
                ::kill(pid, SIGKILL);
                ::waitpid(pid, &status, 0);
                return -2;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        if (WIFEXITED(status))
            return WEXITSTATUS(status);
        return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
    }

    InstallResult Install(const fs::path& package, const InstallOptions& options)
    {
        InstallResult result;
        const fs::path root = options.Root;
        std::error_code ec;
        if (root.empty())
        {
            result.Message = "no install root given";
            return result;
        }
        fs::create_directories(root / "versions", ec);
        fs::create_directories(root / "trusted-keys", ec);
        fs::create_directories(root / "bin", ec);
        RootLock lock(root);
        if (lock.Fd < 0)
        {
            result.Message = "cannot lock the install root " + root.string();
            return result;
        }
        RemoveStaleStaging(root);
        result.Previous = LinkVersion(root / "current");
        const std::string olderPrevious = LinkVersion(root / "previous");

        if (!options.TrustKey.empty())
        {
            TrustedKey key;
            std::string error;
            if (!LoadTrustedKey(options.TrustKey, key, error))
            {
                result.Message = error;
                return result;
            }
            if (LoadTrustStore(root / "trusted-keys").Revoked.contains(key.KeyId))
            {
                result.Refused = true;
                result.Message = "the key " + key.KeyId + " is revoked in " + (root / "trusted-keys").string() + ": not trusting it again";
                return result;
            }
            fs::copy_file(options.TrustKey, root / "trusted-keys" / (key.KeyId + ".pub"), fs::copy_options::overwrite_existing, ec);
        }
        const TrustStore store = LoadTrustStore(root / "trusted-keys");
        const std::vector<TrustedKey> trusted = store.Active();
        const VerifyOptions verifyOptions = store.MakeVerifyOptions();
        auto refuse = [&](std::string message, std::vector<std::string> problems = {}) {
            result.Refused = true;
            result.Message = std::move(message);
            result.Problems = std::move(problems);
            result.Current = LinkVersion(root / "current");
            std::string line = "REFUSED " + package.string() + ": " + result.Message;
            for (const std::string& p : result.Problems)
                line += "; " + p;
            Log(root, line);
            return result;
        };
        if (trusted.empty())
            return refuse("no trusted keys in " + (root / "trusted-keys").string() +
                          (store.Keys.empty() ? std::string(" (give --trust <key.pub> on the first install)") : std::string(" (every key there is revoked)")));

        // ---- unpack / copy into a staging folder, verify there
        const fs::path staging = root / "versions" / (".staging-" + std::to_string(::getpid()) + "-" + Now(true));
        fs::create_directories(staging, ec);
        auto cleanup = [&]() { fs::remove_all(staging, ec); };
        fs::path unpacked = staging / "package";
        fs::create_directories(unpacked, ec);
        if (fs::is_directory(package, ec))
        {
            fs::copy(package, unpacked, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
            if (ec)
            {
                cleanup();
                return refuse("cannot copy the package: " + ec.message());
            }
        }
        else
        {
            std::string error;
            if (!Unpack(package, unpacked, staging, error))
            {
                cleanup();
                return refuse(error);
            }
        }
        const fs::path content = PackageFolder(unpacked);
        VerifyResult verified = VerifyPackage(content, trusted, verifyOptions);
        if (!verified.Ok)
        {
            cleanup();
            return refuse("the package did not verify - nothing was changed", verified.Problems);
        }
        result.Version = verified.Contents.Version;
        if (!ValidVersionName(result.Version))
        {
            cleanup();
            return refuse("unusable version name: " + result.Version);
        }
        const fs::path target = root / "versions" / result.Version;
        if (result.Version == result.Previous)
        {
            cleanup();
            result.Ok = true;
            result.Current = result.Previous;
            result.Message = "version " + result.Version + " is already installed and current";
            return result;
        }
        if (fs::exists(target, ec))
        {
            if (!options.Replace)
            {
                cleanup();
                return refuse("version " + result.Version + " is already installed (not current: `zamin-release rollback` or --replace)");
            }
            fs::remove_all(target, ec);
        }
        if (::rename(content.c_str(), target.c_str()) != 0)
        {
            cleanup();
            return refuse("cannot move the package into " + target.string());
        }
        cleanup();
        ::chmod(target.c_str(), 0755);
        // Verified again where it will run from (nothing changed it on the way).
        verified = VerifyPackage(target, trusted, verifyOptions);
        if (!verified.Ok)
        {
            fs::remove_all(target, ec);
            return refuse("the installed copy did not verify", verified.Problems);
        }

        // ---- switch, then the health check through `current`
        std::string error;
        if (!SwitchLink(root / "current", fs::path("versions") / result.Version, error))
        {
            result.Message = error;
            return result;
        }
        if (!result.Previous.empty())
            SwitchLink(root / "previous", fs::path("versions") / result.Previous, error);
        Log(root, "installed " + result.Version + (result.Previous.empty() ? "" : " (was " + result.Previous + ")") + ", " + verified.Summary());

        const std::vector<std::string>& check = verified.Contents.HealthCheck;
        if (options.HealthCheck && !check.empty())
        {
            std::vector<std::string> command = check;
            command[0] = (root / "current" / check[0]).string();
            const fs::path checkLog = root / "health-check.log";
            const int code = RunCommand(command, root / "current", checkLog, options.HealthCheckTimeoutSeconds);
            if (code != 0)
            {
                // Automatic rollback: back to the version that ran before; the broken one is kept aside for a look.
                const std::string failedName = result.Version + ".failed-" + Now(true);
                result.RolledBack = true;
                result.Problems.push_back("the health check `" + check[0] + "` exited with " +
                                          (code == -2 ? std::string("a timeout") : code == -1 ? std::string("a start failure") : std::to_string(code)) +
                                          " (" + checkLog.string() + ")");
                if (!result.Previous.empty())
                {
                    SwitchLink(root / "current", fs::path("versions") / result.Previous, error);
                    // `previous` back to what it was - the failed version is never a rollback target.
                    if (!olderPrevious.empty() && olderPrevious != result.Version)
                        SwitchLink(root / "previous", fs::path("versions") / olderPrevious, error);
                    else
                        fs::remove(root / "previous", ec);
                }
                else
                    fs::remove(root / "current", ec);
                fs::rename(target, root / "versions" / failedName, ec);
                result.Current = LinkVersion(root / "current");
                result.Message = "version " + result.Version + " failed its health check - " +
                                 (result.Previous.empty() ? std::string("nothing is installed") : "rolled back to " + result.Previous);
                Log(root, "ROLLBACK " + result.Version + " -> " + (result.Previous.empty() ? std::string("none") : result.Previous) + ": " + result.Problems.back());
                return result;
            }
        }
        for (const char* program : { "ZaminEditor", "ZaminPlayer", "zamin-release" })
            if (fs::exists(target / program, ec))
            {
                std::string name = program;
                if (name == "ZaminEditor")
                    name = "zamin-editor";
                else if (name == "ZaminPlayer")
                    name = "zamin-player";
                WriteLauncher(root / "bin" / name, program);
            }
        Prune(root, options.Keep);
        result.Ok = true;
        result.Current = result.Version;
        result.Message = result.Previous.empty() ? "installed " + result.Version : "updated " + result.Previous + " -> " + result.Version;
        return result;
    }

    InstallResult Rollback(const fs::path& root)
    {
        InstallResult result;
        RootLock lock(root);
        result.Previous = LinkVersion(root / "current");
        const std::string target = LinkVersion(root / "previous");
        if (result.Previous.empty())
        {
            result.Message = "nothing is installed in " + root.string();
            return result;
        }
        if (target.empty())
        {
            result.Message = "there is no previous version to roll back to";
            result.Current = result.Previous;
            return result;
        }
        const TrustStore store = LoadTrustStore(root / "trusted-keys");
        const VerifyResult verified = VerifyPackage(root / "versions" / target, store.Active(), store.MakeVerifyOptions());
        if (!verified.Ok)
        {
            result.Refused = true;
            result.Problems = verified.Problems;
            result.Current = result.Previous;
            result.Message = "the previous version " + target + " does not verify any more - not switching to it";
            Log(root, "REFUSED rollback to " + target + ": " + verified.Summary());
            return result;
        }
        std::string error;
        if (!SwitchLink(root / "current", fs::path("versions") / target, error) ||
            !SwitchLink(root / "previous", fs::path("versions") / result.Previous, error))
        {
            result.Message = error;
            return result;
        }
        result.Ok = true;
        result.Version = target;
        result.Current = target;
        result.Message = "rolled back " + result.Previous + " -> " + target;
        Log(root, "rollback " + result.Previous + " -> " + target);
        return result;
    }

    InstallResult SwitchTo(const fs::path& root, const std::string& version)
    {
        InstallResult result;
        RootLock lock(root);
        result.Previous = LinkVersion(root / "current");
        result.Current = result.Previous;
        result.Version = version;
        std::error_code ec;
        if (!ValidVersionName(version) || !fs::is_directory(root / "versions" / version, ec))
        {
            result.Message = "version " + version + " is not installed in " + root.string();
            return result;
        }
        if (version == result.Previous)
        {
            result.Ok = true;
            result.Message = "version " + version + " is already current";
            return result;
        }
        const TrustStore store = LoadTrustStore(root / "trusted-keys");
        const VerifyResult verified = VerifyPackage(root / "versions" / version, store.Active(), store.MakeVerifyOptions());
        if (!verified.Ok)
        {
            result.Refused = true;
            result.Problems = verified.Problems;
            result.Message = "version " + version + " does not verify - not switching to it";
            Log(root, "REFUSED switch to " + version + ": " + verified.Summary());
            return result;
        }
        std::string error;
        if (!SwitchLink(root / "current", fs::path("versions") / version, error) ||
            (!result.Previous.empty() && !SwitchLink(root / "previous", fs::path("versions") / result.Previous, error)))
        {
            result.Message = error;
            return result;
        }
        result.Ok = true;
        result.Current = version;
        result.Message = "switched " + (result.Previous.empty() ? std::string("(none)") : result.Previous) + " -> " + version;
        Log(root, "switch " + (result.Previous.empty() ? std::string("(none)") : result.Previous) + " -> " + version);
        return result;
    }

    RootStatus GetStatus(const fs::path& root)
    {
        RootStatus status;
        status.Current = LinkVersion(root / "current");
        status.Previous = LinkVersion(root / "previous");
        status.Valid = !status.Current.empty();
        std::error_code ec;
        for (const auto& e : fs::directory_iterator(root / "versions", ec))
        {
            const std::string name = e.path().filename().string();
            if (!e.is_directory(ec))
                continue;
            if (name.starts_with(".staging-"))
            {
                status.StaleStaging.push_back(name);
                continue;
            }
            InstalledVersion v;
            v.Version = name;
            v.Current = name == status.Current;
            v.Previous = name == status.Previous;
            v.Failed = name.find(".failed-") != std::string::npos;
            status.Versions.push_back(std::move(v));
        }
        std::sort(status.Versions.begin(), status.Versions.end(), [](const InstalledVersion& a, const InstalledVersion& b) { return a.Version < b.Version; });
        const TrustStore store = LoadTrustStore(root / "trusted-keys");
        status.Keys = store.Active();
        status.Revoked = store.Revoked;
        status.RevocationSerial = store.RevocationSerial;
        for (const KeyRotation& r : store.Rotations)
            status.Rotations.push_back(r.OldKeyId + " -> " + r.NewKeyId);
        return status;
    }

    VerifyResult VerifyInstalled(const fs::path& root, const VerifyOptions& options)
    {
        const std::string current = LinkVersion(root / "current");
        if (current.empty())
        {
            VerifyResult result;
            result.Problems.push_back("nothing is installed in " + root.string());
            return result;
        }
        const TrustStore store = LoadTrustStore(root / "trusted-keys");
        VerifyOptions strict = store.MakeVerifyOptions(options);
        strict.AllowUnsigned = false;
        return VerifyPackage(root / "versions" / current, store.Active(), strict);
    }

}
