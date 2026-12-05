// P8 quality gate, the migration path (docs/Migration.md#tests): the oldest file of every versioned format, opened in
// one place. Tests/Fixtures/OldestFormats/ holds one frozen file per format at the oldest version the engine still reads
// (the project / scene / prefab chains from v0, visual graphs from v1, world definitions from v1, the binary formats as
// the engine first wrote them ...). Each is read with the engine's own reader, checked for a value it carries and, where
// the format has a writer, written back and read again in the current version.
//
// The list below must cover every row of Migration.md's "The versioned formats" table (a new versioned format adds its
// oldest file here), and every file of the fixture folder must be used. The fixtures are never regenerated: a change
// that cannot read one of them any more is a break of the migration path, not a stale fixture.
#include "TestAssertions.h"

#include <Zamin/AI/NavBakeFile.h>
#include <Zamin/Asset/AssetRegistry.h>
#include <Zamin/Asset/SpriteAtlas.h>
#include <Zamin/Asset/TextureCook.h>
#include <Zamin/Gameplay/SaveModel.h>
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Plugin/PluginManifest.h>
#include <Zamin/Project/Project.h>
#include <Zamin/Project/ProjectMigration.h>
#include <Zamin/Renderer/MaterialAsset.h>
#include <Zamin/Scene/Entity.h>
#include <Zamin/Scene/PropertyAnimation.h>
#include <Zamin/Scene/Scene.h>
#include <Zamin/Scene/SceneMigration.h>
#include <Zamin/Scene/SceneSerializer.h>
#include <Zamin/Scene/SpriteClip.h>
#include <Zamin/Scene/TerrainStreaming.h>
#include <Zamin/Scene/WorldCheckpoint.h>
#include <Zamin/Scene/WorldManifest.h>
#include <Zamin/Scene/WorldStreaming.h>
#include <Zamin/Scripting/Visual/VisualGraph.h>
#include <Zamin/Scripting/Visual/VisualGraphBytecode.h>
#include <Zamin/Utils/FileSystem.h>

#include <nlohmann/json.hpp>

#include <format>
#include <functional>
#include <set>
#include <sstream>

using namespace Zamin;
namespace fs = std::filesystem;

#define FAIL(message) ZaminTest::CheckFailed(__FILE__, __LINE__, std::string(message).c_str())

namespace {
    const fs::path& OldestDir()
    {
        static const fs::path dir = fs::path(ZAMIN_SOURCE_DIR) / "Tests" / "Fixtures" / "OldestFormats";
        return dir;
    }
    std::vector<uint8_t> ReadBytes(const fs::path& file)
    {
        const std::string text = FileSystem::ReadTextFile(file);
        return { text.begin(), text.end() };
    }

    struct OldestFile
    {
        const char* Row;                 // the first cell of the row in Migration.md's table, up to its first " ("
        std::vector<fs::path> Files;     // relative to the source folder
        std::function<bool(const std::vector<fs::path>&, std::string&)> Open; // false with what went wrong
    };

    // The formats that are not a file of their own, with the test that covers them instead.
    const std::map<std::string, std::string> NotAFile = {
        { "game module / plugin library", "the SDK fingerprint of the running engine: ModuleABI*, PluginLoad*, ctest ModuleRebuild" },
    };

#define REQUIRE_OPEN(cond, what)                                                                                                  \
    do                                                                                                                            \
    {                                                                                                                             \
        if (!(cond))                                                                                                              \
        {                                                                                                                         \
            why = std::string(what);                                                                                              \
            return false;                                                                                                         \
        }                                                                                                                         \
    } while (0)

    std::vector<OldestFile> OldestFiles()
    {
        const std::string dir = "Tests/Fixtures/OldestFormats/";
        std::vector<OldestFile> list;

        list.push_back({ "project", { dir + "Project.v0.zproject" }, [](const auto& f, std::string& why) {
            const std::string text = FileSystem::ReadTextFile(f[0]);
            REQUIRE_OPEN(ProjectMigration::ReadVersion(text) == 0, "not a v0 (flat) project file");
            ProjectConfig config;
            ProjectMigrationResult migration;
            std::string error;
            REQUIRE_OPEN(ProjectSerializer::ConfigFromString(text, config, &migration, &error), "refused: " + error);
            REQUIRE_OPEN(migration.FileVersion == 0 && migration.Version == ProjectMigration::CurrentVersion, migration.Summary());
            REQUIRE_OPEN(config.Name == "Oldest" && config.StartScene == "Scenes/Start.zscene" && config.BuildScenes.size() == 2 && config.BuildScenes[1].Enabled &&
                             config.Tags == std::vector<std::string>{ "Hero" },
                         "the flat keys were not read");
            const std::string written = ProjectSerializer::ConfigToString(config);
            ProjectConfig again;
            ProjectMigrationResult m2;
            REQUIRE_OPEN(ProjectMigration::ReadVersion(written) == ProjectMigration::CurrentVersion && ProjectSerializer::ConfigFromString(written, again, &m2, &error) &&
                             !m2.Migrated() && again.Name == "Oldest" && again.BuildScenes.size() == 2,
                         "written back: " + error);
            return true;
        } });

        list.push_back({ "scene", { "Tests/Fixtures/Scenes/LegacyV0.zscene" }, [](const auto& f, std::string& why) {
            REQUIRE_OPEN(SceneMigration::ReadVersion(FileSystem::ReadTextFile(f[0])) == 0, "not a v0 scene");
            auto scene = CreateRef<Scene>();
            SceneSerializer serializer(scene);
            REQUIRE_OPEN(serializer.Deserialize(f[0]), "refused: " + serializer.GetLastError());
            REQUIRE_OPEN(serializer.GetMigration().FileVersion == 0 && serializer.GetMigration().Version == SceneMigration::CurrentVersion, serializer.GetMigration().Summary());
            REQUIRE_OPEN(scene->FindEntityByName("Ota") && scene->FindEntityByName("Bola") && scene->FindEntityByName("Yozuv"), "the v0 names were not read");
            const std::string written = SceneSerializer(scene).SerializeToString();
            auto again = CreateRef<Scene>();
            SceneSerializer reader(again);
            REQUIRE_OPEN(SceneMigration::ReadVersion(written) == SceneMigration::CurrentVersion && reader.DeserializeFromString(written) && !reader.GetMigration().Migrated() &&
                             again->FindEntityByName("Bola"),
                         "written back");
            return true;
        } });

        list.push_back({ "prefab", { dir + "Prefab.v0.zprefab" }, [](const auto& f, std::string& why) {
            const std::string text = FileSystem::ReadTextFile(f[0]);
            REQUIRE_OPEN(SceneMigration::ReadVersion(text) == 0, "not a v0 entity set");
            auto scene = CreateRef<Scene>();
            SceneLoadReport report;
            SceneMigrationResult migration;
            SceneSerializer::EntitySetReadOptions options;
            options.Report = &report;
            options.Migration = &migration;
            const auto entities = SceneSerializer::DeserializeEntities(*scene, text, options);
            REQUIRE_OPEN(entities.size() == 1 && report.Count(SceneLoadIssue::Severity::Error) == 0 && migration.FileVersion == 0, "refused or with errors");
            Entity e = scene->FindEntityByName("Oldest prefab");
            REQUIRE_OPEN(e && e.GetComponent<TransformComponent>().Translation == glm::vec3(1, 2, 0) && e.HasComponent<SpriteRendererComponent>(), "its entity was not read");
            const std::string written = SceneSerializer::SerializeEntities(*scene, { e }, false);
            REQUIRE_OPEN(SceneMigration::ReadVersion(written) == SceneMigration::CurrentVersion && written.find("\"Kind\": \"Prefab\"") != std::string::npos, "written back");
            return true;
        } });

        list.push_back({ "visual graph", { dir + "Graph.v1.zgraph" }, [](const auto& f, std::string& why) {
            Visual::Graph graph;
            try
            {
                graph = Visual::Graph::Parse(nlohmann::json::parse(FileSystem::ReadTextFile(f[0])));
            }
            catch (const std::exception& e)
            {
                why = std::string("refused: ") + e.what();
                return false;
            }
            REQUIRE_OPEN(graph.SourceVersion == 1 && graph.Validate().empty() && graph.Variables.size() == 2 && graph.Nodes.size() == 3, "not read as a valid v1 graph");
            Visual::Program program;
            std::string error;
            REQUIRE_OPEN(Visual::Machine::Prepare(graph, program, error), "does not prepare: " + error);
            const auto written = graph.Serialize();
            REQUIRE_OPEN(written["Version"] == Visual::Graph::FormatVersion, "not written in the current version");
            const auto again = Visual::Graph::Parse(written);
            REQUIRE_OPEN(again.SourceVersion == Visual::Graph::FormatVersion && again.Serialize() == written, "written back");
            return true;
        } });

        list.push_back({ "world definition", { dir + "World.v1.zworld" }, [](const auto& f, std::string& why) {
            WorldManifest manifest;
            WorldStreaming::Policy policy;
            std::string error;
            REQUIRE_OPEN(nlohmann::json::parse(FileSystem::ReadTextFile(f[0]))["Version"] == WorldManifest::OldestVersion, "not the oldest version");
            REQUIRE_OPEN(WorldStreaming::LoadDefinition(f[0], manifest, policy, error), "refused: " + error);
            REQUIRE_OPEN(manifest.Cells.size() == 2 && policy.ViewDirectionWeight == 0 && policy.AlwaysLoadedLayers.empty() && !policy.PersistCellState, "not read as v1");
            std::string text;
            REQUIRE_OPEN(manifest.Serialize(text, error), "not written: " + error);
            WorldManifest again;
            REQUIRE_OPEN(nlohmann::json::parse(text)["Version"] == WorldManifest::Version && again.Deserialize(text, error) && again.Cells.size() == 2, "written back: " + error);
            return true;
        } });

        list.push_back({ "material", { dir + "Material.v1.zmat" }, [](const auto& f, std::string& why) {
            MaterialData data;
            std::string error;
            REQUIRE_OPEN(MaterialSerializer::DeserializeFromString(FileSystem::ReadTextFile(f[0]), data, &error), "refused: " + error);
            REQUIRE_OPEN(data.AlbedoMap == "Textures/Oldest.png" && data.Roughness == 0.55f && data.Tiling == glm::vec2(2.0f), "its values were not read");
            MaterialData again;
            REQUIRE_OPEN(MaterialSerializer::DeserializeFromString(MaterialSerializer::SerializeToString(data), again, &error) && again.AlbedoMap == data.AlbedoMap, "written back: " + error);
            return true;
        } });

        list.push_back({ "sprite clip, property clip", { dir + "SpriteClip.v1.zsanim", dir + "PropertyClip.v1.zanim" }, [](const auto& f, std::string& why) {
            SpriteClip clip;
            std::string error;
            REQUIRE_OPEN(SpriteClipSerializer::DeserializeFromString(FileSystem::ReadTextFile(f[0]), clip, &error), "sprite clip refused: " + error);
            REQUIRE_OPEN(clip.Frames.size() == 2 && clip.FPS == 2.5f, "the sprite clip's frames were not read");
            SpriteClip clipAgain;
            REQUIRE_OPEN(SpriteClipSerializer::DeserializeFromString(SpriteClipSerializer::SerializeToString(clip), clipAgain, &error) && clipAgain.Frames == clip.Frames, "sprite clip written back");
            PropertyClip property;
            REQUIRE_OPEN(PropertyClipSerializer::DeserializeFromString(FileSystem::ReadTextFile(f[1]), property, &error), "property clip refused: " + error);
            REQUIRE_OPEN(property.Tracks.size() == 1 && property.Duration == 3.0f, "the property clip's track was not read");
            PropertyClip propertyAgain;
            REQUIRE_OPEN(PropertyClipSerializer::DeserializeFromString(PropertyClipSerializer::SerializeToString(property), propertyAgain, &error) && propertyAgain.Tracks.size() == 1,
                         "property clip written back");
            return true;
        } });

        list.push_back({ "sprite atlas, terrain tile set", { dir + "SpriteAtlas.v1.zatlas", dir + "TerrainTileSet.v1.zterrain" }, [](const auto& f, std::string& why) {
            SpriteAtlasDefinition atlas;
            std::string error;
            REQUIRE_OPEN(SpriteAtlasDefinition::FromJson(FileSystem::ReadTextFile(f[0]), atlas, &error), "atlas refused: " + error);
            REQUIRE_OPEN(atlas.Sources == "Sprites/Oldest" && atlas.SourceHash == 0x1a0cd2932ce366daull, "the atlas was not read");
            SpriteAtlasDefinition atlasAgain;
            REQUIRE_OPEN(SpriteAtlasDefinition::FromJson(atlas.ToJson(), atlasAgain, &error) && atlasAgain.Sources == atlas.Sources, "atlas written back");
            TerrainTileSet set;
            REQUIRE_OPEN(TerrainTileSet::FromJson(FileSystem::ReadTextFile(f[1]), set, &error), "tile set refused: " + error);
            REQUIRE_OPEN(set.Validate().empty(), "tile set: " + set.Validate());
            TerrainTileSet setAgain;
            REQUIRE_OPEN(TerrainTileSet::FromJson(set.ToJson(), setAgain, &error) && setAgain.ToJson() == set.ToJson(), "tile set written back");
            return true;
        } });

        list.push_back({ "the editor's asset registry cache", { dir + "AssetRegistry.v1.json" }, [](const auto& f, std::string& why) {
            AssetRegistry::Snapshot snapshot;
            std::string error;
            size_t skipped = 0;
            REQUIRE_OPEN(AssetRegistry::Deserialize(FileSystem::ReadTextFile(f[0]), snapshot, &error, &skipped), "refused: " + error);
            REQUIRE_OPEN(snapshot.size() == 2 && skipped == 0 && snapshot[0].Path == "Textures/Oldest.png", std::format("{} entries, {} skipped", snapshot.size(), skipped));
            AssetRegistry::Snapshot again;
            REQUIRE_OPEN(AssetRegistry::Deserialize(AssetRegistry::SerializeSnapshot(snapshot), again, &error) && again == snapshot, "written back: " + error);
            return true;
        } });

        list.push_back({ "baked navigation", { dir + "NavBake.v1.znav" }, [](const auto& f, std::string& why) {
            const std::vector<uint8_t> bytes = ReadBytes(f[0]);
            NavBakeList entries;
            std::string error;
            REQUIRE_OPEN(NavBakeFile::Read(bytes, entries, &error), "refused: " + error);
            REQUIRE_OPEN(!entries.empty(), "no grid");
            NavBakeList again;
            REQUIRE_OPEN(NavBakeFile::Read(NavBakeFile::Write(entries), again, &error) && again.size() == entries.size(), "written back: " + error);
            return true;
        } });

        list.push_back({ "world checkpoint", { dir + "Checkpoint.scene5.json", dir + "World.v1.zworld" }, [](const auto& f, std::string& why) {
            WorldManifest manifest;
            std::string error;
            REQUIRE_OPEN(manifest.Deserialize(FileSystem::ReadTextFile(f[1]), error), "the world: " + error);
            WorldCheckpoint checkpoint(manifest);
            REQUIRE_OPEN(checkpoint.Load(f[0], error), "refused: " + error);
            const auto cell = checkpoint.Get(manifest.Cells[0].ID);
            REQUIRE_OPEN(cell && cell->find("Oldest checkpoint") != std::string::npos, "its cell was not read");
            auto scene = CreateRef<Scene>();
            SceneSerializer reader(scene);
            REQUIRE_OPEN(WorldCheckpoint::ValidateDocument(*cell, error), "its cell is not a valid scene document: " + error);
            REQUIRE_OPEN(reader.DeserializeFromString(*cell) && scene->FindEntityByName("Oldest checkpoint"), "its cell's scene does not load");
            return true;
        } });

        list.push_back({ "game save / transfer", { "Tests/Fixtures/GameSaves/v1.json", "Tests/Fixtures/GameSaves/transfer-v1.json" }, [](const auto& f, std::string& why) {
            const std::string text = FileSystem::ReadTextFile(f[0]);
            Gameplay::GameSave save;
            std::string error;
            REQUIRE_OPEN(Gameplay::DecodeGameSave(text, save, error), "save refused: " + error);
            REQUIRE_OPEN(save.Version == 1 && !save.Entities.empty() && Gameplay::EncodeGameSave(save) == text, "the v1 save was not decoded as written");
            const std::string transferText = FileSystem::ReadTextFile(f[1]);
            Gameplay::GameTransfer transfer;
            REQUIRE_OPEN(Gameplay::DecodeGameTransfer(transferText, transfer, error), "transfer refused: " + error);
            Gameplay::GameTransfer again;
            REQUIRE_OPEN(Gameplay::DecodeGameTransfer(Gameplay::EncodeGameTransfer(transfer), again, error), "transfer written back: " + error);
            return true;
        } });

        list.push_back({ "cooked visual graph", { dir + "Graph.v2.zgbc" }, [](const auto& f, std::string& why) {
            // Bound to the node catalogue it was cooked with: read, or - once the catalogue changed - refused with
            // "export the game again". Never misread, never another reason.
            const std::vector<uint8_t> bytes = ReadBytes(f[0]);
            Visual::Program program;
            std::string error;
            if (Visual::Bytecode::Read(bytes.data(), bytes.size(), program, error))
            {
                Visual::Machine machine;
                REQUIRE_OPEN(machine.Load(std::move(program)), "read but does not load");
                return true;
            }
            REQUIRE_OPEN(error.find("node catalogue differs): export the game again") != std::string::npos, "refused for another reason: " + error);
            return true;
        } });

        list.push_back({ "binary scene cache", { dir + "SceneCache.v1.zsceneb" }, [](const auto& f, std::string& why) {
            const std::vector<uint8_t> bytes = ReadBytes(f[0]);
            REQUIRE_OPEN(SceneSerializer::IsBinary(bytes.data(), bytes.size()), "not a binary scene");
            auto scene = CreateRef<Scene>();
            SceneSerializer serializer(scene);
            REQUIRE_OPEN(serializer.DeserializeFromBinary(bytes), "refused: " + serializer.GetLastError());
            REQUIRE_OPEN(scene->FindEntityByName("Ota") && scene->FindEntityByName("Bola"), "its entities were not read");
            return true;
        } });

        list.push_back({ "cooked textures, cook manifest", { dir + "CookedTexture.v1.ztex", dir + "CookManifest.json" }, [](const auto& f, std::string& why) {
            const std::vector<uint8_t> bytes = ReadBytes(f[0]);
            REQUIRE_OPEN(TextureCook::IsCooked(bytes.data(), bytes.size()), "not a cooked texture");
            std::vector<uint8_t> pixels;
            CookedTextureInfo info;
            std::string error;
            REQUIRE_OPEN(TextureCook::Decode(bytes.data(), bytes.size(), pixels, info, &error), "refused: " + error);
            REQUIRE_OPEN(info.Width == 4 && info.Height == 4 && info.Channels == 4 && pixels.size() == 64, "not the 4x4 texture");
            for (size_t i = 0; i < pixels.size(); i++)
                REQUIRE_OPEN(pixels[i] == uint8_t(i * 17), std::format("pixel byte {} differs", i));
            std::vector<CookedAsset> assets;
            REQUIRE_OPEN(TextureCook::ManifestFromJson(FileSystem::ReadTextFile(f[1]), assets) && assets.size() == 2 && assets[0].Width == 4 && assets[1].Note == "already small",
                         "the cook manifest was not read");
            return true;
        } });

        list.push_back({ "plugin manifest", { dir + "Plugin.abi1.zplugin" }, [](const auto& f, std::string& why) {
            PluginManifest manifest;
            std::string error;
            REQUIRE_OPEN(PluginManifest::Parse(FileSystem::ReadTextFile(f[0]), manifest, &error), "refused: " + error);
            REQUIRE_OPEN(manifest.Name == "Oldest" && manifest.EngineABI == 1, "its values were not read");
            REQUIRE_OPEN(manifest.EngineABI == PluginEngineABI, std::format("plugin engine ABI {} is not loaded any more (this engine: {}) - update Migration.md", manifest.EngineABI, PluginEngineABI));
            return true;
        } });
        return list;
    }
#undef REQUIRE_OPEN

    // The first cells of the rows of Migration.md's "The versioned formats" table, up to the first " (" or " `".
    std::vector<std::string> MigrationFormatRows()
    {
        const std::string doc = FileSystem::ReadTextFile(fs::path(ZAMIN_SOURCE_DIR) / "docs" / "Migration.md");
        const size_t start = doc.find("\n## The versioned formats");
        const size_t end = start == std::string::npos ? std::string::npos : doc.find("\n## ", start + 1);
        std::vector<std::string> rows;
        if (start == std::string::npos)
            return rows;
        std::istringstream in(doc.substr(start, end - start));
        std::string line;
        bool header = true;
        while (std::getline(in, line))
        {
            if (!line.starts_with("| "))
                continue;
            if (header) // the column names, then the |---| line
            {
                header = false;
                continue;
            }
            if (line.starts_with("|-") || line.starts_with("|---"))
                continue;
            std::string cell = line.substr(2, line.find(" |", 2) - 2);
            for (const char* cut : { " (", " `" })
                if (const size_t at = cell.find(cut); at != std::string::npos)
                    cell = cell.substr(0, at);
            rows.push_back(cell);
        }
        return rows;
    }
}

TEST(OldestFormatsOpenInOnePlace)
{
    const auto list = OldestFiles();
    std::set<std::string> covered, used;
    int opened = 0;
    for (const OldestFile& entry : list)
    {
        std::vector<fs::path> files;
        for (const fs::path& rel : entry.Files)
        {
            files.push_back(fs::path(ZAMIN_SOURCE_DIR) / rel);
            used.insert(rel.filename().string());
            if (!fs::is_regular_file(files.back()))
                FAIL(std::format("{}: {} is missing", entry.Row, rel.string()));
        }
        std::string why;
        bool ok = false;
        try
        {
            ok = entry.Open(files, why);
        }
        catch (const std::exception& e)
        {
            why = std::string("threw: ") + e.what();
        }
        if (!ok)
            FAIL(std::format("the oldest {} file ({}) does not open: {}", entry.Row, entry.Files[0].string(), why));
        else
            opened++;
        covered.insert(entry.Row);
    }
    // Every row of the table, and every fixture.
    const auto rows = MigrationFormatRows();
    CHECK(rows.size() >= 15);
    for (const std::string& row : rows)
        if (!covered.contains(row) && !NotAFile.contains(row))
            FAIL(std::format("Migration.md lists \"{}\" but Tests/Fixtures/OldestFormats has no oldest file for it (Tests/OldestFormatTests.cpp)", row));
    for (const std::string& row : covered)
        if (std::find(rows.begin(), rows.end(), row) == rows.end())
            FAIL(std::format("\"{}\" is not a row of Migration.md's table any more", row));
    for (const auto& file : fs::directory_iterator(OldestDir()))
        if (file.path().filename() != "README.md" && !used.contains(file.path().filename().string()))
            FAIL(std::format("{} is not opened by any entry", file.path().filename().string()));
    std::printf("  %d formats: the oldest file of each opened, %zu table rows covered (%zu not a file)\n", opened, rows.size(), NotAFile.size());
}
