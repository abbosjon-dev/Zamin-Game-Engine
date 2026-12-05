# Moving a project to another engine version

How a Zamin project moves from one engine version to another: which files carry a format version, what the engine
upgrades by itself when it reads an older file, what you have to do by hand, what happens to a file written by a
*newer* engine, and how this fits with several engine versions installed side by side
([Release.md](Release.md#5-installing-updating-and-rolling-back)). Everything here is what the code does; each rule names
the file it comes from.

**In short:**

1. **Commit or copy the project first.** No upgrade writes a backup of a file that changes format (see
   [Backups](#backups)). Version control is the backup.
2. Open the project with the new engine. Older project, scene, prefab, visual graph, world and save files are read and
   upgraded **in memory**. Nothing on disk changes yet.
3. Save. A file is written in the current format when it is saved, and only then. Files you never save stay in their old
   format and are upgraded again on every load. That is harmless, only slower.
4. Rebuild the game's C++ module and any plugins with the new engine's SDK. The engine refuses a native library built
   against other engine headers ([Native code](#native-code-the-game-module-and-plugins)).
5. Export the game again. Cooked files of an export (visual graph bytecode, the binary scene cache, cooked textures)
   belong to the engine that exported them ([Exported games](#exported-games-and-player-saves)).

Going back to an **older** engine after saving with a newer one is not supported in general: see
[Files from a newer engine](#files-from-a-newer-engine).

There is no importer for projects of other engines. Assets come in through the normal importers (images, glTF models,
audio, fonts); scenes, prefabs and scripts are made in Zamin.

## Contents

- [The versioned formats](#the-versioned-formats)
- [The migration chains](#the-migration-chains)
- [What is automatic and what is manual](#what-is-automatic-and-what-is-manual)
- [Files from a newer engine](#files-from-a-newer-engine)
- [Backups](#backups)
- [Native code: the game module and plugins](#native-code-the-game-module-and-plugins)
- [Caches](#caches)
- [Exported games and player saves](#exported-games-and-player-saves)
- [Engine versions side by side](#engine-versions-side-by-side)
- [Tests](#tests)

## The versioned formats

| File | Version key | Current | Oldest read | Older file | Newer file | Code |
|---|---|---|---|---|---|---|
| project (`.zproject`) | top-level `"Version"` (v0: flat keys, v1: a `"Project"` object without `"Version"`) | 2 | 0 | migrated in memory, written as v2 on save | read as far as understood; unknown keys and sections kept and written back | `Zamin/src/Zamin/Project/ProjectMigration.h`, `Project.cpp` (`ParseConfig`) |
| scene (`.zscene`) | `"Version"` (none: v0) | 5 | 0 | migrated in memory, written as v5 on save | read as far as understood, a warning in the load report; unknown data is **lost** when saved | `Zamin/src/Zamin/Scene/SceneMigration.h`, `SceneSerializer.cpp` |
| prefab (`.zprefab`), copied entities | `"Version"`, `"Kind": "Prefab"` / `"Clipboard"` (none: v0) | 5 (the scene chain) | 0 | migrated when read; written as v5 when the prefab is saved | read as far as understood; **not written** (saving or applying to it is refused) | `Prefab.cpp`, `PrefabDatabase.cpp` |
| visual graph (`.zgraph`) | `"Format": "Zamin.VisualGraph"`, `"Version"` | 10 | 1 | read; a newer node or type in an older-version file is refused, not guessed | refused | `Zamin/src/Zamin/Scripting/Visual/VisualGraph.h` (`FormatVersion`), `VisualGraph.cpp` (`Parse`) |
| world definition (`.zworld`) | `"Format": "ZaminWorld"`, `"Version"` | 3 | 1 | v1 / v2 load unchanged (the new policy keys are off), written as v3 | refused | `Zamin/src/Zamin/Scene/WorldManifest.h` |
| material (`.zmat`) | `"Version"` | 1 | 1 | - | the known fields are read, with a warning | `Zamin/src/Zamin/Renderer/MaterialAsset.h` |
| sprite clip, property clip | `"Version"` | 1 | 1 | - | refused ("newer version") | `Scene/SpriteClip.h`, `Scene/PropertyAnimation.h` |
| sprite atlas, terrain tile set | `"Version"` | 1 | 1 | - | refused ("made by a newer engine") | `Asset/SpriteAtlas.h`, `Scene/TerrainStreaming.h` |
| the editor's asset registry cache (`.zamin/AssetRegistry.json`) | `"Version"` | 1 | 1 | - | ignored, the asset folder is scanned again | `Asset/AssetRegistry.h` (`SnapshotVersion`), `Project.cpp` |
| baked navigation (`.znav`) | binary header | 1 | 1 | - | ignored ("unknown version") and baked again | `AI/NavBakeFile.h` |
| world checkpoint | the scene version inside | exactly 5 | 5 | refused | refused | `Scene/WorldCheckpoint.cpp` |
| game save / transfer (`Zamin.GameSave`, `Zamin.GameplayTransfer`) | `"Version"` | save 4, transfer 1 | save 1 | decoded as written; the game's next save is v4 | refused | `Gameplay/SaveModel.cpp`, `Gameplay/SaveWorld.cpp` |
| cooked visual graph (`ZGBC`) | binary format version and the node catalogue's hash | 2 | 2 | refused: "export the game again" | refused | `Scripting/Visual/VisualGraphBytecode.h` |
| binary scene cache (`.zsceneb`) | binary format byte | 1 | 1 | the scene tree inside is migrated like a text scene | refused, the text scene is read | `SceneSerializer.cpp` (`s_BinaryFormat`) |
| cooked textures, cook manifest | `ChainVersion` | 2 | 1 (single level) | read | - | `Asset/TextureCook.h` |
| plugin manifest (`.zplugin`) | `"EngineABI"` | 1 | 1 | refused before its library is opened | refused | `Plugin/PluginAPI.h` (`PluginEngineABI`), `PluginManager.cpp` |
| game module / plugin library | the `.zamin_abi` record: the SDK fingerprint | the engine's | the engine's | refused before `dlopen` | refused | `Scripting/ModuleABI.h`, `cmake/ModuleABI.cmake` |

The project file also records `"EngineVersion"`: the engine that last saved it (`ZM_ENGINE_VERSION`,
`Zamin/src/Zamin/Core/Version.h`; `Project.cpp` writes it). **No engine reads it back**: opening a project never
checks it. The format versions in the table are what protects the files.

## The migration chains

The project and the scene formats have real migration chains: one step per version, each a function over the parsed
JSON, run before anything is read from the file. They are the same code for every reader of the format (the editor,
the player, a background scene load, the scene info shown in the Scenes window), so a file reads the same everywhere.

### Project files - `ProjectMigration` (v0 -> v2)

`Zamin/src/Zamin/Project/ProjectMigration.cpp`, `GetChain()`:

| Step | What it changes |
|---|---|
| v0 -> v1 | flat keys (`Name`, `StartScene`, ...) moved into the `"Project"` object |
| v1 -> v2 | build scenes converted from a path string to a `{ Path, Enabled }` object; `"Version"` added |

`ProjectSerializer` (`Project.cpp`, `ParseConfig`) migrates the text, then reads it. The log says once per load:
`The project file is in an old format: <name> v0 -> v2 (2 steps, 4 changes) - it is written in the current format when
saved`. **Project settings** shows `v1 -> v2 (when saved)` next to the format (`Editor/src/Panels/ProjectSettingsPanel.cpp`).
Keys and sections the engine does not know (a newer engine's, a tool's, a plugin's) are kept in
`ProjectConfig::ExtraSections` and written back.

### Scene files and entity sets - `SceneMigration` (v0 -> v5)

`Zamin/src/Zamin/Scene/SceneMigration.cpp`, `Steps()`:

| Step | What it changes |
|---|---|
| v0 -> v1 | a file without a version: object IDs to numbers, `"Name"` -> `"Tag"` |
| v1 -> v2 | Text `"Centered"` -> `AlignH` / `AlignV`; UITransform `"Anchor"` -> `AnchorMin` / `AnchorMax` / `Pivot`; scene `"Metadata"` |
| v2 -> v3 | SubScene `"Scene"` -> `"Path"` (the reference follows the file when it moves) |
| v3 -> v4 | gravity: the engine's default value is taken out, the scene follows the project's gravity |
| v4 -> v5 | prefab links: `Editor.Prefab` paths with `/`; instance links (`PrefabEntity` / `Overrides`) |

The same chain runs over:
- scene files (`SceneSerializer::Deserialize`, `SceneLoadJob` for background and additive loads);
- the scene tree inside a binary scene cache (`.zsceneb`);
- prefab files and copied entities (`"ZaminEntities"`): `SceneMigrationJson::Migrate` in `Prefab.cpp`;
- world cells (`WorldCellLoader.cpp`), which refuse a cell newer than v5.

`SceneMigration::LogMigration` logs a migration once per file and version:
`Scene format upgraded v1 -> v5 (4 steps, 7 changes): Level.zscene (written in the new format when the file is saved)`,
then one line per step. The editor shows the file's version:
- the status bar of an open scene: `v5 (file v1)` (`EditorLayer.cpp`);
- the **Scenes** window: `Format v1: upgraded to v5 on load` (`ScenesPanel.cpp`);
- the asset inspector of a scene file (`AssetInspectorPanel.cpp`).

### Other formats

These have versions but no chain of steps. An older version is read by the current reader, which knows what each
version may contain:
- **Visual graphs** (`VisualGraph.cpp`, `Parse`): versions 1-10 load. Each newer feature has a minimum version: enums
  2, structs 3, macros and enum arrays 4, curves, inheritance and renames 5, native calls 6, network nodes and
  replicated variables 7, scene change and lag compensation 8, world streaming 9, floating origin 10. A file that uses
  a feature its version does not have is refused with the reason (`Enum types need graph format version 2`). The graph
  editor shows `(format 4: saving writes format 10)` until the graph is saved (`VisualGraphPanel.cpp`).
- **World definitions** (`WorldManifest.h`): v1 and v2 load unchanged, with the newer policy keys off, and are written
  as v3.
- **Game saves** (`SaveModel.cpp`): a save keeps its version when decoded. Version 1 has no quests, 2 adds quests,
  3 adds the loadout, 4 adds status effects and combat. The game writes its next save as v4 (`SaveWorld.cpp`). What an
  older save does not have comes from the authored scene: a v1 save's quests start locked with 0 XP, a v1 / v2 save's
  loadout is the authored one.
- **Terrain**: a scene's single `TerrainComponent` is not converted by itself. **Convert to tiles** (under **Tiled
  terrain (streaming)** in the editor's terrain tools, `EditorTiledTerrain.cpp`, `TerrainTileTools::MigrateFromTerrain`) writes the tile files.

## What is automatic and what is manual

| Automatic (on load, in memory) | Manual |
|---|---|
| project, scene, prefab, entity set, world cell and world definition upgrades | **saving** every scene, prefab and graph you want in the new format: there is no "upgrade all" command |
| reading older visual graphs, world definitions and game saves | rebuilding the game's C++ module (compile the scripts: Ctrl+B) |
| a C++ build folder configured with another engine version is configured again before it builds (see [below](#engine-versions-side-by-side)) | rebuilding plugins against the new SDK and setting `"EngineABI"` in their manifests |
| caches keyed by their inputs (shader binaries, font atlases, cooked textures, thumbnails) | exporting the game again |
| | converting a single terrain to tiled terrain, a scene to a world partition |
| | a backup before you save ([Backups](#backups)) |

A file that is read but never saved costs a migration on each load (milliseconds for a scene: the **Migrate** stage of
the scene load timing, `SceneLoadTiming.h`). Opening each scene and saving it once (Ctrl+S) puts it in the current
format.

## Files from a newer engine

What an older engine does with a file a newer one wrote (each `IsNewer()` in the code):

- **Project:** read; what it does not understand is kept and written back. Project settings shows
  `v3 (newer engine)` and the log warns.
- **Scene:** read as far as it is understood. The load report has a **Newer format** warning: `The file is in a newer
  format (v6, this engine knows up to v5): unknown data was not read and is lost when saved`. Saving it then loses the
  newer data.
- **Prefab:** read, but saving or applying overrides to it is refused: `The prefab file is in a newer format (v6, this
  engine knows up to v5): not written`.
- **Visual graph, world definition, sprite clip, property clip, sprite atlas, terrain tile set, cooked graph:** refused
  with a message.
- **Material:** the known fields are read, with a warning.

So **do not open a project with an older engine after saving it with a newer one** unless you go back in version
control too. The project file survives, a scene can lose data, and some assets refuse to load.

## Backups

**No format upgrade writes a backup.** A file keeps its old format until you save it. When you save, the new format
replaces the old file in place (atomically: `FileSystem::WriteTextFileAtomic`, so a crash leaves the old file or the
new one, never half of each). Commit the project before moving it to a new engine.

The `.bak` copies the engine does write are for damaged files and game saves, not for format upgrades:
- **a broken scene** that is recovered in part is first copied aside as `<name>.zscene.corrupt-<time>.bak`
  (`SceneRecovery.cpp`, `EditorSceneRecovery.cpp`);
- **a broken prefab** is copied as `.bak` before **Save with a backup** writes the recovered part (`EditorPrefabStage.cpp`);
- **game saves and transfers** keep the previous save as `<slot>.json.bak` and fall back to it when the save is damaged
  (`SaveWorld.cpp`);
- **autosave** copies of open scenes are kept in `<project>/.zamin/autosave` (`EditorAutosave.cpp`) and offered back after a
  crash.

## Native code: the game module and plugins

C++ is not migrated: it is compiled again.

- **The game module** (`Source/*.cpp`, built by `zamin_add_game_module`) carries a `.zamin_abi` record. It holds the
  SDK fingerprint: a SHA-256 of every engine header, the GLM / EnTT / JSON headers, the toolchain and the ABI
  definitions (`cmake/ModuleABI.cmake`). It also has a stamp per compiled file. The engine reads them **before
  `dlopen`** and refuses a module built against other headers: `Script module rejected: ... (engine=<hash>,
  module=<hash>)` (`ScriptEngine.cpp`, `ModuleABI.cpp`). Any engine change that touches a header changes the
  fingerprint, so every new engine version needs a rebuild of the module. See
  [Scripting.md](Scripting.md#native-sdk--abi-compatibility).
- **CMake** refuses to configure a game against an engine whose headers changed since the engine was built
  (`Zamin SDK headers changed since the engine build`), or with another compiler (`Zamin SDK toolchain mismatch`).
- **Plugins:** the manifest names the plugin interface it was built for (`"EngineABI"`, `PluginEngineABI` in
  `PluginAPI.h`, now 1). A plugin of another ABI is refused before its library is opened: `it was built for plugin
  engine ABI 2; this engine uses 1. Rebuild it with this engine's SDK`. The library also passes the module ABI check
  above. An export refuses such a plugin too (`PluginManager.cpp`). A plugin's components are plain data in the scene
  (`PluginComponentsComponent`), so a scene keeps them while the plugin is missing or refused, and they bind again when
  it loads.
- **Network play:** the transport version (`TransportVersion`, `NetTransport.h`) and the game's protocol version must
  match on both sides. The protocol version comes from the game's version (**Project settings > Player**) and the
  engine's session protocol (`NetGame.cpp`, `NetSession.h`). A client of another engine or game version is refused
  with `WrongVersion`.

## Caches

Caches never need migrating. Each one is keyed by what made it, or checked when it is read:

| Cache | Where | Keyed / checked by |
|---|---|---|
| shader binaries | `~/.cache/zamin/ShaderBinaries` | the shader sources and the driver, plus a file version (`ShaderCache.cpp`) |
| font atlases | `~/.cache/zamin/FontAtlases` | the font, the size and a format version (`Font.cpp`) |
| cooked textures | `<project>/Build/CookCache` | the source bytes, the cook settings and `ChainVersion` (`TextureCook::CacheKey`) |
| thumbnails | `<project>/.zamin/Thumbnails` | a version per kind (`AssetThumbnails.cpp`, `ThumbnailCache.cpp`) |
| asset registry | `<project>/.zamin/AssetRegistry.json` | its `Version`; a newer one is ignored and the folder scanned |
| binary scene cache | next to each scene of an export (`.zsceneb`) | the text scene's size and time; its tree is migrated when read |

Several engine versions can share `~/.cache/zamin` and a project's `.zamin` folder.

## Exported games and player saves

An exported game is self-contained. It ships the player it was exported with, its own cooked files and its own game
module. A newer engine does not change it. To move a game to a new engine, export it again:
- a cooked visual graph is refused by any other engine version: `Cooked graph made by another engine version (its node
  catalogue differs): export the game again` (`VisualGraphBytecode.cpp`);
- the binary scene caches and cooked textures are written again;
- the module is compiled again in `Build/ExportRelease`.

Player saves move forward. A game exported with a newer engine reads saves of versions 1-4 and transfers of version 1
that its older build wrote, keeps the previous save as `.bak`, and writes v4 from then on. A save written by a newer
game is refused by an older one (`Unsupported gameplay save format/version`).

## Engine versions side by side

`zamin-release` installs every engine version in its own folder of the install root ([Release.md](Release.md#5-installing-updating-and-rolling-back)):

```
<root>/versions/0.1.0/   <root>/versions/0.1.1/   current -> versions/0.1.1   previous -> versions/0.1.0
```

The launchers start `current`. **Help > Engine versions** and the launcher's sidebar switch `current`, or roll back to
`previous` ([Release.md](Release.md#the-editors-engine-versions)). The running editor keeps running, and the next start
uses the new version. Projects are not tied to an engine version: whichever editor opens a project reads it with the
rules above. That means:

- **Moving forward** (0.1.0 -> 0.1.1) is the normal path: the files are upgraded on load and saved in the new format.
- **Rolling back after saving** with the newer version hits [Files from a newer engine](#files-from-a-newer-engine).
  `zamin-release rollback` restores the engine, not your project. Go back in version control too.
- **The C++ build folder** (`<project>/Build`) remembers the engine it was configured with (`Zamin_DIR` in its
  `CMakeCache.txt`, the version's own folder). When another version's editor builds the module, it configures the
  folder again for itself first (`ExportModuleBuild::NeedsConfigure`, `EditorBuild.cpp`). Otherwise it would compile
  against the other version's SDK and then refuse its own module. An export always configures its folder
  (`Build/ExportRelease`) with the exporting engine.
- **Per-user files** are shared by every version: the preferences and layouts in `~/.config/zamin`, the recent
  projects, the caches in `~/.cache/zamin`. They have no format version. A key an older editor does not know is
  ignored.
- **Plugins** of a project are built per engine version: switching versions means rebuilding them, as above.

## Tests

The chains and the newer-file rules are covered by unit tests (`ZaminTests`, [Testing.md](Testing.md)):

| Format | Tests | Oldest input |
|---|---|---|
| project | `ProjectFileMigrationAndUnknownKeys` | v0 (flat) and v1 |
| scene | `SceneVersionMigration` | `Tests/Fixtures/Scenes/LegacyV0.zscene`, `LegacyV1.zscene` |
| prefab / entity set | `EntitySetVersionMigration`, `PrefabLegacyLinkMenuScene` | v0 sets, the sample prefabs |
| visual graph | `BlueprintFormatVersion6AndOlderMigration`, `BlueprintFormatVersion3StructFilesLoadUnchanged`, `BlueprintFormatVersion4FilesLoadUnchanged`, `NetGraphFormat7ValidationAndMigration`, `NetGraphFormat8MigrationAndRefusal` | v1 |
| world definition | `WorldDefinitionVersion2PolicyRoundTripAndVersion1LoadsUnchanged`, `WorldDefinitionVersion3HLODAndOriginKeys` | v1 |
| game saves | `GameSaveLegacyFixturesDecodeAndReencodeIdentically`, `GameSaveLegacyV3RestoresIntoCombatScene`, `LoadoutWorldLegacyV1AndV2MigrationInitializesAuthoredState`, `QuestWorldV1SaveMigrationIntroducesLockedZeroXPQuests` | `Tests/Fixtures/GameSaves/v1.json` |
| terrain | `TerrainMigrationFromSingleTerrain` | a single terrain |
| module / plugin ABI | `ModuleABI*`, `PluginLoad*`, ctest `ModuleRebuild` | a stale object file, another ABI |
| build folder of another engine | `ModuleBuildFolderReconfiguresForAnotherEngine` | a `CMakeCache.txt` of another version |

All of them in one place: `OldestFormatsOpenInOnePlace` (`Tests/OldestFormatTests.cpp`) opens a frozen file of every
format in [the table above](#the-versioned-formats) at the oldest version it lists (`Tests/Fixtures/OldestFormats/`, the
scene v0 and save v1 fixtures), checks a value each carries and, where the format has a writer, writes it back and reads it
again in the current version. The test fails when a row of that table has no oldest file (a new versioned format adds one),
when a fixture is not opened, and when a reader refuses its oldest file - which means the migration path broke, never that
the fixture should be regenerated. The cooked visual graph may instead be refused with "export the game again" once the
node catalogue changes; any other refusal fails.

The fuzz tests ([QualityGate.md](QualityGate.md#fuzzing-the-file-formats)) feed every one of these readers damaged and
mixed-version input.
