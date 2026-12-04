#include "Zamin/Project/ExportBuild.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Utils/StringUtils.h"

#include "Zamin/Asset/AssetTypes.h"
#include "Zamin/Project/Project.h"
#include "Zamin/Utils/FileSystem.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <sys/wait.h>

namespace Zamin {

    namespace fs = std::filesystem;
    using ordered_json = nlohmann::ordered_json;

    // ------------------------------------------------------------------ commands
    std::string ShellQuote(std::string_view text)
    {
        std::string out = "'";
        for (char c : text)
        {
            if (c == '\'')
                out += "'\\''";
            else
                out += c;
        }
        return out + "'";
    }

    int RunShellCommand(const std::string& command, const std::function<void(const std::string&)>& onLine)
    {
        // (Every part of a compound command sends its errors along too.)
        FILE* pipe = ::popen(("{ " + command + "\n} 2>&1").c_str(), "r");
        if (!pipe)
            return -1;
        char buffer[4096];
        std::string line;
        while (std::fgets(buffer, sizeof(buffer), pipe))
        {
            line += buffer;
            if (line.empty() || line.back() != '\n')
                continue; // a longer line goes on
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
                line.pop_back();
            if (onLine)
                onLine(line);
            line.clear();
        }
        if (!line.empty() && onLine)
            onLine(line);
        const int status = ::pclose(pipe);
        if (status == -1)
            return -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

    fs::path ExportModuleBuild::DefaultBuildDirectory(const fs::path& projectDirectory) { return projectDirectory / "Build" / "ExportRelease"; }

    std::string ExportModuleBuild::MakeConfigureCommand() const
    {
        std::error_code ec;
        const bool fresh = !fs::exists(BuildDirectory / "CMakeCache.txt", ec);
        std::string command = "cmake -S " + ShellQuote(ProjectDirectory.string()) + " -B " + ShellQuote(BuildDirectory.string());
        if (fresh && Ninja)
            command += " -G Ninja";
        const fs::path compilerCache = EngineDirectory / "ZaminModuleCompiler.cmake";
        if (fs::is_regular_file(compilerCache, ec))
            command += " -C " + ShellQuote(compilerCache.string());
        command += " -DCMAKE_BUILD_TYPE=Release";
        command += " " + ShellQuote("-DCMAKE_CXX_FLAGS_RELEASE=" + OptimizationFlags);
        command += " " + ShellQuote("-DCMAKE_C_FLAGS_RELEASE=" + OptimizationFlags);
        command += " " + ShellQuote("-DZamin_DIR=" + EngineDirectory.string());
        command += " " + ShellQuote("-DZAMIN_GAME_MODULE_OUTPUT_DIR=" + OutputDirectory.string());
        return command;
    }

    std::string ExportModuleBuild::MakeBuildCommand() const
    {
        return "cmake --build " + ShellQuote(BuildDirectory.string()) + " --config Release --parallel";
    }

    fs::path ExportModuleBuild::ConfiguredEngineDirectory(const fs::path& buildDirectory)
    {
        std::ifstream cache(buildDirectory / "CMakeCache.txt");
        std::string line;
        while (std::getline(cache, line))
        {
            // "Zamin_DIR:PATH=/opt/zamin/versions/0.1.0" (the type is PATH, or another one when set by hand)
            if (!line.starts_with("Zamin_DIR:"))
                continue;
            const size_t equals = line.find('=');
            if (equals == std::string::npos)
                return {};
            std::string value = line.substr(equals + 1);
            while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
                value.pop_back();
            return value;
        }
        return {};
    }

    bool ExportModuleBuild::NeedsConfigure(const fs::path& buildDirectory, const fs::path& engineDirectory)
    {
        std::error_code ec;
        if (!fs::exists(buildDirectory / "CMakeCache.txt", ec))
            return true;
        const fs::path configured = ConfiguredEngineDirectory(buildDirectory);
        if (configured.empty())
            return false; // a cache made without Zamin_DIR (by hand): left as it is
        const fs::path a = fs::weakly_canonical(configured, ec), b = fs::weakly_canonical(engineDirectory, ec);
        return a.lexically_normal() != b.lexically_normal();
    }

    // ------------------------------------------------------------------ strip
    bool BinaryStrip::IsAvailable()
    {
        static const bool available = std::system("command -v strip >/dev/null 2>&1") == 0;
        return available;
    }

    bool BinaryStrip::IsElfFile(const fs::path& file)
    {
        std::ifstream in(file, std::ios::binary);
        char magic[4] = {};
        if (!in.read(magic, 4))
            return false;
        return magic[0] == 0x7f && magic[1] == 'E' && magic[2] == 'L' && magic[3] == 'F';
    }

    StripResult BinaryStrip::Strip(const fs::path& file)
    {
        StripResult result;
        std::error_code ec;
        result.SizeBefore = result.SizeAfter = fs::file_size(file, ec);
        if (ec)
        {
            result.Error = "file not found";
            return result;
        }
        if (!IsElfFile(file))
        {
            result.Error = "not an ELF file";
            return result;
        }
        if (!IsAvailable())
        {
            result.Error = "the strip program is not installed (binutils)";
            return result;
        }
        std::string output;
        const int code = RunShellCommand("strip --strip-unneeded " + ShellQuote(file.string()), [&](const std::string& line) {
            if (!output.empty())
                output += "; ";
            output += line;
        });
        result.SizeAfter = fs::file_size(file, ec);
        result.Ok = code == 0 && !ec;
        if (!result.Ok)
            result.Error = output.empty() ? std::format("strip ended with an error ({})", code) : output;
        return result;
    }

    // ------------------------------------------------------------------ report
    namespace {
        constexpr std::array<const char*, (size_t)ExportCategory::Count> s_CategoryNames = {
            "Binarlar", "Teksturalar", "Modellar", "Audio", "Sahnalar", "Shriftlar", "Ma'lumotlar", "Boshqa"
        };
        constexpr std::array<const char*, (size_t)ExportCategory::Count> s_CategoryKeys = {
            "Binaries", "Textures", "Models", "Audio", "Scenes", "Fonts", "Data", "Other"
        };

        bool IsReportFile(const std::string& relative)
        {
            return relative == ExportReport::JsonFileName || relative == ExportReport::TextFileName || relative == ExportAssets::ReportFileName;
        }
    }

    bool ExportReport::operator==(const ExportReport& o) const
    {
        auto excludedEqual = [](const std::vector<ExcludedAsset>& a, const std::vector<ExcludedAsset>& b) {
            return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const ExcludedAsset& x, const ExcludedAsset& y) {
                       return x.Path == y.Path && x.Size == y.Size && x.Reason == y.Reason && x.Type == y.Type;
                   });
        };
        return Game == o.Game && Version == o.Version && Company == o.Company && OutputDirectory == o.OutputDirectory && Date == o.Date &&
               std::abs(Seconds - o.Seconds) < 1e-3 && Succeeded == o.Succeeded && TotalBytes == o.TotalBytes && FileCount == o.FileCount &&
               Categories == o.Categories && Largest == o.Largest && excludedEqual(Excluded, o.Excluded) && ExcludedBytes == o.ExcludedBytes &&
               ScriptModule == o.ScriptModule && Plugins == o.Plugins && PluginsLeftOut == o.PluginsLeftOut && StrippedBytes == o.StrippedBytes && Warnings == o.Warnings && Errors == o.Errors &&
               Cooked == o.Cooked && CookCacheHits == o.CookCacheHits && CookedAtlases == o.CookedAtlases && CookedGraphs == o.CookedGraphs &&
               GraphCacheHits == o.GraphCacheHits;
    }

    size_t ExportReport::CookedGraphCount() const
    {
        return (size_t)std::count_if(CookedGraphs.begin(), CookedGraphs.end(), [](const CookedGraph& g) { return g.Action == "cooked"; });
    }

    uintmax_t ExportReport::CookedSourceBytes() const
    {
        uintmax_t bytes = 0;
        for (const CookedAsset& a : Cooked)
            if (a.Action == "cooked") bytes += a.SourceBytes;
        return bytes;
    }

    uintmax_t ExportReport::CookedBytes() const
    {
        uintmax_t bytes = 0;
        for (const CookedAsset& a : Cooked)
            if (a.Action == "cooked") bytes += a.CookedBytes;
        return bytes;
    }

    size_t ExportReport::CookedCount() const
    {
        return (size_t)std::count_if(Cooked.begin(), Cooked.end(), [](const CookedAsset& a) { return a.Action == "cooked"; });
    }

    ExportCategory ExportReport::Categorize(const fs::path& path, bool elf)
    {
        const std::string name = StringUtils::ToLower(path.filename().string());
        if (elf || name.ends_with(".so") || name.find(".so.") != std::string::npos)
            return ExportCategory::Binaries;
        const std::string extension = StringUtils::ToLower(path.extension().string());
        if (extension == ".bin" || extension == ".gltf" || extension == ".glb")
            return ExportCategory::Models;
        if (extension == ".zsceneb" || extension == ".znav")
            return ExportCategory::Scenes;
        if (extension == ".png" || extension == ".ico" || extension == ".svg")
        {
            // The game's icons next to the launcher are not the game's textures.
            const std::string first = path.has_parent_path() ? StringUtils::ToLower(path.begin()->string()) : std::string();
            if (first == "icons" || !path.has_parent_path())
                return ExportCategory::Other;
        }
        switch (AssetTypes::FromExtension(extension))
        {
            case AssetType::Texture:
            case AssetType::Environment: return ExportCategory::Textures;
            case AssetType::Model: return ExportCategory::Models;
            case AssetType::Audio: return ExportCategory::Audio;
            case AssetType::Scene:
            case AssetType::Prefab: return ExportCategory::Scenes;
            case AssetType::Font: return ExportCategory::Fonts;
            case AssetType::Material:
            case AssetType::PhysicsMaterial:
            case AssetType::Animation:
            case AssetType::SpriteAnimation:
            case AssetType::ParticlePreset:
            case AssetType::Project: return ExportCategory::Data;
            default: break;
        }
        static const char* s_Data[] = { ".zmeta", ".json", ".zlang", ".zreg", ".glsl", ".vert", ".frag", ".csv", ".zsettings" };
        for (const char* data : s_Data)
            if (extension == data)
                return ExportCategory::Data;
        return ExportCategory::Other;
    }

    const char* ExportReport::GetCategoryName(ExportCategory category)
    {
        return category < ExportCategory::Count ? s_CategoryNames[(size_t)category] : "?";
    }

    const char* ExportReport::GetCategoryKey(ExportCategory category)
    {
        return category < ExportCategory::Count ? s_CategoryKeys[(size_t)category] : "Other";
    }

    void ExportReport::ScanDirectory(const fs::path& directory, size_t largest)
    {
        TotalBytes = 0;
        FileCount = 0;
        Categories = {};
        Largest.clear();
        std::vector<ExportReportFile> files;
        std::error_code ec;
        for (auto it = fs::recursive_directory_iterator(directory, fs::directory_options::skip_permission_denied, ec);
             !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        {
            std::error_code e;
            if (!it->is_regular_file(e))
                continue;
            const std::string relative = fs::relative(it->path(), directory, e).generic_string();
            if (e || IsReportFile(relative))
                continue;
            ExportReportFile file;
            file.Path = relative;
            file.Size = it->file_size(e);
            const bool elf = !it->path().has_extension() && BinaryStrip::IsElfFile(it->path());
            file.Category = Categorize(relative, elf);
            TotalBytes += file.Size;
            FileCount++;
            CategoryTotal& total = Categories[(size_t)file.Category];
            total.Bytes += file.Size;
            total.Files++;
            files.push_back(std::move(file));
        }
        std::sort(files.begin(), files.end(), [](const ExportReportFile& a, const ExportReportFile& b) {
            return a.Size != b.Size ? a.Size > b.Size : a.Path < b.Path;
        });
        if (files.size() > largest)
            files.resize(largest);
        Largest = std::move(files);
    }

    void ExportReport::SetExcluded(const ExportAssetPlan& plan)
    {
        Excluded = plan.Excluded;
        ExcludedBytes = plan.ExcludedBytes;
    }

    std::string ExportReport::ToJson() const
    {
        ordered_json j;
        j["Game"] = Game;
        j["Version"] = Version;
        j["Company"] = Company;
        j["OutputDirectory"] = OutputDirectory;
        j["Date"] = Date;
        j["Seconds"] = std::round(Seconds * 1000.0) / 1000.0;
        j["Succeeded"] = Succeeded;
        j["TotalBytes"] = TotalBytes;
        j["FileCount"] = FileCount;
        ordered_json categories = ordered_json::object();
        for (size_t i = 0; i < Categories.size(); i++)
            categories[GetCategoryKey((ExportCategory)i)] = { { "Bytes", Categories[i].Bytes }, { "Files", Categories[i].Files } };
        j["Categories"] = categories;
        ordered_json largest = ordered_json::array();
        for (const ExportReportFile& file : Largest)
            largest.push_back({ { "Path", file.Path }, { "Size", file.Size }, { "Category", GetCategoryKey(file.Category) } });
        j["Largest"] = largest;
        ordered_json excluded = ordered_json::array();
        for (const ExcludedAsset& asset : Excluded)
            excluded.push_back({ { "Path", asset.Path }, { "Size", asset.Size }, { "Reason", asset.Reason } });
        j["Excluded"] = excluded;
        j["ExcludedBytes"] = ExcludedBytes;
        j["ScriptModule"] = ScriptModule;
        if (!Plugins.empty() || !PluginsLeftOut.empty())
        {
            j["Plugins"] = Plugins;
            j["PluginsLeftOut"] = PluginsLeftOut;
        }
        j["StrippedBytes"] = StrippedBytes;
        if (!Cooked.empty())
        {
            ordered_json cooked = ordered_json::array();
            for (const CookedAsset& a : Cooked)
                cooked.push_back({ { "Path", a.Path }, { "Action", a.Action }, { "SourceBytes", a.SourceBytes }, { "CookedBytes", a.CookedBytes },
                                   { "Size", { a.Width, a.Height } }, { "SourceSize", { a.SourceWidth, a.SourceHeight } }, { "CacheHit", a.CacheHit },
                                   { "Note", a.Note } });
            j["Cook"] = { { "Textures", cooked }, { "CacheHits", CookCacheHits }, { "Atlases", CookedAtlases },
                          { "Seconds", std::round(CookSeconds * 1000.0) / 1000.0 } };
        }
        if (!CookedGraphs.empty())
        {
            ordered_json graphs = ordered_json::array();
            for (const CookedGraph& g : CookedGraphs)
                graphs.push_back({ { "Path", g.Path }, { "Action", g.Action }, { "SourceBytes", g.SourceBytes }, { "CookedBytes", g.CookedBytes },
                                   { "Nodes", g.Nodes }, { "CacheHit", g.CacheHit }, { "Note", g.Note } });
            j["GraphCook"] = { { "Graphs", graphs }, { "CacheHits", GraphCacheHits }, { "Seconds", std::round(GraphCookSeconds * 1000.0) / 1000.0 } };
        }
        j["Warnings"] = Warnings;
        j["Errors"] = Errors;
        return j.dump(4);
    }

    bool ExportReport::FromJson(const std::string& text, ExportReport& out)
    {
        const ordered_json j = ParseJson<ordered_json>(text, false);
        if (j.is_discarded() || !j.is_object())
            return false;
        ExportReport r;
        auto str = [&](const char* key, std::string& value) {
            if (auto it = j.find(key); it != j.end() && it->is_string())
                value = it->get<std::string>();
        };
        auto size = [](const ordered_json& o, const char* key) -> uintmax_t {
            if (auto it = o.find(key); it != o.end() && it->is_number_unsigned())
                return it->get<uintmax_t>();
            return 0;
        };
        str("Game", r.Game);
        str("Version", r.Version);
        str("Company", r.Company);
        str("OutputDirectory", r.OutputDirectory);
        str("Date", r.Date);
        str("ScriptModule", r.ScriptModule);
        for (const char* key : { "Plugins", "PluginsLeftOut" })
            if (auto it = j.find(key); it != j.end() && it->is_array())
                for (const auto& name : *it)
                    if (name.is_string())
                        (std::string_view(key) == "Plugins" ? r.Plugins : r.PluginsLeftOut).push_back(name.get<std::string>());
        if (auto it = j.find("Seconds"); it != j.end() && it->is_number())
            r.Seconds = it->get<double>();
        if (auto it = j.find("Succeeded"); it != j.end() && it->is_boolean())
            r.Succeeded = it->get<bool>();
        r.TotalBytes = size(j, "TotalBytes");
        r.FileCount = (size_t)size(j, "FileCount");
        r.ExcludedBytes = size(j, "ExcludedBytes");
        r.StrippedBytes = size(j, "StrippedBytes");
        if (auto it = j.find("Categories"); it != j.end() && it->is_object())
            for (size_t i = 0; i < r.Categories.size(); i++)
                if (auto c = it->find(GetCategoryKey((ExportCategory)i)); c != it->end() && c->is_object())
                {
                    r.Categories[i].Bytes = size(*c, "Bytes");
                    r.Categories[i].Files = (size_t)size(*c, "Files");
                }
        auto category = [](const std::string& key) {
            for (size_t i = 0; i < (size_t)ExportCategory::Count; i++)
                if (key == s_CategoryKeys[i])
                    return (ExportCategory)i;
            return ExportCategory::Other;
        };
        if (auto it = j.find("Largest"); it != j.end() && it->is_array())
            for (const auto& item : *it)
                if (item.is_object() && item.contains("Path") && item["Path"].is_string())
                    r.Largest.push_back({ item["Path"].get<std::string>(), size(item, "Size"),
                                          category(item.value("Category", std::string("Other"))) });
        if (auto it = j.find("Excluded"); it != j.end() && it->is_array())
            for (const auto& item : *it)
                if (item.is_object() && item.contains("Path") && item["Path"].is_string())
                {
                    ExcludedAsset asset;
                    asset.Path = item["Path"].get<std::string>();
                    asset.Type = AssetTypes::FromPath(asset.Path);
                    asset.Size = size(item, "Size");
                    asset.Reason = item.value("Reason", std::string());
                    r.Excluded.push_back(std::move(asset));
                }
        if (auto it = j.find("Cook"); it != j.end() && it->is_object())
        {
            r.CookCacheHits = (size_t)size(*it, "CacheHits");
            r.CookedAtlases = (size_t)size(*it, "Atlases");
            if (auto s = it->find("Seconds"); s != it->end() && s->is_number()) r.CookSeconds = s->get<double>();
            if (auto list = it->find("Textures"); list != it->end() && list->is_array())
                for (const auto& item : *list)
                {
                    if (!item.is_object()) continue;
                    CookedAsset a;
                    a.Path = item.value("Path", std::string());
                    a.Action = item.value("Action", std::string());
                    a.SourceBytes = size(item, "SourceBytes");
                    a.CookedBytes = size(item, "CookedBytes");
                    if (item.contains("Size") && item["Size"].is_array() && item["Size"].size() == 2)
                    {
                        a.Width = item["Size"][0].get<uint32_t>();
                        a.Height = item["Size"][1].get<uint32_t>();
                    }
                    if (item.contains("SourceSize") && item["SourceSize"].is_array() && item["SourceSize"].size() == 2)
                    {
                        a.SourceWidth = item["SourceSize"][0].get<uint32_t>();
                        a.SourceHeight = item["SourceSize"][1].get<uint32_t>();
                    }
                    a.CacheHit = item.value("CacheHit", false);
                    a.Note = item.value("Note", std::string());
                    r.Cooked.push_back(std::move(a));
                }
        }
        if (auto it = j.find("GraphCook"); it != j.end() && it->is_object())
        {
            r.GraphCacheHits = (size_t)size(*it, "CacheHits");
            if (auto s = it->find("Seconds"); s != it->end() && s->is_number()) r.GraphCookSeconds = s->get<double>();
            if (auto list = it->find("Graphs"); list != it->end() && list->is_array())
                for (const auto& item : *list)
                {
                    if (!item.is_object()) continue;
                    CookedGraph g;
                    g.Path = item.value("Path", std::string());
                    g.Action = item.value("Action", std::string());
                    g.SourceBytes = size(item, "SourceBytes");
                    g.CookedBytes = size(item, "CookedBytes");
                    g.Nodes = (uint32_t)size(item, "Nodes");
                    g.CacheHit = item.value("CacheHit", false);
                    g.Note = item.value("Note", std::string());
                    r.CookedGraphs.push_back(std::move(g));
                }
        }
        for (auto [key, list] : { std::pair<const char*, std::vector<std::string>*>{ "Warnings", &r.Warnings }, { "Errors", &r.Errors } })
            if (auto it = j.find(key); it != j.end() && it->is_array())
                for (const auto& item : *it)
                    if (item.is_string())
                        list->push_back(item.get<std::string>());
        out = std::move(r);
        return true;
    }

    std::string ExportReport::ToText() const
    {
        std::string text = std::format("{} {} - export report\n", Game.empty() ? std::string("Game") : Game, Version);
        if (!Company.empty())
            text += "Company: " + Company + "\n";
        text += std::format("Folder: {}\nDate: {}\nStatus: {} ({:.1f} s)\n", OutputDirectory, Date, Succeeded ? "succeeded" : "with errors", Seconds);
        text += std::format("Total: {} files, {}\n", FileCount, ExportAssets::FormatSize(TotalBytes));
        if (!ScriptModule.empty())
            text += "Script module: " + ScriptModule + "\n";
        if (!Plugins.empty() || !PluginsLeftOut.empty())
        {
            std::string in, out;
            for (const auto& name : Plugins) in += (in.empty() ? "" : ", ") + name;
            for (const auto& name : PluginsLeftOut) out += (out.empty() ? "" : ", ") + name;
            text += "Plugins: " + (in.empty() ? std::string("none") : in) + (out.empty() ? std::string() : " (left out: " + out + ")") + "\n";
        }
        if (StrippedBytes > 0)
            text += "strip: binaries " + ExportAssets::FormatSize(StrippedBytes) + " smaller\n";

        text += "\nBy type:\n";
        for (size_t i = 0; i < Categories.size(); i++)
        {
            const CategoryTotal& c = Categories[i];
            if (c.Files == 0)
                continue;
            const double percent = TotalBytes ? 100.0 * (double)c.Bytes / (double)TotalBytes : 0.0;
            text += std::format("  {:<14}{:>10}  {:>5.1f}%  {} files\n", GetCategoryKey((ExportCategory)i), ExportAssets::FormatSize(c.Bytes), percent,
                                c.Files);
        }
        if (!Largest.empty())
        {
            text += "\nLargest files:\n";
            for (const ExportReportFile& file : Largest)
                text += std::format("  {:>10}  {:<12}  {}\n", ExportAssets::FormatSize(file.Size), GetCategoryKey(file.Category), file.Path);
        }
        text += std::format("\nExcluded assets: {} ({})\n", Excluded.size(), ExportAssets::FormatSize(ExcludedBytes));
        for (const ExcludedAsset& asset : Excluded)
            text += std::format("  {:>10}  {}  ({})\n", ExportAssets::FormatSize(asset.Size), asset.Path, asset.Reason);
        if (!Cooked.empty())
        {
            text += std::format("\nCooked textures: {} of {} ({} -> {}), {} from the cook cache, {} atlas pages re-packed, {:.2f} s\n", CookedCount(),
                                Cooked.size(), ExportAssets::FormatSize(CookedSourceBytes()), ExportAssets::FormatSize(CookedBytes()), CookCacheHits,
                                CookedAtlases, CookSeconds);
            for (const CookedAsset& a : Cooked)
                text += std::format("  {:<7} {:>10} -> {:>10}  {}x{}{}  {}{}\n", a.Action, ExportAssets::FormatSize(a.SourceBytes), ExportAssets::FormatSize(a.CookedBytes),
                                    a.Width, a.Height, a.Width != a.SourceWidth || a.Height != a.SourceHeight ? std::format(" (from {}x{})", a.SourceWidth, a.SourceHeight) : "",
                                    a.Path, a.Note.empty() ? "" : "  (" + a.Note + ")");
        }
        if (!CookedGraphs.empty())
        {
            uintmax_t source = 0, cooked = 0;
            for (const CookedGraph& g : CookedGraphs)
                if (g.Action == "cooked") source += g.SourceBytes, cooked += g.CookedBytes;
            text += std::format("\nCooked graphs: {} of {} ({} -> {}), {} from the cook cache, {:.2f} s\n", CookedGraphCount(), CookedGraphs.size(),
                                ExportAssets::FormatSize(source), ExportAssets::FormatSize(cooked), GraphCacheHits, GraphCookSeconds);
            for (const CookedGraph& g : CookedGraphs)
                text += std::format("  {:<8} {:>10} -> {:>10}  {:>5} nodes  {}{}\n", g.Action, ExportAssets::FormatSize(g.SourceBytes), ExportAssets::FormatSize(g.CookedBytes),
                                    g.Nodes, g.Path, g.Note.empty() ? "" : "  (" + g.Note + ")");
        }
        text += std::format("\nWarnings: {}\n", Warnings.size());
        for (const std::string& warning : Warnings)
            text += "  - " + warning + "\n";
        if (!Errors.empty())
        {
            text += std::format("\nErrors: {}\n", Errors.size());
            for (const std::string& error : Errors)
                text += "  - " + error + "\n";
        }
        return text;
    }

    bool ExportReport::Write(const fs::path& directory) const
    {
        const bool json = FileSystem::WriteTextFile(directory / JsonFileName, ToJson());
        const bool text = FileSystem::WriteTextFile(directory / TextFileName, ToText());
        return json && text;
    }

    bool ExportReport::Read(const fs::path& directory, ExportReport& out)
    {
        std::error_code ec;
        const fs::path file = directory / JsonFileName;
        if (!fs::exists(file, ec))
            return false;
        return FromJson(FileSystem::ReadTextFile(file), out);
    }

    // ------------------------------------------------------------------ the exported folder
    std::vector<std::string> ExportFiles::CheckExportFolder(const fs::path& folder, const std::string& gameName, bool scriptModule)
    {
        std::vector<std::string> problems;
        std::error_code ec;
        if (!fs::is_directory(folder, ec))
        {
            problems.push_back(std::format("no export folder: {}", folder.string()));
            return problems;
        }
        auto executable = [&](const fs::path& file, const std::string& what) {
            std::error_code e;
            if (!fs::is_regular_file(file, e))
                problems.push_back(std::format("{} missing: {}", what, file.filename().string()));
            else if ((fs::status(file, e).permissions() & fs::perms::owner_exec) == fs::perms::none)
                problems.push_back(std::format("{} cannot be run (no execute permission): {}", what, file.filename().string()));
        };
        executable(folder / (gameName + ".sh"), "launch script");
        executable(folder / "ZaminPlayer", "player");
        bool engine = false;
        for (const auto& entry : fs::directory_iterator(folder, ec))
            if (entry.path().filename().string().starts_with("libZamin") && entry.is_regular_file(ec))
                engine = true;
        if (!engine)
            problems.push_back("the engine library is missing (libZamin.so)");
        if (!fs::is_directory(folder / "Resources", ec) || fs::is_empty(folder / "Resources", ec))
            problems.push_back("the Resources/ folder is missing or empty (fonts, shaders)");
        if (!fs::is_regular_file(folder / (gameName + ".desktop"), ec))
            problems.push_back(std::format("{}.desktop is missing", gameName));
        executable(folder / DesktopInstallScriptName, DesktopInstallScriptName);

        // The game: Game/<one>.zproject and what it names.
        const fs::path game = folder / "Game";
        std::vector<fs::path> projects;
        for (const auto& entry : fs::directory_iterator(game, ec))
            if (entry.path().extension() == ".zproject")
                projects.push_back(entry.path());
        if (projects.empty())
        {
            problems.push_back("no .zproject in the Game/ folder");
            return problems;
        }
        if (projects.size() > 1)
            problems.push_back(std::format("the Game/ folder has {} .zproject files (the player opens the first)", projects.size()));
        ProjectConfig config;
        std::string error;
        if (!ProjectSerializer::ConfigFromString(FileSystem::ReadTextFile(projects.front()), config, nullptr, &error))
        {
            problems.push_back(std::format("{} could not be read: {}", projects.front().filename().string(), error));
            return problems;
        }
        const fs::path assets = game / config.AssetDirectory;
        if (!fs::is_directory(assets, ec))
        {
            problems.push_back(std::format("no assets folder: Game/{}", config.AssetDirectory.generic_string()));
            return problems;
        }
        const fs::path start = Project::ResolveStartScene(config, assets);
        if (start.empty())
            problems.push_back("no start scene (neither StartScene nor a scene in the build list)");
        else if (!fs::is_regular_file(assets / start, ec))
            problems.push_back(std::format("the start scene file is missing: {}", start.generic_string()));
        for (const BuildSceneEntry& scene : config.BuildScenes)
            if (scene.Enabled && !fs::is_regular_file(assets / scene.Path, ec))
                problems.push_back(std::format("build scene missing: {}", scene.Path.generic_string()));
        if (!fs::is_regular_file(game / Project::BuildAssetRegistryFile, ec))
            problems.push_back(std::format("no asset registry: Game/{}", Project::BuildAssetRegistryFile));
        if (scriptModule && !config.ScriptModulePath.empty() && !fs::is_regular_file(game / config.ScriptModulePath, ec))
            problems.push_back(std::format("no script module: Game/{}", config.ScriptModulePath.generic_string()));
        return problems;
    }

}
