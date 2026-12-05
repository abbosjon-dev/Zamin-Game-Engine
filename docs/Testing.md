# Tests and regression tests

All the automatic checks of Zamin Engine, what each one guards and how it is run. Every test runs with **the same
script** on a local machine and in CI (`.github/workflows/linux.yml`): the CI steps only call the `Tests/*.sh`
scripts. Numbers and measured results: [Quality.md](Quality.md).

## What to run when

| Change | Run | Time (Debug, 4 vCPU) |
|---|---|---|
| Any change (before a commit) | `cmake --build build && ./build/bin/ZaminTests` (ends with `N tests, 0 failures`) | ~5 minutes (~85 % of it the slice playthroughs) |
| A quick check (while working) | `./build/bin/ZaminTests --quick` (or `ctest --test-dir build -L unit`): without the `SLOW_TEST`s (whole-game playthroughs) | ~45 s |
| One part only | `./build/bin/ZaminTests "Prefab*"`, `--filter "Scene*:-*Fuzz*"`, `--list` | seconds |
| Rendering, shaders, post effects | `Tests/render_tests.sh` | seconds |
| Editor UI (panel, menu, popup, inspector) | `Tests/editor_smoke.sh` | ~3 minutes |
| Script system, module loading | `Tests/hot_reload_test.sh` | ~20 s |
| Export, player, launch script | `Tests/export_test.sh` (one game), `Tests/package_games.sh` (all three games + packages) | 1-5 minutes |
| A sample game (script, scene, generator) or the part of the engine it uses | `Tests/samples_test.py --game <Game>` (all: no arguments), `Tests/samples_assets.py --regen` | 1-5 minutes per game, ~30 minutes for all; ~20 s |
| Memory, pointers, ownership | `Tests/sanitize.sh address --smoke` (`--editor-smoke`), `Tests/sanitize.sh undefined` | 20-40 minutes (with the build) |
| A change that affects speed | `Tests/bench.sh --compare`, `Tests/render_bench.sh`, `Tests/player_bench.sh` | 1-5 minutes (Release) |
| New code: are there enough tests | `Tests/coverage.sh` (`--gui`) | ~25 minutes |
| Formatting | `Tests/format_check.sh` (changed lines) | seconds |
| World partition v2 (sources, priorities, budgets, persistence, edit-time cells, HLOD, floating origin) | `./build/bin/ZaminTests --filter 'World*'`, `ctest --test-dir build -R WorldHLODAndOrigin`, `ctest --test-dir build -R 'BenchWorldSmoke|WorldScaleFlythrough'`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/world_editor_test.py` | ~1 s, ~3 minutes, ~2 minutes |
| Networking (transport, session, RPCs, graph networking nodes, NetArena) | `./build/bin/ZaminTests --filter Net`, `ctest --test-dir build -R 'NetworkIntegration|BenchNetSmoke|SampleNetArena'`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/network_editor_test.py` | ~1 s, ~1 minute, ~2 minutes |
| Plugins (manifests, load / unload / reload, crash isolation, the Plugins window, export) | `./build/bin/ZaminTests --filter Plugin`, `ctest --test-dir build -R PluginSystem`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/plugin_editor_test.py` | ~1 s, ~20 s, ~3 minutes |
| Long sessions (leaks, growth, crashes over time), saving, autosave, crash handling | `python3 Tests/soak.py` (ctest `Soak`; `--profile long` for 60 minutes a scenario), `python3 Tests/crash_recovery_test.py` (ctest `CrashRecovery`) | ~8 minutes, ~5 minutes |
| The final quality gate: long sessions on the slices and samples, leak checks, file format fuzzing, the reference scenes' frame times | `ctest --test-dir build -R 'SoakGate|FormatFuzz'`, `python3 Tests/fuzz.py --seconds 60` (long fuzz), `ZAMIN_SOAK_MINUTES=12 python3 Tests/soak.py --gate --jobs 5` (long soak), `ctest --test-dir build-release -R FrameTimeGate` ([QualityGate.md](QualityGate.md)) | ~13 minutes, ~2 minutes, ~35 minutes, ~30 minutes, ~13 minutes (Release) |
| Release packaging, signing, update / rollback, update feeds, key rotation / revocation, .deb / AppImage, the crash folder, the Crash Reports and engine versions UI | `./build/bin/ZaminTests --filter 'Release*,Crash*'`, `ctest --test-dir build -L release` (`ThirdPartyLicenses`, `ReleaseUpdate`, `ReleaseKeys`, `ReleasePackage`, `ReleaseInstall`, `CrashReportsEditor`, `EngineVersionsEditor`, `ReleaseAppImage`, `ReleaseDeb`; [Release.md](Release.md#9-tests)) | ~10 s, ~10 minutes |
| Documentation, a component, the script API or a player option | `Tests/docs_check.py` (after a component change first `Tests/docs_components.py --update docs/Components.md`), `Tests/docs_snippets.py` | ~1 s, ~5 s |
| Content authoring: import settings, materials, atlases, the cook, asset undo | `ctest --test-dir build -R ContentRoundtrip` (`python3 Tests/content_roundtrip_test.py --sample Brookside3D`), `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/content_editor_test.py` | ~1.5 minutes, ~1 minute |
| The render graph, temporal AA, the Render Graph window | `./build/bin/ZaminTests "RenderGraph*:TemporalAA*"`, `Tests/render_tests.sh --filter TAA`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/render_graph_editor_test.py` | ~1 s, ~10 s, ~3 minutes |
| Clustered lights, occlusion culling, their debug views | `./build/bin/ZaminTests "LightClusters*:OcclusionPyramid*:OcclusionDrawList*:RenderGraphBuffer*"`, `Tests/render_tests.sh --filter ManyLights`, `--filter OcclusionCity`, `ctest --test-dir build -R BenchLargeSceneSmoke`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/large_scene_editor_test.py` | ~6 s, ~30 s, ~1 minute, ~4 minutes |
| Local light shadows (budget, atlas, cache, the inspector, the atlas viewer) | `./build/bin/ZaminTests "LocalShadow*:LightShadow*"`, `Tests/render_tests.sh --filter Shadow` (with `SpotShadow`, `PointShadow`, `ManyShadowedLights`), `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/local_shadows_editor_test.py` | ~1 s, ~30 s, ~2 minutes |
| Compute passes (barriers, the GPU light cluster build against the CPU one, foliage culling), the Render Graph window's compute passes | `./build/bin/ZaminTests "RenderGraphComputePasses*:LightClustersGPU*"`, `Tests/render_tests.sh --filter ManyLights`, `--filter OcclusionCity`, `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/compute_passes_editor_test.py` | ~2 s, ~30 s, ~3 minutes |
| Motion vectors of transparent surfaces, particles and sprites | `./build/bin/ZaminTests "TemporalAA*:ParticlePreviousPosition*"`, `Tests/render_tests.sh --filter TAAGhosting` (with `TAAGhostingTransparent`, `TAAGhostingParticles`, `TAAGhostingSprite`; `--save-all` also writes each one's picture without the vectors and the plain frame) | ~1 s, ~40 s |
| Everything (with the GUI tests) | `ctest --test-dir build` (`-LE gui` - the quick ones, `-L gui` - editor/export) | ~10 minutes |

Without a display (SSH, CI) the GUI tests use `xvfb-run` themselves (`sudo apt-get install xvfb`).

## 1. Unit tests - `ZaminTests`

`Tests/ZaminTests.cpp` (+ `Tests/TestFramework.h/.cpp`): **631 tests**, running without a GPU or a window
(headless) - an ordinary program linked with the engine library (`libZamin.so`). Scenes, the ECS, serialization,
prefabs, scripts and their fields, 2D/3D physics, animation, particles, UI, audio, navigation and AI, project
settings, player settings, editor logic (the parts without panels), math and the helper libraries. The full list is
below, in the [appendix](#appendix-all-unit-tests).

```bash
./build/bin/ZaminTests                         # everything; the last line: "628 tests, 0 failures"
./build/bin/ZaminTests Prefab*                 # a glob (case-insensitive); without *, ? - a part of the name
./build/bin/ZaminTests --filter "Scene*:-*Fuzz*"   # several patterns (: or ,), '-' excludes
./build/bin/ZaminTests Prefab* -Physics*       # the same with separate arguments (a single letter like "-x" is an option)
./build/bin/ZaminTests --list                  # the names only
./build/bin/ZaminTests --quick                 # without the SLOW_TESTs (whole slice playthroughs): a quick check; --slow - only those
./build/bin/ZaminTests --timing --slowest 20   # the timing report: total, mean, median, the slowest, the distribution
./build/bin/ZaminTests --report r.json --junit r.xml --fail-fast
ZAMIN_TESTS=Physics ./build/bin/ZaminTests     # a filter through the environment variable (the old way)
```

Writing a new test:

```cpp
TEST(MyFeatureWorks)
{
    Ref<Scene> scene = CreateRef<Scene>();
    Entity e = scene->CreateEntity("A");
    CHECK(e.HasComponent<TransformComponent>());
    CHECK_NEAR(e.GetTransform().Scale.x, 1.0f, 1e-6f);
}
```

- The tests have no GPU: do not create textures, meshes, fonts or shaders. A scene without a primary camera
  (`Primary`) is not drawn, so `OnUpdateRuntime` (`UpdateRuntime` + `RenderRuntime`) is safe headless. The edit-mode
  frame `OnUpdateEditor` draws from the editor camera; tests use its non-drawing half, `UpdateEditorAnimation`.
- A failed `CHECK` fails the test and the other tests keep running; an exception that escapes a test fails it too.
- Random numbers use a fixed seed; timing-dependent checks (speed-ups, linear growth) have a safety margin and are
  skipped in a coverage build (`ZAMIN_COVERAGE_BUILD`).
- Tests that write files use their own folder under `std::filesystem::temp_directory_path()` and delete it.
- Some tests read the sample projects (`Projects/*`, `ZAMIN_SOURCE_DIR`): the samples' assets have to stay valid.
- After adding a test, update the list: `Tests/test_catalog.py --update docs/Testing.md`.
- A test that plays a whole game (tens of seconds: the slices' oracle, defeat, determinism and resume tests) is
  written with `SLOW_TEST`, not `TEST`: a full run and CI run them, `--quick` leaves them out, `--slow` runs only
  them.

`ctest` runs two entries: `ZaminTests` (`--quick --timing --report build/TestResults/ZaminTests.json --junit
build/TestResults/ZaminTests.xml`, label `unit`) and `ZaminSliceTests` (`--slow`, `ZaminSliceTests.json/.xml`, label
`slices;slow`) — `ctest -j2` runs them side by side, `-LE gui` takes both; CI uploads these files as the
`unit-tests-<compiler>` artifact.

## 2. Rendering regression test - `ZaminRenderTests`

`Tests/RenderTests.cpp`: reference scenes are drawn offscreen at 480x270 - through a view's render graph (`ViewFrame`),
the way the player and the editor draw - and compared with `Tests/Reference/*.png`.
A case fails when more than `--max-percent` (0.5 %) of the pixels differ by more than `--threshold` (8) in a
channel; then the new picture, the difference picture (`<name>.diff.png`) and `<name>.compare.png` (reference | new |
difference) are written to `build/RenderTests/`; every run writes `report.json` and `summary.md`.

| Case | What it guards |
|---|---|
| `Lit3D` | PBR primitives, the sun's shadow (cascades), point and spot lights, the gradient sky |
| `Lit3D_NoCulling` | frustum culling and instancing off - has to come out the same as `Lit3D` |
| `Materials` | transparent (sorted), emissive + bloom, unlit, double-sided, an instanced row, fog |
| `Sky` | several suns (only one casts a shadow), the curvature of the sky gradient, a large sun disc |
| `PostEffects` | SSAO, bloom tint and lens dirt, chromatic aberration, vignette, film grain, FXAA |
| `DebugNormals` | the debug view: normals |
| `Sprites2D` | Renderer2D: sprites (rotated, transparent, sorted), circles and rings, text |
| `Particles` | additive circles, transparent quads, a flipbook, local space, trails (GPU instancing) |
| `Particles_NoInstancing` | instancing off - has to come out the same as `Particles` |
| `Foliage` | packed foliage: 4096 instances, GPU compute culling, near/far LOD, HLOD clump proxies with the dithered crossfade, the culled shadow set |
| `Foliage_CPU` | the CPU culling path - has to come out the same as `Foliage` |
| `FoliageLODDebug` | the LOD/HLOD debug colours (near green, far yellow, HLOD magenta) |
| `Showcase3D` | the Showcase3D sample: models, textures, HDRI, a skinned mesh |
| `Platformer2D` | the Platformer2D sample: tilemap, sprites, text |
| `SelectionOutline` | the editor's selection outline: a skinned model, an occluded entity, multi-selection, hover |
| `TAAConvergence` | temporal AA, 24 frames of a still view (thin poles, slats, edges); also: on the edges it must be closer to a 2x2 supersampled picture than 0.7 x the plain frame's difference (13.96 against 59.60) |
| `TAAUpscale` | temporal upscaling from render scale 0.5, 32 frames; also: closer to the supersampled picture than 0.85 x the linear upscale (38.90 against 54.31) |
| `TAAGhosting` | a cube sweeping over black and white panels for 24 frames (motion vectors); also: behind the cube the picture must match the plain frame of its last position (mean difference 2.6 < 6) |
| `TAAGhostingTransparent` | a checkered cube at alpha 0.85 sweeping over the same panels, its motion vectors from the transparent velocity draw; also: with the vectors, the error behind it and over its sweep against the plain frame below those without them (behind 2.89 against 3.57, sweep 7.46 against 9.08; < 0.9 x required for the sweep) |
| `TAAGhostingParticles` | a moving local-space cloud of 220 particles (one simulation step a frame); also: 220 particle quads write vectors, behind 2.36 against 2.78 without, sweep 3.14 against 4.49 (< 0.9 x) |
| `TAAGhostingSprite` | a moving checkered sprite (its delta from the last frame); also: 1 quad writes vectors, the trail behind it no worse than without them (2.70 both: sprites write depth, so their disocclusion worked before) |
| `ManyLights` | 256 point and spot lights over a field of pillars, clustered (16 x 9 x 24); also: the same picture (largest difference 0) as a 1 x 1 x 1 grid - one cluster listing every light, the plain loop - and no light reference dropped; the GPU build (a compute pass) checked against the CPU build - 3 456 clusters, 0 differ - and the CPU build's picture identical |
| `SpotShadow` | a spot light's shadow (one view of the local shadow atlas, PCF 3x3) over a crate, a ball and a post in a dark yard; also: against the same scene without the shadow, at least 2 000 pixels darker (2 290) and none brighter, 1 light / 1 view shadowed |
| `PointShadow` | a point light's shadow (a cube of six views) in the middle of the same yard; also: at least 2 000 pixels darker than without it (26 930), none brighter, 1 light / 6 views |
| `ManyShadowedLights` | 24 shadow-casting point and spot lights (12 of each, every other one static) over rows of pillars, the default budget of 8, two frames; also: 8 shadowed (the rest left out), the static ones' tiles kept on the second frame (5 kept, 3 views drawn) |
| `OcclusionCity` | a fast fly-through (13 m a frame, a sharp turn) of the stress sample's city (`Projects/NightCity`, 8 x 8 blocks, 320 lights); also: frames 1, 2, 4, 7, 8, 9, 10 each identical (largest difference 0) to the same frame with occlusion culling off - nothing visible is dropped, also right after the turn - while 72 .. 324 meshes a frame are culled, and the last frame identical to one cluster with every light; the GPU light cluster build of every frame checked against the CPU build (0 differ) |

```bash
Tests/render_tests.sh                    # everything (llvmpipe, a 1280x720x24 xvfb when there is no display)
Tests/render_tests.sh --filter Sky --save-all --out /tmp/rt
Tests/render_tests.sh --update           # rewrite the references when the look changed on purpose
ZAMIN_BUILD_DIR=build-clang Tests/render_tests.sh
```

The script always uses Mesa's software rasterizer (llvmpipe) - the references were made with it. CMake targets:
`render_tests`, `update_render_references`.

## 3. Editor smoke test - all the windows

`ZAMIN_EDITOR_OPEN_ALL_PANELS=1` (`Editor/src/EditorSmokeTest.cpp`), script: `Tests/editor_smoke.sh`. On a copy of a
sample project the editor opens, for a few frames each, every window (alone and all together), every settings page,
every menu and submenu, the viewport popups, the prompt dialogs, the inspector of every asset type, every entity of
the scene and the inspector of every component added in turn to a temporary entity, the sprite editor, prefab mode,
the built-in layouts, and Play / Pause / Stop / Simulate (Showcase3D - 221 steps, Platformer2D - 263 steps). An error
in the log (OpenGL debug output too, `ZAMIN_GL_DEBUG=1`), the OpenGL error flag, a failed ImGui check (`IM_ASSERT` is
on in every build) or a run that does not reach the last step fails the test (exit code 1).

```bash
Tests/editor_smoke.sh                        # Showcase3D and Platformer2D
Tests/editor_smoke.sh Projects/Adventure3D --shots --out /tmp/smoke
```

## 4. Script hot reload test

`Tests/hot_reload_test.sh` (`Tests/Fixtures/HotReload`, hook `ZAMIN_EDITOR_HOT_RELOAD_TEST`): the editor builds the
missing module itself and plays version 1; the test changes the source and rebuilds the module outside while the
editor is running; the editor loads the new module and plays version 2. Checked: the field values of the scene are
kept (`Speed=7.5`, `Label`, `Count`), a new field gets its default value (`Extra=42`), the new code runs, the log has
no error, the scene file is unchanged. The in-process variant is the `ScriptReloadKeepsFieldValues` unit test.

## 5. Export test and game builds

`Tests/export_test.sh` exports a sample game with the editor (`ZAMIN_EDITOR_EXPORT`, xvfb) and checks it in the state
a player receives it: `export-report.json` reports success; `<Game>.sh --version`; the exported game runs N frames
with `--benchmark` (exit code 0, no error in the log, the script module loaded); once more with a headless screenshot
(`Tests/png_check.py`: 1280x720, not a single color); it still starts after being moved to another folder and the
`.desktop` icon points to the new place.

`Tests/package_games.sh` does this for all three sample games (Platformer2D, Showcase3D, Adventure3D) and packages
only an export that passed every check as a **game build**: `<Name>-<version>-linux-x86_64.tar.gz` + `.sha256`,
`packages.md`, `summary.md`. The package is unpacked again and the launch script is called from there (tar.gz keeps
the files' executable bits; the zip of a CI artifact used to lose them). CI uploads these packages as the
`player-builds-<compiler>` artifact (kept for 14 days).

```bash
Tests/export_test.sh                                   # Platformer2D
Tests/export_test.sh --project Projects/Adventure3D --frames 60 --keep
Tests/package_games.sh --out dist                      # all three games -> dist/*.tar.gz
```

## Content roundtrip

`Tests/content_roundtrip_test.py` (ctest `ContentRoundtrip`, labels `gui;render`) takes the two samples made of
authored assets, `Projects/Brookside2D` and `Projects/Brookside3D` ([Rendering.md](Rendering.md#authored-content-and-the-content-roundtrip)),
through the real editor on a copy of each. The editor runs a list of steps (`ZAMIN_EDITOR_SCRIPT=<file>`,
`Editor/src/EditorContentScript.cpp`: `import-all`, `asset`, `import`, `material`, `move`, `heightmap`, `undo`,
`redo`, `save`, `hash`, `history`, `export`, `remove`, `quit`; one line `CONTENT <n> <step>: ok|FAILED` each):

1. **Import** (a first session): the atlas pages are deleted before it - the editor builds them again from their
   source sprites, byte for byte the committed pages - and every registered asset is loaded through its importer:
   the count per type (textures, models, materials, audio, sprite clips, graphs, scenes) must match the files on disk,
   none may fail, no atlas may be stale. In the second session the 3D terrain's heightmap import reproduces the saved
   terrain exactly (no Undo step).
2. **Edit with undo / redo**: texture import settings (BC5 / BC1 compression, a max size), a model's import scale, a
   sound's volume and a material's values are changed in the asset inspector (Apply / Save) and an entity is moved -
   one Undo step each, each asset step writing exactly its `.zmeta` / `.zmat`. Undoing them all gives every project
   file byte for byte as imported; redoing them all, the edited files again.
3. **Save**: only the scene file changes.
4. **Export / cook**: three exports - the cook cache removed before the second. The first two (both cooked from
   scratch) must give identical `Game/` folders; the third takes every texture from the cache and differs only in
   the manifest's `"CacheHit"` flags. The cook manifest lists every used texture (cooked, or its smaller pixel-art
   source kept), the edited formats and sizes and the atlas UV table; every unused source (atlas sprites, the
   heightmap) is in `excluded-assets.txt`.
5. **The exported game** runs under xvfb (640 x 360, 90 frames at a fixed 30 fps capture, no error in its log) and its
   frame is compared with `Tests/Reference/ContentRoundtrip/<sample>.png` with the render test's thresholds (a pixel
   differs when a channel differs by more than 8; at most 0.5 % may). `--update` rewrites the pictures.
6. **Undo after save**: everything undone and the scene saved again - every file of the project is byte-identical
   (SHA-256) to the committed sample.

Hashes, Undo histories, cook manifests, logs, the exported frames and difference pictures go to `build/ContentRoundtrip`.
The test found that BC5 normal maps rendered with z = -1 in exported games (their Z is now rebuilt in the shader;
`ZaminTerrainSurfaceTests` checks an RG texel against its three-channel equivalent) and that undoing an asset step
replaced the scene and cleared the inspector.

`Tests/content_editor_test.py` (manual, xvfb + xdotool, like the other `*_editor_test.py`) does the material part with
real input on Brookside3D: a click on the material editor's Roughness slider (the crates change at once, the file does
not), **Save** (the Undo step "Material saved: Crate.zmat"), `Ctrl+Z` (the `.zmat` byte-identical to the original, the
inspector shows the old value), `Ctrl+Y`, `Ctrl+Z`; screenshots in `build/ContentEditor`.

```bash
ctest --test-dir build -R ContentRoundtrip --output-on-failure
python3 Tests/content_roundtrip_test.py --sample Brookside2D --out /tmp/roundtrip
xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/content_editor_test.py
```

Limits: llvmpipe only; the references are llvmpipe pictures; the roundtrip edits a few settings and one material per
sample, not every field.

## 5a. Sample games test

`Tests/samples_test.py` runs all nine samples headless in `ZaminPlayer` (xvfb when there is no display) and checks
them by their logs:

- **demo**: the six M24 games start with `ZAMIN_DEMO=1` and a bot plays them. The `Demo: ...` lines of the log have
  to show a result:
  - Neon Arena: the score, killed enemies, wave 2, a combo;
  - Breakout: level 1 is finished and level 2 starts (the `level6` case: the last level with `ZAMIN_START_LEVEL=6`);
  - FPS Arena: a parkour lap, checkpoints, targets hit;
  - Warehouse Keeper: at least 3 solved levels and an undo;
  - Silk Road: a distance of at least 400 m, the bot hits nothing;
  - Valley Race: the first lap is finished.
- **menus**: no bot, `ZAMIN_PLAYER_INPUT` presses the keys. Enter in the main menu ("Play" is selected), then Esc —
  pause, Esc again — the game continues, then "Main menu" from the pause menu. In the Warehouse Keeper and Silk Road
  cases the results panel opens too. Warehouse Keeper's `menuwait` case waits 10 s in the main menu (the bot behind
  it moves on to the next level), then checks that "Play" opens the player's level 1 and that a second step pressed
  quickly during the step animation is not lost. The games write `Menu: main menu` / `pause` / `pause closed` /
  `results` to the log for each panel, and the test checks the order of these lines. In Platformer2D the game goes
  from `Menu.zscene` through the loading screen to level 1.
- **smoke**: the three older samples (Platformer2D, Showcase3D, Adventure3D) start and their scene loads.
- **record** (after every `demo`): the demo plays with `ZAMIN_DEMO_RECORDS=1`, so the bot's result becomes a record
  too. The log has to contain `New record: ...` and the game's SaveData file (`savedata.json`, in the run's `HOME`)
  has to keep the record keys. Then a short second run with the same `HOME` (without the bot) reads the same value
  in its `Records: ...` line and opens the main menu (`--no-records` — skip this).
- **gamepad**: the six games with a simulated gamepad only (`ZAMIN_PLAYER_INPUT`: `pad=A`, `padhold=` /
  `padrelease=`, `stick=LeftX,0.8`). A in the main menu, the game's own controls (sticks, buttons, triggers), Start —
  pause and back, D-pad down + A — the main menu. Checked: the hints switch to the gamepad (`Input device: gamepad`,
  without going back to the keyboard) and the game shows a result: in Neon Arena a shot fired with RT, in Breakout a
  broken brick, in Warehouse Keeper level 1 solved with the D-pad, in Silk Road the distance — written as a record.

Every run also checks the following:

- exit code 0;
- no `ERROR` / `CRITICAL` line in the log;
- the script module loaded;
- the picture of the last frame is not a single color (`Tests/png_check.py`).

The game clock is fixed: with `ZAMIN_CAPTURE_FPS=20` (`--capture-fps`) every frame is exactly 1/20 s
(`Time::SetCaptureFrameRate`), so N frames are the same game time on every machine. The bots play with seeded random
numbers, so the result is the same on a slow and on a fast machine. A human game picks a fresh seed every session
(`RandomGenerator::Randomize`: new enemies every time); the test sets `ZAMIN_RANDOM_SEED=1` (`--random-seed`), so
those fresh seeds are the same on every run too and the menu and gamepad cases see the same game each time. Every run gets a fresh `HOME` (no saved records
or settings). The report is written to `report.json`; the logs and pictures stay in the `--out` folder.

`Tests/samples_assets.py` (no display, ~1 s) checks the procedural assets of the six M24 games:

- `Assets/` is no larger than 2 MiB;
- every asset has a `.zmeta`, no UUID repeats;
- the PNG and WAV files are correct: 16-bit PCM, not silent, not clipped;
- every file named by a scene, the project file or the scripts exists, every sound and texture is used somewhere.

With `--regen` every generator (`Tools/samples/gen_*.py`) is run into a temporary folder (`ZAMIN_SAMPLES_OUT`) and
the result is compared byte for byte with the files of the repository. This proves that the assets really come from
the generator and can be regenerated (needs numpy).

```bash
Tests/samples_test.py                              # everything (~20 minutes, llvmpipe)
Tests/samples_test.py --game Racing --kind menus   # one case of one game
Tests/samples_test.py --list                       # the cases and checks
Tests/samples_test.py --out build/SampleTests --frames-scale 2
Tests/samples_assets.py --regen --verbose          # the asset table + the comparison with the generators
Tests/samples_export.py --game Breakout            # export, then check by playing the exported game
ZAMIN_BUILD_DIR=build-release Tests/samples_bench.py   # performance (Release, llvmpipe)
```

`Tests/samples_assets.py` checks the input map as well: every action has a keyboard / mouse and a gamepad binding,
every action / axis / vector the scripts read is in the map and every one in the map is read, the scripts never
query the keyboard or the gamepad directly, and the control hint of the main menu uses only names from the map.

`Tests/samples_export.py` (ctest `SampleExports`) exports the nine samples with the editor (`Tests/export_test.sh`)
and plays the exported games (`<export>/<Game>.sh`) with `samples_test.py --exported`: the demo + record cases of the
six games and the smoke of the older samples. `Tests/samples_bench.py` measures each sample's frame time, the number
of entities in the scene and its most expensive parts ([Samples.md](Samples.md#performance)).

## 5b. Long-session soak - `Tests/soak.py`

The player, the editor and a networked session run for a set time and every process samples itself every few seconds
(`ZAMIN_SOAK_SECONDS=<s>`, `ZAMIN_SOAK_FILE=<file.jsonl>`, `Zamin/Core/SoakStats.h`): resident memory, the heap in use
(glibc `mallinfo2`), the engine's live OpenGL objects by kind (every `glGen*` / `glDelete*` of the engine is counted,
`Platform/OpenGL/GLObjects.h`), file descriptors, threads, the active scene's entities and the frame-time p50 / p95 / p99
/ max since the last sample. A leak is judged by slope: a least-squares line through the samples after the warm-up,
with the thresholds in [Quality.md](Quality.md#long-sessions-and-crash-recovery-2026-11-29).

| Mode | What runs |
|---|---|
| `player` | LanternKeeper and BeaconPass in their attract loops (`ZAMIN_DEMO=1`: menu, levels, victory, menu - scene changes, shrine / checkpoint saves, the hero's transfer document saved and loaded), Breakout's C++ bot |
| `editor` | `ZAMIN_EDITOR_SOAK=<seconds>` on copies of Showcase3D and WorldWorkshop3D: windows opened and closed, edits with undo / redo, Play / Stop, the toolbar's Play and Stop buttons clicked by the test (xdotool at the rectangle the layout file `ZAMIN_EDITOR_VISUAL_LAYOUT` gives, following the `soak/phase` value), the C++ module hot reloaded, an image reimported, every world cell unloaded and loaded, prefab mode, the code editor, a visual graph, another scene opened and back, a save and an autosave - every cycle |
| `net` | NetArena: a dedicated server and two headless bot clients through the link conditioner; client B is restarted again and again (SIGKILL and SIGTERM in turn) with its session file |
| `--gate` | the quality gate's set ([QualityGate.md](QualityGate.md#long-sessions)): the player on LanternKeeper, BeaconPass (demo pilots), Brookside2D, Brookside3D and Night City (scripted keys O, L, B, H, Space sent with xdotool), the editor on the same five projects (every window and panel opened and closed, edits with undo / redo, Play / Stop with clicks, save, the scene reloaded from disk and compared, scene switches) - also GL objects by kind and entities per scene are judged |

`python3 Tests/soak.py` - every mode, the short profile (about 10 minutes); `--profile long` (60 minutes a scenario),
`--minutes N`, `--only player,editor,net`, `--games`, `--projects`, `--parallel` (the modes at the same time),
`--jobs N` (up to N scenarios at once, each editor on an X server of its own), `--editor-minutes`, `--out DIR` (default
`build/Soak`: the samples as JSON lines, the logs, `soak.json`, `summary.md` and, with matplotlib, a plot per scenario).
`ZAMIN_SOAK_MINUTES=<n>` overrides `--minutes` (the long run of ctest `SoakGate`). The editor's soak alone: `ZAMIN_EDITOR_SOAK=600 ZAMIN_MAX_FRAMES=100000000 ZaminEditor <project>`
(`ZAMIN_EDITOR_SOAK_STEPS=edit,save` keeps only those steps, `ZAMIN_EDITOR_SOAK_EXTERNAL=1` waits for the clicks).
Any program closes itself after `ZAMIN_MAX_SECONDS=<s>` of wall time.

## 5c. Crash and recovery - `Tests/crash_recovery_test.py`

Fault injection against the real editor and player, each case in a private project copy with its own HOME under a
private Xvfb. A full disk and slow writes come from an `LD_PRELOAD` library compiled by the test
(`Tests/fault/enospc_preload.c`: `write`, `writev`, `pwrite`, `copy_file_range` and `sendfile` to the files whose path
holds `ZAMIN_FAULT_ENOSPC` fail with `ENOSPC` after `ZAMIN_FAULT_ENOSPC_AFTER` bytes; `ZAMIN_FAULT_SLOW` writes 64 KiB at
a time with a pause, so SIGKILL lands while a save is half written); `--tmpfs` (root) also fills a real 1 MiB tmpfs. The
cases (`--only <case>,...`): `kill-mid-save`, `kill-autosave`, `game-crash-segv`, `game-crash-throw`, `game-crash-abort`
(Tests/Fixtures/CrashProbe: a C++ script that fails during Play, built by the editor), `player-crash-report`,
`disk-full-save`, `disk-full-export`, `corrupt-files`, `kill-import`, `kill-cell-save`, `kill-cook`; the matrix and its
results: [Quality.md](Quality.md#fault-injection-matrix). `--shots DIR` keeps pictures of the recovery prompts and the
crash windows. Editor hooks it uses: `ZAMIN_EDITOR_SAVE=<frame>` (Ctrl+S in that frame), `ZAMIN_EDITOR_RECOVER=1`,
`ZAMIN_EDITOR_AUTOSAVE=now`, `ZAMIN_EDITOR_UNDO`, `ZAMIN_EDITOR_SCENE_RECOVER=1`.

## 6. Sanitizers

`Tests/sanitize.sh <address|undefined|leak|thread>` builds with a sanitizer in a separate folder (`build-asan`,
`build-ubsan`, ...; `-DZAMIN_SANITIZE=...`, `cmake/Sanitizers.cmake`) and runs `ZaminTests`; it fails on any
sanitizer report even when the tests pass. The noise of third-party code is in `Tests/sanitizers/*.supp`, with
comments.

```bash
Tests/sanitize.sh address --smoke --editor-smoke   # ASan + LSan: the tests, 3 games, the editor, the editor smoke test
Tests/sanitize.sh undefined --compiler clang       # UBSan (every report in our code is fatal: -fno-sanitize-recover=all), Clang
Tests/sanitize.sh leak                             # LeakSanitizer alone
Tests/sanitize.sh address --filter Prefab --clean  # some tests only; the build folder is deleted at the end
```

`<log folder>/summary.md` lists every run (result, time, log). In CI the `sanitizers` job: `asan`
(`--smoke --editor-smoke`) and `ubsan-clang`. With Clang the sanitizer runtimes are a separate package:
`sudo apt-get install libclang-rt-18-dev` (the script says when it is missing).

When the implementation of third-party code is compiled inside one of our targets (miniaudio for example -
`Zamin/src/Zamin/Audio/MiniaudioImpl.cpp`), it lives in its own translation unit and is recoverable in a sanitizer
build like a vendor library (`-fsanitize-recover=all`, `Zamin/CMakeLists.txt`) - so its report is suppressed in
`ubsan.supp` with a comment, while every report of the engine's code stays fatal.

## 7. Benchmarks as regression tests

| Command | What | Limit |
|---|---|---|
| `ctest --test-dir build -L bench` | `BenchEcsSmoke`, `BenchSerializeSmoke`, `BenchCombatSmoke`, `BenchPhysicsSmoke`, `BenchAnimationSmoke`, `BenchSliceStressSmoke`, `BenchGraphsSmoke`, `BenchNetSmoke`: at a small size; exit code 3 when an invariant of the stress benchmarks breaks (tunnelling, NaN, a foot under the terrain, determinism, blend weight, events at every rate, an allocation-free frame, a graph error, a network client not connected / without a snapshot every tick / seeing every entity / with an entity away from the server's position) | exit code |
| `Tests/bench.sh --compare` | the ECS, serialization, prefab, combat, physics, animation, slice stress, Visual Script graph and network replication benchmarks; compared with `Tests/Baselines/*-release.json` (`Tests/bench_compare.py`) | a noticeable slowdown |
| `python3 Tests/slice_bench.py --build build-release --check --compare Tests/Baselines/slices-release.json` | the vertical slice scenes (Menu, Orchards, Crypt, Pass) in ZaminPlayer `--benchmark`, played by the demo pilot: 284x160 Low (the game code gate) and 1280x720 (compared with the baseline); `--soak 18000` memory growth in the attract loop ([VerticalSlices.md](VerticalSlices.md#resume-export-and-profiling)) | frame ≤ 16.6 ms (2D) / 33.3 ms (3D, llvmpipe), game code ≤ 3 / 4 ms (p95 ≤ 6), +15 %, RAM growth ≤ 32 MiB |
| `python3 Tests/slice_ui_test.py` | the UI gate of the vertical slices in the Player: keyboard / gamepad / mouse runs, UI scale 80–120 % and its being applied again in a new process, the audit at 6 sizes (`ZAMIN_UI_AUDIT`), seeded fuzz, the 2560x1080 menu ([VerticalSlices.md](VerticalSlices.md#gates)) | the audit rules, invariants |
| `Tests/render_bench.sh --max-avg 200` | 10 000 sprites, 1 000 meshes (with / without instancing), both | ms / frame |
| `Tests/player_bench.sh --max-avg 50 --max-p95 80` | the start scenes of the sample games in ZaminPlayer | ms / frame |
| `Tests/startup_bench.py` | editor and player startup time (to the first frame, with its parts), comparing two builds | ms (median) |

Baseline results: [Benchmarks.md](Benchmarks.md).

## 8. Code coverage

`Tests/coverage.sh [--gui] [--html]` (`-DZAMIN_COVERAGE=ON`, `build-cov`), the report by module
(`Tests/coverage_report.py`): [Coverage.md](Coverage.md).

## 9. Formatting - `clang-format`

`.clang-format` describes the existing code style (4 spaces, braces on a new line, the inside of `namespace Zamin {`
indented, no column limit - lines broken by hand are kept). The code base is not reformatted as a whole:
`Tests/format_check.sh` checks only the changed lines (`git clang-format`).

```bash
Tests/format_check.sh                     # uncommitted changes (relative to HEAD)
Tests/format_check.sh --base main         # since the branch left main
Tests/format_check.sh --fix --base main   # format those lines in place
Tests/format_check.sh --files A.cpp       # a whole file
Tests/format_check.sh --stats --top 20    # how far the whole code base is from .clang-format (Tests/format_stats.py)
```

The `format` job of CI is advisory (an annotation per hunk, the diff on the job page) and guards `.clang-format`
itself: the lines that would change in the whole code base must not exceed 3.5 % (`--stats --max-percent 3.5`).

## 10. Compile-time checks

- **Warnings:** our targets (engine, editor, player, tests and benchmarks, the sample game modules) are built with
  `-Wall -Wextra -Wpedantic` (`zamin_target_settings`, `cmake/ZaminGame.cmake`), vendor headers are included through
  `-isystem`; the build has to be free of warnings with GCC and Clang. `-ffp-contract=off`: GCC and Clang builds give
  the same float results (no FMA contraction — Jolt passes `-mfma` to every target linked with it; Clang used to
  contract).
- **Script templates:** `ZaminScriptTemplateGen` generates the editor's "New script" templates and they are compiled
  together with the engine (`ZaminScriptTemplateCheck`) - a broken template fails the build.
- **Shipping DebugDraw:** `Tests/DebugDrawShippingCheck.cpp` compiles the DebugDraw API with `ZM_DEBUG_DRAW 0` (the
  empty functions of a Shipping build) and `ZaminTests` calls it.
- **The sample games** (`Projects/*`) are part of the main build: when the engine API changes they are compiled too.
- **Documentation** (`Tests/docs_check.py`, ctest: `DocsCheck`): every relative link and image of the Markdown files
  exists (`#section` links — against GitHub's heading anchors), every component of `AllComponents` is documented in
  [Components.md](Components.md) and its tables generated from the source are current
  (`Tests/docs_components.py`), every public function of `ScriptableEntity` is mentioned in
  [Scripting.md](Scripting.md), every option of the player's `--help` is in [Runtime.md](Runtime.md) or
  [BuildAndExport.md](BuildAndExport.md), every log / UI message quoted in [FAQ.md](FAQ.md) (a line of the form
  `` > `...` ``; `<...>` - a formatted value) is written exactly so in the source code, every `ZAMIN_*` CMake option
  is documented in [BuildAndExport.md](BuildAndExport.md) and `PROJECT_NUMBER` of the `Doxyfile` equals the engine
  version. Also: the unit test catalogue at the end of this document is current (`Tests/test_catalog.py`),
  [CHANGELOG.md](../CHANGELOG.md) matches the git history — every milestone that is in the history and has a
  finished task has a section, the line under the section (date, tasks, the number and range of commits) is the same
  as the one `Tests/changelog.py` prints, every commit mentioned exists —, the [documentation index](README.md)
  links to every document of `docs/` and to `CONTRIBUTING.md` and `CHANGELOG.md`, and every image of `docs/images/`
  is used in some document and is no larger than 400 KB and 1280 px wide.
- **Code in the documentation** (`Tests/docs_snippets.py`, ctest: `DocsSnippets`): the whole script classes of
  `README.md` and `docs/*.md` (```` ```cpp ```` blocks with `class X : public ScriptableEntity` ... `};`) are
  compiled with `-fsyntax-only`, with the same compiler and flags as the sample games' scripts
  (`build/compile_commands.json`); a warning counts as an error and the message points to the Markdown file and
  line. Code fragments (not a whole class) are not checked.

## ctest

| Test | Label | What |
|---|---|---|
| `ZaminTests` | - | the unit tests (timing report, JSON and JUnit results in `build/TestResults`) |
| `DocsCheck` | `docs` | `Tests/docs_check.py` - the documentation agrees with the code (section 10) |
| `DocsSnippets` | `docs` | `Tests/docs_snippets.py` - the script classes of the documentation compile |
| `BenchEcsSmoke`, `BenchSerializeSmoke`, `BenchCombatSmoke`, `BenchPhysicsSmoke`, `BenchAnimationSmoke`, `BenchSliceStressSmoke`, `BenchGraphsSmoke`, `BenchNetSmoke` | `bench` | the benchmarks at a small size (with the invariants of the stress benchmarks) |
| `NetworkIntegration` | `network;slow` | `Tests/network_integration_test.py`: a dedicated server and two headless bot clients of NetArena as separate processes through the link conditioner (50 ± 10 ms each way, 5% loss): the lobby loads the arena on every side, rounds change the scene again, one client killed after the change and resumed into it, lag-compensated hits; state agreement, RPC effects, RTT, bandwidth, scene load and rewind times (`build/NetworkIntegration/summary.json`) ([Networking.md](Networking.md#tests)) |
| `PluginSystem` | `sdk;plugins` | `Tests/PluginLoadTests.cpp` (`ZaminPluginTests`): real plugin libraries in a temporary project - dependency order, a crashing and a throwing startup, ABI / missing / too old dependency refusals, a name clash that keeps the owner's registration, unload with dependents (data kept, everything unregistered), 100 load / reload / unload rounds (run it in an AddressSanitizer build too), a rebuilt library picked up by Reload, strip, enable / disable, the runtime host, the export and the exported game in `ZaminPlayer --headless` ([Plugins.md](Plugins.md#8-tests)) |
| `Soak` | `soak;gui;slow` | `Tests/soak.py` (short profile, ~10 minutes; section 5b) - `build/Soak` |
| `SoakGate` | `soak;gui;slow` | `Tests/soak.py --gate --minutes 1 --parallel` (~13 minutes): the quality gate's long-session set, short; `ZAMIN_SOAK_MINUTES=12` for the long run ([QualityGate.md](QualityGate.md#long-sessions)) - `build/SoakGate` |
| `FormatFuzz` | `fuzz` | `ZaminTests --filter 'FormatFuzz*'` with 2 500 inputs a format (~2 minutes): every file format the engine reads, seeded ([QualityGate.md](QualityGate.md#fuzzing-the-file-formats)); the long mode is `Tests/fuzz.py` |
| `FrameTimeGate` | `perf;gui;slow` | only in a Release build tree: `Tests/frame_time_gate.py --compare Tests/Baselines/frametime-release.json` (~13 minutes) - the reference scenes' p50 / p95 / p99, slowest frame and hitches against the baseline ([QualityGate.md](QualityGate.md#stable-frame-time)) - `build-release/FrameTimeGate` |
| `CrashRecovery` | `crash;gui;slow` | `Tests/crash_recovery_test.py` (section 5c) - `build/CrashRecovery` |
| `ThirdPartyLicenses` | `release` | `Tests/third_party_licenses_test.py`: every dependency, vendor folder, libsodium and font has a licence entry whose text is in `THIRD_PARTY_LICENSES` ([Release.md](Release.md#third-party-licences)) |
| `ReleasePackage` | `release` | `Tests/release_package_test.py`: the CPack package signed with a throw-away key; verify, install, update, refused tampered / unsigned / untrusted / symlinked packages, a broken update rolled back by itself, explicit rollback ([Release.md](Release.md#9-tests)) |
| `ReleaseInstall` | `release;gui;slow` | `Tests/release_install_test.py`: the clean-machine test - install into a fresh prefix, then with the repository hidden (mount namespace) and `env -i`: ldd, editor smoke, export, the exported game run and crashed, crash folder and opt-in upload, the system requirements check - `build/ReleaseInstall` |
| `CrashReportsEditor` | `release;gui` | `Tests/crash_reports_editor_test.py`: the Crash Reports window on two real player crashes - select, the opt-in, delete - `build/CrashReportsEditor` |
| `ReleaseUpdate` | `release` | `Tests/release_update_test.py`: update feeds against a local HTTP server on 127.0.0.1 - downgrade, wrong key, replay, minimum updater refused; a cut-off download resumed, one cut off every time and a corrupt one refused; health check and rollback |
| `ReleaseKeys` | `release` | `Tests/release_keys_test.py`: key rotation (a package signed by the rotated-in key accepted), revocation (a revoked key's package refused), a forged rotation statement refused, revocation serials |
| `EngineVersionsEditor` | `release;gui` | `Tests/engine_versions_editor_test.py`: the launcher's engine versions with real clicks - switch (cancelled, confirmed), roll back, "Update available" and its install from a local feed - `build/EngineVersionsEditor` |
| `ReleaseAppImage` | `release;gui;slow` | `Tests/release_appimage_test.py`: the AppDir / AppImage (`ZAMIN_APPIMAGETOOL`, `ZAMIN_APPIMAGE_RUNTIME`; the AppDir alone without them) - `--verify`, the player, the release tool, the editor under xvfb - `build/ReleaseAppImage` |
| `ReleaseDeb` | `release;gui;slow` | `Tests/release_deb_test.py` (when `dpkg-deb` is installed): `cpack -G DEB`, control fields = the measured requirements, contents, lintian, `dpkg --root` install and `--verify`, MIME type / default application, then the installed editor read-only in a mount namespace (the double-click smoke test, a sample opened as a copy) - `build/ReleaseDeb` |
| `EditorSmoke` | `gui;slow` | `Tests/editor_smoke.sh` |
| `ScriptHotReload` | `gui;slow` | `Tests/hot_reload_test.sh` |
| `ExportTest` | `gui;slow` | `Tests/export_test.sh` (Platformer2D) |
| `SampleAssets` | `samples` | `Tests/samples_assets.py` - the procedural assets of the sample games |
| `Sample<Game>` (10 of them: `SampleTopDownShooter` ... `SampleAdventure3D`, `SampleNetArena`) | `samples;gui;slow` | `Tests/samples_test.py --game <Game>` (logs and pictures in `build/SampleTests/<Game>`) |
| `BenchLargeSceneSmoke` | `gui;bench` | `ZaminBench --large-scene` at 8 x 8 blocks, 512 lights, 8 frames (xvfb, llvmpipe): every case runs, no light reference is dropped, occlusion culling culls in the city cases |
| `ContentRoundtrip` | `gui;render` | `Tests/content_roundtrip_test.py` - the Brookside samples imported, edited with undo, saved, cooked three times, exported and rendered against `Tests/Reference/ContentRoundtrip` (section Content roundtrip) |
| `SampleExports` | `samples;gui;slow` | `Tests/samples_export.py` - every sample is exported and the exported game is played headless (`build/SampleExports`) |

`ctest --test-dir build -LE gui` - the quick ones (the "Unit tests" step of CI), `ctest --test-dir build -L gui` -
the GUI tests (sequential, need a display or xvfb), `ctest --test-dir build -L samples` - the sample games (or
`cmake --build build --target samples_test`).

## CI (`.github/workflows/linux.yml`)

| Job / step | Script | Artifact |
|---|---|---|
| `build` (gcc, clang; Release): Unit tests | `ctest -LE gui` | `unit-tests-<cc>` |
| `build`: Rendering regression test | `Tests/render_tests.sh --save-all` | `render-tests-<cc>` |
| `build`: Editor smoke test | `Tests/editor_smoke.sh --shots` | `editor-smoke-<cc>` |
| `build`: Script hot reload test | `Tests/hot_reload_test.sh` | - |
| `build`: World partition tests | `ctest -R 'BenchWorldSmoke|WorldScaleFlythrough'`, `Tests/world_editor_test.py` (xvfb) | `world-partition-<cc>` |
| `build`: Networking tests | `ctest -R 'NetworkIntegration|BenchNetSmoke'`, `Tests/network_editor_test.py` (xvfb) | `network-tests-<cc>` |
| `build`: Long-session soak, crash and recovery | `Tests/soak.py --out soak`, `Tests/crash_recovery_test.py --out crash-recovery` | `soak-<cc>` (both folders) |
| `build`: Release package and clean-machine install, Crash Reports window | `Tests/release_package_test.py`, `Tests/release_install_test.py --shots release-install`, `Tests/crash_reports_editor_test.py` (xvfb) | `soak-<cc>` (`release-install/`) |
| `build`: Export test + game builds | `Tests/package_games.sh --out player-builds` | `export-test-<cc>`, `player-builds-<cc>` |
| `build`: headless screenshots | `ZaminPlayer` / `ZaminEditor` (`ZAMIN_MAX_FRAMES`, `ZAMIN_SCREENSHOT`) | `screenshots-<cc>` |
| `sanitizers` (`asan`, `ubsan-clang`) | `Tests/sanitize.sh address --smoke --editor-smoke`, `Tests/sanitize.sh undefined --compiler clang` | `sanitizer-<name>` |
| `format` | `Tests/format_check.sh --base <previous commit> --github`, `--stats --max-percent 3.5` | - |
| `coverage` | `Tests/coverage.sh --html` | `coverage-report` |

## Tests that guard found bugs

Each of them keeps a bug that was found once (often with the tools of this very milestone) and fixed from coming
back: with the fix removed the test fails.

| Test | Bug | How it was found |
|---|---|---|
| `AudioMixerGroupTeardown` | when a mixer group with several child groups was deleted, miniaudio detached only the first input node and the others read freed memory (a crash in `AudioEngine::Shutdown`) | AddressSanitizer |
| `PhysicsDeterminism2D`, `PhysicsDeterminism3D` | Box2D / Jolt bodies were created in component pool order: a scene played in the editor and the same scene loaded from a file (exported) simulated differently | the determinism test (bit-level comparison) |
| `PlayCopyRunsScriptsInFileOrder`, `PhysicsDeterminism2D/3D` (as in the game, without a copy) | `Scene::Copy` copied the component pools through a view (newest first): on Play in the editor the scripts (`OnCreate` ... `OnLateUpdate`), animators and agents ran in the reverse of the exported game's order | review (the tests played a scene read from a file through a copy too) |
| `DeferredDestroyOnceEachAndLinear` | `DestroyEntityDeferred` searched the whole queue for a duplicate: thousands of `Destroy` calls in a frame were quadratic (10 000 - 525 ms) | the ECS benchmark |
| `ScriptReloadKeepsFieldValues` | the script field values of a scene survive a hot reload | the hot reload test |
| `StaleModuleCopiesRemoved` | the script module copies of crashed / killed processes piled up in `/tmp/zamin-modules` (423 MB) | the hot reload test |
| `ParticleSimulationUnchanged` | GCC and Clang took the random numbers of an emitter in a different order (several calls in one expression) | the Clang Release build |
| `Kinematic3DFollowsTransformAtLowFPS` | a kinematic body's velocity was wrong with several physics steps per frame | regression |
| `DestroyKeepsOtherScriptsAlive` | EnTT moves the last component into the place of a removed one - another entity's script was lost | regression |
| `DestroyEntityReentrant` | destroying from inside `OnDestroy` worked with a stale pointer | regression |
| `EntitySetPartialLoad`, `SceneSalvage` | one broken record lost the whole scene; a file cut off in the middle of a write | broken files |
| `SerializationFuzz` | random / broken JSON (infinite floats - `Tests/Fixtures/Fuzz`) does not crash the loader | the fuzz test |
| `FormatFuzz<Format>` (33) | every other file format: wrong value types, numbers beyond a float, thousands of frames of one name, deep or huge documents - no escaped exception, no hang, an accepted file reads back (`Tests/Fixtures/FuzzCorpus`) | the fuzz test, the corpus replay |
| `SceneSaveDeterministic`, `SceneCopyIsIndependent` | the scene file is the same on every save; the Play copy does not affect the original scene | regression |
| `MemoryStatsProcess` | Clang optimized away the memory allocated by the test (a volatile write) | the Clang Release build |
| `CrashHandlerReports` | the backtrace guessed frame 0 - wrong in a sanitizer build | the sanitizer build |

Bugs the GUI tests found as well: the editor loaded a module being built outside while the linker was still writing
it (now it waits until the time and size stop changing for one poll - the hot reload test); the terminal log was
fully buffered into a pipe and lost on a crash (now line by line); the editor smoke test did not see the Inspector
tab (found by code coverage).

## Appendix: all unit tests

The section name is the section heading in `Tests/ZaminTests.cpp` (a code comment, in English).

<!-- test-catalog:begin -->
_Generated by `Tests/test_catalog.py --update docs/Testing.md`: 1573 unit tests, 176 sections (in the order of the files of the `ZaminTests` target). To run one test: `./build/bin/ZaminTests <Name>`._

| # | Section | Tests | Names |
|---|---|---|---|
| 1 | codec | 2 | `NetCodecRoundTripsAndRefusesWhatIsOutOfBounds`, `NetDecodersSurviveRandomAndMutatedInput` |
| 2 | reliability | 2 | `NetReliableMessagesArriveExactlyOnceInOrderUnderLossReorderAndDuplication`, `NetFragmentationReassemblesUpToTheCapAndRefusesMore` |
| 3 | handshake | 3 | `NetHandshakeRejectsWrongVersionProjectFullServerAndForgedChallenges`, `NetRateLimitsDropAndThenKickAFloodingClient`, `NetReconnectResumesTheSessionAndExpiresItLater` |
| 4 | security (transport version 2) | 4 | `NetCryptoSealsAgreesAndKeepsAReplayWindow`, `NetPacketsAreEncryptedAndTamperedReplayedOrForgedOnesRefused`, `NetSealedPacketsSurviveRandomAndMutatedInput`, `NetHandshakePinsTheServerKeyChecksThePasswordAndRefusesOldClients` |
| 5 | the session | 6 | `NetSessionReplicatesSpawnsFieldsAndTransformsWithDeltaCompression`, `NetDestroyedEntityRecordsStayBoundedOverALongSession`, `NetInterestManagementSpawnsAndDespawnsByDistance`, `NetPredictionAndReconciliationConvergeUnderLatencyAndLoss`, `NetRpcsRunWhereTheyShouldAndInvalidCallsAreRejected`, `NetClientReconnectsAndResumesItsPlayer` |
| 6 | graphs | 2 | `NetGraphRpcsReplicatedVariablesAndConnectionEvents`, `NetGraphFormat7ValidationAndMigration` |
| 7 | networked scene changes | 5 | `NetSceneChangeLoadsOnEveryClientAndWaitsForTheirReady`, `NetSceneChangeKicksAClientThatNeverBecomesReady`, `NetLateJoinerAndResumedClientGetTheChangedScene`, `NetSceneGraphNodesChangeTheSceneAndHearItInFormat8`, `NetGraphFormat8MigrationAndRefusal` |
| 8 | entity references | 1 | `NetEntityReferencesMapThroughNetworkIdsWithSpawnOrderAndDespawn` |
| 9 | lag compensation | 4 | `NetLagCompensationHitsWhereTheShooterSawTheTarget`, `NetLagCompensationIsCappedAtMaxRewind`, `NetHitboxRaycastsAgainstTheColliderShapes`, `NetLagCompensationGraphNodeRewoundRaycast` |
| 10 | snapshot quantization | 2 | `NetQuantizationErrorBoundsAndExactSteps`, `NetQuantizedDeltasReproduceTheServersStateUnderLossAndReordering` |
| 11 | SliceUILayoutTests.cpp | 6 | `UIAuditRulesNameEachLayoutDefect`, `UIAuditLaysOutAtAnyViewSizeAndKeepsTheScenesOwn`, `SliceMenuLayoutLanternKeeper`, `SliceMenuLayoutBeaconPass`, `SliceMenuLayoutCatchesABrokenLinkAndTinyText`, `SliceMenuSettingsKeptOnEveryCloseAndLanguagePersists` |
| 12 | LoadoutModelTests.cpp | 6 | `LoadoutModelValidatesStatsAndDefinitions`, `LoadoutModelEquipmentMovesOwnershipWithoutDuplication`, `LoadoutModelFullBagUnequipAndSwapRollback`, `LoadoutModelClampBonusesAndEnergyOnRemoval`, `LoadoutModelTickRegenerationCooldownAndInvalidDelta`, `LoadoutModelRestoreRejectsDefinitionAndProgressMismatch` |
| 13 | LoadoutWorldTests.cpp | 20 | `LoadoutWorldEquipmentAppliesToRealCombatAndArmor`, `LoadoutWorldAbilityChargesOnceAndCooldownDoesNotUseAttackClock`, `LoadoutWorldSpellPowerAndAttackCompose`, `LoadoutWorldBlockedOutOfRangeAndFriendlyCastPreserveResources`, `LoadoutWorldMissingIngredientAndLockedAbilityAreTransactional`, `LoadoutWorldInsufficientEnergyAndRefillClamp`, `LoadoutWorldHealShieldNoEffectDoesNotConsumePotion`, `LoadoutWorldInvulnerabilityDoesNotChargeCast`, `LoadoutWorldDeadInactiveForeignAndGenerationIsolation`, `LoadoutWorldPauseAndInactiveFreezeEnergyAndCooldown`, `LoadoutWorldVersion3SaveRestoresEquipmentResourcesAndCooldown`, `LoadoutWorldMalformedSaveRejectsWholeTransaction`, `LoadoutWorldLegacyV1AndV2MigrationInitializesAuthoredState`, `LoadoutWorldChangedDefinitionRejectedBeforeMutation`, `LoadoutWorldFreshSceneStableKeyRestore`, `LoadoutWorldDefinitionsAndEventsAreBounded`, `LoadoutWorldQuestKillIntegrationAndEquipmentDoesNotForgeCollect`, `LoadoutWorldBlueprintCatalogDispatchAndTypedValidation`, `LoadoutWorldRuntimeStopStartClearsOwnedRecords`, `LoadoutWorldWorkshopGraphsValidateAndRoundtrip` |
| 14 | ProjectileModelTests.cpp | 12 | `ProjectileModelSpecValidationBounds`, `ProjectileModelSweptSphereCatchesFastThinTargetAt20Hz`, `ProjectileModelStartInsideIsZeroAndDegenerateSegmentIsPointTest`, `ProjectileModel2DIgnoresDepth`, `ProjectileModelSweepOrdersByTThenIdAndTruncates`, `ProjectileModelSweepSkipsOwnerHitAndTeam`, `ProjectileModelAdmissionMatrix`, `ProjectileModelHomingTurnCapAndSpeedPreserved`, `ProjectileModelGravityArcIsSemiImplicitEuler`, `ProjectileModelMuzzleSegmentStartsAtAimPoint`, `ProjectileModelPoolLowestFreeGenerationsAndStaleHandles`, `ProjectileModelStateValidationForRestore` |
| 15 | EffectModelTests.cpp | 11 | `EffectModelSpecValidationBounds`, `EffectModelRefreshStacksResetTimerAndKeepTickPhase`, `EffectModelExtendAddsDurationUpToCap`, `EffectModelIndependentEvictsLeastRemainingThenOldest`, `EffectModelHighestWinsStrongerReplacesEqualExtendsWeakerRejected`, `EffectModelBookCapacityRejectsWithoutEvictingOtherKeys`, `EffectModelExactTickCountsAcrossStepRates`, `EffectModelTickCapCarriesAndTicksBeforeExpiry`, `EffectModelComposeModifiersSlowHasteStunAndStacks`, `EffectModelRemoveAndValidateBook`, `AreaModelValidationFalloffAndOrdering` |
| 16 | CombatWorldTests.cpp | 20 | `CombatWorldProjectileHitsThroughSharedRulesWithOwnershipEvents`, `CombatWorldAttackIsSnapshottedAtLaunchAndArmorAppliesAtImpact`, `CombatWorldOwnerlessProjectileKeepsSnapshotsAndExcludesFormerOwner`, `CombatWorldPierceHitsInSegmentOrderOncePerTargetThenSpends`, `CombatWorldRejectedHitConsumesShotAndDeadVictimIsPassedThrough`, `CombatWorldBox2DWallBlocksAndMuzzleInsideWallImpacts`, `CombatWorldWallFaceOnAStepBoundaryStillBlocks`, `CombatWorldHealthActorCollidersAreActorChannelOnly`, `CombatWorldJoltWallBlocksAndCharacterIsHitOnceThroughActorChannel`, `CombatWorldBudgetsPerFrameOwnerAndPoolAreExplicit`, `CombatWorldLifetimeAndDistanceRoundUpToFixedSteps`, `CombatWorldPauseAndTimeScaleZeroFreezeProjectiles`, `CombatWorldPlayStopStartResetsDefinitionsAndProjectiles`, `CombatWorldDefinitionsAreSharedImmutableAndBounded`, `CombatWorldVisualPrefabPoolingValidationAndBudget`, `CombatWorldSaveRestoreReplacesProjectilesInFlight`, `CombatWorldBlueprintCatalogDispatchAndTypedValidation`, `CombatWorldDeterministicEventLogHashAcrossFreshScenes`, `CombatWorldFrameRateIndependentOutcomes`, `CombatRulesDamageRequestGraceTeamCauseAndArmorOnly` |
| 17 | CombatEffectTests.cpp | 22 | `CombatEffectDefinitionsAreSharedValidatedAndResolvedAtUse`, `CombatEffectStackingRulesThroughTheWorldEmitEvents`, `CombatEffectDamageOverTimeTicksIgnoreGraceAndCreditKills`, `CombatEffectDeathClearsEffectsAndRespawnStartsClean`, `CombatEffectInactiveActorsPauseAndTimeScaleFreezeEffects`, `CombatEffectAdmissionTeamsSourcesBudgetAndLimits`, `CombatEffectStatBonusComposesWithLoadoutAndClampsEnergy`, `CombatEffectStunGatesActionsWithoutSpendingAnything`, `CombatEffectSlowHasteAndStunScaleMotors`, `CombatEffectSlowAndStunDriveAINavigationAndFreezeTheBrain`, `CombatAreaFalloffOrderingTargetCapTeamsAndBudget`, `CombatAreaSupportHealsAlliesShieldsAndAffectsOwnerOnRequest`, `CombatAreaLineOfSightUsesBox2DAndJoltWalls`, `CombatProjectileImpactDetonatesAreaWithLaunchSnapshotAndEffects`, `CombatProjectileDetonatesOnExpiryCancelAndWallImpact`, `CombatDetonationBudgetDefersTheRestToLaterSteps`, `CombatEffectBlueprintNodesDispatchAndValidate`, `CombatEffectDeterministicEventLogAcrossFreshScenesAndFrameRates`, `CombatEffectSaveV4RestoresEffectsAndBuffedEnergy`, `CombatEffectPlayStopStartResetsEffectsAndDefinitions`, `CombatImpactDetonationLineOfSightNeverSeesThroughTheStruckWall`, `CombatPureNodesNeverCreateTheCombatWorld` |
| 18 | CombatSaveTests.cpp | 13 | `GameSaveLegacyFixturesDecodeAndReencodeIdentically`, `GameSaveLegacyV3RestoresIntoCombatScene`, `GameSaveModelV4RoundtripKeepsEffectsAndProjectilesExactly`, `GameSaveModelV4StrictFieldsAndBoundsRejectWholeSnapshot`, `GameSaveModelMaximalV4DocumentFitsTwoMiB`, `CombatSaveV4ContinuesExactlyInAFreshScene`, `CombatSaveUnresolvedSourcesAndOwnersBecomeOwnerless`, `CombatSaveEffectsAreStagedBeforeLoadoutEnergyValidation`, `CombatSaveChangedDefinitionsAndInvalidStateRejectWithoutMutation`, `CombatSaveLegacyVersionMigratesBoundActorsToNoEffectsOrProjectiles`, `CombatSaveUnlinkedAbilitySignaturesStayByteIdentical`, `GameSaveModelV4TickPhaseMayExceedItsPeriodByTheModelEpsilon`, `CombatSaveOwnerlessProjectileKeepsItsExclusionAndTeamAfterALoad` |
| 19 | CombatAuthoringTests.cpp | 10 | `CombatAbilityProjectileCommitsAtLaunchAndAMissStillSpends`, `CombatAbilityEffectLinksOverrideAndFollowInstantHits`, `CombatAbilityAreaCommitsOnlyWhenItReachesATarget`, `CombatAbilityBlueprintPinsAimAndReturnTheProjectile`, `CombatHUDEffectStacksTimeLeftAndHitMarker`, `CombatHUDFeedRowsFadeAndRestoreAuthoredText`, `GameUIModelCombatRowsRoundAndFade`, `VisualGraphPinChoicesAreTranslated`, `CombatAbilityCastKeepsEnergyWithinAnEffectLoweredCapacity`, `CombatHUDZeroTicksAreNoHitsAndTickBurstsNeverHideTheMarker` |
| 20 | CombatWorkshopTests.cpp | 2 | `CombatWorkshopGraphsValidateAndRoundtrip`, `CombatWorkshopOracleHeadless` |
| 21 | LanternKeeperTests.cpp | 7 | `LanternKeeperGraphsValidateAndScenesLoad`, `LanternKeeperOracleHeadless`, `LanternKeeperLosePlanHeadless`, `LanternKeeperDeterminism`, `LanternKeeperResumeMatrixHeadless`, `LanternKeeperShrineSaveAndLevelExitCardHoldUp`, `LanternKeeperBossFightResumesInPhaseTwo` |
| 22 | BeaconPassTests.cpp | 8 | `BeaconPassGraphsValidateAndScenesLoad`, `BeaconPassOracleHeadless`, `BeaconPassLocomotionHeadless`, `BeaconPassLosePlanHeadless`, `BeaconPassSaveResumeHeadless`, `BeaconPassDeterminism`, `BeaconPassResumeMatrixHeadless`, `BeaconPassCameraStickTurnsAtARate` |
| 23 | QuestModelTests.cpp | 12 | `QuestModelDefinitionLimitsAndUniqueObjectiveKeys`, `QuestModelStartIsExplicitAndCannotRestart`, `QuestModelManualReceiptIsDeduplicatedWithoutMutation`, `QuestModelManualCannotAdvanceAutomaticObjectives`, `QuestModelReadyRequiresAllObjectivesAndClampsCounts`, `QuestModelFractionWeightsObjectivesEqually`, `QuestModelFailureIsTerminalAndKeepsEvidence`, `QuestModelReceiptCapacityIsBoundedAndTransactional`, `QuestModelForgedModesCountsAndReceiptsAreRejected`, `QuestModelUnknownObjectiveAndInvalidAmountCannotConsumeReceipt`, `QuestModelPrerequisiteDefinitionValidationRejectsDuplicatesAndSelf`, `QuestModelLevelCurveBoundariesAndCapAreDeterministic` |
| 24 | QuestWorldTests.cpp | 27 | `QuestWorldClaimCommitsBagXPAndModeExactlyOnce`, `QuestWorldFullBagCannotPartiallyGrantMultipleRewardsOrXP`, `QuestWorldPrerequisitesRequireClaimAndRejectForwardCycles`, `QuestWorldAutomaticCollectCountsCommittedGainsNotRemovals`, `QuestWorldAutomaticKillCreditsOnlyLethalMatchingSource`, `QuestWorldInteractionNoticesDoNotDoubleCountCollectedEvents`, `QuestWorldRewardGrantsCannotRecursivelyAdvanceCollection`, `QuestWorldDeathInactiveAndForeignActorsCannotMutateProgress`, `QuestWorldUUIDReplacementCannotInheritBook`, `QuestWorldHUDUpdatesFromModelAndReleasesOriginalWidgets`, `QuestWorldHUDCannotCompeteWithGameplayUIBindings`, `QuestWorldEventCapacityAndDefinitionLimitsAreBounded`, `QuestWorldSaveV2RestoresClaimsAndRewardBagTogether`, `QuestWorldSaveReceiptsSurviveNewUUIDRebinding`, `QuestWorldV1SaveMigrationIntroducesLockedZeroXPQuests`, `QuestWorldForgedXPAndCountsCannotPartiallyRestore`, `QuestWorldChangedQuestDefinitionRejectsWholeSnapshot`, `QuestWorldPrimaryBackupKeepsQuestAndRewardConsistency`, `QuestWorldBlueprintConfigureAdvanceClaimAndStateAreTyped`, `QuestWorldPlayRestartClearsBook`, `QuestWorldCodecVersion2RoundtripAndV1RejectsQuestPayload`, `QuestWorldForgedPrerequisiteStateRejectsEntireRestore`, `QuestWorldFailedQuestCannotClaimOrUnlockDependency`, `QuestWorldActorCapacityAndExplicitReplacementAreBounded`, `QuestWorldHUDUsesFallbackForDestroyedSourceAndRejectsStaleWidgetReuse`, `QuestWorldCodecRejectsDuplicateReceiptsAndUnknownQuestFields`, `QuestWorldWorkshopGraphsValidateAndRoundtrip` |
| 25 | GameplayUIModelTests.cpp | 10 | `GameUIModelStackPoliciesRestoreAfterNestedPop`, `GameUIModelDuplicateAndInvalidPushDoNotMutateStack`, `GameUIModelStackDepthIsEightAndRemovalPreservesOrder`, `GameUIModelInventoryPagesAreSortedAndClampBothEnds`, `GameUIModelEmptyBagHasOneEmptyPage`, `GameUIModelInventoryPageReflowsWhenContentsShrink`, `GameUIModelRejectsInvalidRowsBagCapacityAndCounts`, `GameUIModelHUDFractionAndRatioUseCanonicalValues`, `GameUIModelHUDFormatsCountersWithoutScientificNotation`, `GameUIModelHUDRejectsNonfiniteNegativeAndOversizedPrefix` |
| 26 | GameplayUITests.cpp | 33 | `GameUIWorldNestedPanelsRestoreFocusAndTimeScale`, `GameUIWorldModalScopeBlocksOutsideSelectionNavigationAndMousePick`, `GameUIWorldTogglePausesBeforeGameStepAndCloseDefersResumeOneFrame`, `GameUIWorldGamepadStartBAndHeldSubmitDoNotLeakAcrossOpening`, `GameUIWorldKeyboardAndGamepadNavigateOnlyTopPanel`, `GameUIWorldNonpausedPanelBlocksGameplayInputAndCloseFrame`, `GameUIWorldExternalPauseBaselineIsPreserved`, `GameUIWorldInvalidConfigurationAndLowerCloseAreTransactional`, `GameUIWorldInventoryRowsPageAndSelectionReadCanonicalBag`, `GameUIWorldInventoryShrinkDisablesEmptyRowsAndRepairsFocus`, `GameUIWorldHUDBindingsFollowHealthShieldAndInventory`, `GameUIWorldHUDAndInventoryRestoreAuthoredWidgetsWhenRemoved`, `GameUIWorldSourceUUIDReplacementDoesNotInheritBindings`, `GameUIWorldOwnerDestructionClosesMenusAndReleasesPause`, `GameUIWorldExternalPanelDeactivationReleasesPauseAndCanReopen`, `GameUIWorldDestroyedInitialFocusFallsBackInsidePanel`, `GameUIWorldInventoryConflictsAndForeignRowsAreRejected`, `GameUIWorldBoundWidgetComponentRemovalPrunesAndRestoresOthers`, `GameUIWorldSaveRestoreUpdatesHUDBagWithoutSerializingMenus`, `GameUIWorldEventQueueAndPanelCapacityAreBounded`, `GameUIWorldPlayRestartClearsScopeAndRestoresTime`, `GameUIWorldBlueprintHUDInventoryAndStateOutputsAreTyped`, `GameUIWorldNestedOrderTracksStackAndRestoresAuthoredOrder`, `GameUIWorldPanelLosingTransformCannotRetainPauseOrFocusScope`, `GameUIWorldScriptPauseDisableAndRemovalReleaseMenus`, `GameUIWorldPauseControllerBlueprintAndUnscaledClockWork`, `GameUIWorldLayoutScalesWidgetsWithinViewportAtDifferentResolutions`, `GameUIWorldWorkshopGraphsValidateAndRoundtrip`, `GameUIWorldModalFocusRejectsTextFieldOutsideScopeImmediately`, `GameUIWorldOpeningModalCancelsBackgroundScrollDrag`, `GameUIWorldSparseInventoryPageRestoresItemFocusFromFooter`, `GameUIWorldPagingAStaleViewCannotUseAnErasedRecord`, `GameplayInputEmptyActionNamesReadNothing` |
| 27 | SaveModelTests.cpp | 14 | `GameSaveModelRoundtripPreservesHealthItemsAndAI`, `GameSaveModelEncodingIsDeterministic`, `GameSaveModelCorruptionChecksumAndTruncationAreRejectedTransactionally`, `GameSaveModelUnknownVersionAndFormatAreRejected`, `GameSaveModelDuplicateJSONKeysAreRejected`, `GameSaveModelDepthAndByteLimitsAreBounded`, `GameSaveModelRejectsUnsafeKeysAndDuplicateBindings`, `GameSaveModelEntityCountAndIdentityLimits`, `GameSaveModelAbsentTombstoneIsValidButCannotHideActorPayload`, `GameSaveModelHealthDeathConsistencyAndFiniteLimits`, `GameSaveModelInventoryRejectsOverflowInvalidItemsAndZeroStacks`, `GameSaveModelSingularTransformsAndNaNAreRejected`, `GameSaveModelAITargetMustBelongToTheSnapshot`, `GameSaveModelAIStateAndCounterRangesAreChecked` |
| 28 | SaveWorldTests.cpp | 26 | `GameSaveWorldRestoresHealthBagDoorAndAIWithoutReplayRewards`, `GameSaveWorldStableKeysRemapDifferentUUIDsAndAITargets`, `GameSaveWorldInvalidLateEntityCannotPartiallyMutateHealthPoseOrAI`, `GameSaveWorldWrongSceneSchemaAndBindingSetLeaveStateUntouched`, `GameSaveWorldRecreatedUUIDCannotInheritABindingUntilExplicitRebind`, `GameSaveWorldDestroyedSlotsCaptureTombstonesAndDeactivateRecreatedSlots`, `GameSaveWorldTimersRebaseToCurrentClockAndDeadRespawnDelaySurvives`, `GameSaveWorldRestoreClearsTransientRuleAndAIEvents`, `GameSaveWorldLocal2DBodyTransformAndVelocitiesMatchRestoredPose`, `GameSaveWorldThreeDCharacterRestoreClearsControllerIntent`, `GameSaveWorldPhysicalScaleChangesAndParentChangesAreRejected`, `GameSaveWorldBindingRejectsChildrenDuplicatesForeignSceneAndUnsafeKeys`, `GameSaveWorldBindingAndIOBudgetsAreSceneSharedAndBounded`, `GameSaveWorldBackupRecoversCorruptedPrimaryAndPreservesLastGoodProgress`, `GameSaveWorldCorruptedPrimaryIsNeverPromotedOverValidBackup`, `GameSaveWorldBackupWriteFailureKeepsPrimaryUntouched`, `GameSaveWorldBothInvalidFilesAndOversizedFilesDoNotMutateState`, `GameSaveWorldChangedConfigurationDoesNotSilentlyFallBackToOldBackup`, `GameSaveWorldPlayRestartClearsBindings`, `GameSaveWorldBlueprintSaveBindFindInspectLoadOutputsAreTyped`, `GameSaveWorldManagedPrefabSlotRebindsARecreatedInstanceBeforeRestore`, `GameSaveWorldManagedSpawnRejectsTraversalAndEnforcesEightPerFrame`, `GameSaveWorldWorkshopGraphsValidateAndRoundtrip`, `GameSaveWorldForgedHealthAndInteractionProgressAreRejectedBeforeCommit`, `GameSaveWorldSlotsRejectPathEscapeAndMissingPrimaryDoesNotMutate`, `GameSaveWorldAIHomeAndPatrolMemoryRestoreAfterRehome` |
| 29 | TransferTests.cpp | 4 | `GameTransferCodecRoundtripsExactlyAndRejectsCorruption`, `SaveTransferCarriesProgressionAcrossScenesAndNeverReplaysRewards`, `SaveTransferRejectsChangedContentDeadActorsUnboundKeysAndForgedStateTransactionally`, `SaveTransferBackupRecoveryAndSceneIOBudget` |
| 30 | SliceEngineTests.cpp | 6 | `VisualGraphVectorMathNodes`, `GameplaySteerTwoDThreeDAndCameraRoundtripThroughTheMotorMapping`, `GameUIModelEnergyAbilityLevelFormatting`, `GameUIHUDKinds789FollowEnergyCooldownsUnlocksAndLevels`, `VisualGraphAppNodesFadeSettingsAndUIValues`, `VisualGraphSettingsNodesSaveTheLanguageAndDisplayChoice` |
| 31 | BrainModelTests.cpp | 14 | `BrainIdleAndPatrolSelectOnlyTheirOwnMovementIntent`, `BrainVisibleHostileChasesThenAttacksWithHysteresis`, `BrainLostSightInvestigatesAndNeverAttacksFromMemory`, `BrainMemoryExpiresIntoReturnAndDoesNotReacquireBeforeHome`, `BrainDestroyedTargetSkipsMemoryAndReturns`, `BrainHomeAndTargetLeashesForceReturn`, `BrainReturnArrivalResumesPatrolWithoutLosingCounters`, `BrainPatrolWaitThenPingPongDoesNotSkipEndpoints`, `BrainLoopAndSingleWaypointHaveBoundedArrivalEdges`, `BrainDeadStopsAndReviveReturnsWithoutOldMemory`, `BrainDisabledSuppressesAllIntent`, `BrainBlockedIsTerminalUntilExplicitReset`, `BrainInvalidSettingsAndInputsAreTransactional`, `BrainHitchExpiresMemoryWithoutUnboundedWaypointAdvances` |
| 32 | GameplayAITests.cpp | 24 | `AIGameplayPatrolUsesRealBox2DBodyAndWaypointWait`, `AIGameplayThreeDPatrolUsesBakedGridAndCharacter`, `AIGameplaySightChaseAttackAndLockedTargetDamage`, `AIGameplayOccludedTargetIsNotAcquiredInEitherDimension`, `AIGameplayLostTargetInvestigatesThenReturnsHome`, `AIGameplayTargetDestroySkipsMemoryAndUUIDReplacementIsFresh`, `AIGameplayLocalStallRetriesAreBoundedAndTerminal`, `AIGameplayDisableStopsImmediatelyAndRemoveRestoresNavSettings`, `AIGameplayDeathStopsNavigationAndReviveReturns`, `AIGameplayScenePauseFreezesMemoryAndPrunesDestroyedOwners`, `AIGameplayQueryBudgetDefersWithoutCrashingOrMoving`, `AIGameplayRehomeAndInvalidAbsoluteRouteAreTransactional`, `AIGameplayConfigurationRejectsWrongDimensionAndConflictingPatrol`, `AIGameplayHostDestructionReleasesAgentAndCrossSceneIsRejected`, `AIGameplayExplicitStrikeCannotHitACloserDifferentActor`, `AIGameplaySenseHonorsFOVNearRangeTagAndTeam`, `AIGameplayBlueprintStateAndEventsAreTyped`, `AIGameplayBrainCapacityAndEventTelemetryAreBounded`, `AIGameplayPlayRestartClearsContextAndRestoresAgentConfiguration`, `AIGameplayBlueprintOwnerPauseAndDisableSuspendTheController`, `AIGameplayWorkshopGraphsAndPrefabReferencesValidate`, `AIGameplayDynamicThreeDBodyStopsImmediatelyOnDisable`, `AIGameplayOptionalSelfPinsResolveToTheGraphHost`, `AIDelegatedAttackKeepsModesWithoutBuiltInStrike` |
| 33 | RulesModelTests.cpp | 20 | `RulesHealthShieldAbsorbsThenOverflowsIntoHealth`, `RulesHealthPiercingLeavesShieldIntact`, `RulesHealthGraceExpiresAtExactBoundary`, `RulesHealthZeroHitDoesNotStartInvulnerability`, `RulesHealthOverkillReportsOnlyActualLossAndDeathOnce`, `RulesHealthCannotHealDeadActor`, `RulesHealthHealingAndShieldRestorationAreCapped`, `RulesHealthInvalidInputsAreTransactional`, `RulesHealthInvalidConfigurationPreservesState`, `RulesHealthRespawnDelayAndGracePreserveDeathHistory`, `RulesHealthInvalidOrAliveReviveDoesNotMutate`, `RulesHealthExplicitGraceBypassStillRespectsShield`, `RulesBagRejectsUnsafeAndOversizedItemKeys`, `RulesBagAddsAndConsumesWithoutZeroSlots`, `RulesBagMissingKeyCannotAwardReward`, `RulesBagRewardOverflowDoesNotConsumeKey`, `RulesBagCanConsumeLastKeyToFreeRewardSlot`, `RulesBagNonConsumingRequirementAndSameItemExchange`, `RulesBagShrinkingLimitsRejectsWithoutLoss`, `RulesBagBoundaryCountsAndInvalidConfigurationAreTransactional` |
| 34 | GameplayRulesTests.cpp | 31 | `RulesWorldDifferentGraphHostsShareHealth`, `RulesWorldFriendlyFireAndEnvironmentDamage`, `RulesWorldPauseDoesNotExpireDamageGrace`, `RulesWorldResetOnStopAndPlayRestart`, `RulesWorldPrunesDestroyedAndRecreatedUUID`, `RulesWorldRejectsCrossSceneEntity`, `RulesWorldDeathEmitsOneOrderedEdgeAndBoundedEvents`, `RulesWorldDeadActorCannotMoveOrInteract`, `RulesWorldInteractionCollectsOnlyOnceAcrossHosts`, `RulesWorldFailedInteractionDoesNotConsumeOrExhaust`, `RulesWorldFullHealthDoesNotWasteMedkitOrKey`, `RulesWorldInteractionCooldownUsesSharedSceneClock`, `RulesWorldFindReportsLockedPromptWithDeterministicTie`, `RulesWorldInteractionRevalidatesDistanceAfterFind`, `RulesWorldFacingFilterAndInvalidQuery`, `RulesWorldTwoDLineOfSightAndBypass`, `RulesWorldThreeDLineOfSightUsesJolt`, `RulesWorldMeleeUsesFacingTeamAndCooldown`, `RulesWorldMissStillConsumesAttackCooldown`, `RulesWorldMeleeCannotHitThroughWall`, `RulesWorldQueriesAndActorRecordsAreBounded`, `RulesWorldRespawnRestoresCheckpointBeforeReviving`, `RulesWorldMissingCheckpointCannotPartiallyRevive`, `RulesWorldBlueprintInventoryAndEventPinsAreTyped`, `RulesWorkshopGraphsRoundTripAndValidate`, `RulesWorldInteractionInventoryEventsReflectCommittedExchange`, `RulesWorldInvalidBridgeNumbersCannotChangeInventory`, `RulesWorldRecreatedInteractionDoesNotInheritUses`, `RulesWorldPausedFrameRefreshesQueryBudgetWithoutAdvancingTimers`, `RulesWorldLethalDamageStopsIntentWithoutAnotherMotorInvocation`, `RulesWorldRespawnInvalidatesMotorStateWhenDeadFramesSkipTheMotor` |
| 35 | GameplayMathTests.cpp | 22 | `GameplayMotorAcceleratesAndDecelerates`, `GameplayMotorAnalogAndDiagonalSpeedsAreBounded`, `GameplayMotorAccelerationIsFramePartitionInvariant`, `GameplayMotorAirControlPreservesMomentum`, `GameplayMotorCoyoteJumpWorksWithinGrace`, `GameplayMotorExpiredCoyoteDoesNotJump`, `GameplayMotorBuffersJumpUntilLanding`, `GameplayMotorExpiredBufferDoesNotReplay`, `GameplayMotorJumpCutOnlyAppliesOnceToOwnedJump`, `GameplayMotorDoesNotDoubleJumpFromStaleGround`, `GameplayMotorDisableCancelsBufferedInput`, `GameplayMotorZeroDeltaAndInvalidInputAreTransactional`, `GameplayMotorHitchAccelerationIsBoundedAndTimersExpire`, `GameplayMotorHugeFiniteInputKeepsDirectionAndFiniteSpeed`, `GameplayCameraInitializesAndDampsWithoutFrameDependence`, `GameplayCameraSnapHandlesTeleport`, `GameplayCameraOrbitClampsPitchAndWrapsYaw`, `GameplayCameraZeroDeltaPreservesPoseAndInvalidIsTransactional`, `GameplayCheckpointRoundTripsFullActorPrecision`, `GameplayCheckpointRejectsMalformedWithoutReplacingLastGood`, `GameplayCheckpointRejectsWrongVectorAndActorTypes`, `GameplayCheckpointRejectsDeepPayloadAndInvalidIdentity` |
| 36 | GameplayRuntimeTests.cpp | 24 | `GameplayRuntimeMotor2DMovesAndStopsOnDisable`, `GameplayRuntimeTopDownStopCancelsBothAxes`, `GameplayRuntimeMotor2DIgnoresVerticalInputForWalkingSpeed`, `GameplayRuntimeMotorRejectsDuplicateAdvance`, `GameplayRuntimeMotor3DUsesRealCharacterAndJump`, `GameplayRuntimeAnimatorReadsCompletedPhysicsNotNew2DCommand`, `GameplayRuntimeAnimatorBindingIsAtomicForWrongTypes`, `GameplayRuntimeAnimatorBindingRejectsExplicitMissingSource`, `GameplayRuntimeCameraFollowsAndClamps2DBounds`, `GameplayRuntimeCameraObstructionIgnoresPlayerButStopsAtWall`, `GameplayRuntimeCheckpointRestores2DPhysicsAndClearsVelocity`, `GameplayRuntimeCheckpointRestoresCharacterAndResetsIntent`, `GameplayRuntimePersistentCheckpointLoadsIntoFreshRuntime`, `GameplayRuntimeCheckpointIdentityMismatchAndCorruptionDoNotMoveActor`, `GameplayRuntimeFailedPersistentCaptureKeepsMemoryCheckpoint`, `GameplayRuntimeCheckpointClearAndSlotValidation`, `GameplayRuntimeCheckpointIOBudgetAndCacheAreBounded`, `GameplayRuntimeRejectsCrossSceneTargets`, `GameplayRuntimeCheckpointRejectsObstructedRestore`, `GameplayRuntimeTypingBlocksCompositeInput`, `GameplayRuntimeWallCollisionDoesNotAnimateCommandedSpeed`, `GameplayRuntimeDestroyedMotorDoesNotStopReplacementWithSameUUID`, `GameplayWorkshopGraphsValidateAndTextEqualityIsExact`, `GameplayRuntimeNativeHostDisableAndDebuggerPauseStopMotor` |
| 37 | AnimatorControllerTests.cpp | 21 | `Animator2DWeightsResolveExactSamples`, `Animator2DWeightsInterpolateAxisAndClampOutside`, `Animator2DWeightsHaveSymmetryAndPartitionUnity`, `Animator2DWeightsIgnoreDuplicateAndInvalidSamples`, `Animator2DWeightsHandleEmptySingletonAndBudget`, `Animator2DWeightsAreStableUnderTranslationAndScale`, `AnimatorParametersEnforceTypesAndFiniteValues`, `AnimatorDampingIsFramePartitionInvariant`, `AnimatorDampingRejectsInvalidInputAndPreservesValue`, `AnimatorPriorityWinsAndTiesKeepAuthorOrder`, `AnimatorOnlyWinningTransitionConsumesItsTriggers`, `AnimatorFadeInterruptionPolicyKeepsTriggerPending`, `AnimatorMissingOrMistypedConditionsNeverPass`, `AnimatorExitTimeAndInvalidTransitionDoNotConsumeTriggers`, `AnimatorStateEntryRestartsSameClipAndSelf`, `AnimatorModelFreeClockAndDirectModeResume`, `Animator2DStateWeightsUseBothFloatAxes`, `AnimatorControllerValidationReportsNamesTypesAndReferences`, `AnimatorControllerValidationReportsInvalidBlendSamples`, `AnimatorControllerValidationAndBlendBudgetsAreBounded`, `AnimatorBlendEntryPreservesLegacyClipField` |
| 38 | AnimatorRuntimeTests.cpp | 15 | `Animator2DRuntimeBlendsSkeletalPosesAndKeepsPhase`, `Animator2DRuntimeRootMotionUsesWeightedClipDelta`, `AnimatorModelFreeStatesRespectDurationAndResetSharedClipClock`, `AnimatorModelFreeBlendTreeHasARealNormalizedClock`, `AnimatorControllerSerializationKeeps2DAndTransitionPolicy`, `AnimatorControllerLegacySceneStillUses1DAndOrderedTransitions`, `AnimatorBlueprintParametersAndSuccessOutputsDriveRealComponent`, `AnimatorBlueprintRejectsWrongSetterTypeWithoutChangingParameter`, `AnimatorBlueprintDirectClipPausesControllerAndStateResumesIt`, `AnimatorModelFreeClockEmitsBlueprintAnimationEvents`, `AnimatorSpriteClipsFollowTheStateClockDominantMotionAndFade`, `AnimatorSpriteClipsFireFrameEventsOncePerCrossingAtAnyRate`, `AnimatorSpriteClipsDirectionSwitchesFireEachStepOnce`, `AnimatorSpriteClipsSerializeAndResetRuntime`, `AnimatorLayerRestartReplaysTheClipAndItsEvents` |
| 39 | BlueprintTests.cpp | 68 | `BlueprintTypedFunctionReturnsAndLocals`, `BlueprintTypedFunctionDelayPreservesArguments`, `BlueprintSignaturesRoundTripAndRename`, `BlueprintFunctionParameterCannotEscape`, `BlueprintMissingReturnFailsClearly`, `BlueprintArrayForEachUsesFrozenValues`, `BlueprintArrayAppendAndCheckedIndex`, `BlueprintArrayTypesAndBudgets`, `BlueprintCustomEventsAreDeferredAndNamed`, `BlueprintClipboardIsAtomicAndRemapsIDs`, `BlueprintClipboardClonesWholeTypedFunction`, `BlueprintFunctionPinChangePrunesInvalidLinks`, `BlueprintCollectionOperationsAcrossAllElementTypes`, `BlueprintCollectionBoundsRejectWithoutMutation`, `BlueprintConcurrentDelayedCallsHaveIsolatedLocals`, `BlueprintNestedFunctionRestoresCallerArgumentsAndLocals`, `BlueprintRecursiveCallsHaveBoundedDepthAndStackDiagnostic`, `BlueprintVoidFunctionMayFallThrough`, `BlueprintBreakCannotEscapeFunctionIntoCallerLoop`, `BlueprintInvalidSignaturesAndScopesAreRejected`, `BlueprintClipboardConflictNamesDoNotCascade`, `BlueprintClipboardRejectsIncompatibleExistingFunctionAtomically`, `BlueprintCustomEventPayloadAndPendingLimits`, `BlueprintFiniteRecursionRestoresEachInvocationResults`, `BlueprintForEachBreakPublishesCompletedExactlyOnce`, `BlueprintRetainedPayloadIsBoundedAcrossPendingEvents`, `BlueprintArrayArgumentsAndMultipleReturnsRemainTyped`, `BlueprintFunctionCannotCaptureCallerExecutionResults`, `BlueprintEmptyHostPayloadKeepsLegacyEventCompatibility`, `BlueprintUserFunctionNamesCannotAliasEventScopes`, `BlueprintFunctionWithoutReachableReturnIsACompileError`, `BlueprintPartialReturnPathsAreWarnings`, `BlueprintCallArityAndSignatureDiagnostics`, `BlueprintFormatVersion6AndOlderMigration`, `BlueprintEnumSwitchAndConversionsRun`, `BlueprintEnumTypesAreCheckedStaticallyAndAtRuntime`, `BlueprintEnumFunctionParametersReturnsLocalsAndRename`, `BlueprintEnumPasteSharesEqualDefinitionsOnly`, `BlueprintFunctionNodesSelectsTheBodyOnly`, `BlueprintCollapseSelectionToFunctionKeepsBehaviour`, `BlueprintCollapseTurnsExecutionResultsIntoReturns`, `BlueprintCollapseRejectsUnsafeSelectionsAtomically`, `BlueprintSignatureAndEnumEntryRenamesKeepWires`, `BlueprintStructsMakeBreakFieldsFunctionsAndLocalsRun`, `BlueprintStructTypesAreCheckedStaticallyAndAtRuntime`, `BlueprintStructsRoundTripAndPaste`, `BlueprintStructRenamesKeepWiresAndValues`, `BlueprintStructFieldEditsConformValuesAndUndo`, `BlueprintStructArraysRunTheArrayNodes`, `BlueprintCollapseCarriesStructWires`, `BlueprintNestedStructsMakeBreakAndFieldsRun`, `BlueprintNestedStructCyclesAndDepthAreRejected`, `BlueprintNestedStructRenamesAndFieldEditsPropagate`, `BlueprintEnumArraysRunTheArrayNodesForEachAndLocals`, `BlueprintEnumArraysRenameRoundTripAndVersion`, `BlueprintFormatVersion3StructFilesLoadUnchanged`, `BlueprintMacrosExpandInlineWithLatentFlow`, `BlueprintMacrosPassThroughNestAndPureData`, `BlueprintMacroDiagnosticsAndErrorsPointAtTheInstance`, `BlueprintMacroRenamesPasteAndCollapse`, `BlueprintCurveEvaluatesConstantLinearAndCubic`, `BlueprintCurveNodesRunAndCheckTheirValues`, `BlueprintCurvePinsInStructsFunctionsLocalsAndMacros`, `BlueprintFormatVersion4FilesLoadUnchanged`, `BlueprintInheritanceInheritsMembersAndOverridesFunctionsAndEvents`, `BlueprintInheritanceChainsParentCallsAcrossThreeLevels`, `BlueprintInheritanceDiagnostics`, `BlueprintInheritanceParentEditsAndRenamesPropagateOnLoad` |
| 40 | Bytecode cook and the VM profiler | 3 | `BlueprintBytecodeRunsLikeTheSource`, `BlueprintBytecodeRejectsWhatTheRuntimeRejects`, `BlueprintProfilerCountsNodesFunctionsAndHotPaths` |
| 41 | Native method reflection (ZM_METHOD / ZM_FUNCTION) and the graph cook | 6 | `BlueprintNativeMethodsReflectTypedSignatures`, `BlueprintNativeMethodsRunPureExecStaticStructsAndArrays`, `BlueprintNativeMethodErrorsAreClearAndStopTheGraph`, `BlueprintNativeMethodsSurviveHotReloadChanges`, `BlueprintNativeFormatVersionAndValidation`, `BlueprintGraphCookCompilesValidatesCachesAndKeepsParents` |
| 42 | NavRecoveryTests.cpp | 10 | `NavRecoveryBoundsRetriesAndBecomesTerminal`, `NavRecoveryProgressAccumulatesAndClearsAttempts`, `NavRecoverySmallJitterCannotResetWatchdog`, `NavRecoveryPendingQueriesDoNotConsumeRetryBudget`, `NavRecoveryPortalAndZeroSpeedArePaused`, `NavRecoveryCooldownDoesNotCreatePerFrameRetryLoop`, `NavRecoveryResetAndArrivalKeepExplicitState`, `NavRecoveryInvalidInputStopsAndDisabledIsHarmless`, `NavRecoveryDeltaIsClampedAndZeroDoesNotAdvanceTimers`, `NavRecoveryWaitingDoesNotResetExistingAttemptCount` |
| 43 | NavCrowdTests.cpp | 17 | `NavCrowdIsolatedAgentKeepsPreferredAndSpeedCap`, `NavCrowdHeadOnPairPassesWithoutOverlap`, `NavCrowdFourWayCrossingReachesGoals`, `NavCrowdPermutationDoesNotChangeVelocities`, `NavCrowdStationaryAndDifferentFloors`, `NavCrowdOverlappingPairSeparatesDeterministically`, `NavCrowdNeighborAndCandidateOverflowStopVisibly`, `NavCrowdInvalidInputAndCapacityFailClosed`, `NavCrowdSparseBroadphaseSkipsDistantActors`, `NavAtlasSegmentRejectsHolesWallsCornersAndBudgets`, `NavAtlasSegmentClearanceAndWeightedCostAreConservative`, `NavAtlasSmoothingReducesCornersAndPreservesPortalHandshake`, `NavAtlasWorkerSmoothingOptionAndCancellation`, `NavAtlasSegmentChecksFloorClimbAndStartHeight`, `NavAtlasSmoothingKeepsWeightedDetourAndStaleRoutes`, `NavCrowdSettingsClampAndNonfiniteReject`, `NavCrowdMovingUnresponsiveObstacleIsPredicted` |
| 44 | NavQueryQueueTests.cpp | 10 | `NavQueryQueueStartAndPublicationBudgetsAreSeparate`, `NavQueryQueueLatestRequestReplacesQueuedWorkWithinCapacity`, `NavQueryQueueSharesSnapshotAccountingAndReleasesCancelledPayloads`, `NavQueryQueueSnapshotBudgetRejectsWithoutDestroyingPreviousRequest`, `NavQueryQueueResultByteBudgetFailsExplicitlyAndDoesNotLeak`, `NavQueryQueuePointAndExpansionLimitsAreEnforced`, `NavQueryQueueCancelsRunningSearchAndRetainsCapacityUntilAcknowledged`, `NavQueryQueueShutdownJoinsAnActiveCancelledSearch`, `NavQueryQueueRejectsInvalidInputAndPrecancelledAtlasSearch`, `NavQueryQueueMixedReplacementCyclesStayBounded` |
| 45 | NavAtlasTests.cpp | 16 | `NavAtlasSparseGapsUseOnlyLoadedCells`, `NavAtlasAdjacentTilesMatchDensePathCost`, `NavAtlasOneWayLinksAndInactiveEndpoints`, `NavAtlasCheapPortalAwayFromGoalRemainsOptimal`, `NavAtlasBuildIsTransactionalAndCopiesSources`, `NavAtlasRejectsInvalidTilesAndLinks`, `NavAtlasClimbCostsAndCornerRulesCrossTiles`, `NavAtlasSnapHeightBoundsAndExpansionLimit`, `NavAtlasCarvesAndRetainedSnapshots`, `NavAtlasDeterministicParallelQueries`, `NavRouteFollowerRequiresExplicitTraversalAndRejectsStale`, `NavRouteFollowerPartialDistanceAndInvalidInput`, `NavAtlasRandomizedDenseCostOracle`, `NavAtlasSourceOrderingAndBudgetedLargeWorld`, `NavAtlasRejectsCollapsedFloatCellCentres`, `NavAtlasAndFollowerLargeFiniteHeightDoesNotOverflow` |
| 46 | the framework itself (TestFramework.h) | 3 | `TestFrameworkPatterns`, `TestFrameworkOptions`, `TestFrameworkReports` |
| 47 | Main (scene, scripts, physics, prefabs, particles) | 26 | `UUIDsAreUnique`, `UUIDTextAndHashing`, `EntityLifecycle`, `SerializerRoundTrip`, `SceneCopyIsIndependent`, `ScriptLifecycleAndFields`, `PhysicsGravityAndCollision`, `InstantiateAndDeferredDestroy`, `DecomposeTransform`, `ProjectTemplate`, `HierarchyWorldTransforms`, `PrefabsAndClipboard`, `SpriteAnimationFrames`, `Physics3D`, `Raycast2DAndSceneRequests`, `Kinematic3DFollowsTransformAtLowFPS`, `TilemapCollisionAndResize`, `ParticlesSimulate`, `ParticleSimulationUnchanged`, `ParticleGradientStops`, `ParticleCurvesAndSize`, `ParticlePreviousPositionForMotionVectors`, `ParticleVelocityOverLifetime`, `ParticleTextureSheetFrames`, `ParticleConeAndEdgeShapes`, `ParticleModulesSerialization` |
| 48 | M14 Particle II: mesh shape, sub-emitters, collisions, noise, trails | 29 | `ParticleMeshEmitterSampling`, `ParticleSubEmitters`, `ParticleCollisionPlane`, `ParticleCollisionWorld`, `ParticleNoise`, `ParticleTrails`, `ParticleModulesSerializationII`, `ParticleBurstsList`, `ParticleDurationDelayAndSpeed`, `ParticlePrewarm`, `ParticleSortOrder`, `ParticleSimulationSpaces`, `ParticleStopActions`, `ParticleStopActionWaitsForSubEmitters`, `ParticleStartBurstWaitsForDelay`, `ParticlePlayOnStart`, `ParticleMainSerialization`, `ParticleModuleSwitchesAndPlayback`, `ParticleNearFadeAndStretchedBounds`, `ParticleFollowCameraWeather`, `ParticleBuiltinPresets`, `ParticlePresetFiles`, `ParticleSerializationEverything`, `ParticleSampleScenesRoundTrip`, `ParticlePerformance`, `SkeletalPoseEvaluation`, `CharacterController3D`, `AnimatorStateMachine`, `IrradianceSH` |
| 49 | EntityRef fields | 2 | `EntityRefSerialization`, `EntityRefRemapOnCopy` |
| 50 | timers (Invoke) | 1 | `InvokeTimers` |
| 51 | tweens / easing | 2 | `EasingFunctions`, `TweensRunAndChain` |
| 52 | input action map | 13 | `InputActionMapDefaults`, `InputBindingNames`, `InputActionMapSerialization`, `ProjectInputMapRoundTrip`, `InputKeyAndMouseFrames`, `InputBindingHints`, `InputActiveDeviceAndTextHints`, `InputSimulatedKeys`, `InputActionQueries`, `InputAxes`, `SaveDataValuesAndFile`, `SaveDataSubmitRecord`, `SaveDataProjectLocation` |
| 53 | M01: Random | 3 | `RandomDeterminism`, `RandomRanges`, `RandomGeometry` |
| 54 | M01: tags | 2 | `TagsQueries`, `ProjectTagList` |
| 55 | M01: messages / events | 3 | `ScriptMessages`, `EventBusBasics`, `EventBusInScene` |
| 56 | M01: hierarchy queries | 1 | `HierarchyQueries` |
| 57 | M01: name cache | 1 | `FindEntityNameCache` |
| 58 | script lifecycle (OnEnable / OnStart / OnDisable) | 3 | `ScriptLifecycleOrder`, `ScriptLifecycleEdgeCases`, `DestroyKeepsOtherScriptsAlive` |
| 59 | triggers (OnTriggerBegin / OnTriggerEnd) | 3 | `TriggerCallbacks2D`, `TriggerEndWhenDestroyed`, `TriggerCallbacks3D` |
| 60 | script field attributes (enum, color, range, tooltip) | 1 | `ScriptFieldEnumColorRange` |
| 61 | new-script templates | 1 | `ScriptTemplates` |
| 62 | script component removed / replaced at runtime | 2 | `ScriptComponentRemovedAtRuntime`, `DestroyEntityReentrant` |
| 63 | M02: editor UX (hierarchy order, multi-selection) | 7 | `HierarchySiblingOrder`, `SceneOrderStableOnDestroy`, `HierarchyOrderSerialization`, `MultiEntityDuplicateDestroy`, `EntitySelectionModel`, `GroupTransformEditing`, `TransformClipboardText` |
| 64 | M02: viewport (snap, grid, camera) | 8 | `EditorSnapSettings`, `EditorViewSettingsJson`, `EditorCameraBookmarkTransition`, `EditorCameraFrameBounds`, `NameLookupFollowsSceneOrder`, `DestroyKeepsSceneOrder`, `SceneBoundsForFraming`, `GizmoDuplicateWhileDragging` |
| 65 | M02: inspector / hierarchy (31-35) | 5 | `ComponentKeysMatchSceneFiles`, `InspectorComponentOrder`, `ComponentClipboardCopyPaste`, `EditorHiddenAndLockedFlags`, `InspectorFoldStateJson` |
| 66 | content browser / assets | 7 | `AssetTypesAndFilter`, `AssetListingAndSorting`, `AssetJsonReferenceRewrite`, `AssetMoveUpdatesReferences`, `AssetMoveKeepsNamesAndTags`, `AssetMoveUpdatesParticlePresets`, `AssetImportFromOutside` |
| 67 | asset registry, .zmeta, file watcher | 20 | `AssetTypeDetection`, `AssetHandleText`, `AssetMetaFileRoundTrip`, `AssetRegistryScanAndLookup`, `AssetRegistryFollowsFileChanges`, `AssetHotReloadAppliesChanges`, `ProjectAssetRegistry`, `AssetRegistrySnapshots`, `ProjectAssetRegistryCache`, `FileChangeQueueDebounce`, `FileWatcherSeesChanges`, `TextureImportSettingsInMeta`, `ModelImportSettingsInMeta`, `ModelImportTransformSkinning`, `ImportSettingsOfProjectAssets`, `AssetReferencesFollowUUIDs`, `AssetMovesOutsideEditorAreDetected`, `AssetSearchByPath`, `ContentBrowserSettingsJson`, `SelectionSummaryForStatusBar` |
| 68 | active / inactive entities (M03) | 11 | `ActiveFlagAndHierarchy`, `InactiveEntitiesAreNotDrawn`, `InactiveEntitiesLeavePhysics2D`, `InactiveEntitiesEndContacts`, `InactiveEntitiesLeavePhysics3D`, `InactiveEntityScripts`, `ScriptsSwitchingEntitiesOff`, `ScriptActiveApi`, `ActiveOnEnableOnDisable`, `ActiveStateSerialization`, `SelectionSummaryInactive` |
| 69 | M03: what else an inactive entity stops | 37 | `InactiveParticlesStop`, `InactiveAudioSourcesStop`, `AudioMixerGroupTeardown`, `AudioMixerGroupMath`, `AudioMixerGroupsDeviceless`, `AudioMusicCrossfade`, `AudioListenerSelection`, `ProjectAudioSettings`, `AudioRandomVariation`, `AudioVoiceLimit`, `AudioSourceScriptControl`, `AudioDoppler`, `AudioFilterMath`, `AudioFiltersDeviceless`, `AudioFades`, `AudioClipImportSettings`, `AudioPlayerSettingsSaveLoad`, `AudioProfiler`, `AudioWaveformViewAndLoopRegion`, `AudioDirectionalCone`, `AudioAmbientZones`, `AudioOnSoundFinished`, `InactiveAnimatorsPause`, `InactiveUIButtons`, `InactiveCamerasDoNotCount`, `InactiveLightsDoNotCount`, `SpotLightComponentRoundTrip`, `SpotLightCone`, `FxaaSceneSetting`, `LocalLightSelection`, `InactiveTilemapCollision`, `InactiveCharacterControllers`, `CharacterContactsSwitchedOffAndOnInOneFrame`, `ContactsOfBodiesReplacedDuringDispatch`, `PrefabInstancesKeepActiveState`, `InstantiateFromTransformedInactiveGroup`, `ActivityHierarchyPhysicsScripts` |
| 70 | asset inspector / references | 7 | `AssetInfoImages`, `AssetInfoAudio`, `AssetInfoModels`, `AssetReferenceIndexScans`, `AssetImportLogReportsOnce`, `AssetDeletionWarnings`, `AssetThumbnailsAndDiskCache` |
| 71 | materials (.zmat) | 10 | `MaterialFormatRoundtrip`, `MaterialAssetLibraryAndReload`, `MeshRendererMaterialAssets`, `TransparentSortBackToFront`, `MaterialSurfaceStates`, `PrimitiveWindingFacesOutward`, `GLTFMaterialModes`, `InlineMaterialModesRoundtrip`, `MaterialInstancesCopyOnWrite`, `GLTFMaterialExport` |
| 72 | M05: tasks 096-100 | 22 | `TransparentSortPriority`, `MaterialEmission`, `MaterialSerializationFields`, `MaterialSerializationRobust`, `MaterialSceneSerialization`, `MaterialPresetLibrary`, `MaterialThumbnailStamp`, `RenderScaleResolution`, `RenderScaleSceneSetting`, `AutoExposureMath`, `AutoExposureSceneSetting`, `FrustumCullingVolume`, `CullingBounds`, `EditorDebugViews`, `Culling2DBounds`, `MeshInstancingBatches`, `ShadowQualitySettings`, `ShadowSettingsSceneSetting`, `RenderStatsSummary`, `MultipleDirectionalLights`, `SkySettingsSceneSetting`, `LensEffectsSceneSetting` |
| 73 | debug drawing (M07) | 19 | `DebugDrawShapes`, `DebugDrawDurations`, `DebugDrawFollowsGameTime`, `DebugDrawRaycasts`, `DebugDrawContacts`, `DebugDrawShippingIsEmpty`, `DebugDrawSettingsSaved`, `DebugDrawVelocities`, `DebugDrawNavigationPath`, `FrustumCornersCamera`, `EditorGizmoSettingsSaved`, `TransformGizmoSettingsSaved`, `SelectionOutlineSettingsSaved`, `EditorBoundsAndSkeletonGizmosSaved`, `SelectionOutlineLookup`, `SelectionOutlineCoverage`, `SkeletonJointTransforms`, `EntityLocalBounds`, `ImageCompare` |
| 74 | M07: profiler tree, overlay, normals, queue | 7 | `ProfilerHierarchy`, `ProfilerScopedTimersAndAverages`, `FrameTimeHistoryStats`, `StatsOverlaySettingsSaved`, `VertexNormalLines`, `DebugDrawPausedFramesDoNotPileUp`, `DebugDrawQueueLimitsAndShortDurations` |
| 75 | M08: 2D (sprite sheets, 9-slice, sorting layers, parallax) | 13 | `SpriteSheetSliceGrid`, `SpriteFrameUVAndRegions`, `SpriteSheetStorageAndSequences`, `SpriteSheetFromAssetRegistry`, `SpriteGeometryNineSlice`, `SpriteGeometryTiled`, `SpriteRendererRectAndBounds`, `SortingLayerListEdits`, `SortKey2DOrder`, `SortingLayersInProjectFile`, `Scene2DFieldsSerialized`, `ParallaxOffsetAndRepeat`, `ParallaxCopiedWithScene` |
| 76 | M08: 2D camera follow and shake | 6 | `Camera2DFollowMath`, `Camera2DFollowStep`, `Camera2DFollowInScene`, `CameraShakeTrauma`, `CameraShakeInScene`, `EnglishContentDefaults` |
| 77 | M08: tilemap layers, auto-tiles, tools | 16 | `TilemapLayersEdit`, `TilemapLayersSerializedAndSolid`, `AutoTileMasks`, `AutoTilePaintEdges4`, `AutoTilePaintBlob8AndFallback`, `AutoTileSetStorage`, `TilemapFloodFillRectAndLine`, `TilemapSampleAutoTilesConsistent`, `TilesetPropertiesStorage`, `TilemapCollisionBoxes`, `OneWayPlatformDecision`, `OneWayBoxColliderInScene`, `TilemapTilePropertiesInScene`, `TileBrushStamp`, `SpriteFlashAndOutline`, `SpriteOutlineDrawModes` |
| 78 | M08: tint animation, 2D lights, pixel perfect, Y-sort | 8 | `TintGradientAndPhases`, `TintAnimationInScene`, `TintAnimationOnSpawnedEntities`, `Light2DMathAndGathering`, `PixelPerfectCamera`, `PixelPerfectCameraOddSizes`, `YSortedSortingLayers`, `TopDown2DSampleScene` |
| 79 | 2D joints (M09) | 9 | `DistanceJoint2DRodRopeAndWorldAnchor`, `DistanceJoint2DSpring`, `RevoluteJoint2DLimitAndMotor`, `PrismaticJoint2DAxisLimitAndMotor`, `WeldJoint2DRigidAndSoft`, `WheelJoint2DCarDrives`, `Joint2DBreakForceAndScriptCallback`, `Joint2DFollowsBodiesInAndOut`, `Joint2DSerializeAndRemap` |
| 80 | 2D colliders, materials, layers, platforms (M09) | 8 | `Polygon2DDecomposition`, `Polygon2DTraceAlphaOutline`, `PolygonCollider2DInScene`, `EdgeCollider2DInScene`, `PhysicsMaterialCombineAndJson`, `PhysicsMaterialAssetOnColliders`, `CollisionLayers2DMatrixAndFiltering`, `PlatformEffector2DInScene` |
| 81 | M09: effectors, queries, filtering (171-175) | 6 | `Polygon2DClipping`, `AreaEffector2DPushesBodies`, `BuoyancyEffector2DFloats`, `Overlap2DQueries`, `Raycast2DAllOrdering`, `CollisionFiltering2D` |
| 82 | 2D physics settings, sleeping, joint prefabs, ragdoll (M09) | 6 | `Physics2DStepSettingsAndSubSteps`, `Physics2DSleeping`, `Physics2DScriptForcesAcrossSteps`, `Physics2DOwnSleepTimingWakeAndSwitch`, `Joint2DPrefabFileAndSpawn`, `Ragdoll2DSampleScene` |
| 83 | 3D joints and convex hulls (M10) | 14 | `FixedJoint3DHoldsAndWelds`, `HingeJoint3DPendulumLimitsMotorSpring`, `HingeJoint3DSlowSpringDoesNotSleepShort`, `Joint3DStartAsleepBodiesStayAsleep`, `DistanceJoint3DRodRopeAndSpring`, `SliderJoint3DAxisLimitsAndMotor`, `Joint3DBreakForceAndScriptCallback`, `Joint3DFollowsBodiesInAndOut`, `Joint3DCollideConnected`, `ConeJoint3DSwingTwistAndFriction`, `Joint3DSerializeAndRemap`, `ConvexHullBuildAndCache`, `Joints3DSampleScene`, `Ragdoll3DSampleScene` |
| 84 | M10: mesh colliders, layers, 3D queries | 6 | `MeshCollider3DStaticAndCached`, `CollisionLayers3DMatrixAndFiltering`, `Overlap3DQueries`, `ShapeCast3DQueries`, `Raycast3DAllOrdering`, `Queries3DSampleScene` |
| 85 | 3D physics: CCD, sleeping, materials, triggers, pushing (M10) | 7 | `ContinuousCollision3DStopsFastBodies`, `Physics3DSleepingAndWakeUp`, `PhysicsMaterial3DOnColliders`, `Triggers3DMixedCollidersAndCharacters`, `CharacterController3DPushesBodies`, `Triggers3DContactsOfSleepingBodies`, `Physics3DSampleScene` |
| 86 | 3D physics II: debug contacts, joint debug, joint prefabs, script queries (M10) | 6 | `Physics3DDebugContactData`, `DebugDrawJoints`, `Joint3DPrefabFileAndSpawn`, `ScriptQueries3D`, `PhysicsDebug3DSampleScene`, `AudioSampleScene` |
| 87 | M12: UI widgets (image, slider, toggle, progress bar, input field) | 11 | `UIImageFillGeometry`, `UISliderValueMapping`, `UISliderDragging`, `UIToggleClicksAndGroups`, `UIImageBlocksTheMouse`, `UIProgressBarFollowsValue`, `TextEditUTF8`, `UIInputFieldEditing`, `UIWidgetSerialization`, `TextInputEventStream`, `UIWidgetsSampleScene` |
| 88 | M12: UI layout, canvas, layout groups, events, navigation (226-230, 236) | 11 | `UIRectLayoutMath`, `UICanvasScaleMath`, `UIHierarchyLayout`, `UICanvasScalesTheUI`, `UILayoutGroupMath`, `UILayoutGroupsInTheScene`, `UIPointerEventsReachScripts`, `UIKeyboardAndGamepadNavigation`, `UINavigationIntoInputFields`, `UILayoutSerialization`, `UILayoutSampleScene` |
| 89 | M12: text layout, font atlases | 5 | `TextLayoutAlignment`, `TextLayoutWordWrap`, `TextLayoutOverflowModes`, `TextComponentAlignmentSerialization`, `FontAtlasSizeLadder` |
| 90 | M12: UI animations | 5 | `UIAnimationMath`, `UILookScalesAndFadesWithChildren`, `UITweensRunOnUITime`, `UIAnimationShowHideAndFeedback`, `UIAnimationSerialization` |
| 91 | M12: editor UI picking (rect) and its coordinates | 1 | `UIRectPickingForTheEditor` |
| 92 | M12: masks and scroll views | 7 | `UIScrollMath`, `UIMaskClipsDrawingAndPicking`, `UIScrollViewLayoutAndWheel`, `UIScrollViewDragging`, `UIScrollViewScrollbarAndNavigation`, `UIScrollViewWithAViewport`, `UIScrollViewCopiesAndClones` |
| 93 | M12: game time (pause menus), display options | 6 | `GameTimeScaleAndPause`, `DisplaySettingsAreSaved`, `PauseMenuSampleScene`, `UIEventOrderInScrollViews`, `UIScrollViewDragOfItsBackgroundIsNoClick`, `UIScrollViewHorizontalInACanvas` |
| 94 | property animation (M13) | 9 | `PropertyClipInterpolation`, `PropertyClipFileRoundtrip`, `AnimationEventsFireOnce`, `AnimationPlayerPlaysClips`, `RootMotionExtraction`, `BlendTree1DWeights`, `AnimatorBlendTreeSyncsClips`, `AnimatorLayersMasks`, `SpriteClipAssetsPlayWithEvents` |
| 95 | M13: clip trimming / sub-clips (254) | 2 | `AnimationClipTrimming`, `ModelClipSettingsSplitClips` |
| 96 | M13: glTF morph targets (255) | 2 | `MorphTargetsApplyWeights`, `MorphWeightsFromClipsAndScripts` |
| 97 | M13: skeletal scrub preview (251) | 1 | `AnimatorEditorPreviewScrub` |
| 98 | M13: bone attachments (252) | 1 | `BoneAttachmentFollowsJoint` |
| 99 | M13: footsteps from animation events (253) | 1 | `FootstepsFromAnimationEvents` |
| 100 | M13: multiple skins, pose cache, culling | 4 | `MultipleSkinsInOneGLTF`, `AnimationPoseCache`, `SkinJointInfluencesFitPalette`, `AnimatorSkipsUnchangedAndCulledPoses` |
| 101 | M13: animation tests (258) - every property a clip animates, events through the scene | 3 | `PropertyClipAnimatesEveryProperty`, `AnimationEventsExactlyOnceInScene`, `AnimationPlayerPlayFromTurnsRound` |
| 102 | M15: scene management | 6 | `SceneManagerAdditiveScenes`, `SceneManagerDontDestroyOnLoad`, `SceneManagerAsyncLoad`, `SceneManagerStartFromBackgroundLoad`, `SceneManagerFadeTransition`, `BuildSceneList` |
| 103 | M15: scene events, build index, queries, load errors, stable files | 15 | `SceneEventsOrder`, `LoadSceneByBuildIndex`, `SceneQueryIndices`, `SceneLoadErrors`, `SceneSaveDeterministic`, `SceneVersionMigration`, `SceneMetadataAndThumbnail`, `ServicesRegistry`, `GlobalGameState`, `SceneLoadTimingBreakdown`, `SceneBinaryCache`, `LargeSceneSerialization`, `SubScenes`, `SubSceneFileMoveUpdatesReference`, `ReadTextFileFolder` |
| 104 | M15: scene management end to end | 1 | `SceneManagementFlow` |
| 105 | M17: project settings (quality, input, layers) | 21 | `QualityLevelLimits`, `QualitySettingsJson`, `QualityRuntimeLevel`, `ProjectQualityAndSections`, `InputVectorsComposite`, `InputBindingConflicts`, `CollisionLayerPresets`, `SceneFileTagReferences`, `ProjectSettingsIndexSearch`, `SemanticVersionParseCompare`, `PlayerSettingsSerialization`, `PlayerCommandLineParser`, `PlayerLaunchSettingsPrecedence`, `PlayerSettingsFullscreenToggleAndSplash`, `FramePacingPlanAndPacer`, `SplashTimelineAndLogo`, `InputAnyKeyAndMonitorPlacement`, `PlayerCompanySaveDataAndVersion`, `GameIconImagesAndDesktopEntry`, `ProjectFileMigrationAndUnknownKeys`, `BuildSceneChecksAndStartScene` |
| 106 | M17: graphics context, time, default gravity | 7 | `GraphicsContextSettings`, `TimeSettingsAndClock`, `TimeCaptureFrameRate`, `TimeApiTimeScaleAndUnscaledTimers`, `ProjectDescriptionThumbnailAndSummary`, `ProjectDefaultGravityAndStep`, `ProjectSettingsFullRoundTrip` |
| 107 | M17: audio defaults, localization, editor language | 7 | `AudioSpatialDefaults`, `LocalizationStringFiles`, `LocalizationLookupFormatPlural`, `LocalizationTableEditingAndFiles`, `LocalizedTextComponentAndScripts`, `ProjectLocalizationSettings`, `EditorLanguageStrings` |
| 108 | M18: the player's log file and crash reports | 2 | `PlayerLogFileRotation`, `CrashHandlerReports` |
| 109 | M18: the cursor API for scripts | 1 | `CursorApiForScripts` |
| 110 | M18: window size changes, a fixed aspect ratio (letterbox) | 1 | `PlayerViewportFixedAspect` |
| 111 | M18: the export leaves out unused assets | 12 | `ExportExcludesUnusedAssets`, `ExportReleaseModuleAndStrip`, `ModuleBuildFolderReconfiguresForAnotherEngine`, `ExportDesktopEntryRelocatableAndIcons`, `ExportReportSizesAndFiles`, `PauseInBackgroundAudioOutput`, `DisplayGammaAndBrightness`, `PlayerBenchmarkStatsAndLimits`, `BuildInfoAndVersionText`, `ExportFolderSelfCheck`, `DisplayResolutionSettings`, `GameMenuSampleScene` |
| 112 | M19: noise | 2 | `NoiseRangeContinuityDeterminism`, `NoiseFractalsAndTiling` |
| 113 | M19: AnimationCurve | 2 | `AnimationCurveEvaluateAndWrap`, `AnimationCurveScriptField` |
| 114 | M19: splines | 5 | `SplineEvaluation`, `SplineArcLengthAndClosest`, `SplineComponentsSerializeAndFollow`, `SplineFollowerRuntimeStateClearedOnCopy`, `SplineFollowerMovesKinematicBodies` |
| 115 | M19: colours | 2 | `ColorConversions`, `SplineSampleScenes` |
| 116 | M19: math utilities (366) | 4 | `MathUtilsRanges`, `MathUtilsWrapping`, `MathUtilsMoveTowards`, `MathUtilsSmoothDamp` |
| 117 | M19: quaternion helpers (367) | 3 | `QuaternionEulerConvention`, `QuaternionLookAndFromTo`, `QuaternionSlerpRotateTowards` |
| 118 | M19: job system (368) | 4 | `JobSystemInlineWithoutWorkers`, `JobSystemParallelForCorrectness`, `JobSystemDependencies`, `JobSystemSpeedupAndStats` |
| 119 | M19: parallel particles and animators (369) | 2 | `JobSystemParticlesMatchSerial`, `JobSystemAnimatorsMatchSerial` |
| 120 | M19: memory statistics (370) | 3 | `MemoryStatsCategories`, `MemoryStatsProcess`, `MemoryStatsScenesAndPoseCaches` |
| 121 | M19: StringUtils | 2 | `StringUtilsBasics`, `StringUtilsUtf8` |
| 122 | M19: Stopwatch, ScopedLogTimer, Timer | 1 | `StopwatchAndTimers` |
| 123 | M19: log levels per logger, the log file's level, --log-level | 1 | `LogLevelsPerLogger` |
| 124 | M19: asserts with messages | 9 | `AssertsWithMessages`, `FileSystemLexicalPaths`, `FileSystemDiskPathsAndFolders`, `GeometryBoundingVolumes`, `GeometryRayAABBAndSphere`, `GeometryRayPlaneAndTriangle`, `GeometryOverlapsAndClosestPoints`, `MathPropertiesRandomized`, `GeometrySampleScene` |
| 125 | navigation (M20) | 16 | `NavGridBasics`, `NavAStarOptimalAgainstDijkstra`, `NavAStarCornersAndNeighbours`, `NavPartialPaths`, `NavLineOfSightAndErosion`, `NavStringPullingAndSpline`, `NavGridBuilderShapes`, `NavGridFromTilemap`, `NavGrid2DBakeInScene`, `NavGrid3DBakeOnColliders`, `NavAgent2DWalksToDestination`, `NavAgentFollowsTargetAndRepaths`, `NavAgent3DWithCharacterController`, `NavComponentsSerializationAndCopies`, `NavScriptApi`, `NavSampleScene3D` |
| 126 | M20: dynamic obstacles (386) | 3 | `NavGridCarving`, `NavObstacleCarvesAndAgentsRepath`, `NavObstacle3DOnFloor` |
| 127 | M20: steering (387) | 1 | `SteeringBehaviours` |
| 128 | M20: obstacle avoidance (388) | 2 | `SteeringFeelers`, `NavAgentAvoidsMovingBodies` |
| 129 | M20: AI state machine (389) | 1 | `AIStateMachineTransitions` |
| 130 | M20: sight (390) | 4 | `SightConeMath`, `SightSensor2DWithWalls`, `SightSensor3DWithWalls`, `SightScriptCallbacksAndAIComponentsSerialization` |
| 131 | M20: patrol routes, navigation debug drawing | 21 | `NavRandomGridsSmoothingAndCornerRules`, `PatrolPathModesAndWaits`, `PatrolPathWithNavAgent`, `PatrolPathChildrenAndSplineSources`, `PatrolScriptApiEventsAndSerialization`, `NavigationDebugDrawing`, `PatrolSampleScenes`, `BehaviorTreeComposites`, `BehaviorTreeDecoratorsParallelAndBlackboard`, `FormationSlotsAndAssignment`, `FormationMembersFollowTheLeader`, `FormationWithNavAgentsOnGrid`, `FormationSerializationAndCopies`, `FormationSampleScene`, `NavBakeFileFormat`, `NavBakeSavedWithScene`, `NavigationComponentsRoundTrip`, `NavAgentTargetPauseAndResume`, `NavGridStartBakesLateAndSpawned`, `NavSerializationAndFingerprintEdgeCases`, `FormationMembersKeepUpWhileWalking` |
| 132 | M21: prefab links, overrides, apply / revert, nesting | 9 | `PrefabLinkSerialization`, `PrefabInstantiateLinked`, `PrefabLegacyLinkMenuScene`, `PrefabOverrideDetection`, `PrefabApplyPropagate`, `PrefabRevertLevels`, `PrefabSyncStructural`, `PrefabNested`, `PrefabUndoFileEdits` |
| 133 | M21 batch B: prefab mode, references, versions, recovery | 6 | `EntityRefVisitorCoverage`, `PrefabEntityRefRemap`, `EntitySetVersionMigration`, `EntitySetPartialLoad`, `SceneSalvage`, `PrefabStageRoundTrip` |
| 134 | serialization fuzz (411) | 10 | `SerializationFuzz`, `PrefabCacheReads`, `LargeSceneLinkedInstances`, `PrefabVariants`, `PrefabPlacementAndThumbs`, `PrefabHotReloadSync`, `ClipboardPrefabFormat`, `PrefabExportValidation`, `PrefabFieldLabelsExist`, `PrefabDamagedFileNotWritten` |
| 135 | physics determinism (Box2D, Jolt) | 2 | `PhysicsDeterminism2D`, `PhysicsDeterminism3D` |
| 136 | editor Play copy (the exported game's order) | 1 | `PlayCopyRunsScriptsInFileOrder` |
| 137 | script hot reload (in-process) | 3 | `ScriptReloadKeepsFieldValues`, `StaleModuleCopiesRemoved`, `DeferredDestroyOnceEachAndLinear` |
| 138 | M25: optimization (tasks 481-487) | 16 | `BatchOrderGroupsDrawsThatDoNotOverlap`, `BatchOrderKeepsOverlappingDrawsInOrder`, `BatchOrderRandomScenesKeepEveryOverlap`, `WorldTransformCacheFollowsChanges`, `SteadyFramesMakeNoHeapAllocations`, `FontKerningIsOptInAndNarrowsPairs`, `FontAtlasCacheGivesTheSameAtlas`, `AsyncLoaderWorkOnWorkersFinishOnMainThread`, `AsyncLoaderImmediateFinishesLoadsAndRestoresMode`, `PrimitiveLODForSmallCurvedMeshes`, `AsyncLoaderStartupModeFollowsCaptures`, `ModelLoadedOnWorkerKeepsGpuWorkForMainThread`, `ShaderCacheStoresProgramBinaries`, `ShadowCastersCulledByWhatTheCameraSees`, `LargeParticleSystemSteppedInPiecesMatchesSerial`, `AnimatorVisibilityMarkedInParallelMatchesSerial` |
| 139 | M25: start-up time, editor font icons, translations (tasks 495, 496, 499) | 4 | `StartupTimerParsesProcessStartTime`, `IconGlyphRangesCoverIconsHeader`, `EditorTranslationKeysComplete`, `EditorNoRawUzbekLiterals` |
| 140 | WorldPartitionTests.cpp | 10 | `WorldPartitionAssignsEntitiesToCellsByPositionAndSavesLocalFiles`, `WorldPartitionLoadUnloadMigrateAndRoundTripInEditMode`, `WorldStreamingPriorityFollowsDistanceAndViewDirection`, `WorldStreamingCancelsCellsWhenTheSourceTurnsBack`, `WorldStreamingMeasuredBudgetEvictsLowestPriorityCells`, `WorldStreamingPersistsMovedAndDestroyedEntitiesAcrossUnload`, `WorldStreamingCollidersComeAndGoWithTheirCells`, `WorldStreamingMultipleSourcesAndAlwaysLoadedLayer`, `WorldDefinitionVersion2PolicyRoundTripAndVersion1LoadsUnchanged`, `WorldGraphNodesNeedFormat9` |
| 141 | WorldHLODTests.cpp | 13 | `WorldHLODBakeIsDeterministicSimplifiedAndWithinBudget`, `WorldHLODTerrainBordersMatchTheNeighbours`, `WorldHLODClusterKeepsColoursAndDropsDegenerateTriangles`, `WorldHLODProxyFilesAreVersionedAndContentHashed`, `WorldHLODCookBakesMissingAndStaleProxiesOnly`, `WorldHLODRuntimeSwapsProxiesWithoutGapsWithinItsBudget`, `WorldHLODRuntimeCountsAGapWhenAProxyIsMissing`, `SceneShiftOriginMovesTransformsBodiesParticlesAudioAndNavigation`, `FloatingOriginPrecisionAt50KilometresWithAndWithoutRebasing`, `WorldStreamingRebasesAWorld50KilometresOut`, `WorldDefinitionVersion3HLODAndOriginKeys`, `WorldOriginGraphNodesNeedFormat10`, `WorldOriginGraphKeepsAFlyingCameraInWorldCoordinates` |
| 142 | WorldCheckpointTests.cpp | 10 | `WorldCheckpointAtomicRoundtripReplacementAndEmptyCell`, `WorldCheckpointRejectsBrokenFilesWithoutChangingState`, `WorldCheckpointRejectsDuplicateKeysCyclesAndUnknownParents`, `WorldCheckpointRejectsSymlinkAndFIFOWritesPreservePreviousFile`, `WorldGridAuthoringCreatesPortable2DAnd3DBundles`, `WorldGridAuthoringBoundsFailureAndSymlinkProtection`, `WorldGridAuthoringClonesTemplateHierarchyAndRemapsReferences`, `WorldGridAuthoringTemplateFailureLeavesNoBundle`, `WorldCheckpointWriterIsBoundedAndOwnsImmutableSnapshot`, `WorldCheckpointWriterJoinsAndReportsIOFailure` |
| 143 | ResidencyTerrainNavTests.cpp | 12 | `ResidencyLRUPreservesLiveOwnersAndLoading`, `ResidencyLRUTouchAndBudgetSemantics`, `ResidencyPressureHysteresisAndDisabledSignals`, `NavMosaicCrossTilePathAndUnloadHole`, `NavMosaicHeightCostCarveAndClimb`, `NavMosaicRejectsOverlapsAlignmentAndHugeBoundsTransactionally`, `NavMosaicNegativeOriginAndInputOrder`, `WorldTerrainContinuousGeneratorAndRangeRollback`, `WorldTerrainStitchUnequalResolutionAllDirections`, `WorldTerrainStitchFailureIsAtomic`, `WorldTerrainBorderLODAndSerialization`, `ResidencyBytePlannerDoesNotLoseOverflowDebt` |
| 144 | WorldStreamingTests.cpp | 59 | `WorldStreamingDefinitionPolicyRoundtripAndTransactionalValidation`, `WorldStreamingCameraHysteresisOffsetUnloadAndReturn`, `WorldStreamingDependenciesLayersAndDeclaredAdmissionBudget`, `WorldStreamingBulkImportStartsScriptsAfterAllEntitiesExist`, `WorldStreamingSharedPhysics2DAnd3DThenBodyUnload`, `WorldStreamingEntityQuotaCollisionFailureRetryAndSingleLoad`, `WorldStreamingXYSelectionAndRapidCancellation`, `WorldStreamingExportReachabilityAndProjectSettingRoundtrip`, `WorldStreamingTinyBudgetStillProgressesAtManifestCapacity`, `WorldStreamingObservedMemoryGateDoesNotDropLiveCells`, `WorldStreamingNavigationAcrossLoadedCellsAndRetirement`, `WorldStreamingResidencyPolicyRoundTripAndBounds`, `WorldStreamingPressureRetiresCellsBeforeNewAdmission`, `WorldStreamingTerrainSeamSharesPhysicalFloor`, `WorldStreamingReloadChangedEntityCountResetsResolutionCursor`, `WorldStreamingManualAndAutomaticTrimShareFrameAllowance`, `WorldCheckpointRuntimeCapturesEditsDeletesAndAdoptedSubtrees`, `WorldCheckpointFailedCaptureKeepsLiveCellAndPreviousFile`, `WorldCheckpointRestorePreflightAndOwnershipAreTransactional`, `WorldCheckpointSessionRestartRestoresColdCells`, `WorldCheckpointCommandQueueIsBoundedFIFOAndFrameLimited`, `WorldCheckpointCaptureRequiresExplicitChildOwnership`, `WorldCheckpointComponentPreflightRejectsBadSnapshotBeforeRetirement`, `WorldStreamingCellPreviewDoesNotStartTheWholeConfiguredWorld`, `WorldStreamingSparseAtlasLinksRoundTripAndUnload`, `WorldStreamingNavigationLinkDefinitionRejectsMalformedTransactionally`, `WorldNavAgentWalksPortalsAndRequiresExactCompletionToken`, `WorldNavAgentStaleAndCancelledRequestsCannotCompleteLater`, `WorldNavAgentUnloadStopsAndReturnReplans`, `WorldNavAgentControllerCannotWalkThroughPhysicalWallOrOccupiedExit`, `WorldNavAgentSerializationCopyAndRuntimeReset`, `WorldNavAgentPeriodicRepathDoesNotTurnBackWithinStartCell`, `WorldNavAgentVisualGraphDrivesDestinationAndPortalCompletion`, `WorldNavAgentGraphOverflowDoesNotChangeNavigationMode`, `WorldAsyncNavigationPolicyRoundTripAndLimits`, `WorldAsyncNavigationPendingStopsUntilOwnerPublishesAndStillTraverses`, `WorldAsyncNavigationRejectsChangedGoalAndCrossedStartCell`, `WorldAsyncNavigationCancelDestroyAndTopologyRetirePendingJobs`, `WorldAsyncNavigationBackpressureEventuallyServesEveryAgent`, `WorldAsyncNavigationControllerWallAndExitOccupancyRemainAuthoritative`, `WorldAsyncNavigationDoesNotDeliverToRecreatedUUID`, `WorldAsyncNavigationGraphPendingReflectsOwnerQueue`, `WorldAsyncNavigationEmptyAtlasFailsAndReturnResumes`, `WorldCrowdSettingsSerializeAndRuntimeReset`, `WorldSmoothingUsesExistingAgentSetting`, `WorldCrowdHeadOnAgentsReachGoalsIn2DAnd3D`, `WorldMovementGuardCannotWalkThroughMissingTiles`, `WorldAsyncSmoothingChangeRejectsOldOptions`, `WorldCarvingPublishesBeforeAgentMotionIn2DAnd3D`, `WorldMosaicBindingCarvesSourceTilesWithoutRebuildFeedback`, `WorldObstacleDisableDestroyAndRetainedSnapshotsAreCoherent`, `WorldObstacleInvalidatesQueuedQueryBeforeDelivery`, `WorldRecoveryPhysicalControllerStallHasBoundedRetries`, `WorldRecoveryPartialEndExhaustsAndNewTopologyResumesIntent`, `WorldRecoverySettingsSerializeCopyAndClampWithoutRuntimeState`, `WorldObstacleAtPortalExitRevokesCompletionBeforeNextTick`, `WorldRecoveryGraphReportsExhaustionAndRetriesExplicitly`, `AIGameplayWorldQueryWaitAndPortalHandshakeArePreservedAndCancelled`, `GameSaveWorldStreamingRestoreCancelsQueriesAndInvalidatesPortalTickets` |
| 145 | WorldAssetStreamingTests.cpp | 16 | `AsyncLoaderUploadBudgetBoundsBytesAndCallsPerUpdateInOrder`, `AsyncLoaderUploadsCountTheMainThreadsCpuTimeAndWaitsApartFromWallTime`, `AsyncLoaderUploadBudgetCutsSteppedUploadsAndIsolatesOversizeUnits`, `AsyncLoaderUploadBudgetIsIgnoredByExplicitWaitsAndCancelledPieces`, `WorldAssetStagerDecodesOffTheOwnerThreadWithinByteBudgets`, `WorldAssetStagerFileBudgetsMissingAndCorruptFiles`, `WorldAssetStagerRapidSubmitAndCancelKeepsReservationsBounded`, `WorldAssetStagerModelsMaterialsAndUploadUnitLimit`, `WorldStreamingAssetBudgetPolicyRoundTripDefaultsAndBounds`, `WorldStreamingAssetBudgetActivatesAssetFreeCellsAndRestoresUploadBudget`, `WorldStreamingResidencyLimitEvictsFarthestCellsAndReturnsAfterCooldown`, `WorldStreamingResidencyLimitWithoutEvictionOnlyPausesAdmission`, `WorldStreamingResidencyLimitKeepsDependenciesOfRemainingCells`, `WorldTourEvaluatesByFrameNumberWithJumpsAndRoundTrips`, `WorldTourReportPercentilesAndRunnerRecordsEveryTourFrameOnce`, `WorldGalleryDemoSavesReloadsAndExportsItsAssetClosure` |
| 146 | WorldCellLoaderTests.cpp | 11 | `WorldCellLoaderDependencyClosureBackpressureAndRealSceneBuild`, `WorldCellLoaderCancellationDropsOldGenerationAndRetriesExplicitly`, `WorldCellLoaderInvalidRequestsPreserveWantedAndDependencyFailurePropagates`, `WorldCellLoaderRejectsUntrustedSceneStructuresAndLimits`, `WorldCellLoaderRejectsSymlinksAndSpecialFiles`, `WorldCellLoaderPinsAssetRootAgainstPathReplacement`, `WorldCellLoaderRapidCameraChangesKeepReservationsBounded`, `WorldCellLoaderValidatesConfigurationAndOwnerThread`, `WorldCellLoaderStagesReal2DAnd3DScenesWithoutActivation`, `WorldCellOverrideIsImmutableUntilNextGeneration`, `WorldCellOverrideBoundsMalformedAndMissingAuthoredSource` |
| 147 | WorldManifestTests.cpp | 5 | `WorldManifestCanonicalRoundtripBoundsAndOrder`, `WorldManifestRejectsInvalidDependenciesAndLayers`, `WorldManifestUntrustedInputIsBoundedAndTransactional`, `WorldManifestAtomicFilesSafeResolutionAndWorkerParse`, `WorldManifestCapacityAndDeepDependencyChain` |
| 148 | PackedFoliageTests.cpp | 9 | `PackedFoliageDistanceFrustumAndHysteresis`, `PackedFoliageValidationAndDeterministicPlacement`, `PackedFoliageSaveLoadCopyAndBounds`, `PackedFoliageProjectsWithoutBreakingRootTransform`, `PackedFoliageHLODBakeIsDeterministic`, `PackedFoliageHLODInvalidatesOnlyEditedCells`, `PackedFoliageHLODCellLimitAndFadeLevels`, `PackedFoliageHLODSettingsSanitizeAndSerialize`, `PackedFoliageCPUBoxTestMatchesFrustum` |
| 149 | ModuleABITests.cpp | 8 | `ModuleABIValidRecordAndFingerprintMismatch`, `ModuleABIRejectsLayoutAndFlagMismatch`, `ModuleABIRejectsMissingOrMalformedRecord`, `ModuleABIRejectsELFOverflowTruncationAndWrongArchitecture`, `ModuleABIRejectsMalformedSectionRanges`, `ModuleABIMutatedRecordsAreBounded`, `ModuleABIRefusesStaleObjectFiles`, `ModuleABIRejectsMissingOrBrokenStamps` |
| 150 | Plugins: manifests, registry, component data, discovery and refusals, registry stage | 9 | `PluginVersionParsesAndOrders`, `PluginManifestReadsEveryField`, `PluginManifestRefusesBadFieldsWithTheReason`, `PluginComponentDataGetSetAndFallbacks`, `PluginComponentsSaveAndLoadUnchangedWithoutThePlugin`, `PluginContextChecksRegistrationsAndRegistryRemovesByPlugin`, `ScriptRegistryStageCapturesCommitsAndDiscards`, `PluginManagerDiscoversAndRefusesBeforeOpeningALibrary`, `PluginManagerCountsAndStripsComponentsByPrefix` |
| 151 | TerrainFoliageTests.cpp | 5 | `TerrainFoliageReprojectsTaggedRootsAndKeepsHierarchy`, `TerrainFoliageRegionOffsetBoundsAndEditorLocks`, `TerrainFoliageAlignsWorldNormalUnderNonuniformParent`, `TerrainFoliageRejectsInvalidRuntimeAndSingularInputs`, `TerrainFoliageReprojectSerializesAndCopiesIndependently` |
| 152 | CodeDocumentTests.cpp | 9 | `CodeDocumentPreservesUnicodeBomCrlfAndFinalNewline`, `CodeDocumentConflictsNeverSilentlyOverwrite`, `CodeDocumentRecoveryKeepsOriginalConflictBaseline`, `CodeDocumentUndoToSavedRemovesStaleRecovery`, `CodeDocumentRejectsBinaryInvalidUtf8AndOversizedEdits`, `CodeDocumentSearchReplaceIsNonOverlappingAndBounded`, `CodeDocumentProjectBoundaryAndSymlinkEscape`, `CodeDocumentFailedAtomicSaveKeepsDraft`, `CodeDocumentDamagedRecoveryDoesNotBlockSource` |
| 153 | The code editor's clangd/LSP client (Zamin/Editor/LspProtocol.h, LspClient.h, CodeIntelligence.h) | 9 | `LspFramingRoundTripsSplitAndBrokenMessages`, `LspPositionsInUtf8AndUtf16CodeUnits`, `LspIncrementalChangesTurnTheOldTextIntoTheNew`, `LspWorkspaceEditsParseApplyAndPreview`, `LspParsesCompletionLocationsHoverAndDiagnostics`, `CodeIntelligenceCompileDatabaseKeepsFlagsAndAddsNewSources`, `CodeIntelligenceWithoutClangdKeepsTheCatalogue`, `CodeIntelligenceRealClangdCompletesNavigatesRenamesAndRecovers`, `LspClientTimesOutAndReportsServersThatStop` |
| 154 | VisualGraphTests.cpp | 30 | `VisualGraphTypedRoundTrip`, `VisualGraphRejectsInvalidPinsAndCycles`, `VisualGraphVariableTypesChecked`, `VisualGraphForLoopReadsFreshVariables`, `VisualGraphDelayKeepsLoopContinuation`, `VisualGraphSequenceWaitsForDelayedBranch`, `VisualGraphBranchChoosesOnePath`, `VisualGraphInfiniteExecutionIsBounded`, `VisualGraphNonFiniteMathFailsAtNode`, `VisualGraphInstancesAndOverridesAreIsolated`, `VisualGraphDebugPauseStepAndContinue`, `VisualGraphEventPayloadDrivesDataPins`, `VisualGraphVectorBridgeReceivesScaledDelta`, `VisualGraphRejectsUnsupportedFormats`, `VisualGraphBuiltinCannotBeUnregistered`, `VisualGraphNativeHostLifecycleWithoutCppModule`, `VisualGraphFunctionsResumeAfterDelayAndReturnToCaller`, `VisualGraphFunctionNamesAreValidated`, `VisualGraphWhileReevaluatesConditionAndBreakCompletes`, `VisualGraphWritesAndReadsReflectedCppFields`, `VisualGraphReadsAndWritesReflectedCppEnums`, `VisualGraphPendingWorkIsBoundedAndStopCancelsDelay`, `VisualGraphExplicitNullEntityDoesNotMoveSelf`, `VisualGraphCatalogHasTypedDefaultsAndUniquePins`, `VisualGraphBridgeCanReturnSeveralTypedOutputs`, `VisualGraphSampleAssetsRemainReachableInExport`, `VisualGraphTargetsEntitiesInOtherLoadedScenes`, `VisualGraphTraversalTokensKeepFullUnsignedPrecisionAndSuccessOutput`, `VisualGraphWorldDestinationFailureAndCancelReturnBooleans`, `BlueprintWorkshopRunsTypedDelayedCollectionsInRealScenes` |
| 155 | TerrainTests.cpp | 10 | `TerrainBrushesAndNormalizedPaint`, `TerrainWeightValidationDoesNotDriftAcrossFrames`, `TerrainGeometryRaycastAndSeeds`, `TerrainSerializationCopyAndHeightmap`, `TerrainPBRSerializationAndCopy`, `TerrainPBRInvalidValuesAreSanitized`, `TerrainLegacyLayersKeepPBRDefaults`, `TerrainPBRReferencesFollowRenameAndExportReachability`, `TerrainJoltCollisionAndPlayCopy`, `TerrainSceneWriteFailurePreservesOriginal` |
| 156 | terrain patch geometry and distance LOD | 8 | `TerrainPatchCoverageAndWinding`, `TerrainDistanceLODAndTransformInvariance`, `TerrainMixedLODEdgesRemainClosed`, `TerrainLODHysteresisAndOrthographicQuality`, `TerrainBoundaryNormalsAndInvalidPatches`, `TerrainCollisionRemainsFullResolutionAcrossLOD`, `TerrainStitchedCornersPreserveAreaAndTopology`, `TerrainPartialPatchesBalanceAndRemainManifold` |
| 157 | TerrainStreamingTests.cpp | 7 | `TerrainTileFileLevelsAndDamage`, `TerrainTileSetCreateAndSharedSamples`, `TerrainStreamingBudgetAndDistanceLOD`, `TerrainStreamingAsyncReads`, `TerrainStreamingSeamsBetweenLODs`, `TerrainStreamingSculptAcrossTileBorders`, `TerrainMigrationFromSingleTerrain` |
| 158 | AtlasCookTests.cpp | 8 | `AtlasPackerDeterministicAndDisjoint`, `AtlasPackerBleedAndMipSafety`, `AtlasPackerPagesAndLimits`, `SpriteSliceByAlphaAndKeepReferences`, `SpriteAtlasAssetReimportKeepsReferences`, `TextureCookRoundTripAndDamage`, `TextureCookCacheInvalidation`, `ExportCookRunReportsAndRepacks` |
| 159 | large 2D tilemap hierarchical visibility | 3 | `TilemapHierarchyMatchesConservativeReference`, `TilemapLargeMapPrunesWithoutFullScan`, `TilemapFullViewAndNoFrustumKeepRowOrder` |
| 160 | TextureResidencyTests.cpp | 12 | `TextureBytesAreExact`, `TextureBlockCompressionRoundTrip`, `TextureCookChainReadsSingleLevels`, `TextureMipSourceImagesAndChains`, `TextureStreamingFitsTheBudget`, `TextureStreamingHysteresis`, `TextureStreamingScreenSizeFeedback`, `TextureStreamingFramesStayWithinBudget`, `TextureImportSettingsResidencyKeys`, `ImportSettingsHistoryUndoRedo`, `QualityLevelTextureBudget`, `TextureCookCompressesWithMipChains` |
| 161 | audit regression tests | 6 | `ProcessLiteralArgumentsAndOutput`, `ProcessDrainsOutputAndReapsOnCallbackFailure`, `IncompleteShaderFilesDoNotCrash`, `UndoMemoryBudgetAndSavedState`, `UndoBudgetIncludesFileEditsAndRewrite`, `AtomicSavePermissionFailureKeepsOriginal` |
| 162 | long sessions: the soak recorder | 4 | `SoakPercentileNearestRank`, `SoakGPUObjectCountsAddUpAndNeverGoNegative`, `SoakProcessResourcesSeeANewDescriptor`, `SoakSampleWritesJsonLinesAndTheLogLine` |
| 163 | crash recovery: atomic writes and leftovers | 3 | `AtomicBinaryWriteReplacesWholeOrNotAtAll`, `InterruptedWriteLeftoversAreFoundAndOnlyNextToTheirFile`, `CrashReportContextLine` |
| 164 | render graph: compiling | 10 | `RenderGraphOrdersPassesByWhatTheyReadAndWrite`, `RenderGraphKeepsDeclarationOrderAmongIndependentPasses`, `RenderGraphWriteWaitsForEarlierReaders`, `RenderGraphCullsPassesWhoseResultsNobodyReads`, `RenderGraphAliasesTargetsWhoseLifetimesDoNotOverlap`, `RenderGraphAliasingFollowsExecutionOrderNotDeclaration`, `RenderGraphRejectsCyclesAndBadReads`, `RenderGraphResetKeepsWorkingFrameAfterFrame`, `RenderGraphBufferResourcesOrderCullAndAlias`, `RenderGraphComputePassesGetMemoryBarriersForTheirReaders` |
| 165 | temporal anti-aliasing: CPU side | 7 | `TemporalAAJitterIsALowDiscrepancySequenceInsideThePixel`, `TemporalAAJitteredProjectionMovesThePictureBySubpixels`, `TemporalAAHistoryResetsWhenTheViewChangesTooMuch`, `TemporalAAMotionHistoryFindsMovedObjects`, `TemporalAAMotionHistoryKeepsStamps`, `TemporalAASurfaceMotionRecordsMovedQuads`, `TemporalAASceneSettingAndQualityLevels` |
| 166 | clustered lights | 3 | `LightClustersMatchABruteForceOracle`, `LightClustersSkipLightsOutsideTheViewAndCountTheGrid`, `LightClustersGPUWayMatchesTheCPUBuild` |
| 167 | occlusion culling: the depth pyramid | 2 | `OcclusionPyramidNeverCullsAVisibleBox`, `OcclusionPyramidEdgeCases` |
| 168 | phase two's indirect draws (the GPU test's oracle) | 1 | `OcclusionDrawListMatchesTheBoxTestAndPacksInOrder` |
| 169 | local light shadows: budget, atlas, cache | 6 | `LocalShadowsSelectTheBestLightsWithinTheBudget`, `LocalShadowsPackBlocksWithoutOverlapInsideTheAtlas`, `LocalShadowsUseSmallerTilesWhenTheAtlasIsFull`, `LocalShadowsKeepAStaticLightsTilesUntilItChanges`, `LocalShadowViewsProjectWhatTheShaderLooksUp`, `LightShadowSettingsSaveOnlyWhenSet` |
| 170 | P7 release: signatures, manifest, verification | 2 | `ReleaseSha256AndEd25519`, `ReleaseManifestVerification` |
| 171 | P7 release: install, update, rollback | 1 | `ReleaseInstallUpdateRollback` |
| 172 | P7 release: the crash folder and the opt-in upload hook | 2 | `CrashFolderReportsWithBuildIdAndRegisters`, `CrashUploadIsOptInWithLocalSink` |
| 173 | P7 v2: key rotation / revocation, update feeds | 2 | `ReleaseKeyRotationAndRevocation`, `ReleaseUpdateFeedFromFile` |
| 174 | FormatFuzzTests.cpp | 1 | `JsonParseRefusesDeepNesting` |
| 175 | OldestFormatTests.cpp | 1 | `OldestFormatsOpenInOnePlace` |
| 176 | M16 Editor II | 16 | `ConsoleFilterAndCollapse`, `GameViewResolutionLayout`, `EditorPreferencesSettings`, `ShortcutRegistryLookup`, `KeyChordAtPress`, `RecentFilesMRU`, `EditorAutosaveRecovery`, `UndoHistoryNamingAndJumps`, `EditorLayoutLibraryFiles`, `SceneViewAxesAndCamera`, `EntityLabelsLayoutAndFade`, `SceneStatisticsCounting`, `ExternalEditorCommands`, `CompilerOutputParsing`, `IdleThrottleDecision`, `EditorIIPureLogic` |
<!-- test-catalog:end -->


## Terrain map regression

`Tests/TerrainTests.cpp`: `TerrainBrushesAndNormalizedPaint`, `TerrainGeometryRaycastAndSeeds`, `TerrainSerializationCopyAndHeightmap`, `TerrainJoltCollisionAndPlayCopy`, `TerrainSceneWriteFailurePreservesOriginal`. They check the brush limits, the CCW mesh, a raycast that matches the surface, independent copies / caches, saving, R16 and the Jolt collision.


The code editor's clangd: `ZaminTests --filter "Lsp*:CodeIntelligence*"` (JSON-RPC framing, positions, incremental changes, workspace edits and rename plans, the parsers, the compile database, timeouts and stopped stand-in servers; no clangd needed) and `ctest -R ClangdLsp` (label `clangd`; the real clangd: live diagnostics, member completion, go-to-definition, a cross-file rename, a dropped stale answer, a crash and the restart — `SKIP` and a pass without clangd; it is also part of `ZaminSliceTests`). `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/code_editor_ui_test.py` drives the real editor through the same features ([CodeEditor.md](CodeEditor.md#checks-and-components)).

SDK and profiling checks: `ctest --test-dir build-review -R 'ModuleABILoad|SDKManifest|ModuleRebuild' --output-on-failure` (`ModuleRebuild`: an engine header change of a copied SDK recompiles every object of a module, and a module linked with a stale object file is refused with the stale count); in a GL context `ZaminGPUProfilerTests` and `ZaminTerrainSurfaceTests`. `Tests/sdk_manifest_test.py --build build-review` checks relocated SDK headers and a compiler mismatch without changing the engine source. `ZAMIN_EDITOR_TERRAIN=foliage-test` runs the reproject / Undo / Redo check on a copy of the test project only.


The extra GL oracle of packed foliage: `ZaminFoliageRenderTests --require-gpu` (GL 4.3+) and `MESA_GL_VERSION_OVERRIDE=4.1 MESA_GLSL_VERSION_OVERRIDE=410 ZaminFoliageRenderTests` (the CPU fallback). Run each under `LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=2 xvfb-run -a`. 4096 instances and 5 cameras: CPU/GPU count / pixels, LOD hysteresis, the input upload cache, the multi-part indirect command, the backend switch, shadow / picking / wire and the rejection of wrong winding / LOD; then HLOD with a shadow-casting sun over 5 more cameras: the CPU and GPU paths agree on the camera set per LOD, the shadow set per LOD, the HLOD-replaced instances and the drawn / fading cells (and the pictures), the GPU timestamp result, the LOD/HLOD debug colours, a one-cell rebake after an edit and HLOD off. `ctest -R FoliageGPUCulling` runs the GL 4.5 (GPU) variant under xvfb (label `gui`). [The foliage sample](../Projects/FoliageWorkshop/README.md) and [the limits](Terrain.md#packed-foliage-and-two-model-lod).

Also for packed foliage: the reference renders `Foliage` (GPU compute culling, near/far LOD, HLOD clumps with the dithered crossfade, the culled shadow set), `Foliage_CPU` (the CPU path, compared with the `Foliage` reference) and `FoliageLODDebug` (the debug colours) in `ZaminRenderTests`; `BenchFoliageSmoke` (ctest, labels `gui;bench`: `ZaminBench --foliage` at 262 144 instances, the CPU and GPU paths must end with the same per-LOD and shadow counts); and the inspector test `xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/foliage_editor_test.py` (FoliageWorkshop: types the LOD/HLOD distance, transition and cell into the inspector, picks CPU culling in the combo, saves with Ctrl+S and reads the scene back, undoes, and checks that the LOD/HLOD debug view colours the viewport; screenshots in `<build>/FoliageEditor`).

Atlas / cook, tiled terrain and the 2D content workflow: the unit tests `AtlasCookTests.cpp` (packing determinism, bleed
and mip safety, page limits, alpha slicing and re-slicing that keeps references, atlas assets rebuilt keeping the page's
UUID and frame names, ZTEX round trip and damage, cook cache invalidation, the export cook with atlas re-packing) and
`TerrainStreamingTests.cpp` (tile files and levels, the memory budget and distance LOD, background reads, watertight
borders between LODs, sculpting across tile borders, migration from a single terrain); `BenchTerrainTilesSmoke` (ctest,
labels `gui;bench`: `ZaminBench --terrain-tiles` at 6 x 6 tiles, within the budget and without cracks); the editor test
`xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/atlas_terrain_editor_test.py` (StreamingWorkshop:
alpha slicing and a pivot in the Sprite editor, a sprite atlas made from a folder's context menu and rebuilt when a
source changes, the tiled terrain's stats, LOD colours and a brush stroke across tile borders saved with Ctrl+S;
widgets found through `ZAMIN_EDITOR_VISUAL_LAYOUT`; screenshots in `<build>/AtlasTerrainEditor`); and
`ExportCookedTest` (ctest, labels `gui;slow`: `Tests/cook_export_test.sh`, the cooked StreamingWorkshop export run in
the exported Player, the cook report and cache checked; then VisualWorkshop exported with every graph cooked to bytecode,
the exported Player running the cooked graphs - the native method graph through the Release module - and a second
export taking every graph from the cook cache).

Visual Script native methods, bytecode and profiling: the unit tests `BlueprintNativeTests.cpp` (reflected signatures,
running instance/static/free methods with enum/struct/array values in a scene, the error messages, a module unloaded
and re-registered with a changed signature, format 6, the export's graph cook with its cache and kept parents) and the
`Bytecode and the VM profiler` section of `BlueprintTests.cpp` (every kind of graph cooked and run against its source,
damaged/foreign/outdated bytes refused, the profiler's counts, functions, hot path and merge); `BenchGraphsSmoke`
(ctest, label `bench`: `ZaminBench --graphs` at about 600 nodes - every case loads, validates, cooks and runs from the
source and from the bytecode with the same result, and the profiler counts it; the Release numbers: `Tests/bench.sh
--only graphs`, `Tests/Baselines/graphs-release.json`); phase 6 of `Tests/visual_graph_editor_test.py` (a C++ method
node from the node library, a hot reload that changes its signature - the nodes marked, Refresh from C++ - and a
3000-node graph played with the heat overlay, the canvas culling and the Visual Script profiler; screenshots in
`<build>/VisualEditorTest`).


`SanitizerSharedLink` (Linux + Clang/compiler-rt) checks the production CMake shared-library policy
in a small separate project: the DSO / consumer link with Clang ASan, UBSan and both,
a normal start, the detection of a real signed overflow and the rejection of an
application symbol that a plain Clang build lacks. Skipped without Clang/compiler-rt; `ctest -R SanitizerSharedLink`
or `python3 Tests/sanitizer_link_test.py --compiler /usr/bin/clang++-18`.


### World streaming package regression

`ZAMIN_BUILD_DIR=build-review ctest --test-dir build-review -R WorldStreamingRuntime --output-on-failure`
or `python3 Tests/world_streaming_test.py --build build-review --out build-review/WorldPackage/Runtime`:
the WorldWorkshop3D/2D Player camera path, unloading into an empty region and returning, the admission limit, 0
failed cells, a real framebuffer screenshot and the editor's world panel. The test has the `gui;world` label,
separate from the usual CTest run without a GUI. The CPU suite checks shared 2D/3D physics, the bulk import
lifecycle, radius / hysteresis, dependency / declared admission, UUID collision / retry, Stop / Single, the export
closure and the progress of a very small budget on a manifest of 4096 cells.


### World partition v2

`Tests/WorldPartitionTests.cpp` (`ZaminTests --filter 'WorldPartition*'` and the `WorldStreaming*` / `WorldDefinition*` /
`WorldGraph*` tests in it, without GL): the edit-time partition (entities assigned to cells by position, cell-local
files, the anchor copy without them, no rewrite of an unchanged cell; load / unload with save or discard, a member
migrating into an unloaded cell, load all / around / unload all, the runtime streaming what edit mode saved); the
priority order (the source's own cell first, ahead before behind, nearer first); cancellation when the source turns
back; a measured CPU budget evicting the lowest-priority cells without a frame over it; a moved and a removed entity
surviving unload / reload (`PersistCellState`); physics bodies equal to the loaded cells' Rigidbody3D count along a
path; two weighted sources and an always-loaded layer; the `.zworld` version 2 policy round trip and a version 1 file
loading unchanged; the graph format 9 nodes refused in format 8 and the WorldScale flythrough graph validating.

`ctest -R BenchWorldSmoke` (xvfb, the 8 x 8 WorldScale seed) and `ctest -R WorldScaleFlythrough` (`Tests/world_scale_test.py`:
a 32 x 32 world generated at test time, flown out and back with one and two sources): `ZaminBench --world --check` -
persistence, no frame over a budget, no streaming update over 30 ms of **main-thread CPU time** and its 99th percentile
within 16.7 ms (ThreadClock, not wall time: a preempted VM does not fail it; 30 ms is the Debug build's hard gate, as in
the world asset streaming test), physics consistent, no failed cell, a cancellation
([Benchmarks.md](Benchmarks.md#world-streaming-zaminbench---world)). Every flight bakes the missing / stale HLOD proxies first and gates
0 HLOD gap frames (a cell in reach drawn by neither its content nor its proxy), proxies drawn and swapped, the proxies'
budget; a third flight on the same world generated 50 km out (`--origin 50000`) gates the floating origin: rebases
happened, none over the hitch threshold (they run inside the streaming update, so its CPU-time gate covers the
streaming, the HLOD swap and the rebase together), the camera never farther from the scene origin than the rebase
distance plus a frame and a cell.

`ctest -R WorldHLODExport` (`Tests/world_hlod_export_test.py`, xvfb): a copy of the WorldScale seed without proxies is
exported by the real editor - the export cooks the 65 proxies, the package holds `Worlds/Main.hlod/` with 65 format 1
proxies current against the packaged cell scenes, and the exported game (`ZAMIN_PLAYER_STATS`) finds all 65, draws some
(its last frame's world HLOD count), none stale or unreadable, no gap, no error in its log.

`Tests/WorldHLODTests.cpp` (`ctest -R WorldHLODAndOrigin`, without GL): the HLOD bake (deterministic bytes, simplified
to its triangle budget, inactive entities and children handled, terrain borders that match the neighbour's exactly,
per-axis clustering that never merges colours and keeps a thin pillar), the `.zhlod` files (round trip, header-only read,
current / stale / missing / invalid, a referenced texture's content in the hash, another format version, corrupt and
truncated files refused), `WorldHLOD::Cook` baking only missing / stale proxies, the runtime swap along a strip flown out
and back (a non-active cell with a resident proxy always shows it whole, 0 gaps, swaps / shows, the proxies' budget held)
and a gap counted when a proxy is missing; `Scene::ShiftOrigin` (roots, children, screen-space UI, Jolt bodies with
their velocity, world particles, audio, navigation grids, agents); the precision at 50 km with and without rebasing (a
Jolt body: centimetres against under 0.1 mm; a 1 mm-a-frame transform); a world 50 km out rebased by its source
(whole cells, the event, bodies with their entities, persistence across rebases, an explicit `Rebase`, the same world
without a floating origin); the `.zworld` version 3 keys; the graph format 10 nodes and a graph that keeps a camera in
world coordinates with World.GetOrigin.

`xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/world_editor_test.py`: the real editor, widgets by
the layout file - a scene split into a world (files cell-local, the world linked to the project), Ctrl+S writing the
anchor without the cells, unload all / load around the camera / a cell's row, no rewrite of unchanged cells; the
WorldScale seed: every proxy missing, Bake HLOD: all (65 current, the proxy files), the edit scene drawing the proxies of
the unloaded cells, the HLOD overlay, a cell edited on disk turning stale and Bake HLOD: dirty baking only it; loaded
around the camera with the cell overlay, Play streaming it around the camera's Streaming Source with the budgets in the
World panel, HLOD proxies drawn and swapped with 0 gaps; the same world 50 km out: Play rebases the floating origin.


### World asset streaming: budget, limit and demo

`Tests/WorldAssetStreamingTests.cpp` (`ZaminTests "AsyncLoaderUpload*" "WorldAssetStager*" "WorldStreamingAsset*"
"WorldStreamingResidencyLimit*" "WorldTour*" "WorldGalleryDemo*"`, without GL): the `AsyncLoader` upload budget
(bytes / calls, queue order, chunked upload, a unit larger than the budget on its own), `WorldAssetStager`
(decoding on a worker, rejection from the header, the file / cell / total budget, a missing / broken file, quick
submit / cancel, model / material), the policy round trip and the defaults of an old file, evicting the farthest
cell on a limit and the dependency order, `.ztour` evaluation / round trip / invalid files, the report's
percentiles, the WorldGallery3D save / reload / export plan.

`ctest -R AssetResidencyGPU` (`ZaminResidencyGPUTests`, real GL): the byte budget of a row-by-row upload and its
equality with a texture uploaded without a budget (the worker's mip chain differs by 0 from the driver's
`glGenerateMipmap`), a half-uploaded texture staying invisible, forced completion, the GPU allocation being
returned on cancel; a real cell (sprite + OBJ + `.zmat`): 0 decode / parse on the main thread, the frame budget,
returning, cancelling, a fast camera, the release budget, a file over the budget and Retry; on the path with
`AssetStreaming` off the counters are > 0.

`ctest -R WorldAssetStreaming` (`gui;world;slow`, three stages, each on its own:
`python3 Tests/world_asset_streaming_test.py --stage budget|residency|demo [--out DIR] [--keep DIR]`) —
the real Player, the `ZAMIN_WORLD_TOUR` camera path and the `ZAMIN_WORLD_REPORT` report:

- **budget** — a generated heavy world (24 cells, 2048 px textures, a model of 5184 triangles, 640×360) with the
  budget and on the `--legacy` (main thread) path. Hard gates: 0 decode / parse on the main thread; upload bytes
  per frame ≤ `MaxAssetUploadBytesPerFrame`, calls ≤ the limit, 0 units larger than the budget; staging ≤
  `MaxStagedAssetBytes`; **the streaming work of one frame (world update + upload) ≤ 30 ms of the main thread's CPU
  time** (`ZAMIN_WORLD_HARD_MS`) and less than half of legacy's, while legacy has to be above 30 ms (which proves that
  the gate fails without the change); a frame whose streaming work blocked (a voluntary context switch: a lock, a
  driver wait, IO) must also stay within 30 ms of wall time; none of the frames 40 ms longer than the median is tied to
  streaming work (> 5 ms of CPU time), p99 − p50 ≤ 40 ms; with a cell budget of 8 MiB the cells are rejected by name and
  nothing is loaded. The demo stage applies the same 30 ms streaming gate.

  Why CPU time: wall time also counts the time the main thread was runnable but not running. On a busy 4-vCPU VM the
  same 2 MiB upload piece (13–16 ms of CPU) was measured at 50–62 ms of wall time with 0 voluntary and 3–5 involuntary
  context switches — preemption (or the host stealing the vCPU, which the kernel leaves out of the thread's CPU time),
  not more work; that made the old wall-time gate fail now and then in full runs and pass when rerun alone. A real
  blocking wait still fails the test through the wall-time rule above.
- **residency** — a two-lap tour without limits (a fast camera, an empty region, returning: the GPU / RSS in the
  empty region and the lap peaks do not grow), the requested GPU limit (never reached, the world keeps working),
  the RSS limit (pressure, returning to the OS / eviction, a bounded overshoot) and a broken world (a missing cell,
  broken cell JSON, a broken and a missing texture, a broken model: exactly 2 failed cells, the rest work).
- **demo** — `Projects/WorldGallery3D` is byte for byte the generator's output; two tours have the same camera path
  and the same active cells at the rest points; the editor's world panel; export, moving the folder and the same
  tour in the export.

Frame time is measured on Mesa llvmpipe: this is a correctness and budget check, not an estimate of the speed of a
physical GPU. A single long frame (up to 300 ms) is the renderer compiling a shader variant used for the first
time — the streaming work in that frame is 0.2 ms; the report counts it separately.

### Residency / world terrain / grid mosaic package

`ZaminTests --filter "Residency:NavMosaic:WorldTerrain:WorldStreaming"` checks the LRU and the live / loading pin,
byte overflow, pressure hysteresis, the transactional seam, a cross-cell path and an unloaded hole, the observed
memory gate, a stale mosaic disappearing on a source topology error, the explicit grid choice and the world close
lifecycle. `xvfb-run -a build/bin/ZaminResidencyGPUTests` checks texture / model / material / mesh ownership,
deferred upload, async load and 32 eviction cycles with real GPU allocation accounting. In CI it runs on normal GL
4.1 and in the ASan smoke. `python3 Tests/world_streaming_test.py --build build --out world-streaming` saves the
screenshots / logs of the camera tour, the cross-cell path, the residency metrics, the world panel and the terrain
pair edit Undo / Redo in the two enlarged demos. The headless `WorldModuleLocations` CTest checks the default,
isolated and custom module output paths.

### World checkpoint and authoring

`ZaminTests --filter "WorldCheckpoint:WorldGridAuthoring:WorldCellOverride:WorldStreamingCellPreview"`:
checks of the atomic snapshot round trip, the immutable writer, exit join, IO failure, UUID / hierarchy and
malformed preflight, parent / child ownership, a deleted / adopted subtree, the origin offset, cold-session restore,
the bounded FIFO command, override generation, template clone / remap, no-overwrite staging cleanup and the anchor /
cell preview. `python3 Tests/world_checkpoint_test.py --build build --out world-checkpoint` saves the 2D/3D Player
and editor workflows, the checkpoint JSON, a screenshot and a copy of the generated export project. This is the GUI
CTest `WorldCheckpointRuntime`; it also runs in the normal GCC/Clang CI matrix.

### Sparse atlas and traversal workflow

`ZaminTests --filter "NavAtlas:NavRouteFollower:WorldStreamingSparse:WorldStreamingNavigationLink"`
checks loaded-only allocation, the dense path cost oracle, random cost / obstacle maps, the height / climb / corner
rules, directed / disabled / missing / carved links, immutable copies, a deterministic parallel query, the expansion
cap, float precision / overflow, explicit traversal completion and the stale route stop.
The world fixture covers the `.zworld` link round trip / malformed input and far-apart tile unload / return.
`python3 Tests/world_navigation_test.py --build build --out navigation` checks, in the real 2D/3D Player over
420 frames, the portal completion, disable, stale stop, empty unload and return replan oracles,
then the route preview and the framebuffer PNG in each editor. The GUI CTest is named
`WorldNavigationRuntime`; the GCC/Clang CI uses the same runner. `--no-editor` is for the Player part.
In the native export test `ZAMIN_WORLD_NAVIGATION_TEST=1` and `--frames 420` run the same
workflow in the exported Player too. The ASan/UBSan leaf probe is not to be read as a sanitizer result for the whole
engine.

### NavAgent / controller / Visual Graph integration

`ZaminTests --filter "WorldNavAgent:VisualGraphTraversal:VisualGraphWorldDestination"` checks, on a real world
fixture, distant tiles, portal entry and the completion token, cancel / stale / retry, scene ownership,
a controller wall and an occupied exit, BaseOffset, runtime reset / copy / serialize, the periodic replan and the
exact goal, the built-in graph destination / completion, String uint64 precision and the Success outputs.
`python3 Tests/world_agent_test.py --build build --out agents` checks, with ZAMIN_CAPTURE_FPS=30, three real
traversals / arrivals, disable / unload / return over 420 frames in each 2D/3D Player and a 120-frame graph
editor screenshot. The CTest `WorldAgentRuntime` is wired into the normal Linux GCC/Clang CI.
For a native export: `ZAMIN_WORLD_AGENT_TEST=1 ZAMIN_CAPTURE_FPS=30 Tests/export_test.sh ... --frames 420`.
The targeted sanitizer probe is linked with the agent / VM TUs and the tests; the shared engine is a normal
build in it, so it is not to be read as a full engine sanitizer run.

### Async navigation queue

`NavQueryQueueTests.cpp`: independent start/publication budgets, queued replacement, unique snapshot accounting,
capacity/byte limits, oversized result failure, expansion/point cap, active cancellation, joined shutdown,
a pre-cancelled path and mixed replacement cycles. The pure queue/atlas/grid ASan/UBSan probe is linked without the
engine. `WorldAsyncNavigation*`: policy, pending motion, actor destruction/cancel, same UUID/new generation, changed
goal, crossed start cell, backpressure fairness, controller wall/occupied exit, graph pending state, empty
atlas/return. `Tests/world_agent_test.py` checks three delivered queries and a real portal arrival in the async
demo; the editor attaches the graph to the actor instance. Worker scratch is separate from the payload budgets; no
TSan result is claimed.

World crowd runtime: `python3 Tests/world_crowd_test.py --build build --out build/WorldCrowdRuntime`.
Each 2D/3D Player passes, in 450 frames, the oracle of a four-way crossing, two destination stages, Stop / reverse,
minimal separation and real VisualGraph telemetry. The editor takes, in 130 frames,
a screenshot of the 5-node / 6-link CrowdMonitor graph and of the scene instance (`--no-editor`: Player).
`ZAMIN_WORLD_CROWD_TEST=1 ZAMIN_CAPTURE_FPS=30` runs the same oracle in a native export too.
The leaf tests check crowd snapshot determinism, head-on / crossing, cap / invalid input and the sparse segment /
weighted smoothing / portal / floor / budget rules. The scene regressions check a real 2D/3D
controller, serialization / reset, a change of the async option and the unloaded gap movement guard.

The CI dependency installer `Tests/install_linux_dependencies.sh` checks the DNS of the Azure Ubuntu mirror
within a bounded time; on a DNS or apt error it switches to the signed official archive mirror.
Download retries / timeouts are bounded, and if the fallback fails too the job ends with an error.
This does not replace the engine tests; when the dependency stage has not passed, the C++ checks have not run yet.

`Tests/world_recovery_test.py --build build --out build/WorldRecoveryRuntime`: the 2D/3D Player for 420 frames,
a live blocker, bounded exhaustion, stable source carving (no mosaic feedback), graph telemetry,
and arrival after the door opens without giving the destination again. The editor takes, in 160 frames, the
8-node / 9-link RecoveryMonitor graph and the scene instance. `ZAMIN_WORLD_RECOVERY_TEST=1 ZAMIN_CAPTURE_FPS=30`
runs the oracle in a native export too. The unit regressions check same-frame publication, a queued stale
result, portal-exit revocation, a physical controller stall and the serialize / copy reset.

The installer regression `Tests/install_linux_dependencies_test.py` does not run the real apt / sudo:
it checks DNS fail-fast, the mirror fallback, the bounded retry and the timeout arguments of the whole apt command
with mocks. Because the HTTP timeout did not bound the DNS wait per package,
the whole update / install is also limited to 120 / 240 seconds (+10 seconds of kill grace).

With `--editor-only` the recovery runner checks the editor diagnostics on their own, without repeating a Player run
that already passed (not to be combined with `--no-editor`). In the installer, when all the packages are already
installed on the runner, the DNS / apt stage is skipped; the mock regression covers this case too.
