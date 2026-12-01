#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A plugin's manifest: the <Name>.zplugin file in its folder under the project's Plugins/ (docs/Plugins.md).
//
//   {
//     "Name": "Spinner",                  letters, digits, '_' and '-' (the folder's name is not required to match)
//     "Version": "1.2.0",                 major.minor.patch
//     "EngineABI": 1,                     the plugin interface it was built for (PluginEngineABI)
//     "Module": "Binaries/libSpinner.so", relative to the manifest's folder
//     "Description": "...", "Author": "...",
//     "Dependencies": [ { "Name": "Core", "MinVersion": "1.0.0" } ],
//     "Editor": true,                     loaded by the editor
//     "Runtime": true                     loaded by the game (ZaminPlayer) and bundled by an export
//   }
namespace Zamin {

    struct PluginVersion
    {
        int Major = 0, Minor = 0, Patch = 0;
        /// "1.2.3", "1.2" or "1" (missing parts are 0); nothing else.
        static std::optional<PluginVersion> Parse(std::string_view text);
        std::string ToString() const;
        auto operator<=>(const PluginVersion&) const = default;
    };

    struct PluginDependency
    {
        std::string Name;
        PluginVersion MinVersion; ///< 0.0.0: any version
    };

    struct PluginManifest
    {
        std::string Name;
        PluginVersion Version;
        int EngineABI = 0;
        std::filesystem::path Module;
        std::string Description, Author;
        std::vector<PluginDependency> Dependencies;
        bool Editor = true;
        bool Runtime = true;

        /// Reads and checks a manifest; false with a message that names the problem (the file stays unread).
        static bool Parse(const std::string& text, PluginManifest& out, std::string* error);
        static bool Load(const std::filesystem::path& file, PluginManifest& out, std::string* error);
        std::string ToJson() const;
        /// A plugin name: 1-64 letters, digits, '_' or '-', starting with a letter.
        static bool IsValidName(std::string_view name);
    };
}
