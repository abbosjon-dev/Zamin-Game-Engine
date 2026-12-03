#include "Zamin/Release/ReleaseFeed.h"
#include "Zamin/Core/JsonParse.h"

#include "Zamin/Release/ReleaseCrypto.h"

#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

#ifndef ZAMIN_RELEASE_ENGINE_VERSION
#define ZAMIN_RELEASE_ENGINE_VERSION "0.0.0"
#endif

namespace Zamin::Release {

    namespace fs = std::filesystem;
    using ojson = nlohmann::ordered_json;
    using json = nlohmann::json;

    namespace {
        std::string Now()
        {
            const std::time_t t = std::time(nullptr);
            std::tm tm{};
            gmtime_r(&t, &tm);
            char text[32];
            std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &tm);
            return text;
        }

        std::string ReadFile(const fs::path& file, bool* ok = nullptr)
        {
            std::ifstream in(file, std::ios::binary);
            if (ok)
                *ok = (bool)in;
            std::ostringstream text;
            text << in.rdbuf();
            return text.str();
        }

        bool WriteFile(const fs::path& file, const std::string& text)
        {
            std::error_code ec;
            if (!file.parent_path().empty())
                fs::create_directories(file.parent_path(), ec);
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << text;
            return (bool)out;
        }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            return s;
        }

        // ---- versions
        std::vector<std::string> SplitVersion(const std::string& v, std::string& prerelease)
        {
            const size_t dash = v.find('-');
            prerelease = dash == std::string::npos ? std::string() : v.substr(dash + 1);
            const std::string main = v.substr(0, dash);
            std::vector<std::string> parts;
            std::string part;
            for (char c : main)
                if (c == '.')
                {
                    parts.push_back(part);
                    part.clear();
                }
                else
                    part += c;
            parts.push_back(part);
            return parts;
        }

        int ComparePart(const std::string& a, const std::string& b)
        {
            const bool na = !a.empty() && std::all_of(a.begin(), a.end(), ::isdigit), nb = !b.empty() && std::all_of(b.begin(), b.end(), ::isdigit);
            if (na && nb)
            {
                const unsigned long long x = std::strtoull(a.c_str(), nullptr, 10), y = std::strtoull(b.c_str(), nullptr, 10);
                return x < y ? -1 : x > y ? 1 : 0;
            }
            if (na != nb)
                return na ? 1 : -1;
            return a < b ? -1 : a > b ? 1 : 0;
        }

        // ---- http://
        struct ParsedUrl
        {
            std::string Scheme, Host, Port, Path;
        };

        bool ParseUrl(const std::string& url, ParsedUrl& out)
        {
            const size_t colon = url.find("://");
            if (colon == std::string::npos)
                return false;
            out.Scheme = Lower(url.substr(0, colon));
            std::string rest = url.substr(colon + 3);
            const size_t slash = rest.find('/');
            std::string authority = rest.substr(0, slash);
            out.Path = slash == std::string::npos ? "/" : rest.substr(slash);
            if (authority.find('@') != std::string::npos)
                return false; // no credentials in URLs
            if (!authority.empty() && authority.front() == '[')
            {
                const size_t close = authority.find(']');
                if (close == std::string::npos)
                    return false;
                out.Host = authority.substr(1, close - 1);
                out.Port = close + 1 < authority.size() && authority[close + 1] == ':' ? authority.substr(close + 2) : "";
            }
            else
            {
                const size_t portColon = authority.rfind(':');
                out.Host = authority.substr(0, portColon);
                out.Port = portColon == std::string::npos ? "" : authority.substr(portColon + 1);
            }
            if (out.Port.empty())
                out.Port = out.Scheme == "https" ? "443" : "80";
            return !out.Host.empty();
        }

        struct Socket
        {
            int Fd = -1;
            ~Socket()
            {
                if (Fd >= 0)
                    ::close(Fd);
            }
        };

        bool Connect(const ParsedUrl& url, int timeoutSeconds, Socket& socket, std::string& error)
        {
            addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* found = nullptr;
            if (const int code = ::getaddrinfo(url.Host.c_str(), url.Port.c_str(), &hints, &found); code != 0)
            {
                error = "cannot resolve " + url.Host + ": " + ::gai_strerror(code);
                return false;
            }
            timeval timeout{ timeoutSeconds, 0 };
            for (addrinfo* a = found; a; a = a->ai_next)
            {
                const int fd = ::socket(a->ai_family, a->ai_socktype | SOCK_CLOEXEC, a->ai_protocol);
                if (fd < 0)
                    continue;
                ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)); // also bounds connect(2) on Linux
                if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0)
                {
                    socket.Fd = fd;
                    break;
                }
                ::close(fd);
            }
            ::freeaddrinfo(found);
            if (socket.Fd < 0)
                error = "cannot connect to " + url.Host + ":" + url.Port + " (" + std::strerror(errno) + ")";
            return socket.Fd >= 0;
        }

        bool SendAll(int fd, const std::string& data)
        {
            size_t sent = 0;
            while (sent < data.size())
            {
                const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
                if (n <= 0)
                {
                    if (n < 0 && errno == EINTR)
                        continue;
                    return false;
                }
                sent += (size_t)n;
            }
            return true;
        }

        // A buffered reader over the socket: header lines, then the body.
        struct Reader
        {
            int Fd;
            std::string Buffer;
            bool Eof = false, TimedOut = false;

            bool Fill()
            {
                char chunk[65536];
                while (true)
                {
                    const ssize_t n = ::recv(Fd, chunk, sizeof(chunk), 0);
                    if (n > 0)
                    {
                        Buffer.append(chunk, (size_t)n);
                        return true;
                    }
                    if (n < 0 && errno == EINTR)
                        continue;
                    TimedOut = n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
                    Eof = true;
                    return false;
                }
            }

            bool Line(std::string& line)
            {
                while (true)
                {
                    const size_t end = Buffer.find("\r\n");
                    if (end != std::string::npos)
                    {
                        line = Buffer.substr(0, end);
                        Buffer.erase(0, end + 2);
                        return true;
                    }
                    if (Buffer.size() > 65536 || !Fill())
                        return false;
                }
            }
        };

        enum class Transfer { Done, CutOff, Failed, Restart };

        // One GET of `url` from `offset` (Range) appended to `part`. Redirects are followed (up to 5).
        Transfer HttpGet(std::string url, const fs::path& part, uint64_t offset, const FetchOptions& options, FetchResult& result, std::string& error)
        {
            for (int redirect = 0; redirect < 6; redirect++)
            {
                ParsedUrl parsed;
                if (!ParseUrl(url, parsed) || parsed.Scheme != "http")
                {
                    error = "not an http:// URL: " + url;
                    return Transfer::Failed;
                }
                Socket socket;
                if (!Connect(parsed, options.TimeoutSeconds, socket, error))
                    return Transfer::Failed;
                std::string request = "GET " + parsed.Path + " HTTP/1.1\r\nHost: " + parsed.Host + (parsed.Port == "80" ? "" : ":" + parsed.Port) +
                                      "\r\nUser-Agent: zamin-release/" + GetUpdaterVersion() +
                                      "\r\nAccept: */*\r\nAccept-Encoding: identity\r\nConnection: close\r\n";
                if (offset > 0)
                    request += "Range: bytes=" + std::to_string(offset) + "-\r\n";
                request += "\r\n";
                if (!SendAll(socket.Fd, request))
                {
                    error = "cannot send the request to " + parsed.Host;
                    return Transfer::Failed;
                }
                Reader reader{ socket.Fd };
                std::string statusLine;
                if (!reader.Line(statusLine))
                {
                    error = "no answer from " + url + (reader.TimedOut ? " (timed out)" : "");
                    return Transfer::Failed;
                }
                int status = 0;
                if (std::sscanf(statusLine.c_str(), "HTTP/%*d.%*d %d", &status) != 1)
                {
                    error = "not an HTTP answer from " + url;
                    return Transfer::Failed;
                }
                int64_t length = -1;
                bool chunked = false;
                std::string location, contentRange;
                for (std::string line; reader.Line(line) && !line.empty();)
                {
                    const size_t colon = line.find(':');
                    if (colon == std::string::npos)
                        continue;
                    const std::string name = Lower(line.substr(0, colon));
                    std::string value = line.substr(colon + 1);
                    value.erase(0, value.find_first_not_of(" \t"));
                    if (name == "content-length")
                        length = std::strtoll(value.c_str(), nullptr, 10);
                    else if (name == "transfer-encoding" && Lower(value).find("chunked") != std::string::npos)
                        chunked = true;
                    else if (name == "location")
                        location = value;
                    else if (name == "content-range")
                        contentRange = value;
                }
                if (status >= 300 && status < 400 && !location.empty())
                {
                    url = ResolveUrl(url, location);
                    result.FinalUrl = url;
                    continue;
                }
                if (status == 416)
                    return Transfer::Restart; // the range does not fit (a different file now): start again
                if (status != 200 && status != 206)
                {
                    error = "HTTP " + std::to_string(status) + " for " + url;
                    return Transfer::Failed;
                }
                if (offset > 0 && status == 206)
                {
                    // "bytes <start>-<end>/<total>": it must continue where the partial file ends.
                    unsigned long long start = 0;
                    if (std::sscanf(contentRange.c_str(), "bytes %llu-", &start) != 1 || start != offset)
                        return Transfer::Restart;
                    result.Resumed++;
                }
                std::ofstream out(part, std::ios::binary | (status == 206 ? std::ios::app : std::ios::trunc));
                if (!out)
                {
                    error = "cannot write " + part.string();
                    return Transfer::Failed;
                }
                uint64_t have = status == 206 ? offset : 0;
                auto write = [&](const char* data, size_t n) {
                    if (options.ExpectedSize && have + n > options.ExpectedSize)
                        return false;
                    out.write(data, (std::streamsize)n);
                    have += n;
                    result.Bytes += n;
                    if (options.Progress)
                        options.Progress(have, options.ExpectedSize);
                    return true;
                };
                auto tooLarge = [&]() {
                    error = url + " is larger than the " + std::to_string(options.ExpectedSize) + " bytes expected";
                    out.close();
                    std::error_code ec;
                    fs::remove(part, ec);
                    return Transfer::Failed;
                };
                if (chunked)
                {
                    while (true)
                    {
                        std::string sizeLine;
                        if (!reader.Line(sizeLine))
                        {
                            error = url + ": cut off in a chunk header";
                            return Transfer::CutOff;
                        }
                        const uint64_t size = std::strtoull(sizeLine.c_str(), nullptr, 16);
                        if (size == 0)
                            break;
                        while (reader.Buffer.size() < size + 2)
                            if (!reader.Fill())
                            {
                                if (!write(reader.Buffer.data(), std::min<size_t>(reader.Buffer.size(), size)))
                                    return tooLarge();
                                error = url + ": cut off after " + std::to_string(have) + " bytes" + (reader.TimedOut ? " (timed out)" : "");
                                return Transfer::CutOff;
                            }
                        if (!write(reader.Buffer.data(), size))
                            return tooLarge();
                        reader.Buffer.erase(0, size + 2);
                    }
                    return Transfer::Done;
                }
                const uint64_t total = length >= 0 ? (uint64_t)length : 0;
                uint64_t body = 0;
                while (true)
                {
                    if (!reader.Buffer.empty())
                    {
                        size_t n = reader.Buffer.size();
                        if (length >= 0)
                            n = (size_t)std::min<uint64_t>(n, total - body);
                        if (!write(reader.Buffer.data(), n))
                            return tooLarge();
                        body += n;
                        reader.Buffer.erase(0, n);
                    }
                    if (length >= 0 && body >= total)
                        return Transfer::Done;
                    if (!reader.Fill())
                        break;
                }
                out.flush();
                if (length >= 0)
                {
                    error = url + ": cut off after " + std::to_string(have) + " of " + std::to_string(status == 206 ? offset + total : total) + " bytes" +
                            (reader.TimedOut ? " (timed out)" : "");
                    return Transfer::CutOff;
                }
                return reader.TimedOut ? Transfer::CutOff : Transfer::Done;
            }
            error = "too many redirects for " + url;
            return Transfer::Failed;
        }

        std::string LocalPath(const std::string& url)
        {
            if (url.starts_with("file://"))
                return url.substr(7);
            return url;
        }

        bool IsRemote(const std::string& url) { return url.find("://") != std::string::npos && !url.starts_with("file://"); }

        int64_t ReadLastSerial(const fs::path& root, std::string& feed)
        {
            bool ok = false;
            const json j = ParseJson<json>(ReadFile(root / "update-state.json", &ok), false);
            if (!ok || !j.is_object())
                return -1;
            feed = j.value("Feed", "");
            return j.value("Serial", (int64_t)-1);
        }
    }

    int CompareVersions(const std::string& a, const std::string& b)
    {
        std::string preA, preB;
        const std::vector<std::string> x = SplitVersion(a, preA), y = SplitVersion(b, preB);
        for (size_t i = 0; i < std::max(x.size(), y.size()); i++)
            if (const int c = ComparePart(i < x.size() ? x[i] : "0", i < y.size() ? y[i] : "0"); c != 0)
                return c;
        if (preA.empty() != preB.empty())
            return preA.empty() ? 1 : -1;
        return preA < preB ? -1 : preA > preB ? 1 : 0;
    }

    const char* GetUpdaterVersion() { return ZAMIN_RELEASE_ENGINE_VERSION; }

    std::string ResolveUrl(const std::string& base, const std::string& relative)
    {
        if (relative.find("://") != std::string::npos)
            return relative;
        if (!relative.empty() && relative.front() == '/')
        {
            const size_t scheme = base.find("://");
            if (scheme == std::string::npos || base.starts_with("file://"))
                return base.starts_with("file://") ? "file://" + relative : relative;
            const size_t pathStart = base.find('/', scheme + 3);
            return base.substr(0, pathStart) + relative;
        }
        const size_t slash = base.rfind('/');
        const size_t scheme = base.find("://");
        if (slash == std::string::npos || (scheme != std::string::npos && slash < scheme + 3))
            return scheme == std::string::npos ? relative : base + "/" + relative;
        return base.substr(0, slash + 1) + relative;
    }

    // ---------------------------------------------------------------------------------------------------- the feed
    std::string Feed::ToJson() const
    {
        ojson j;
        j["Format"] = Format;
        j["Product"] = Product;
        j["Channel"] = Channel;
        j["Serial"] = Serial;
        j["Published"] = Published;
        j["MinimumUpdaterVersion"] = MinimumUpdaterVersion;
        ojson releases = ojson::array();
        for (const FeedRelease& r : Releases)
        {
            ojson e = { { "Version", r.Version }, { "Platform", r.Platform }, { "Url", r.Url }, { "Size", r.Size }, { "Sha256", r.Sha256 } };
            if (!r.Published.empty())
                e["Published"] = r.Published;
            if (!r.Notes.empty())
                e["Notes"] = r.Notes;
            if (!r.MinimumUpdaterVersion.empty())
                e["MinimumUpdaterVersion"] = r.MinimumUpdaterVersion;
            releases.push_back(std::move(e));
        }
        j["Releases"] = std::move(releases);
        if (!KeyRotations.empty())
            j["KeyRotations"] = ParseJson<ojson>(json(KeyRotations).dump());
        if (!Revocations.empty())
            j["Revocations"] = ParseJson<ojson>(json(Revocations).dump());
        return j.dump(2) + "\n";
    }

    bool Feed::FromJson(const std::string& text, Feed& out, std::string& error)
    {
        const json j = ParseJson<json>(text, false);
        if (j.is_discarded() || !j.is_object())
        {
            error = "the feed is not valid JSON";
            return false;
        }
        try
        {
            out = Feed();
            out.Format = j.at("Format").get<int>();
            if (out.Format != 1)
            {
                error = "unknown feed format " + std::to_string(out.Format);
                return false;
            }
            out.Product = j.at("Product").get<std::string>();
            out.Channel = j.value("Channel", "");
            out.Serial = j.value("Serial", (int64_t)0);
            out.Published = j.value("Published", "");
            out.MinimumUpdaterVersion = j.value("MinimumUpdaterVersion", "");
            for (const json& r : j.at("Releases"))
            {
                FeedRelease release;
                release.Version = r.at("Version").get<std::string>();
                release.Platform = r.value("Platform", "linux-x86_64");
                release.Url = r.at("Url").get<std::string>();
                release.Size = r.at("Size").get<uint64_t>();
                release.Sha256 = Lower(r.at("Sha256").get<std::string>());
                release.Published = r.value("Published", "");
                release.Notes = r.value("Notes", "");
                release.MinimumUpdaterVersion = r.value("MinimumUpdaterVersion", "");
                if (release.Version.empty() || release.Version.find('/') != std::string::npos || release.Version.front() == '.' || release.Sha256.size() != 64)
                {
                    error = "a damaged release entry in the feed: " + release.Version;
                    return false;
                }
                out.Releases.push_back(std::move(release));
            }
            if (j.contains("KeyRotations"))
                for (const json& s : j["KeyRotations"])
                    out.KeyRotations.push_back(s);
            if (j.contains("Revocations"))
                for (const json& s : j["Revocations"])
                    out.Revocations.push_back(s);
        }
        catch (const std::exception& e)
        {
            error = std::string("the feed is damaged: ") + e.what();
            return false;
        }
        return true;
    }

    const FeedRelease* Feed::Newest(const std::string& platform) const
    {
        const FeedRelease* best = nullptr;
        for (const FeedRelease& r : Releases)
            if (r.Platform == platform && (!best || CompareVersions(r.Version, best->Version) > 0))
                best = &r;
        return best;
    }

    const FeedRelease* Feed::Find(const std::string& version, const std::string& platform) const
    {
        for (const FeedRelease& r : Releases)
            if (r.Platform == platform && r.Version == version)
                return &r;
        return nullptr;
    }

    bool WriteSignedFeed(const Feed& feed, const fs::path& secretKeyFile, const fs::path& out, std::string& error)
    {
        KeyPair keys;
        if (!ReadSecretKey(secretKeyFile, keys, error))
            return false;
        const std::string text = feed.ToJson();
        if (!WriteFile(out, text) || !WriteFile(out.string() + FeedSignatureSuffix, MakeSignatureText(SigningMessage("feed", text), keys)))
        {
            error = "cannot write " + out.string();
            return false;
        }
        return true;
    }

    bool DescribePackage(const fs::path& archive, const std::string& urlPrefix, FeedRelease& release, std::string& error)
    {
        std::string pattern = (fs::temp_directory_path() / "zamin-feed.XXXXXX").string();
        const char* made = ::mkdtemp(pattern.data());
        if (!made)
        {
            error = "cannot make a temporary folder";
            return false;
        }
        const fs::path scratch = made;
        std::error_code ec;
        const fs::path listing = scratch / "list.txt";
        std::string member;
        if (RunCommand({ "tar", "-tzf", archive.string() }, scratch, listing, 600) == 0)
        {
            std::istringstream names(ReadFile(listing));
            for (std::string line; std::getline(names, line);)
            {
                std::string name = line;
                while (name.starts_with("./"))
                    name = name.substr(2);
                if ((name == ManifestFileName || (name.ends_with(std::string("/") + ManifestFileName) &&
                                                  std::count(name.begin(), name.end(), '/') == 1)) &&
                    IsSafeRelativePath(name))
                    member = line;
            }
        }
        Manifest manifest;
        bool ok = !member.empty() && RunCommand({ "tar", "-xzf", archive.string(), "-C", scratch.string(), member }, scratch, listing, 600) == 0 &&
                  Manifest::FromJson(ReadFile(scratch / member), manifest, error);
        fs::remove_all(scratch, ec);
        if (!ok)
        {
            if (error.empty())
                error = archive.string() + " is not a release package (no release-manifest.json)";
            return false;
        }
        release.Version = manifest.Version;
        release.Platform = manifest.Platform;
        release.Url = urlPrefix + archive.filename().string();
        release.Published = Now();
        if (!Sha256File(archive, release.Sha256, &release.Size, &error))
            return false;
        return true;
    }

    // ------------------------------------------------------------------------------------------------- transport
    FetchResult Fetch(const std::string& url, const fs::path& destination, const FetchOptions& options)
    {
        FetchResult result;
        result.FinalUrl = url;
        std::error_code ec;
        const fs::path part = destination.string() + ".part";
        if (!destination.parent_path().empty())
            fs::create_directories(destination.parent_path(), ec);
        fs::remove(destination, ec);
        if (!options.Resume)
            fs::remove(part, ec);

        if (!IsRemote(url))
        {
            const fs::path source = LocalPath(url);
            result.Attempts = 1;
            const uint64_t size = fs::file_size(source, ec);
            if (ec)
            {
                result.Error = "cannot read " + source.string();
                return result;
            }
            if (options.ExpectedSize && size != options.ExpectedSize)
            {
                result.Error = source.string() + " has " + std::to_string(size) + " bytes, the feed says " + std::to_string(options.ExpectedSize);
                return result;
            }
            fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec);
            if (ec)
            {
                result.Error = "cannot copy " + source.string() + ": " + ec.message();
                return result;
            }
            result.Bytes = size;
            result.Ok = true;
            return result;
        }

        const bool https = Lower(url).starts_with("https://");
        for (int attempt = 1; attempt <= std::max(1, options.Attempts); attempt++)
        {
            result.Attempts = attempt;
            uint64_t offset = fs::exists(part, ec) ? fs::file_size(part, ec) : 0;
            if (options.ExpectedSize && offset > options.ExpectedSize)
            {
                fs::remove(part, ec);
                offset = 0;
            }
            if (options.ExpectedSize && offset == options.ExpectedSize)
            {
                fs::rename(part, destination, ec);
                result.Ok = !ec;
                return result;
            }
            std::string error;
            Transfer transfer = Transfer::Failed;
            if (https)
            {
                // TLS is the system curl's job (no TLS code in the engine): -C - resumes the partial file.
                const fs::path log = destination.string() + ".curl.log";
                const int code = RunCommand({ "curl", "--fail", "--silent", "--show-error", "--location", "--proto", "=https", "--connect-timeout",
                                              std::to_string(options.TimeoutSeconds), "--speed-time", std::to_string(options.TimeoutSeconds),
                                              "--speed-limit", "1", "-C", "-", "-o", part.string(), url },
                                            destination.parent_path().empty() ? fs::current_path() : destination.parent_path(), log, 3600);
                if (code == -1)
                {
                    result.Error = "https:// needs the curl program (not found): " + url;
                    return result;
                }
                if (offset > 0)
                    result.Resumed++;
                transfer = code == 0 ? Transfer::Done : Transfer::CutOff;
                if (code != 0)
                    error = "curl exited with " + std::to_string(code) + ": " + ReadFile(log);
                fs::remove(log, ec);
            }
            else
                transfer = HttpGet(url, part, offset, options, result, error);
            if (transfer == Transfer::Done)
            {
                const uint64_t size = fs::file_size(part, ec);
                if (!options.ExpectedSize || size == options.ExpectedSize)
                {
                    fs::rename(part, destination, ec);
                    result.Ok = !ec;
                    if (ec)
                        result.Error = "cannot rename " + part.string() + ": " + ec.message();
                    return result;
                }
                error = url + ": " + std::to_string(size) + " bytes, the feed says " + std::to_string(options.ExpectedSize);
                if (size > options.ExpectedSize)
                    fs::remove(part, ec);
            }
            else if (transfer == Transfer::Restart)
            {
                fs::remove(part, ec);
                error = url + ": the server could not continue the partial download - starting again";
            }
            result.Error = error;
            if (attempt < options.Attempts)
                std::this_thread::sleep_for(std::chrono::milliseconds(250 * attempt));
        }
        return result;
    }

    // ---------------------------------------------------------------------------------------------- the updater
    std::string GetConfiguredFeed(const fs::path& root)
    {
        if (const char* env = std::getenv("ZAMIN_UPDATE_FEED"); env && *env)
            return env;
        bool ok = false;
        const json j = ParseJson<json>(ReadFile(root / "update.json", &ok), false);
        return ok && j.is_object() ? j.value("Feed", "") : std::string();
    }

    bool SetConfiguredFeed(const fs::path& root, const std::string& feed, std::string& error)
    {
        std::error_code ec;
        if (feed.empty() || feed == "none")
        {
            fs::remove(root / "update.json", ec);
            return true;
        }
        if (!WriteFile(root / "update.json", ojson{ { "Feed", feed } }.dump(2) + "\n"))
        {
            error = "cannot write " + (root / "update.json").string();
            return false;
        }
        return true;
    }

    UpdateCheck CheckForUpdate(const fs::path& root, const UpdateOptions& options)
    {
        UpdateCheck check;
        const std::string feedUrl = options.Feed.empty() ? GetConfiguredFeed(root) : options.Feed;
        check.Current = GetStatus(root).Current;
        if (feedUrl.empty())
        {
            check.Message = "no update feed is configured (zamin-release set-feed --root R <url>, or --feed)";
            return check;
        }
        std::error_code ec;
        fs::create_directories(root / "downloads", ec);
        const std::string tag = std::to_string(::getpid()) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const fs::path feedFile = root / "downloads" / ("feed-" + tag + ".json"), sigFile = feedFile.string() + FeedSignatureSuffix;
        FetchOptions fetch = options.Fetch;
        fetch.ExpectedSize = 0;
        fetch.Resume = false;
        fetch.Attempts = std::min(fetch.Attempts, 3);
        auto fail = [&](const std::string& message) {
            fs::remove(feedFile, ec);
            fs::remove(sigFile, ec);
            check.Message = message;
            return check;
        };
        if (const FetchResult r = Fetch(feedUrl, feedFile, fetch); !r.Ok)
            return fail("cannot fetch the update feed: " + r.Error);
        else
            check.FeedUrl = r.FinalUrl;
        if (const FetchResult r = Fetch(feedUrl + FeedSignatureSuffix, sigFile, fetch); !r.Ok)
            return fail("the update feed has no signature (" + feedUrl + FeedSignatureSuffix + "): " + r.Error);
        const std::string text = ReadFile(feedFile), sigText = ReadFile(sigFile);
        fs::remove(feedFile, ec);
        fs::remove(sigFile, ec);
        std::string error;
        if (!Feed::FromJson(text, check.Contents, error))
            return fail(error);

        // The feed's own trust statements first (each one verifies on its own), then the feed's signature.
        TrustStore store = LoadTrustStore(root / "trusted-keys");
        if (!options.ExtraTrustKey.empty())
        {
            TrustedKey key;
            if (LoadTrustedKey(options.ExtraTrustKey, key, error) && !store.Find(key.KeyId))
                store.Keys.push_back(key);
        }
        for (const json& list : check.Contents.Revocations)
        {
            std::string message;
            const int before = store.RevocationSerial;
            const bool applied = ApplyRevocationList(store, list, false, message);
            if (!applied)
                check.TrustChanges.push_back("ignored: " + message);
            else if (store.RevocationSerial != before)
                check.TrustChanges.push_back(message);
        }
        for (const json& rotation : check.Contents.KeyRotations)
        {
            std::string message;
            const size_t before = store.Keys.size();
            if (!ApplyKeyRotation(store, rotation, false, message))
                check.TrustChanges.push_back("ignored: " + message);
            else if (store.Keys.size() != before)
                check.TrustChanges.push_back(message);
        }
        std::string signature;
        if (!ParseSignatureText(sigText, check.FeedKeyId, signature))
            return fail("the update feed's signature file is damaged");
        if (const auto revoked = store.Revoked.find(check.FeedKeyId); revoked != store.Revoked.end())
            return fail("the update feed is signed by the revoked key " + check.FeedKeyId + (revoked->second.empty() ? "" : " (" + revoked->second + ")"));
        const TrustedKey* key = store.Find(check.FeedKeyId);
        if (!key)
            return fail("the update feed is signed by a key that is not trusted (" + check.FeedKeyId + ")");
        if (!VerifyDetached(SigningMessage("feed", text), signature, key->PublicKey))
            return fail("the update feed's signature does not match it (changed after signing)");
        if (check.Contents.Product != "Zamin Engine")
            return fail("the feed is for " + check.Contents.Product + ", not Zamin Engine");
        std::string lastFeed;
        const int64_t lastSerial = ReadLastSerial(root, lastFeed);
        if (lastSerial >= 0 && check.Contents.Serial < lastSerial && !options.AllowDowngrade)
            return fail("the update feed is older than the one used last (serial " + std::to_string(check.Contents.Serial) + " < " +
                        std::to_string(lastSerial) + "): a replayed feed is refused (--allow-downgrade accepts it)");

        check.Ok = true;
        const FeedRelease* newest = check.Contents.Newest();
        if (newest)
            check.Newest = *newest;
        check.Available = newest && (check.Current.empty() || CompareVersions(newest->Version, check.Current) > 0);
        const std::string channel = check.Contents.Channel.empty() ? std::string() : ", channel " + check.Contents.Channel;
        if (!newest)
            check.Message = "the feed offers no version for linux-x86_64" + channel;
        else if (check.Available)
            check.Message = "update available: " + newest->Version + " (current " + (check.Current.empty() ? std::string("none") : check.Current) + channel + ")";
        else
            check.Message = "up to date: " + (check.Current.empty() ? std::string("none") : check.Current) + " (newest in the feed " + newest->Version + channel + ")";
        return check;
    }

    InstallResult UpdateFromFeed(const fs::path& root, const InstallOptions& install, const UpdateOptions& options, UpdateCheck* checkOut)
    {
        InstallResult result;
        UpdateCheck check = CheckForUpdate(root, options);
        result.Previous = check.Current;
        result.Current = check.Current;
        auto refuse = [&](std::string message, std::vector<std::string> problems = {}) {
            result.Refused = true;
            result.Message = std::move(message);
            result.Problems = std::move(problems);
            std::ofstream(root / "install.log", std::ios::app) << Now() << " REFUSED update from feed: " << result.Message << "\n";
            if (checkOut)
                *checkOut = check;
            return result;
        };
        if (!check.Ok)
            return refuse(check.Message);
        const FeedRelease* target = options.Version.empty() ? check.Contents.Newest() : check.Contents.Find(options.Version);
        if (!target)
            return refuse(options.Version.empty() ? check.Message : "the feed has no version " + options.Version + " for linux-x86_64");
        for (const std::string& minimum : { check.Contents.MinimumUpdaterVersion, target->MinimumUpdaterVersion })
            if (!minimum.empty() && CompareVersions(GetUpdaterVersion(), minimum) < 0)
                return refuse("this updater (zamin-release " + std::string(GetUpdaterVersion()) + ") is older than the feed needs (" + minimum +
                              "): download and install " + target->Version + " by hand");
        const int order = check.Current.empty() ? 1 : CompareVersions(target->Version, check.Current);
        if (order == 0)
        {
            result.Ok = true;
            result.Version = target->Version;
            result.Message = "already up to date: " + check.Current;
        }
        else if (order < 0 && !options.AllowDowngrade)
            return refuse("refusing to downgrade from " + check.Current + " to " + target->Version + " (--allow-downgrade, or `zamin-release rollback`)");

        // The feed's trust statements become part of the root's store.
        if (options.PersistTrust && (!check.Contents.Revocations.empty() || !check.Contents.KeyRotations.empty()))
        {
            TrustStore store = LoadTrustStore(root / "trusted-keys");
            std::string message;
            for (const json& list : check.Contents.Revocations)
                ApplyRevocationList(store, list, true, message);
            for (const json& rotation : check.Contents.KeyRotations)
                ApplyKeyRotation(store, rotation, true, message);
        }
        auto remember = [&]() {
            WriteFile(root / "update-state.json", ojson{ { "Feed", options.Feed.empty() ? GetConfiguredFeed(root) : options.Feed },
                                                         { "Serial", check.Contents.Serial },
                                                         { "Version", target->Version },
                                                         { "Checked", Now() } }
                                                      .dump(2) +
                                                      "\n");
        };
        if (result.Ok)
        {
            remember();
            if (checkOut)
                *checkOut = check;
            return result;
        }

        // An older (or newer) version still installed: switched to after verifying it, nothing to download.
        std::error_code ec;
        if (fs::is_directory(root / "versions" / target->Version, ec))
        {
            result = SwitchTo(root, target->Version);
            if (result.Ok)
                remember();
            if (checkOut)
                *checkOut = check;
            return result;
        }

        // ---- download (resumed / retried), then the feed's size and hash
        const std::string url = ResolveUrl(check.FeedUrl, target->Url);
        const fs::path download = root / "downloads" / ("Zamin-" + target->Version + "-" + target->Platform + ".tar.gz");
        std::vector<std::string> problems;
        bool verified = false;
        for (int round = 0; round < 2 && !verified; round++)
        {
            FetchOptions fetch = options.Fetch;
            fetch.ExpectedSize = target->Size;
            const FetchResult fetched = Fetch(url, download, fetch);
            if (!fetched.Ok)
            {
                problems.push_back("download: " + fetched.Error + " (" + std::to_string(fetched.Attempts) + " attempts; the partial file is kept for the next try)");
                break;
            }
            if (fetched.Resumed > 0)
                problems.push_back("download: continued a cut-off transfer " + std::to_string(fetched.Resumed) + " time(s)");
            std::string hex, error;
            uint64_t size = 0;
            if (Sha256File(download, hex, &size, &error) && size == target->Size && hex == target->Sha256)
                verified = true;
            else
            {
                problems.push_back("download: " + (error.empty() ? "its SHA-256 differs from the feed's" : error) + " - downloaded again from the start");
                fs::remove(download, ec);
            }
        }
        if (!verified)
            return refuse(problems.empty() || problems.back().find("attempts;") == std::string::npos
                              ? "the download of " + target->Version + " did not match the feed (size / SHA-256) - nothing was changed"
                              : "cannot download " + target->Version + " - nothing was changed",
                          problems);

        result = Install(download, install);
        if (result.Ok || result.RolledBack)
            remember();
        if (result.Ok || result.Refused)
            fs::remove(download, ec);
        for (const std::string& p : problems)
            if (p.find("continued") != std::string::npos)
                result.Problems.insert(result.Problems.begin(), p);
        if (checkOut)
            *checkOut = check;
        return result;
    }

}
