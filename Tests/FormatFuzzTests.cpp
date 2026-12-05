// P8 quality gate, recovery / fuzz (docs/QualityGate.md#fuzzing-the-file-formats): every file format the engine reads
// that SerializationFuzz (scenes, prefabs, the binary scene cache) and the network decoders' fuzz tests do not cover -
// project files, materials, sprite and property animation clips, physics materials, particle presets, sprite atlases,
// visual graphs and their cooked bytecode, world definitions / tours / checkpoints, HLOD proxies, terrain tiles, baked
// navigation, cooked textures, asset metadata and the registry snapshot, localization tables, plugin manifests, game saves,
// transfers and checkpoints, the release manifest / feed / signature / key files / rotation and revocation statements,
// crash reports, network session files and the editor's preference files.
//
// One test per format (FormatFuzz<Format>). Its seeds are real files of the sample projects (or ones the test writes
// with the engine's own writers); each run mutates them (bytes: flips, cuts, splices, inserted tokens and interesting
// integers; JSON: values of the wrong type, extreme numbers, deleted / repeated / deeply nested members, members of other
// seeds) with a seeded generator, so a run is the same every time:
//   ZAMIN_FUZZ_SEED=<n>          the generator's seed (default: from the format's name); printed
//   ZAMIN_FUZZ_ITERATIONS=<n>    inputs per format (default 150: the unit test; ctest FormatFuzz runs 2 500)
//   ZAMIN_FUZZ_SECONDS=<s>       instead: inputs until that much time went by (the long mode, Tests/fuzz.py)
//   ZAMIN_FUZZ_FINDINGS=<dir>    where a failing input is written (default <temp>/zamin-fuzz-findings)
//   ZAMIN_FUZZ_CURRENT=<file>    every input is written there before it runs (Tests/fuzz.py: a crash leaves it)
//   ZAMIN_FUZZ_HANG_SECONDS=<s>  one input running longer aborts the process with its name (default 60)
// A run fails when a reader throws, takes over 5 s for one input, or - for the formats with a writer - accepts an input
// whose own re-written text it then refuses. Crashes and undefined behaviour end the process (run it in a sanitizer
// build: Tests/sanitize.sh). Every file of Tests/Fixtures/FuzzCorpus/<Format>/ runs first: inputs that once failed.
#include "TestAssertions.h"

#include <Zamin/AI/NavBakeFile.h>
#include <Zamin/Asset/AssetMetadata.h>
#include <Zamin/Asset/AssetRegistry.h>
#include <Zamin/Asset/SpriteAtlas.h>
#include <Zamin/Asset/TextureCook.h>
#include <Zamin/Core/JsonParse.h>
#include <Zamin/Core/Log.h>
#include <Zamin/Editor/EditorLayouts.h>
#include <Zamin/Editor/EditorPreferences.h>
#include <Zamin/Editor/RecentFiles.h>
#include <Zamin/Gameplay/GameplayRuntime.h>
#include <Zamin/Gameplay/SaveModel.h>
#include <Zamin/Localization/Localization.h>
#include <Zamin/Network/NetGame.h>
#include <Zamin/Physics/CollisionLayers.h>
#include <Zamin/Physics/PhysicsDefaults.h>
#include <Zamin/Physics/PhysicsMaterial.h>
#include <Zamin/Plugin/PluginManifest.h>
#include <Zamin/Project/ExportAssets.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Release/CrashStore.h>
#include <Zamin/Release/ReleaseCrypto.h>
#include <Zamin/Release/ReleaseFeed.h>
#include <Zamin/Release/ReleaseManifest.h>
#include <Zamin/Release/ReleaseTrust.h>
#include <Zamin/Renderer/GraphicsSettings.h>
#include <Zamin/Renderer/MaterialAsset.h>
#include <Zamin/Renderer/Quality.h>
#include <Zamin/Renderer/SpriteSheet.h>
#include <Zamin/Scene/ParticlePresets.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Scene/SceneSerializer.h>
#include <Zamin/Scene/PropertyAnimation.h>
#include <Zamin/Scene/SpriteClip.h>
#include <Zamin/Scene/TerrainStreaming.h>
#include <Zamin/Scene/TilemapTools.h>
#include <Zamin/Scene/TilesetProperties.h>
#include <Zamin/Scene/WorldCheckpoint.h>
#include <Zamin/Scene/WorldHLOD.h>
#include <Zamin/Scene/WorldManifest.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scene/WorldTour.h>
#include <Zamin/Scripting/Visual/VisualGraph.h>
#include <Zamin/Scripting/Visual/VisualGraphBytecode.h>
#include <Zamin/Utils/FileSystem.h>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

using namespace Zamin;
namespace fs = std::filesystem;

namespace {

    // The reader accepted an input but its own writer's text of it does not read back.
    struct RoundtripFailure
    {
        std::string What;
    };

    struct FuzzRng
    {
        uint64_t State;
        uint64_t Next()
        {
            uint64_t z = (State += 0x9E3779B97F4A7C15ull);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            return z ^ (z >> 31);
        }
        size_t Below(size_t n) { return n ? size_t(Next() % n) : 0; }
        bool Chance(int percent) { return int(Next() % 100) < percent; }
    };

    uint64_t HashName(std::string_view text)
    {
        uint64_t h = 1469598103934665603ull;
        for (unsigned char c : text)
            h = (h ^ c) * 1099511628211ull;
        return h;
    }

    // ---- mutations
    const char* const kTokens[] = { "NaN", "Infinity", "-Infinity", "1e309", "-1e309", "-1", "0", "-0", "4294967295", "4294967296",
                                    "18446744073709551615", "18446744073709551616", "-9223372036854775809", "2147483648", "-2147483649",
                                    "1e-320", "1.7976931348623157e308", "3.5e38", "null", "true", "false", "\"\"", "[]", "{}", "\"\\u0000\"",
                                    "\"../../../../etc/passwd\"", "\"/tmp\"", "[[[[[[[[", "]]]]", "{\"\":", ",", ":", "\"\xff\xfe\"",
                                    "\"\\ud800\"", "0x10", "01", "1e", "\"", "\\", "\n", "\r\n", "\t" };

    nlohmann::json ExtremeNumber(FuzzRng& rng)
    {
        switch (rng.Below(14))
        {
            case 0:  return 0;
            case 1:  return -1;
            case 2:  return 2147483647;
            case 3:  return -2147483648ll;
            case 4:  return 4294967296ll;
            case 5:  return 9223372036854775807ll;
            case 6:  return 18446744073709551615ull;
            case 7:  return 1e300;
            case 8:  return -1e300;
            case 9:  return 3.5e38;
            case 10: return 1e-320;
            case 11: return 0.5;
            case 12: return -65536;
            default: return 1u << (rng.Below(31) + 1);
        }
    }

    nlohmann::json RandomScalar(FuzzRng& rng)
    {
        switch (rng.Below(8))
        {
            case 0:  return nullptr;
            case 1:  return rng.Chance(50);
            case 2:  return ExtremeNumber(rng);
            case 3:  return "";
            case 4:  return std::string(rng.Chance(80) ? 300 : 70000, char('a' + rng.Below(26)));
            case 5:  return "../../../../outside";
            case 6:  return nlohmann::json::array();
            default: return nlohmann::json::object();
        }
    }

    void CollectNodes(nlohmann::json& node, std::vector<nlohmann::json*>& out, int depth = 0)
    {
        if (out.size() > 20000 || depth > 200)
            return;
        out.push_back(&node);
        if (node.is_object())
            for (auto& [key, value] : node.items())
                CollectNodes(value, out, depth + 1);
        else if (node.is_array())
            for (auto& value : node)
                CollectNodes(value, out, depth + 1);
    }

    // How deep the document nests (stops counting at `limit`).
    size_t Depth(const nlohmann::json& node, size_t limit = 64)
    {
        if (limit == 0 || !node.is_structured())
            return 0;
        size_t deepest = 0;
        for (const auto& child : node)
            if ((deepest = std::max(deepest, 1 + Depth(child, limit - 1))) >= limit)
                break;
        return deepest;
    }

    void CollectKeys(const nlohmann::json& node, std::set<std::string>& keys, int depth = 0)
    {
        if (depth > 64 || keys.size() > 2000)
            return;
        if (node.is_object())
            for (auto& [key, value] : node.items())
            {
                keys.insert(key);
                CollectKeys(value, keys, depth + 1);
            }
        else if (node.is_array())
            for (const auto& value : node)
                CollectKeys(value, keys, depth + 1);
    }

    // One change to a parsed JSON document: a node replaced, removed, repeated, nested or taken from another seed.
    void MutateTree(nlohmann::json& root, FuzzRng& rng, const std::vector<std::string>& keys, const std::vector<nlohmann::json>& others)
    {
        std::vector<nlohmann::json*> nodes;
        CollectNodes(root, nodes);
        if (nodes.empty())
            return;
        nlohmann::json& node = *nodes[rng.Below(nodes.size())];
        switch (rng.Below(11))
        {
            case 0: node = RandomScalar(rng); break;
            case 1:
                if (node.is_number())
                    node = rng.Chance(50) ? ExtremeNumber(rng) : nlohmann::json(-node.get<double>());
                else
                    node = ExtremeNumber(rng);
                break;
            case 2: // remove a member / element
                if (node.is_object() && !node.empty())
                {
                    auto it = node.begin();
                    std::advance(it, rng.Below(node.size()));
                    node.erase(it);
                }
                else if (node.is_array() && !node.empty())
                    node.erase(node.begin() + std::ptrdiff_t(rng.Below(node.size())));
                break;
            case 3: // repeat an element (sometimes a lot: limits)
                if (node.is_array() && !node.empty())
                {
                    const nlohmann::json copy = node[rng.Below(node.size())];
                // (Many copies only of a value without children: repeated mutations must not grow the input exponentially.)
                    const bool small = !copy.is_structured() || (copy.size() <= 8 && node.size() < 64);
                    for (size_t i = 0, n = rng.Chance(90) || !small || node.size() > 4096 ? 1 + rng.Below(16) : 4096; i < n; i++)
                        node.push_back(copy);
                }
                break;
            case 4: // a member of another name / a known key with a wrong value
                if (node.is_object() && !keys.empty())
                    node[keys[rng.Below(keys.size())]] = rng.Chance(50) ? RandomScalar(rng) : nlohmann::json::array({ RandomScalar(rng) });
                break;
            case 5: // nested deeper (rarely very deep: once a document - stacked 3 000-level nestings overflowed the
                    // harness's own copy of the tree under ASan; deeper documents are the deep probe's, as text)
            {
                const bool veryDeep = rng.Chance(5) && Depth(root) < 64;
                nlohmann::json inner = node;
                for (size_t i = 0, n = veryDeep ? 3000 : 1 + rng.Below(8); i < n; i++)
                    inner = rng.Chance(50) ? nlohmann::json::array({ std::move(inner) }) : nlohmann::json{ { "a", std::move(inner) } };
                node = std::move(inner);
                break;
            }
            case 6: // the same place in another seed
                if (!others.empty())
                {
                    nlohmann::json other = others[rng.Below(others.size())];
                    std::vector<nlohmann::json*> from;
                    CollectNodes(other, from);
                    if (!from.empty())
                        node = *from[rng.Below(from.size())];
                }
                break;
            case 7: // type swap: an object becomes an array of its values and back
                if (node.is_object())
                {
                    nlohmann::json values = nlohmann::json::array();
                    for (auto& [k, v] : node.items())
                        values.push_back(v);
                    node = std::move(values);
                }
                else if (node.is_array())
                {
                    nlohmann::json object = nlohmann::json::object();
                    for (size_t i = 0; i < node.size(); i++)
                        object[std::to_string(i)] = node[i];
                    node = std::move(object);
                }
                else if (node.is_string())
                    node = node.get<std::string>().size();
                break;
            case 8: // a string changed
                if (node.is_string())
                {
                    std::string s = node.get<std::string>();
                    if (rng.Chance(30))
                        s.clear();
                    else if (rng.Chance(50) && !s.empty())
                        s[rng.Below(s.size())] = char(rng.Next());
                    else
                        s += rng.Chance(50) ? "/../.." : std::string(1, '\0');
                    node = s;
                }
                break;
            case 9: // an array cleared / an object emptied
                if (node.is_structured())
                    node = node.is_array() ? nlohmann::json::array() : nlohmann::json::object();
                break;
            default: // a hex id / UUID-like string where a number was
                node = rng.Chance(50) ? nlohmann::json("FFFFFFFFFFFFFFFFF") : nlohmann::json("0000000000000000");
                break;
        }
    }

    void MutateBytes(std::string& data, FuzzRng& rng, const std::vector<std::string>& seeds, bool binary)
    {
        switch (rng.Below(binary ? 9 : 8))
        {
            case 0: // flip bits
                for (size_t i = 0, n = 1 + rng.Below(8); i < n && !data.empty(); i++)
                    data[rng.Below(data.size())] ^= char(1u << rng.Below(8));
                break;
            case 1: // cut short
                if (!data.empty())
                    data.resize(rng.Below(data.size()));
                break;
            case 2: // remove a range
                if (!data.empty())
                {
                    const size_t at = rng.Below(data.size());
                    data.erase(at, 1 + rng.Below(std::min<size_t>(data.size() - at, 64)));
                }
                break;
            case 3: // repeat a range
                if (!data.empty() && data.size() < (4u << 20))
                {
                    const size_t at = rng.Below(data.size());
                    const std::string part = data.substr(at, 1 + rng.Below(std::min<size_t>(data.size() - at, 256)));
                    data.insert(rng.Below(data.size() + 1), part);
                }
                break;
            case 4: // a token
            {
                const char* token = kTokens[rng.Below(std::size(kTokens))];
                data.insert(rng.Below(data.size() + 1), token);
                break;
            }
            case 5: // splice with another seed
                if (!seeds.empty())
                {
                    const std::string& other = seeds[rng.Below(seeds.size())];
                    const size_t cut = rng.Below(data.size() + 1);
                    const size_t from = rng.Below(other.size() + 1);
                    data = data.substr(0, cut) + other.substr(from);
                }
                break;
            case 6: // random bytes
                for (size_t i = 0, n = 1 + rng.Below(16); i < n; i++)
                    data.insert(data.begin() + std::ptrdiff_t(rng.Below(data.size() + 1)), char(rng.Next()));
                break;
            case 7: // a number in the text replaced (text) / an integer overwritten (binary)
                if (!binary)
                {
                    const size_t start = rng.Below(data.size() + 1);
                    const size_t digit = data.find_first_of("0123456789", start);
                    if (digit != std::string::npos)
                    {
                        size_t end = digit;
                        while (end < data.size() && (std::isdigit((unsigned char)data[end]) || data[end] == '.' || data[end] == 'e' || data[end] == '-'))
                            end++;
                        data.replace(digit, end - digit, kTokens[rng.Below(11)]);
                    }
                    break;
                }
                [[fallthrough]];
            default: // an interesting little-endian integer at a random (often aligned) offset
                if (data.size() >= 8)
                {
                    static const uint64_t values[] = { 0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x100000000ull,
                                                       0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0x40000000, 0x10000 };
                    const uint64_t v = values[rng.Below(std::size(values))];
                    size_t at = rng.Below(data.size() - 7);
                    if (rng.Chance(70))
                        at &= ~size_t(3);
                    const size_t width = size_t(1) << rng.Below(4);
                    std::memcpy(data.data() + at, &v, width);
                }
                break;
        }
    }

    // ---- the run
    struct FuzzTarget
    {
        std::string Name;
        bool Binary = false;
        std::vector<std::string> Seeds;
        // Reads one input; throws RoundtripFailure when the reader accepted it but refuses its own re-written text.
        std::function<void(const std::string&)> Run;
    };

    // Aborts the process (with the format and the input written down) when one input runs too long: a hang.
    class Watchdog
    {
    public:
        static Watchdog& Get()
        {
            static Watchdog w;
            return w;
        }
        void Begin(const std::string& target, const std::string* input)
        {
            std::lock_guard lock(m_Mutex);
            m_Target = target;
            m_Input = input;
            m_Start = std::chrono::steady_clock::now();
            m_Running = true;
        }
        void End()
        {
            std::lock_guard lock(m_Mutex);
            m_Running = false;
        }

    private:
        Watchdog()
        {
            const char* text = std::getenv("ZAMIN_FUZZ_HANG_SECONDS");
            m_Limit = text && *text ? std::max(1.0, std::atof(text)) : 60.0;
            std::thread([this] {
                while (true)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    std::lock_guard lock(m_Mutex);
                    if (m_Running && std::chrono::duration<double>(std::chrono::steady_clock::now() - m_Start).count() > m_Limit)
                    {
                        std::fprintf(stderr, "    FAIL fuzz %s: one input has run for over %.0f s (a hang)\n", m_Target.c_str(), m_Limit);
                        if (m_Input)
                        {
                            const fs::path file = fs::temp_directory_path() / std::format("zamin-fuzz-hang-{}.bin", m_Target);
                            if (FILE* f = std::fopen(file.c_str(), "wb"))
                            {
                                std::fwrite(m_Input->data(), 1, m_Input->size(), f);
                                std::fclose(f);
                                std::fprintf(stderr, "    the input: %s\n", file.c_str());
                            }
                        }
                        std::fflush(stderr);
                        std::abort();
                    }
                }
            }).detach();
        }
        std::mutex m_Mutex;
        std::string m_Target;
        const std::string* m_Input = nullptr;
        std::chrono::steady_clock::time_point m_Start;
        bool m_Running = false;
        double m_Limit = 60.0;
    };

    // The input of the moment, for Tests/fuzz.py: after a crash the file holds what crashed it.
    class CurrentInputFile
    {
    public:
        CurrentInputFile()
        {
            if (const char* path = std::getenv("ZAMIN_FUZZ_CURRENT"); path && *path)
                m_Fd = ::open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        }
        ~CurrentInputFile()
        {
            if (m_Fd >= 0)
                ::close(m_Fd);
        }
        void Write(const std::string& input)
        {
            if (m_Fd < 0)
                return;
            if (::ftruncate(m_Fd, 0) != 0 || ::pwrite(m_Fd, input.data(), input.size(), 0) != (ssize_t)input.size())
                return;
        }

    private:
        int m_Fd = -1;
    };

    fs::path SourceDir() { return fs::path(ZAMIN_SOURCE_DIR); }

    // Files of the sample projects with `extension` (Build / .zamin left out), the smallest first, at most `count`
    // (spread over the list) and none over `maxBytes`.
    std::vector<std::string> ProjectFiles(std::string_view extension, size_t count, uintmax_t maxBytes = 256 * 1024)
    {
        std::vector<std::pair<uintmax_t, fs::path>> found;
        std::error_code ec;
        const fs::path projects = SourceDir() / "Projects";
        for (auto it = fs::recursive_directory_iterator(projects, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            const std::string name = it->path().filename().string();
            if (it->is_directory(ec) && (name == "Build" || name == ".zamin" || name == "Binaries"))
            {
                it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec) && it->path().extension() == extension)
                if (const uintmax_t size = it->file_size(ec); !ec && size <= maxBytes)
                    found.emplace_back(size, it->path());
        }
        std::sort(found.begin(), found.end());
        std::vector<std::string> out;
        for (size_t i = 0; i < count && !found.empty(); i++)
        {
            const size_t index = found.size() <= count ? i : i * (found.size() - 1) / std::max<size_t>(count - 1, 1);
            if (index >= found.size())
                break;
            std::string text = FileSystem::ReadTextFile(found[index].second);
            if (!text.empty())
                out.push_back(std::move(text));
        }
        return out;
    }

    std::string ReadSource(const char* rel) { return FileSystem::ReadTextFile(SourceDir() / rel); }

    void RunFuzzTarget(FuzzTarget& target)
    {
        CHECK(!target.Seeds.empty());
        if (target.Seeds.empty())
            return;
        const char* seedText = std::getenv("ZAMIN_FUZZ_SEED");
        const char* iterationsText = std::getenv("ZAMIN_FUZZ_ITERATIONS");
        const char* secondsText = std::getenv("ZAMIN_FUZZ_SECONDS");
        const uint64_t seed = (seedText && *seedText ? std::strtoull(seedText, nullptr, 0) : 0x5A4D2803ull) ^ HashName(target.Name);
        const int iterations = iterationsText && *iterationsText ? std::max(0, std::atoi(iterationsText)) : 150;
        const double seconds = secondsText && *secondsText ? std::max(0.0, std::atof(secondsText)) : 0.0;
        const char* findingsText = std::getenv("ZAMIN_FUZZ_FINDINGS");
        const fs::path findings = (findingsText && *findingsText ? fs::path(findingsText) : fs::temp_directory_path() / "zamin-fuzz-findings") / target.Name;

        const LogLevel level = Log::GetMinLevel();
        Log::SetMinLevel(LogLevel::Off); // thousands of broken inputs: their reports are not printed
        struct Restore
        {
            LogLevel Level;
            ~Restore() { Log::SetMinLevel(Level); }
        } restore{ level };

        std::vector<nlohmann::json> trees;
        std::set<std::string> keySet;
        if (!target.Binary)
            for (const std::string& s : target.Seeds)
            {
                nlohmann::json tree = nlohmann::json::parse(s, nullptr, false);
                if (!tree.is_discarded())
                {
                    CollectKeys(tree, keySet);
                    trees.push_back(std::move(tree));
                }
            }
        const std::vector<std::string> keys(keySet.begin(), keySet.end());

        Watchdog& watchdog = Watchdog::Get();
        CurrentInputFile current;
        size_t inputs = 0, failures = 0, slow = 0;
        double slowest = 0.0;
        auto runOne = [&](const std::string& input, const std::string& label) {
            current.Write(input);
            watchdog.Begin(target.Name, &input);
            const auto start = std::chrono::steady_clock::now();
            std::string failure;
            try
            {
                target.Run(input);
            }
            catch (const RoundtripFailure& e)
            {
                failure = "accepted, but its re-written text does not read back: " + e.What;
            }
            catch (const std::exception& e)
            {
                failure = std::string("an exception escaped the reader: ") + e.what();
            }
            catch (...)
            {
                failure = "an exception escaped the reader";
            }
            watchdog.End();
            const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            slowest = std::max(slowest, took);
            inputs++;
            if (failure.empty() && took > 5.0)
            {
                failure = std::format("one input took {:.1f} s", took);
                slow++;
            }
            if (failure.empty())
                return;
            failures++;
            std::error_code ec;
            fs::create_directories(findings, ec);
            const fs::path file = findings / std::format("{}-{:016x}.{}", label, HashName(input), target.Binary ? "bin" : "txt");
            if (FILE* f = std::fopen(file.c_str(), "wb"))
            {
                std::fwrite(input.data(), 1, input.size(), f);
                std::fclose(f);
            }
            if (failures <= 5)
                ZaminTest::Fail(std::format("fuzz {} ({}): {} - input {}", target.Name, label, failure, file.string()));
        };

        // Inputs that failed once (kept fixed), then the seeds as they are.
        std::error_code ec;
        const fs::path corpus = SourceDir() / "Tests" / "Fixtures" / "FuzzCorpus" / target.Name;
        size_t replayed = 0;
        if (fs::is_directory(corpus, ec))
        {
            std::vector<fs::path> files;
            for (const auto& entry : fs::directory_iterator(corpus, ec))
                if (entry.is_regular_file())
                    files.push_back(entry.path());
            std::sort(files.begin(), files.end());
            for (const fs::path& file : files)
            {
                const std::vector<uint8_t> bytes = FileSystem::ReadBinaryFile(file);
                runOne(std::string(bytes.begin(), bytes.end()), "corpus-" + file.stem().string());
                replayed++;
            }
        }
        for (size_t i = 0; i < target.Seeds.size(); i++)
            runOne(target.Seeds[i], std::format("seed{}", i));
        // Very deep nesting (100 000 levels, written as text: nlohmann's copy, compare and dump recurse, so a reader that
        // copies or writes back a member that deep runs out of stack) in place of each member of the first seeds, two
        // levels down - and as a whole document.
        {
            constexpr size_t deep = 100000;
            const std::string nested = std::string(deep, '[') + std::string(deep, ']');
            runOne(nested, "deep-document");
            size_t probes = 0;
            for (size_t t = 0; t < trees.size() && t < 3; t++)
            {
                std::vector<std::pair<nlohmann::json*, std::string>> members;
                if (trees[t].is_object())
                    for (auto& [key, value] : trees[t].items())
                    {
                        members.emplace_back(&trees[t], key);
                        if (value.is_object())
                            for (auto& [inner, ignored] : value.items())
                                members.emplace_back(&value, inner);
                    }
                for (const auto& [parent, key] : members)
                {
                    if (probes >= 48)
                        break;
                    nlohmann::json& slot = (*parent)[key];
                    nlohmann::json kept = std::move(slot);
                    slot = "@@ZAMIN-DEEP@@";
                    std::string text = trees[t].dump();
                    slot = std::move(kept);
                    if (const size_t at = text.find("\"@@ZAMIN-DEEP@@\""); at != std::string::npos)
                    {
                        text.replace(at, 16, nested);
                        runOne(text, std::format("deep{}", probes++));
                    }
                }
            }
        }

        FuzzRng rng{ seed };
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0;; i++)
        {
            if (seconds > 0.0 ? std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds : i >= iterations)
                break;
            const size_t pick = rng.Below(target.Seeds.size());
            std::string input;
            if (!target.Binary && pick < trees.size() && rng.Chance(65))
            {
                nlohmann::json tree = trees[pick];
                for (size_t m = 0, n = 1 + rng.Below(4); m < n; m++)
                    MutateTree(tree, rng, keys, trees);
                // (Pretty printing indents every level: only shallow documents, or a deep one grows quadratically.)
                input = tree.dump(rng.Chance(50) && Depth(tree) < 64 ? 1 : -1, ' ', false, nlohmann::json::error_handler_t::replace);
                if (rng.Chance(20))
                    MutateBytes(input, rng, target.Seeds, false);
            }
            else
            {
                input = target.Seeds[pick];
                for (size_t m = 0, n = 1 + rng.Below(4); m < n; m++)
                    MutateBytes(input, rng, target.Seeds, target.Binary);
            }
            if (input.size() > (16u << 20))
                continue; // (the mutations' own size limit)
            runOne(input, std::format("i{}", i));
        }
        std::printf("    fuzz %s: seed=0x%llx, %zu inputs (%zu corpus, %zu seeds), %zu failures, slowest %.3f s\n", target.Name.c_str(),
                    (unsigned long long)seed, inputs, replayed, target.Seeds.size(), failures, slowest);
        (void)slow;
    }

    // A temporary file a path-based reader reads (written for every input).
    struct InputFile
    {
        TempDirectory Dir{ "zamin-format-fuzz" };
        fs::path Path;
        explicit InputFile(const char* name) : Path(Dir.GetPath() / name) {}
        const fs::path& Write(const std::string& input)
        {
            if (FILE* f = std::fopen(Path.c_str(), "wb"))
            {
                std::fwrite(input.data(), 1, input.size(), f);
                std::fclose(f);
            }
            return Path;
        }
    };

    template<typename Read, typename WriteBack>
    void Roundtrip(const char* what, Read read, WriteBack write)
    {
        // read(text) -> bool; write() -> text of what was read last
        const std::string again = write();
        if (!read(again))
            throw RoundtripFailure{ std::string(what) + " written as " + again.substr(0, 300) };
    }

    std::string Bytes(const std::vector<uint8_t>& v) { return std::string(v.begin(), v.end()); }

    // One reader of a target that runs several: an exception names it.
    template<typename F>
    void Named(const char* reader, F&& f)
    {
        try
        {
            f();
        }
        catch (const RoundtripFailure&)
        {
            throw;
        }
        catch (const std::exception& e)
        {
            throw std::runtime_error(std::string(reader) + ": " + e.what());
        }
    }

}

#define FUZZ_TEST(name) TEST(FormatFuzz##name)

// ParseJson (Zamin/Core/JsonParse.h): a document nested deeper than MaxJsonDepth is refused like a syntax error - before
// nlohmann's recursive copy / dump could run out of stack on it (100 000 levels crashed 13 readers, found by the deep
// probe of every FormatFuzz test); strings with brackets do not count, the limit itself parses.
TEST(JsonParseRefusesDeepNesting)
{
    const auto nest = [](size_t n) { return std::string(n, '[') + std::string(n, ']'); };
    CHECK(JsonNestingDepth(nest(MaxJsonDepth)) == MaxJsonDepth);
    CHECK(JsonNestingDepth(R"({"a": "[[[[{{{{", "b": [1, [2]]})") == 3);
    CHECK(JsonNestingDepth(R"(["\"", ["\\"]])") == 2);
    CHECK(!ParseJson(nest(MaxJsonDepth), false).is_discarded());
    CHECK(ParseJson(nest(MaxJsonDepth + 1), false).is_discarded());
    CHECK(ParseJson<nlohmann::ordered_json>(nest(100000), false).is_discarded());
    bool threw = false;
    try
    {
        (void)ParseJson(nest(100000));
    }
    catch (const nlohmann::json::parse_error& e)
    {
        threw = e.id == 101 && std::string_view(e.what()).find("nested deeper") != std::string_view::npos;
    }
    CHECK(threw);
    const std::string text = "{\"x\": " + nest(3) + "}";
    CHECK(ParseJson(text.begin(), text.end(), false)["x"].is_array());
    // A scene with a member 100 000 levels deep is refused, not a crash.
    SceneSerializer serializer(CreateRef<Scene>());
    CHECK(!serializer.DeserializeFromString(R"({"Scene": "Deep", "Entities": [{"Entity": 1, "TagComponent": )" + nest(100000) + "}]}"));
}

// ---------------------------------------------------------------------------------------------- project files
FUZZ_TEST(Project)
{
    FuzzTarget t{ "Project", false, ProjectFiles(".zproject", 8), {} };
    t.Run = [](const std::string& input) {
        ProjectConfig config;
        std::string error;
        if (ProjectSerializer::ConfigFromString(input, config, nullptr, &error))
        {
            ProjectConfig again;
            Roundtrip("the project", [&](const std::string& text) { return ProjectSerializer::ConfigFromString(text, again, nullptr, &error); },
                      [&] { return ProjectSerializer::ConfigToString(config); });
            (void)ProjectSerializer::ConfigToSections(config);
        }
        (void)ProjectSerializer::SummaryFromString(input, "/tmp/Fuzz/Fuzz.zproject");
    };
    RunFuzzTarget(t);
}

// The sections of a project file read on their own (the project settings window, the player's quality switch ...).
FUZZ_TEST(ProjectSections)
{
    std::vector<std::string> seeds;
    for (const std::string& project : ProjectFiles(".zproject", 12))
    {
        const nlohmann::json tree = nlohmann::json::parse(project, nullptr, false);
        if (!tree.is_object())
            continue;
        for (const auto& [key, value] : tree.items())
            if (value.is_structured())
                seeds.push_back(value.dump(1));
    }
    FuzzTarget t{ "ProjectSections", false, seeds, {} };
    t.Run = [](const std::string& input) {
        Named("QualitySettings", [&] {
            QualitySettings quality;
            (void)QualitySettings::FromJson(input, quality);
        });
        Named("GraphicsSettings", [&] {
            GraphicsSettings graphics;
            (void)GraphicsSettings::FromJson(input, graphics);
        });
        Named("ExportSettings", [&] {
            ExportSettings exportSettings;
            (void)ExportSettings::FromJson(input, exportSettings);
        });
        Named("PhysicsDefaults", [&] {
            PhysicsDefaults physics;
            (void)PhysicsDefaults::FromJson(input, physics);
        });
        Named("CollisionLayers2D", [&] {
            CollisionLayers2D layers;
            (void)CollisionLayers2D::FromJson(input, layers);
        });
        Named("LocalizationSettings", [&] {
            LocalizationSettings localization;
            (void)LocalizationSettings::FromJson(input, localization);
        });
        Named("AssetImportSettings", [&] {
            AssetImportSettings import;
            (void)AssetImportSettings::FromJson(input, import);
        });
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- assets
FUZZ_TEST(Material)
{
    FuzzTarget t{ "Material", false, ProjectFiles(".zmat", 10), {} };
    t.Run = [](const std::string& input) {
        MaterialData data;
        std::string error;
        MaterialSerializer::ReadNotes notes;
        if (MaterialSerializer::DeserializeFromString(input, data, &error, &notes))
        {
            MaterialData again;
            Roundtrip("the material", [&](const std::string& text) { return MaterialSerializer::DeserializeFromString(text, again, &error, &notes); },
                      [&] { return MaterialSerializer::SerializeToString(data); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(SpriteClip)
{
    FuzzTarget t{ "SpriteClip", false, ProjectFiles(".zsanim", 10), {} };
    t.Run = [](const std::string& input) {
        SpriteClip clip;
        std::string error;
        if (SpriteClipSerializer::DeserializeFromString(input, clip, &error))
        {
            SpriteClip again;
            Roundtrip("the sprite clip", [&](const std::string& text) { return SpriteClipSerializer::DeserializeFromString(text, again, &error); },
                      [&] { return SpriteClipSerializer::SerializeToString(clip); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(PropertyClip)
{
    FuzzTarget t{ "PropertyClip", false, ProjectFiles(".zanim", 6), {} };
    t.Run = [](const std::string& input) {
        PropertyClip clip;
        std::string error;
        if (PropertyClipSerializer::DeserializeFromString(input, clip, &error))
        {
            PropertyClip again;
            Roundtrip("the property clip", [&](const std::string& text) { return PropertyClipSerializer::DeserializeFromString(text, again, &error); },
                      [&] { return PropertyClipSerializer::SerializeToString(clip); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(PhysicsMaterial)
{
    FuzzTarget t{ "PhysicsMaterial", false, ProjectFiles(".zphysmat", 6), {} };
    t.Run = [](const std::string& input) {
        PhysicsMaterialData data;
        std::string error;
        if (PhysicsMaterial::FromJson(input, data, &error))
        {
            PhysicsMaterialData again;
            Roundtrip("the physics material", [&](const std::string& text) { return PhysicsMaterial::FromJson(text, again, &error); },
                      [&] { return PhysicsMaterial::ToJson(data); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(ParticlePreset)
{
    std::vector<std::string> seeds = ProjectFiles(".zparticle", 4);
    for (const auto& info : ParticlePresets::GetBuiltins())
        if (auto preset = ParticlePresets::GetBuiltin(info.Key); preset && seeds.size() < 8)
            seeds.push_back(ParticlePresets::ToString(*preset));
    FuzzTarget t{ "ParticlePreset", false, seeds, {} };
    t.Run = [](const std::string& input) {
        ParticlePreset preset;
        std::string error;
        if (ParticlePresets::FromString(input, preset, &error))
        {
            ParticlePreset again;
            Roundtrip("the particle preset", [&](const std::string& text) { return ParticlePresets::FromString(text, again, &error); },
                      [&] { return ParticlePresets::ToString(preset); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(SpriteAtlas)
{
    FuzzTarget t{ "SpriteAtlas", false, ProjectFiles(".zatlas", 4), {} };
    t.Run = [](const std::string& input) {
        SpriteAtlasDefinition atlas;
        std::string error;
        if (SpriteAtlasDefinition::FromJson(input, atlas, &error))
        {
            SpriteAtlasDefinition again;
            Roundtrip("the atlas", [&](const std::string& text) { return SpriteAtlasDefinition::FromJson(text, again, &error); },
                      [&] { return atlas.ToJson(); });
        }
    };
    RunFuzzTarget(t);
}

// The small JSON documents of tile sets, auto tiles and sprite sheets (parts of scenes and .zmeta files).
FUZZ_TEST(TileAndSheetSettings)
{
    std::vector<std::string> seeds;
    for (const std::string& meta : ProjectFiles(".zmeta", 40, 16 * 1024))
    {
        const nlohmann::json tree = nlohmann::json::parse(meta, nullptr, false);
        if (tree.is_object() && tree.contains("Import") && tree["Import"].is_object())
            for (const auto& [key, value] : tree["Import"].items())
                if (value.is_structured() && seeds.size() < 16)
                    seeds.push_back(value.dump());
    }
    seeds.push_back(R"({"Columns":4,"Rows":4,"Frames":[{"Name":"a","X":0,"Y":0,"W":16,"H":16}],"Tiles":{"0":{"Solid":true,"Tags":["x"]}}})");
    FuzzTarget t{ "TileAndSheetSettings", false, seeds, {} };
    t.Run = [](const std::string& input) {
        Named("TilesetProperties", [&] {
            TilesetProperties tiles;
            (void)TilesetProperties::FromJson(input, tiles);
        });
        Named("AutoTileSet", [&] {
            AutoTileSet autoTiles;
            (void)AutoTileSet::FromJson(input, autoTiles);
        });
        Named("SpriteSheet", [&] {
            SpriteSheet sheet;
            (void)SpriteSheet::FromJson(input, sheet);
        });
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(AssetMetadata)
{
    FuzzTarget t{ "AssetMetadata", false, ProjectFiles(".zmeta", 12, 16 * 1024), {} };
    t.Run = [](const std::string& input) {
        AssetMetadata meta;
        std::string error;
        if (AssetMetaFile::Deserialize(input, meta, &error))
        {
            AssetMetadata again;
            Roundtrip("the .zmeta", [&](const std::string& text) { return AssetMetaFile::Deserialize(text, again, &error); },
                      [&] { return AssetMetaFile::Serialize(meta); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(AssetRegistrySnapshot)
{
    std::string entries;
    int n = 0;
    for (const std::string& meta : ProjectFiles(".zmeta", 6, 16 * 1024))
    {
        const nlohmann::json tree = nlohmann::json::parse(meta, nullptr, false);
        if (!tree.is_object())
            continue;
        nlohmann::json entry = { { "UUID", tree.value("UUID", std::string("1234")) }, { "Type", tree.value("Type", std::string("Texture")) }, { "Path", std::format("Textures/a{}.png", n++) }, { "Size", 1234 }, { "Time", 1700000000 }, { "Meta", 1 } };
        if (tree.contains("Import"))
            entry["Import"] = tree["Import"];
        entries += (entries.empty() ? "" : ",") + entry.dump();
    }
    FuzzTarget t{ "AssetRegistrySnapshot", false, { std::format(R"({{"Version":1,"Assets":[{}]}})", entries) }, {} };
    t.Run = [](const std::string& input) {
        AssetRegistry::Snapshot snapshot;
        std::string error;
        size_t skipped = 0;
        if (AssetRegistry::Deserialize(input, snapshot, &error, &skipped))
        {
            AssetRegistry::Snapshot again;
            Roundtrip("the registry snapshot", [&](const std::string& text) { return AssetRegistry::Deserialize(text, again, &error, &skipped); },
                      [&] { return AssetRegistry::SerializeSnapshot(snapshot); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(Localization)
{
    std::vector<std::string> seeds = ProjectFiles(".json", 40, 64 * 1024);
    std::erase_if(seeds, [](const std::string& s) { return s.find("\"$name\"") == std::string::npos; });
    seeds.push_back(R"({"$name":"English","menu":{"play":"Play","quit":{"text":"Quit","plural":["one","many"]}},"hud.coins":"Coins: {0}"})");
    FuzzTarget t{ "Localization", false, seeds, {} };
    t.Run = [](const std::string& input) {
        StringTable table;
        std::string error;
        std::vector<std::string> warnings;
        if (StringTable::Parse(input, table, &error, &warnings))
        {
            StringTable again;
            Roundtrip("the string table", [&](const std::string& text) { return StringTable::Parse(text, again, &error, &warnings); },
                      [&] { return table.ToJson(); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(CookedTexture)
{
    std::vector<std::string> seeds;
    std::vector<uint8_t> pixels(16 * 8 * 4);
    for (size_t i = 0; i < pixels.size(); i++)
        pixels[i] = uint8_t(i * 37);
    for (bool deflate : { false, true })
        for (ImageFormat format : { ImageFormat::RGBA8, ImageFormat::BC1 })
        {
            CookedChain chain;
            const auto levels = TextureCook::BuildLevels(pixels, 16, 8, 4, format, 0, true, chain);
            seeds.push_back(Bytes(TextureCook::EncodeChain(levels, chain, deflate)));
        }
    CookedTextureInfo info;
    info.Width = info.SourceWidth = 16;
    info.Height = info.SourceHeight = 8;
    info.Channels = 4;
    seeds.push_back(Bytes(TextureCook::Encode(pixels.data(), 16, 8, 4, true, info)));
    FuzzTarget t{ "CookedTexture", true, seeds, {} };
    t.Run = [](const std::string& input) {
        const auto* data = reinterpret_cast<const uint8_t*>(input.data());
        CookedChain chain;
        std::string error;
        if (TextureCook::ParseChain(data, input.size(), input.size(), chain, &error))
        {
            std::vector<std::vector<uint8_t>> levels;
            (void)TextureCook::ReadLevels(data, input.size(), chain, chain.FirstLevel, levels, &error);
            (void)TextureCook::ChainInfo(chain);
        }
        std::vector<uint8_t> decoded;
        CookedTextureInfo decodedInfo;
        (void)TextureCook::Decode(data, input.size(), decoded, decodedInfo, &error);
        (void)TextureCook::IsCooked(data, input.size());
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(CookManifest)
{
    const std::string seed = R"({"Assets":[{"Path":"Textures/a.png","Action":"cooked","SourceBytes":100,"CookedBytes":50,"Width":16,"Height":16,"SourceWidth":16,"SourceHeight":16,"CacheHit":false,"Note":"","Format":"BC1","GPUBytes":128,"Levels":5},{"Path":"b.png","Action":"kept"}]})";
    FuzzTarget t{ "CookManifest", false, { seed }, {} };
    t.Run = [](const std::string& input) {
        std::vector<CookedAsset> assets;
        (void)TextureCook::ManifestFromJson(input, assets);
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- scripts
FUZZ_TEST(VisualGraph)
{
    FuzzTarget t{ "VisualGraph", false, ProjectFiles(".zgraph", 8, 64 * 1024), {} };
    t.Run = [](const std::string& input) {
        const nlohmann::json json = nlohmann::json::parse(input, nullptr, false);
        if (json.is_discarded())
            return;
        // (Graph::Parse / Graph::Load throw for a graph they cannot read - by contract, every caller catches it:
        // VisualGraphHost, the export's cook, the graph editor. Only what comes after a successful parse is checked.)
        Visual::Graph graph;
        try
        {
            graph = Visual::Graph::Parse(json);
        }
        catch (const std::exception&)
        {
            return;
        }
        (void)graph.Validate();
        Visual::Program program;
        std::string error;
        if (Visual::Machine::Prepare(graph, program, error))
        {
            (void)Visual::Bytecode::Compile(graph);
            Visual::Graph again = Visual::Graph::Parse(graph.Serialize());
            Visual::Program program2;
            if (!Visual::Machine::Prepare(again, program2, error))
                throw RoundtripFailure{ "the graph: " + error };
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(GraphBytecode)
{
    std::vector<std::string> seeds;
    for (const std::string& text : ProjectFiles(".zgraph", 12, 64 * 1024))
    {
        const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
        if (json.is_discarded() || json.contains("Parent"))
            continue;
        const Visual::Bytecode::CompileResult cooked = Visual::Bytecode::Compile(Visual::Graph::Parse(json));
        if (cooked.Ok && seeds.size() < 5)
            seeds.push_back(Bytes(cooked.Bytes));
    }
    FuzzTarget t{ "GraphBytecode", true, seeds, {} };
    t.Run = [](const std::string& input) {
        Visual::Program program;
        std::string error;
        if (Visual::Bytecode::Read(reinterpret_cast<const uint8_t*>(input.data()), input.size(), program, error))
        {
            Visual::Machine machine;
            (void)machine.Load(std::move(program));
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(PluginManifest)
{
    std::vector<std::string> seeds = ProjectFiles(".zplugin", 4);
    seeds.push_back(R"({"Name":"Gadget","Version":"1.2.3","EngineABI":7,"Description":"x","Editor":true,"Runtime":true,"Dependencies":[{"Name":"Base","Version":">=1.0.0"}],"Library":"libGadget.so"})");
    FuzzTarget t{ "PluginManifest", false, seeds, {} };
    t.Run = [](const std::string& input) {
        PluginManifest manifest;
        std::string error;
        (void)PluginManifest::Parse(input, manifest, &error);
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- worlds
FUZZ_TEST(WorldDefinition)
{
    FuzzTarget t{ "WorldDefinition", false, ProjectFiles(".zworld", 4, 512 * 1024), {} };
    auto file = std::make_shared<InputFile>("Main.zworld");
    t.Run = [file](const std::string& input) {
        WorldManifest manifest;
        std::string error;
        if (manifest.Deserialize(input, error))
        {
            std::string text;
            if (manifest.Serialize(text, error))
            {
                WorldManifest again;
                if (!again.Deserialize(text, error))
                    throw RoundtripFailure{ "the world manifest: " + error };
            }
        }
        WorldManifest streamed;
        WorldStreaming::Policy policy;
        (void)WorldStreaming::LoadDefinition(file->Write(input), streamed, policy, error);
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(WorldTour)
{
    FuzzTarget t{ "WorldTour", false, ProjectFiles(".ztour", 2), {} };
    t.Run = [](const std::string& input) {
        WorldTour tour;
        std::string error;
        if (tour.Deserialize(input, error))
        {
            std::string text;
            if (tour.Serialize(text, error))
            {
                WorldTour again;
                if (!again.Deserialize(text, error))
                    throw RoundtripFailure{ "the tour: " + error };
            }
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(WorldCheckpoint)
{
    // A checkpoint written by the engine: two cells of a three-cell world.
    WorldManifest manifest;
    for (uint64_t i = 1; i <= 3; ++i)
    {
        WorldCell cell;
        cell.ID = UUID(i);
        cell.Coordinate.x = int(i - 1);
        cell.ScenePath = "Cells/" + std::to_string(i) + ".zscene";
        manifest.Cells.push_back(cell);
    }
    TempDirectory temp("zamin-fuzz-checkpoint");
    WorldCheckpoint written(manifest);
    std::string error;
    auto cellScene = CreateRef<Scene>();
    cellScene->CreateEntityWithUUID(UUID(100), "Persisted");
    CHECK(written.Put(UUID(1), SceneSerializer(cellScene).SerializeToString(), error));
    CHECK(written.Put(UUID(2), SceneSerializer(CreateRef<Scene>()).SerializeToString(), error));
    CHECK(written.Save(temp.GetPath() / "checkpoint.json", error));
    auto file = std::make_shared<InputFile>("checkpoint.json");
    FuzzTarget t{ "WorldCheckpoint", false, { FileSystem::ReadTextFile(temp.GetPath() / "checkpoint.json") }, {} };
    t.Run = [file, manifest](const std::string& input) {
        std::string error;
        (void)WorldCheckpoint::ValidateDocument(input, error);
        WorldCheckpoint checkpoint(manifest);
        (void)checkpoint.Load(file->Write(input), error);
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(HLODProxy)
{
    std::vector<std::string> seeds;
    for (const std::string& s : ProjectFiles(".zhlod", 4, 128 * 1024))
        seeds.push_back(s);
    auto file = std::make_shared<InputFile>("cell.zhlod");
    {
        // No proxy is committed (the world tests bake theirs), so one written here is always a seed: two triangles,
        // a two-colour palette.
        HLODProxy proxy;
        proxy.Cell = UUID(7);
        proxy.Coordinate = { 1, 0, -2 };
        proxy.SourceHash = 0x1234;
        proxy.SceneHash = 0x5678;
        proxy.BoundsMax = { 4, 2, 4 };
        for (int i = 0; i < 4; i++)
        {
            MeshVertex v{};
            v.Position = { float(i & 1) * 4.0f, float(i >> 1) * 2.0f, 0.0f };
            v.Normal = { 0, 0, 1 };
            proxy.Vertices.push_back(v);
        }
        proxy.Indices = { 0, 1, 2, 2, 1, 3 };
        proxy.Palette = { 0xff2040c0u, 0xff80c040u };
        proxy.SourceTriangles = 2;
        proxy.SourceObjects = 1;
        std::string error;
        CHECK(WorldHLOD::Write(file->Path, proxy, error));
        const std::string written = FileSystem::ReadTextFile(file->Path);
        CHECK(!written.empty());
        seeds.push_back(written);
    }
    FuzzTarget t{ "HLODProxy", true, seeds, {} };
    t.Run = [file](const std::string& input) {
        const fs::path& path = file->Write(input);
        HLODProxy proxy;
        std::string error;
        (void)WorldHLOD::Read(path, proxy, error, true);
        HLODProxy full;
        (void)WorldHLOD::Read(path, full, error, false);
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(TerrainTile)
{
    auto file = std::make_shared<InputFile>("0_0.ztile");
    FuzzTarget t{ "TerrainTile", true, ProjectFiles(".ztile", 4, 128 * 1024), {} };
    t.Run = [file](const std::string& input) {
        const fs::path& path = file->Write(input);
        std::string error;
        for (uint32_t level : { 0u, 1u, 3u, 40u })
        {
            TerrainTileData data;
            (void)TerrainTileIO::Read(path, level, level == 0, data, &error);
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(TerrainTileSet)
{
    FuzzTarget t{ "TerrainTileSet", false, ProjectFiles(".zterrain", 2), {} };
    t.Run = [](const std::string& input) {
        TerrainTileSet set;
        std::string error;
        if (TerrainTileSet::FromJson(input, set, &error))
        {
            (void)set.Validate();
            (void)set.UsableLevels();
            TerrainTileSet again;
            Roundtrip("the tile set", [&](const std::string& text) { return TerrainTileSet::FromJson(text, again, &error); },
                      [&] { return set.ToJson(); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(NavBake)
{
    FuzzTarget t{ "NavBake", true, ProjectFiles(".znav", 2, 1024 * 1024), {} };
    t.Run = [](const std::string& input) {
        NavBakeList entries;
        std::string error;
        const std::vector<uint8_t> bytes(input.begin(), input.end());
        if (NavBakeFile::Read(bytes, entries, &error))
        {
            NavBakeList again;
            if (!NavBakeFile::Read(NavBakeFile::Write(entries), again, &error))
                throw RoundtripFailure{ "the nav bake: " + error };
        }
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- game saves
FUZZ_TEST(GameSave)
{
    std::vector<std::string> seeds;
    for (const char* rel : { "Tests/Fixtures/GameSaves/v1.json", "Tests/Fixtures/GameSaves/v2.json", "Tests/Fixtures/GameSaves/v3.json",
                             "Tests/Fixtures/GameSaves/loadout-v3.json" })
        seeds.push_back(ReadSource(rel));
    FuzzTarget t{ "GameSave", false, seeds, {} };
    t.Run = [](const std::string& input) {
        Gameplay::GameSave save;
        std::string error;
        if (Gameplay::DecodeGameSave(input, save, error))
        {
            Gameplay::GameSave again;
            Roundtrip("the save", [&](const std::string& text) { return Gameplay::DecodeGameSave(text, again, error); },
                      [&] { return Gameplay::EncodeGameSave(save); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(GameTransfer)
{
    FuzzTarget t{ "GameTransfer", false, { ReadSource("Tests/Fixtures/GameSaves/transfer-v1.json") }, {} };
    t.Run = [](const std::string& input) {
        Gameplay::GameTransfer transfer;
        std::string error;
        if (Gameplay::DecodeGameTransfer(input, transfer, error))
        {
            Gameplay::GameTransfer again;
            Roundtrip("the transfer", [&](const std::string& text) { return Gameplay::DecodeGameTransfer(text, again, error); },
                      [&] { return Gameplay::EncodeGameTransfer(transfer); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(GameCheckpoint)
{
    Gameplay::Checkpoint sample{ "Scenes/Level1.zscene", 0x1234567890ull, { 1.5f, -2.0f, 3.25f }, { 0.0f, 90.0f, 0.0f } };
    FuzzTarget t{ "GameCheckpoint", false, { Gameplay::EncodeCheckpoint(sample) }, {} };
    t.Run = [](const std::string& input) {
        Gameplay::Checkpoint checkpoint;
        std::string error;
        if (Gameplay::DecodeCheckpoint(input, checkpoint, error))
        {
            Gameplay::Checkpoint again;
            Roundtrip("the checkpoint", [&](const std::string& text) { return Gameplay::DecodeCheckpoint(text, again, error); },
                      [&] { return Gameplay::EncodeCheckpoint(checkpoint); });
        }
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- release / updates
FUZZ_TEST(ReleaseManifest)
{
    Release::Manifest manifest;
    manifest.Version = "1.4.0";
    manifest.Commit = "0123456789abcdef";
    manifest.BuildType = "Release";
    manifest.BuildDate = "2026-12-03";
    manifest.HealthCheck = { "bin/ZaminPlayer", "--version" };
    manifest.Files = { { "bin/ZaminPlayer", 1234, std::string(64, 'a'), true }, { "share/readme.txt", 5, std::string(64, 'b'), false } };
    FuzzTarget t{ "ReleaseManifest", false, { manifest.ToJson() }, {} };
    t.Run = [](const std::string& input) {
        Release::Manifest m;
        std::string error;
        if (Release::Manifest::FromJson(input, m, error))
        {
            (void)m.TotalBytes();
            Release::Manifest again;
            Roundtrip("the manifest", [&](const std::string& text) { return Release::Manifest::FromJson(text, again, error); }, [&] { return m.ToJson(); });
        }
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(ReleaseFeed)
{
    Release::Feed feed;
    feed.Serial = 42;
    feed.Published = "2026-12-03T10:00:00Z";
    feed.MinimumUpdaterVersion = "1.0.0";
    feed.Releases = { { "1.4.0", "linux-x86_64", "https://example.invalid/z-1.4.0.tar.gz", std::string(64, 'c'), "2026-12-03", "Fixes", "1.0.0", 123456 },
                      { "1.3.0", "linux-x86_64", "z-1.3.0.tar.gz", std::string(64, 'd'), "2026-11-03", "", "", 100 } };
    feed.KeyRotations.push_back(nlohmann::json{ { "Type", "key-rotation" }, { "Statement", "e30=" }, { "Signature", "00" } });
    FuzzTarget t{ "ReleaseFeed", false, { feed.ToJson() }, {} };
    t.Run = [](const std::string& input) {
        Release::Feed f;
        std::string error;
        if (Release::Feed::FromJson(input, f, error))
        {
            (void)f.Newest();
            Release::Feed again;
            Roundtrip("the feed", [&](const std::string& text) { return Release::Feed::FromJson(text, again, error); }, [&] { return f.ToJson(); });
        }
    };
    RunFuzzTarget(t);
}

// Signatures, key files, key rotation statements and revocation lists (all signed: a mutation is refused, never applied).
FUZZ_TEST(ReleaseTrust)
{
    CHECK(Release::InitCrypto());
    TempDirectory temp("zamin-fuzz-trust");
    const fs::path dir = temp.GetPath();
    const Release::KeyPair oldKeys = Release::GenerateKeyPair(), newKeys = Release::GenerateKeyPair();
    std::string error;
    CHECK(Release::WriteKeyFiles(dir / "old", oldKeys, error));
    CHECK(Release::WriteKeyFiles(dir / "new", newKeys, error));
    CHECK(Release::MakeKeyRotation(dir / "old.key", dir / "new.pub", "scheduled", dir / "rotation.json", error));
    Release::RevocationList list;
    list.Serial = 3;
    list.Issued = "2026-12-03";
    list.Keys = { { "0123456789abcdef", "lost", "2026-12-01" } };
    CHECK(Release::MakeRevocationList(dir / "old.key", list, dir / "revocation.json", error));
    std::vector<std::string> seeds = { FileSystem::ReadTextFile(dir / "rotation.json"), FileSystem::ReadTextFile(dir / "revocation.json"),
                                       FileSystem::ReadTextFile(dir / "old.pub"), Release::MakeSignatureText("message", oldKeys) };
    Release::TrustStore base;
    base.Keys.push_back({ oldKeys.KeyId, oldKeys.PublicKey, {} });
    auto file = std::make_shared<InputFile>("key.pub");
    FuzzTarget t{ "ReleaseTrust", false, seeds, {} };
    t.Run = [base, file](const std::string& input) {
        std::string keyId, signature, error, message;
        (void)Release::ParseSignatureText(input, keyId, signature);
        Release::TrustedKey key;
        (void)Release::LoadTrustedKey(file->Write(input), key, error);
        std::string publicKey;
        (void)Release::ReadPublicKey(file->Path, publicKey, keyId, error);
        const nlohmann::json json = ParseJson(input, false); // (as the feed reader parses it)
        if (json.is_discarded())
            return;
        Release::TrustStore a = base, b = base;
        (void)Release::ApplyKeyRotation(a, json, false, message);
        (void)Release::ApplyRevocationList(b, json, false, message);
    };
    RunFuzzTarget(t);
}

FUZZ_TEST(CrashReport)
{
    const std::string seed = "=== Zamin crash report ===\nProgram: Zamin Player\nGame: Fuzz 1.0\nEngine: Zamin 0.9 (abc)\nBuild ID: 0011223344\n"
                             "Program build ID: 5566\nTime: 2026-12-03 10:00:00\nReason: SIGSEGV (address 0x10)\nContext: Play mode\n"
                             "System: Linux 6.18 x86_64\n--- Backtrace ---\n#0 libZamin.so(_ZN5Zamin5Scene6UpdateEv+0x10) [0x7f00]\n#1 ZaminPlayer(+0x2000)\n"
                             "--- Registers ---\nrip 0x1\n--- Last log lines ---\n[10:00:00] info: hello\n=== end ===\n";
    auto file = std::make_shared<InputFile>("crash-2026-12-03_10-00-00-fuzz.txt");
    FuzzTarget t{ "CrashReport", false, { seed }, {} };
    t.Run = [file](const std::string& input) {
        Release::CrashRecord record;
        if (Release::ReadCrashReport(file->Write(input), record))
            for (const std::string& frame : record.Backtrace)
                (void)Release::DescribeFrame(frame);
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- network files
FUZZ_TEST(NetSessionFile)
{
    const std::string seed = "17 " + std::string(64, 'a') + "\n";
    auto file = std::make_shared<InputFile>("client.session");
    FuzzTarget t{ "NetSessionFile", false, { seed, std::string(64, '0'), "3 00ff" }, {} };
    t.Run = [file](const std::string& input) {
        uint32_t client = 0;
        Net::Crypto::Key secret{};
        (void)Net::LoadSessionFile(file->Write(input), client, secret);
        Net::Crypto::Key key{};
        std::string error;
        if (input.find('/') == std::string::npos) // (a text with a slash is read as a file path)
            (void)Net::ParseServerKey(input, key, &error);
    };
    RunFuzzTarget(t);
}

// ---------------------------------------------------------------------------------------------- editor files
FUZZ_TEST(EditorFiles)
{
    EditorPreferences prefs;
    RecentFileList recent;
    recent.Add("/tmp/a/A.zproject");
    recent.Add("/tmp/b/B.zproject");
    EditorLayout layout;
    FuzzTarget t{ "EditorFiles", false, { prefs.ToJson(), recent.ToJson(), layout.ToJson() }, {} };
    t.Run = [](const std::string& input) {
        Named("EditorPreferences", [&] {
            EditorPreferences p;
            (void)p.FromJson(input);
        });
        Named("RecentFileList", [&] {
            RecentFileList r;
            (void)r.FromJson(input);
        });
        Named("EditorLayout", [&] {
            EditorLayout l;
            (void)l.FromJson(input);
        });
    };
    RunFuzzTarget(t);
}
