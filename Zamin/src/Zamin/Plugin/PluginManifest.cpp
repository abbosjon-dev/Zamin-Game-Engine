#include "Zamin/Plugin/PluginManifest.h"
#include "Zamin/Core/JsonParse.h"
#include "Zamin/Utils/FileSystem.h"

#include <nlohmann/json.hpp>

#include <charconv>
#include <format>
#include <set>

namespace Zamin {
    using ordered_json = nlohmann::ordered_json;

    std::optional<PluginVersion> PluginVersion::Parse(std::string_view text)
    {
        PluginVersion version;
        int* parts[3] = { &version.Major, &version.Minor, &version.Patch };
        size_t count = 0;
        while (count < 3)
        {
            const size_t dot = text.find('.');
            const std::string_view part = text.substr(0, dot);
            if (part.empty() || part.size() > 6 || part.find_first_not_of("0123456789") != std::string_view::npos)
                return std::nullopt;
            std::from_chars(part.data(), part.data() + part.size(), *parts[count]);
            ++count;
            if (dot == std::string_view::npos)
                return version;
            text.remove_prefix(dot + 1);
        }
        return std::nullopt; // a fourth part
    }

    std::string PluginVersion::ToString() const { return std::format("{}.{}.{}", Major, Minor, Patch); }

    bool PluginManifest::IsValidName(std::string_view name)
    {
        if (name.empty() || name.size() > 64 || !((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= 'a' && name[0] <= 'z')))
            return false;
        for (char c : name)
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
                return false;
        return true;
    }

    bool PluginManifest::Parse(const std::string& text, PluginManifest& out, std::string* error)
    {
        auto fail = [&](std::string message) {
            if (error) *error = std::move(message);
            return false;
        };
        const ordered_json j = ParseJson<ordered_json>(text, false);
        if (j.is_discarded() || !j.is_object())
            return fail("the manifest is not a JSON object");
        PluginManifest m;
        auto string = [&](const char* key, std::string& value, bool required) {
            auto it = j.find(key);
            if (it == j.end())
                return !required;
            if (!it->is_string())
                return false;
            value = it->get<std::string>();
            return true;
        };
        if (!string("Name", m.Name, true) || !IsValidName(m.Name))
            return fail("\"Name\" must be 1-64 letters, digits, '_' or '-', starting with a letter");
        std::string version;
        if (!string("Version", version, true))
            return fail("\"Version\" is missing (major.minor.patch)");
        auto parsed = PluginVersion::Parse(version);
        if (!parsed)
            return fail(std::format("\"Version\" '{}' is not major.minor.patch", version));
        m.Version = *parsed;
        auto abi = j.find("EngineABI");
        if (abi == j.end() || !abi->is_number_integer() || abi->get<int64_t>() < 1 || abi->get<int64_t>() > 1000000)
            return fail("\"EngineABI\" is missing or not a positive integer");
        m.EngineABI = (int)abi->get<int64_t>();
        std::string module;
        if (!string("Module", module, true) || module.empty())
            return fail("\"Module\" (the plugin's .so, relative to its folder) is missing");
        const std::filesystem::path modulePath(module);
        if (modulePath.is_absolute())
            return fail("\"Module\" must be relative to the plugin's folder");
        for (const auto& part : modulePath)
            if (part == "..")
                return fail("\"Module\" must stay inside the plugin's folder (no '..')");
        if (modulePath.extension() != ".so")
            return fail("\"Module\" must name a .so file");
        m.Module = modulePath;
        if (!string("Description", m.Description, false) || !string("Author", m.Author, false))
            return fail("\"Description\" and \"Author\" must be strings");
        for (const char* key : { "Editor", "Runtime" })
        {
            auto it = j.find(key);
            if (it == j.end())
                continue;
            if (!it->is_boolean())
                return fail(std::format("\"{}\" must be true or false", key));
            (std::string_view(key) == "Editor" ? m.Editor : m.Runtime) = it->get<bool>();
        }
        if (!m.Editor && !m.Runtime)
            return fail("\"Editor\" and \"Runtime\" are both false: nothing would load the plugin");
        if (auto deps = j.find("Dependencies"); deps != j.end())
        {
            if (!deps->is_array())
                return fail("\"Dependencies\" must be a list");
            std::set<std::string> seen;
            for (const auto& d : *deps)
            {
                PluginDependency dependency;
                if (d.is_string())
                    dependency.Name = d.get<std::string>();
                else if (d.is_object() && d.contains("Name") && d["Name"].is_string())
                {
                    dependency.Name = d["Name"].get<std::string>();
                    if (auto min = d.find("MinVersion"); min != d.end())
                    {
                        auto v = min->is_string() ? PluginVersion::Parse(min->get<std::string>()) : std::nullopt;
                        if (!v)
                            return fail(std::format("the dependency {}'s \"MinVersion\" is not major.minor.patch", dependency.Name));
                        dependency.MinVersion = *v;
                    }
                }
                else
                    return fail("a dependency must be a name or { \"Name\", \"MinVersion\" }");
                if (!IsValidName(dependency.Name))
                    return fail(std::format("the dependency name '{}' is not a valid plugin name", dependency.Name));
                if (dependency.Name == m.Name)
                    return fail("the plugin depends on itself");
                if (!seen.insert(dependency.Name).second)
                    return fail(std::format("the dependency {} is listed twice", dependency.Name));
                m.Dependencies.push_back(std::move(dependency));
            }
        }
        out = std::move(m);
        return true;
    }

    bool PluginManifest::Load(const std::filesystem::path& file, PluginManifest& out, std::string* error)
    {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec))
        {
            if (error) *error = "the manifest file is missing";
            return false;
        }
        if (std::filesystem::file_size(file, ec) > 256 * 1024)
        {
            if (error) *error = "the manifest is larger than 256 KiB";
            return false;
        }
        return Parse(FileSystem::ReadTextFile(file), out, error);
    }

    std::string PluginManifest::ToJson() const
    {
        ordered_json j;
        j["Name"] = Name;
        j["Version"] = Version.ToString();
        j["EngineABI"] = EngineABI;
        j["Module"] = Module.generic_string();
        if (!Description.empty()) j["Description"] = Description;
        if (!Author.empty()) j["Author"] = Author;
        if (!Dependencies.empty())
        {
            ordered_json deps = ordered_json::array();
            for (const auto& d : Dependencies)
            {
                ordered_json dep = { { "Name", d.Name } };
                if (d.MinVersion != PluginVersion{}) dep["MinVersion"] = d.MinVersion.ToString();
                deps.push_back(std::move(dep));
            }
            j["Dependencies"] = std::move(deps);
        }
        j["Editor"] = Editor;
        j["Runtime"] = Runtime;
        return j.dump(2) + "\n";
    }
}
