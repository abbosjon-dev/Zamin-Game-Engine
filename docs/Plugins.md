# Plugins

A **plugin** extends the engine and the editor for one project without touching the engine's source: it adds component
types, per-frame systems, Visual Script graph functions (and C++ script classes), asset importers, editor panels and
Plugins menu items. Plugins are C++ shared libraries next to a small manifest, in the project's `Plugins/` folder. The
editor loads them when the project opens and can **unload, reload, disable and enable them while it runs**, without a
restart and without losing data. An exported game takes only the plugins it needs at runtime.

Games themselves are still made of graphs and the game's C++ module ([Scripting.md](Scripting.md)); a plugin is the place
for code that several projects share or that extends the editor: a component and its system, a file format importer, a
tool window.

Sample: [Projects/PluginWorkshop](../Projects/PluginWorkshop/README.md) — **Spinner** (a component, a system and graph
functions; editor and game) and **SpinnerTools** (a panel, a menu item and a `.gpl` palette importer; editor only,
depends on Spinner).

## 1. A plugin versus the game module

| | Game module (`lib<Game>.so`) | Plugin (`Plugins/<Name>/`) |
|---|---|---|
| How many | one per project | any number, each with its own manifest |
| Adds | script classes, graph functions | component types, systems, graph functions and script classes, importers, editor panels and menu items |
| Loaded by | the editor and the player | the editor and/or the player, as its manifest says (`Editor`, `Runtime`) |
| Order | — | dependency order (`Dependencies`, with minimum versions) |
| Reload | hot reload after a compile (`Ctrl+B`) | Unload / Load / Reload / Disable in the Plugins window, any time |
| Data it adds to entities | script fields (`NativeScriptComponent`) | plugin components (`PluginComponentsComponent`): plain data that outlives the plugin |
| Export | always | only the enabled plugins with `"Runtime": true` |

Both are built against the engine's SDK with the same ABI check: before a library's code runs, the engine reads the SDK
fingerprint stamped into it (`.zamin_abi`, `.zamin_abi_tu`, [Architecture.md](Architecture.md#9-the-script-system)) and
refuses a library built with other engine headers.

## 2. The folder and the manifest

```
MyGame/
  MyGame.zproject
  Plugins/
    PluginSettings.json            the project's choices: { "Disabled": [ "SpinnerTools" ] } (written by the editor)
    Spinner/
      Spinner.zplugin              the manifest
      Binaries/libSpinner.so       the library the manifest names
      Data/                        files the plugin reads at runtime (exported with it)
      Source/Spinner.cpp           its code (and a CMakeLists.txt to build it)
```

Every sub-folder of `Plugins/` with one `.zplugin` file is a plugin (a folder without one is ignored).

```json
{
  "Name": "SpinnerTools",
  "Version": "1.0.0",
  "EngineABI": 1,
  "Module": "Binaries/libSpinnerTools.so",
  "Description": "Editor tools for Spinner",
  "Author": "Zamin samples",
  "Dependencies": [ { "Name": "Spinner", "MinVersion": "1.0.0" } ],
  "Editor": true,
  "Runtime": false
}
```

| Key | Meaning |
|---|---|
| `Name` | 1-64 letters, digits, `_` or `-`, starting with a letter; unique in the project. By convention its component types are named `<Name>.<Type>` |
| `Version` | `major.minor.patch` (`1.2` and `1` are read as `1.2.0`, `1.0.0`) |
| `EngineABI` | the plugin interface the plugin was built for — `PluginEngineABI` in `Zamin/Plugin/PluginAPI.h` (1 today). Another number is refused before the library is opened |
| `Module` | the library, relative to the manifest's folder (no `..`, a `.so`) |
| `Dependencies` | plugins that must be loaded first: a name, or `{ "Name", "MinVersion" }` |
| `Editor`, `Runtime` | loaded by the editor / by the game (both default to `true`; both `false` is an error). An editor-only plugin is never exported |
| `Description`, `Author` | shown in the Plugins window |

## 3. Writing a plugin

```cpp
#include <Zamin/Plugin/PluginAPI.h>
#include <Zamin/Scene/Components.h>
#include <Zamin/Scene/Scene.h>

using namespace Zamin;

static void Rotate(Scene& scene, float deltaTime, void*)
{
    auto view = scene.GetAllEntitiesWith<PluginComponentsComponent, TransformComponent>();
    for (auto e : view)
        if (const PluginComponentData* spin = view.get<PluginComponentsComponent>(e).Find("Spinner.Spin"))
            view.get<TransformComponent>(e).Rotation.y += glm::radians(spin->Get<float>("Speed", 90.0f)) * deltaTime;
}

static float TurnsToDegrees(float turns) { return turns * 360.0f; }

static bool Startup(PluginContext& plugin)
{
    PluginComponentType spin("Spinner.Spin", "Spin", "Turns the entity while the game runs");
    spin.Field("Speed", 90.0f, "Degrees a second").Last().Range(-720.0f, 720.0f);
    spin.Field("Enabled", true);
    return plugin.RegisterComponent(std::move(spin)) &&
           plugin.RegisterSystem({ "Spinner.Rotate", &Rotate }) &&
           plugin.RegisterFunctions("SpinnerMath", { ZM_PURE_FUNCTION(TurnsToDegrees, "Turns") });
}

static void Shutdown(PluginContext&) {}

ZM_PLUGIN(Startup, Shutdown)
```

`ZM_PLUGIN(Startup, Shutdown)` defines the library's entry points. The startup function registers everything through
the `PluginContext` and returns `true`; `false` (with `plugin.SetError("why")`) refuses the plugin and drops what it
registered. The shutdown function runs before the plugin unloads (free what the plugin allocated itself).

| `PluginContext` | Adds |
|---|---|
| `RegisterComponent(PluginComponentType)` | a component type: fields (`float`, `int`, `bool`, `glm::vec2/3/4`, `std::string`, `EntityRef`) with defaults and the inspector attributes of `ScriptFieldInfo` (`.Last().Range(...)`, `.Tooltip(...)`, `.Color()`, `.Options(...)`) |
| `RegisterSystem({ name, function, user, editor })` | code that runs every frame of the game on each scene (`Scene::UpdateRuntime`, after the gameplay rules); with `editor = true` also on the editor's edit scene (a preview) |
| `RegisterFunctions(library, { ZM_FUNCTION(...), ... })` | free functions for Visual Script graphs (`Library.Function` nodes), as `ZM_REGISTER_FUNCTIONS` |
| `RegisterImporter({ name, { ".ext" }, description, function })` | an asset importer: a dropped file (or the Plugins window's Import) with that extension is passed to it with the Assets folder to write into |
| `RegisterPanel({ title, draw })` | an editor window (the Plugins menu opens it); the editor calls `ImGui::Begin` / `End` around `draw` |
| `RegisterMenuItem({ "Group/Item", action })` | an item of the editor's Plugins menu |
| `GetDirectory()`, `GetVersion()`, `IsEditor()` | the plugin's folder (its `Data/`), its version, whether the editor loaded it |

The static macros of the game module work in a plugin too: `ZM_REGISTER_SCRIPT`, `ZM_REGISTER_FUNCTIONS`,
`ZM_SCRIPT_ENUM`, `ZM_SCRIPT_STRUCT`. They belong to the plugin like its context registrations (staged while it loads,
removed when it unloads). Register only during the startup function. Panels, menu items and importers may use the scene
the host shows: `PluginRegistry::GetActiveScene()`.

Every registration is checked: a name taken by another plugin, the game module or the engine (`Spinner.Spin`, a library
`SpinnerMath`, a panel title, an importer extension) refuses the call — and if a taken name gets through (a static
registrar), the whole plugin is refused with the list of names ("it registers names that exist already: function
library SpinnerMath"). A refused plugin never replaces or removes another's registration.

### Plugin components

A plugin component lives on the entity as plain data — `PluginComponentsComponent::Items`, each a `PluginComponentData`
(`Type` and `Fields`, a map of `ScriptFieldValue`) — with no pointer into the plugin. Read and write it with
`Find(type)`, `Get<T>(field, fallback)` and `Set(field, value)`. In the scene file:

```json
"PluginComponents": { "Spinner.Spin": { "Speed": { "Type": "Float", "Value": 45.0 }, "Enabled": { "Type": "Bool", "Value": true } } }
```

The inspector shows each type under **Plugin components** with its fields (the plugin's labels, ranges and tooltips);
**+ Component → Plugins** lists the loaded types. While the plugin is not loaded the component is **unbound**: its values
are shown read-only, saved and copied unchanged, and bound again when the plugin is loaded (fields the plugin no longer
declares are kept too). `EntityRef` fields hold the entity's UUID (not remapped when an entity is duplicated).

### Building

`zamin_add_plugin(<Name> <sources...>)` (`cmake/ZaminGame.cmake`) builds a plugin like a game module (the SDK ABI marks,
`-fno-gnu-unique` so the library really unloads) into `Binaries/` next to the `CMakeLists.txt`:

```cmake
cmake_minimum_required(VERSION 3.20)
project(Spinner LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
if(NOT TARGET Zamin)
    find_package(Zamin REQUIRED CONFIG)
endif()
zamin_add_plugin(Spinner Source/Spinner.cpp)
```

```bash
cmake -S Plugins/Spinner -B Plugins/Spinner/Build -G Ninja -DZamin_DIR=<engine build folder>
cmake --build Plugins/Spinner/Build
```

`ZAMIN_PLUGIN_OUTPUT_DIR` writes the library elsewhere; a sanitizer build writes it to
`<build>/GameModules/Plugins/<Name>/`. The sample's plugins are built with the engine (`Projects/PluginWorkshop`).
After a rebuild the Plugins window marks the plugin (`Loaded *`, "The library changed on disk"): **Reload** takes the new
library.

## 4. The Plugins window

**Window → Plugins** (or **Plugins → Manage plugins...**):

![The Plugins window](images/plugins-window.png)

- the project's plugins with their state (**Loaded**, **Not loaded**, **Disabled**, **Not for this host**, **Failed**,
  **Crashed**), version and hosts; the selected one's description, dependencies, library, error and everything it
  registered (components, systems, graph libraries, script classes, importers, panels, menu items);
- **Load**, **Unload**, **Reload** and the **On** checkbox (enabled in this project: `Plugins/PluginSettings.json`;
  disabling unloads, enabling loads); **Rescan** finds new plugin folders; **Open folder**;
- **Import with a plugin**: a file path and **Import** (the results go to `Assets/Imported/`); a file dropped onto the
  editor with an importer's extension goes through the importer too (into the content browser's folder).

**Plugins** in the main menu opens the loaded plugins' panels and runs their menu items (`Group/Item` makes a sub menu).

Unloading or disabling a plugin first stops Play, then unloads the plugins that depend on it. When the open scene has
components of these plugins, the editor asks:

- **Keep data and unload** — the components stay on the entities as they are (unbound), the scene saves them unchanged,
  and the plugin finds them again when it is loaded;
- **Strip components and unload** — the components are removed from the scene's entities as one undo step (`Ctrl+Z`
  brings them back);
- **Cancel**.

![Unloading a plugin whose components the scene uses](images/plugins-unload-confirm.png)

## 5. Safe load and unload

**Loading** (`PluginManager::Load`): the manifest is read and checked; `EngineABI` must be this engine's; the dependencies
must be in the project, enabled, for this host and new enough — and are loaded first (a cycle is an error). The library
is copied to a temporary file (`/tmp/zamin-plugins/<Name>-<pid>-<n>.so`, so the original can be rebuilt while it is
loaded), checked against the engine SDK (`ModuleABI`), opened, and its startup function runs. Everything it registers —
through the context or through static registrars — goes to a stage first and becomes live only when the startup
succeeded and no name clashes.

Refusals say what to do, in the window and the log:

> `Plugin Legacy: it was built for plugin engine ABI 99; this engine uses 1. Rebuild it with this engine's SDK`

> `Plugin TooNew: it needs the plugin Spinner 2.0.0 or newer; the project has version 1.0.0`

> `Plugin Orphan: it needs the plugin Ghost, which is not in the project's Plugins folder`

> `Plugin X: its library does not match this engine: The module and the engine SDK/ABI do not match. Rebuild the scripts with the current engine SDK.`

**A crashing plugin**: its library's constructors, its startup and its shutdown run under a guard. A C++ exception
refuses the plugin ("its startup threw: ..."); a crash signal on the main thread (SIGSEGV, SIGBUS, SIGFPE, SIGILL,
SIGABRT) is caught and the plugin is marked **Crashed** ("its startup crashed (SIGSEGV, signal 11); it stays unused until
the editor restarts"). Its registrations are dropped; its library stays mapped but is never called again (its state is
unknown, so closing it — running its destructors — could crash). The editor goes on.

**Unloading** (`PluginManager::Unload`): the loaded plugins that depend on it are unloaded first; the host is told (the
editor stops Play — the game's copy of the scene may be running the plugin's systems and script classes); the shutdown
function runs; then every registration of the plugin is removed: component types, systems, importers, panels (their
windows close), menu items, script classes, enums, structs and graph libraries (a new `ScriptRegistry::Generation()`, so
graph nodes bound to its functions look them up again and show as unbound in the Visual Script window — the same path
as a game module's hot reload); only then is the library closed and its copy deleted. Nothing the engine keeps points
into a closed plugin: component data is plain data, and graph bindings are looked up again by generation.
`Tests/PluginLoadTests.cpp` loads, reloads and unloads plugins 100 times under AddressSanitizer to check it.

## 6. Export and the game

An export ([BuildAndExport.md](BuildAndExport.md)) copies every enabled plugin with `"Runtime": true` — its manifest, its
library (checked against the SDK and stripped with the other binaries) and its `Data/` folder — to
`Game/Plugins/<folder>/`. Editor-only and disabled plugins stay out; the export report lists both
("Plugins: Spinner (left out: SpinnerTools (editor only))"). A runtime plugin whose dependency is left out is an export
error. The exported player (and `ZaminPlayer --headless` / `--server`) loads the game's plugins after the script module,
before the start scene.

## 7. Limits

- Linux x86-64 only (the same as game modules). A plugin is native code with the editor's rights: it is not a sandbox.
- Crash isolation covers loading and unloading on the main thread. A crash later — in a system, a panel or an importer —
  or on another thread ends the process like any other crash.
- Plugins must not keep engine callbacks registered outside the context (EventBus subscriptions, services, threads) past
  their shutdown function.
- `EntityRef` fields of plugin components are not remapped by duplicate / prefab instantiate.
- Other open scenes, prefab files and scene files on disk keep their plugin data as it is when a plugin is stripped:
  **Strip** works on the open scene only.

## 8. Tests

| Test | What it checks |
|---|---|
| `ZaminTests` "Plugins" (`Tests/PluginTests.cpp`) | manifests and versions, refusals before a library is opened (ABI, missing / too old dependency, cycles, duplicate names, editor- / game-only), the registry and its checks, plugin component data and its scene round trip while unbound, the script registry stage, strip, export selection |
| ctest `PluginSystem` (`Tests/PluginLoadTests.cpp`) | real plugin libraries: dependency order, a crashing and a throwing startup, a name clash that must not remove the owner's registration, static registrations, unload with dependents and data kept, 100 load / reload / unload rounds, a rebuilt library picked up by Reload, strip, enable / disable, the runtime host, the export and the exported game in `ZaminPlayer --headless` |
| `Tests/plugin_editor_test.py` | the editor under xvfb: the Plugins window, refusals shown, the inspector bound / unbound, the Plugins menu (panel, menu item), the importer, Unload (keep / strip + undo), Load, Reload, Disable / Enable, a real export and the exported player |
