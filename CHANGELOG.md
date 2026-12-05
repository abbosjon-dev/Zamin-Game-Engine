# Changelog

The changes of Zamin Engine by the milestones of the [task plan](docs/TASKS.md): each milestone is 20 tasks, the
newest at the top. The source is the git history: `Tests/changelog.py` splits the commits into milestones
(`Tests/changelog.py --commits M05` — all the commits of one milestone), and the first line under each section (date,
tasks, the number and range of commits) has to be the same as what that script prints — `Tests/docs_check.py` (ctest
`DocsCheck`) checks this. A commit whose subject does not start with `Mnn` belongs to the milestone of the commit
before it; the commits before the 500-task plan are **M00**, the first version of the engine.

Engine version: **0.1.0** (`project(Zamin VERSION ...)`, not released yet). The planned milestone — M25
"Optimization and polish" — is in [docs/TASKS.md](docs/TASKS.md). When work on the tasks of a new
milestone starts, add a section for it ([CONTRIBUTING.md](CONTRIBUTING.md#9-the-task-list-and-the-changelog)).

## M25 Optimization and polish

2026-11-08 · tasks 481–500 · from `670faf9` on (the newest milestone)

- **Final quality gate v2 - P8** (2026-12-04, [docs/QualityGate.md](docs/QualityGate.md), [docs/Migration.md](docs/Migration.md)):
  Beacon Pass's ~1 s text draw stall fixed (the 2D batch binds the white texture to its unused units: llvmpipe compiled
  a program variant per set of bound textures) and its frame-time baseline measured again; the migration path document
  (versioned formats, the project / scene / prefab chains, newer files, backups, module and plugin ABI, engine versions
  side by side) and a fix for a C++ build folder configured by another installed engine version; a review of Lantern
  Keeper and Beacon Pass (every workflow phase played under Xvfb) with the half-bound D-pad movement fixed, and then
  its other findings: locked ability slots greyed out with a padlock (HUD kind 8 takes an image, new kind 10 *Ability
  lock*), the damage taken drawn red in combat feeds (`Gameplay.UICombatFeed` `Taken`), no toast over the victory
  panel, a focus frame at least 2 screen pixels wide at any UI scale, the game drawn below the viewport toolbar in
  editor Play, Beacon Pass's quest tracker readable at 640x360 (32 px rows instead of 25), and a material warm-up when a game
  starts (`Renderer3D::RequestMaterialWarmUp`: two unculled frames, instanced and not) that removed Beacon Pass's
  frame-287 first-use stall on llvmpipe; the oldest file of every versioned format opened in one test
  (`OldestFormatsOpenInOnePlace`, frozen fixtures in `Tests/Fixtures/OldestFormats/`, checked against Migration.md's table).
- **Final quality gate v1 - P8** (2026-12-03, [docs/QualityGate.md](docs/QualityGate.md), measured on llvmpipe): long
  sessions - `Tests/soak.py --gate` runs the slices, Brookside2D / 3D and Night City in the player and in the editor
  (every window, undo / redo, Play / Stop with real clicks, save and reopen, scene switches), RSS / heap / GL objects by
  kind / descriptors / threads / entities judged by slope; ctest `SoakGate` (short) and a 26-minute long run (10 of 10
  passed); leak checks - ASan + LSan on all unit tests, the smoke runs, the editor smoke test and ASan player sessions,
  no leak in Zamin's code; fuzzing - 33 `FormatFuzz<Format>` tests with a corpus, ctest `FormatFuzz` and
  `Tests/fuzz.py` (a 49-minute ASan run of 7.57 million inputs); JSON nested deeper than 512 levels is refused by every
  reader (`ParseJson`, `Zamin/Core/JsonParse.h`: 100 000 levels crashed 13 readers) and the hang / exception /
  non-finite write-back bugs it found are fixed; frame time - `Tests/frame_time_gate.py` and ctest `FrameTimeGate`
  (Release): p50 / p95 / p99, the slowest frame and hitches of five reference scenes against
  `Tests/Baselines/frametime-release.json`; finer 2D / UI profile scopes.
- **Release v2 - P7, Linux** (2026-12-03, [docs/Release.md](docs/Release.md#distribution-formats)): a `.deb` (CPack;
  `/opt/zamin` with `/usr/bin` links, Depends measured from the binaries, a desktop entry, icons and a `.zproject` MIME
  type so a double-click opens the editor; lintian clean) and an AppImage (appimagetool, runtime + mksquashfs, or the
  AppDir alone); signed update feeds (`zamin-release feed create`, `set-feed`, `check-update`, `update --feed` over
  http:// / file / https:// via curl, with replay, minimum-updater and downgrade checks, a resumed and retried download
  checked against the feed's SHA-256, then the v1 install, health check and rollback); key rotation statements and
  numbered revocation lists in a multi-key trust store; the launcher's engine versions (switch or roll back after a
  confirmation, "Update available" from the feed). `ReleaseUpdate`, `ReleaseKeys`, `ReleaseDeb`, `ReleaseAppImage` and
  `EngineVersionsEditor` tests.
- **Release, update and crash reports v1 - P7, Linux** (2026-12-03, [docs/Release.md](docs/Release.md)): the engine's
  own release package (`cmake --install --component Engine`, CPack `.tar.gz` + `.sha256`, relocatable with RUNPATH
  `$ORIGIN`, stripped, the compiler-free samples), `release-manifest.json` with every file's SHA-256 and a
  `THIRD_PARTY_LICENSES` bundle (configure fails when a dependency has no licence entry); the `zamin-release` tool with
  Ed25519 signatures (libsodium) - keygen, sign, verify, install / update into versioned folders with atomic
  `current` / `previous` links, a health check with automatic rollback, explicit rollback, status, verify-installed;
  crash reports format 2 (build IDs, system, registers, stack and code bytes) copied into a shared crash folder,
  `zamin-release crashes` and the editor's Help > Crash reports window; an opt-in, off-by-default crash upload hook
  with only a local test sink (nothing is sent over the network); system requirements measured from the binaries;
  `ThirdPartyLicenses`, `ReleasePackage`, `ReleaseInstall` (clean machine: the repository hidden, a scrubbed
  environment) and `CrashReportsEditor` tests. Windows / macOS not started (on request).
- **Networking v1** (2026-11-28, [docs/Networking.md](docs/Networking.md)): a UDP transport of its own (handshake with
  version/project checks and a challenge token, reliable-ordered and unreliable channels, fragmentation, rate limits,
  session resume, a link conditioner), a server-authoritative replication session (delta snapshots against the acked
  state, distance-based interest, networked prefab spawns, interpolation, client-side prediction and reconciliation),
  C++ and graph RPCs with argument checks, `.zgraph` format 7 (graph RPCs, replicated variables, `Net.*` nodes),
  `ZaminPlayer --server` / `--connect`, the editor's Play with clients and Network panel, the NetArena sample,
  `ZaminBench --net`, a multi-process integration test and a GUI test.
- **Networking security** (transport version 2, [docs/Networking.md](docs/Networking.md#7-security)): an X25519
  handshake and ChaCha20-Poly1305 on every later packet (libsodium) with a replay window, an HMAC challenge token, a
  resume secret derived on both sides (never sent), an optional pinned server key (`--server-key`, trust on first use
  otherwise), server identity files and a password; the Network panel's Security section; old clients refused with the
  reason. +16 bytes and about 2.5 µs of seal + open per packet.
- **Networking v3** (session protocol 2, [docs/Networking.md](docs/Networking.md#scene-changes)): **networked scene
  changes** - the server drives them (`Session::LoadScene`, `Net.ServerLoadScene`, or its game's own loads), clients
  load the scene generation in the background behind a loading screen and say they are ready, the server sends
  nothing of the new scenes before that and kicks a client that takes longer than `SceneLoadTimeout`; late joiners and
  resumed clients get the current scenes, additive scenes and DontDestroyOnLoad entities follow; **entity references**
  (`EntityRef` fields, Entity graph variables and RPC arguments) mapped through network ids, pending until the entity
  arrives, null once it is gone; **lag compensation** - a second of networked hitbox history on the server,
  `Session::RewoundRaycast` / `RewindScope` / the `Net.RewoundRaycast` node against where the client saw them (its
  view time travels with its input and RPCs), capped at 0.3 s, with a debug view; **quantized snapshots** (1 mm,
  0.0005 rad; the change from the baseline in steps): half the bytes per entity update. `.zgraph` format 8 (format 1-7
  files load unchanged); the dedicated server runs a `SceneManager` (headless); NetArena has a lobby, rounds and
  lag-compensated hitscan shots; the Network panel shows scene generations, readiness, snapshot sizes and rewinds.
- **World partition v2** (2026-11-29, [docs/Terrain.md](docs/Terrain.md#world-partition-v2)): streaming sources (the
  `StreamingSourceComponent`, `WorldStreaming::SetSources` for a server's players), a priority by distance, source
  weight and view direction that orders admission, worker reads, builds and evictions, cancellation counted per cell,
  measured CPU / GPU budgets (heap and mesh bytes freed at a cell's unload, the median before its own) charged at
  admission with eviction by priority, always-loaded layers, cell-state persistence on unload, one-pass cell destroy
  and a tree capture that keep the main thread inside its budget; `.zworld` version 2 and `.zgraph` format 9
  (`Event.WorldCellLoaded/Unloaded`, `World.IsCellLoaded`, `World.SetStreamingSource`; older files load unchanged); the
  editor's World panel (a scene split into cell files, cells loaded / unloaded / saved atomically in the edit scene,
  the cell overlay, the runtime view in Play); the WorldScale sample and its generator, `ZaminBench --world`, the
  `BenchWorldSmoke` / `WorldScaleFlythrough` ctests (a 32 x 32 world, persistence, budgets, CPU-time hitch gate) and
  `Tests/world_editor_test.py`.
- **Long sessions and crash recovery** (2026-11-29, [docs/Quality.md](docs/Quality.md#long-sessions-and-crash-recovery-2026-11-29)):
  `SoakRecorder` (RSS, `mallinfo2` heap, the engine's GL objects counted at every `glGen*` / `glDelete*`, descriptors,
  threads, frame-time percentiles; `ZAMIN_SOAK_SECONDS`, `ZAMIN_SOAK_FILE`) in the player, the headless server / client
  and the editor; `ZAMIN_MAX_SECONDS`; the editor's scripted session `ZAMIN_EDITOR_SOAK`; `Tests/soak.py` (player bots,
  editor session with real Play / Stop clicks, server + reconnecting clients; slope-based leak gates, plots; ctest
  `Soak`) and `Tests/crash_recovery_test.py` (SIGKILL mid-save / import / cell save / cook, a full disk through an
  `LD_PRELOAD` shim and a tmpfs, corrupt files, a game module that crashes / throws / aborts in Play, player crash
  reports; ctest `CrashRecovery`). Fixed: the editor's crash handler (report with a context line, the crash window), a
  safety copy before Play, exceptions from game code stop Play instead of the editor, atomic writes for `.zmeta`, the
  project settings, materials, clips, localization, reference rewrites and caches, `WriteBinaryFile` checks its close,
  failed saves and exports say so, crash leftovers are cleaned, corrupt worlds / graphs are named.
- **Plugins** (2026-12-01, [docs/Plugins.md](docs/Plugins.md)): project plugins in `Plugins/<Name>/` with a `.zplugin`
  manifest (version, `EngineABI`, dependencies with minimum versions, `Editor` / `Runtime`); the plugin SDK
  (`Zamin/Plugin/PluginAPI.h`, `ZM_PLUGIN`, `zamin_add_plugin`) registers component types (`PluginComponentsComponent`:
  plain data, kept unbound while the plugin is unloaded), systems, graph function libraries and script classes, asset
  importers, editor panels and Plugins menu items; `PluginManager` loads in dependency order, refuses ABI / version /
  missing-dependency problems with a message, stages every registration (`ScriptRegistryStage`) so a refused plugin never
  touches another's names, catches a startup that crashes or throws, and unloads dependents first, removing everything
  the plugin registered before its library closes. The editor's Plugins window (load, unload with keep / strip + undo,
  reload, enable / disable, import), the Plugins menu, the player's runtime plugins, the export of the enabled runtime
  plugins only; the PluginWorkshop sample (Spinner, SpinnerTools), ctest `PluginSystem` and `Tests/plugin_editor_test.py`.
- **World HLOD and floating origin** (2026-12-02, [docs/Terrain.md](docs/Terrain.md#hlod-proxies-for-unloaded-cells)):
  - **HLOD proxies**: one baked proxy per cell (terrain subsampled with matching borders, meshes simplified by
    per-axis vertex clustering, foliage clumps, a colour palette), in versioned, content-hashed `<world>.hlod/*.zhlod`
    files that report current / stale / missing. The runtime draws them for the cells not loaded within
    `HLODDistance`, from a reader thread into one paged multi-draw batch with its own budget. A proxy hides only after
    its cell's import, with a dither fade-out; the gaps are counted.
  - **Editor and export**: the World panel bakes all / dirty / selected, shows the stats, an HLOD overlay and a preview
    of the unloaded cells; the export cooks the proxies.
  - **Floating origin** (`FloatingOriginDistance`): rebasing in whole cells moves every loaded scene's roots, the
    Jolt / Box2D bodies, world particles, audio, navigation grids and agents, with the `WorldOriginShifted` event.
  - **Formats**: `.zgraph` format 10 (`Event.WorldOriginShifted`, `World.GetOrigin`) and `.zworld` version 3.
  - **Tests**: the flythrough now gates HLOD gaps and the rebases inside the streaming CPU time, including a world
    50 km out; `Tests/WorldHLODTests.cpp` (precision at 50 km with and without rebasing); `Tests/world_editor_test.py`
    covers the HLOD workflow.
- **Authored content and the content roundtrip** (2026-12-02, [docs/Rendering.md](docs/Rendering.md#authored-content-and-the-content-roundtrip)):
  the `Brookside2D` / `Brookside3D` samples made only of authored asset files (hand-drawn tiles and props in atlases,
  painted PBR maps, hand-built glTF / OBJ models, a heightmap terrain, foliage, sounds); a material's Save and an
  applied import setting are steps of the editor's Undo history (byte-identical undo, the asset reimported); the editor's
  content script (`ZAMIN_EDITOR_SCRIPT`); ctest `ContentRoundtrip` (import, edits with undo / redo, save, a deterministic
  cook, the exported game against a reference picture) and `Tests/content_editor_test.py`; BC5 normal maps rebuild Z in
  the shader (they rendered inverted in exported games).
- **Render graph and temporal AA** (2026-12-02, P4 v1, [docs/Rendering.md](docs/Rendering.md#the-render-graph)):
  `RenderGraph` - passes declaring the targets they read and write, compiled (topological order, cycles rejected, unused
  passes culled, transient lifetimes, aliasing into pooled framebuffers) and run with a GPU timer per pass; every view's
  frame (`ViewFrame`: the player, the editor viewport and scene views, the render tests and benchmark) records the
  scene's shadow / opaque / velocity / sky / grid / transparent / 2D passes while it updates, then the TAA resolve,
  post-processing (now graph passes, `PostProcessor::AddPasses`) and the view's overlays - the 15 render references
  unchanged. **Temporal AA** (`PostProcessSettings::TemporalAA`): Halton jitter, motion vectors for moved and skinned
  meshes, history reprojection with variance clipping and depth-based disocclusion, temporal upscaling below render
  scale 1; a quality-level switch. *Window > Render graph* with the intermediate target viewer; render cases
  `TAAConvergence` / `TAAUpscale` / `TAAGhosting`, `Tests/render_graph_editor_test.py`, `ZaminBench --render` TAA cases.
  Vulkan: a design note only ([docs/VulkanBackend.md](docs/VulkanBackend.md)).
- **Large-scene visibility and lighting** (2026-12-02, P4, [docs/Rendering.md](docs/Rendering.md#clustered-lights-and-occlusion-culling)):
  **clustered forward lighting** - point and spot lights (up to 4 096, was 32) sorted into 16 x 9 x 24 view clusters
  (`LightClusterGrid`, conservative, in ascending order: the same picture as the plain loop) read through a buffer
  texture; the render graph got **buffer resources** (transient and imported, aliasing, `RenderBufferPool`) and the
  clusters are one. **Occlusion culling**: large scenes draw their opaque pass in two phases around a depth pyramid of
  this frame (`HiZBuilder` / `HiZBuffer`, R32F, read back) - conservative, so a fast camera or a disocclusion never drops
  a visible object; meshes, transparent surfaces, world HLOD proxies, foliage HLOD cells and foliage batches; a view that
  hides little pauses it. *Window > Render graph*: the light cluster heatmap and the occlusion boxes as graph passes and
  targets for the viewer, statistics. The `Projects/NightCity` stress sample (C++ gameplay), render cases `ManyLights` /
  `OcclusionCity`, `ZaminBench --large-scene` (occlusion culling: 159 -> 120 ms a frame on llvmpipe; 256 lights: 291 ms
  as a plain loop, 86 ms clustered), `Tests/large_scene_editor_test.py`.
- **Local light shadows and the GPU occlusion test** (2026-12-03, P4, [docs/Rendering.md](docs/Rendering.md#local-light-shadows)):
  point and spot lights cast shadows (`CastShadows`, off by default; `ShadowPriority`, `StaticShadow`) into one local
  shadow atlas - a spot light one perspective view, a point light a cube of six - with a per-scene budget (8, at most 16)
  picked by priority and distance, smaller tiles for far lights, tiles of unchanged static lights kept from frame to frame,
  the scene's PCF filter; the clustered light records carry the shadow's views, the atlas is a render graph pass and
  resource. Inspector fields, scene settings, the atlas with its tiles outlined in *Window > Render graph*; render cases
  `SpotShadow` / `PointShadow` / `ManyShadowedLights` (the 23 earlier references unchanged), 6 unit tests,
  `Tests/local_shadows_editor_test.py`, Night City's lamps (H), the `city-shadows` bench case. Occlusion culling's test
  moved to the GPU (a compute pass over the depth pyramid writes phase two's indirect draws; no mid-frame readback, the
  readback path stays as the fallback; checked against the CPU oracle every frame of `OcclusionCity`).
- **Compute passes and surface motion vectors** (2026-12-03, P4, [docs/Rendering.md](docs/Rendering.md#compute-passes)):
  the render graph declares compute passes and each pass's use of a resource (storage, image, texture, indirect, vertex
  ...) and issues one `glMemoryBarrier` after a pass that stored data, with the bits of its later uses; *Window > Render
  graph* shows compute passes, their GPU time and each pass's barrier. The light cluster build is a GL 4.3 compute pass
  (the CPU build stays the GL 4.1 fallback and the oracle: identical lists and pictures), packed foliage culling runs in
  its own compute pass. Temporal AA gets motion vectors of transparent meshes, particles and moving sprites / circles
  where their alpha reaches 0.5 ([docs/Rendering.md](docs/Rendering.md#motion-vectors-of-transparent-surfaces-particles-and-sprites));
  render cases `TAAGhostingTransparent` / `TAAGhostingParticles` / `TAAGhostingSprite` (the 23 earlier references
  unchanged), 5 unit tests, `Tests/compute_passes_editor_test.py`, the `city-cpuclusters` bench case.
- **Key chords** read the modifiers held when their key went down (`Zamin/ImGui/KeyChordPress.h`): a Ctrl released in the
  same frame right after the S (xdotool, a quick chord) no longer loses Ctrl+S in the code editor or the other panels.

- **2D batch order** (`BatchOrder`): sprites / circles / texts that do not overlap on the screen are moved next to
  the batch of their own kind (the picture is the same), rows of sprites with many textures are grouped by texture;
  statistics on why a batch was flushed early (`Flush2DTextures`, `Flush2DKind`, `Flush2DState`). The `mixed2d`
  benchmark: 670 -> 65 draw calls.
- **Per-frame allocations**: measured with `Tests/AllocCounter` (an operator new counter, `ZAMIN_ALLOC_TRACE`) and
  reduced - a frame of 10 000 sprites 10 023 -> 2 allocations, 1 000 meshes 1 504 -> 6 (without instancing 7 105 ->
  6): the world transform cache, the 2D lists and the instancing groups are kept between frames, shader uniform names
  are `std::string_view`, a text layout cache.
- **World transform cache** (finds a change by comparing the values, follows the hierarchy) and a cache of the
  component pools: a repeated `GetWorldTransform` 221 -> 33 ns.
- **Fonts**: baked atlases on disk (`FontAtlasCache`: a 2.4 ms read instead of 45 ms of rasterizing), a glyph table,
  optional **kerning** (GPOS pairs, `.zmeta` `Import.Kerning`, a checkbox in the font inspector).
- **Background loading** (`AsyncLoader`): `TextureLibrary::LoadAsync`, `Model::LoadAsync` - the file is read on a
  worker thread and uploaded to the GPU on the main thread, ~4 ms per frame; the editor opens scenes this way,
  automatic screenshots load immediately.
- **Shader cache** (`ShaderCache`): linked programs as program binaries in `~/.cache/zamin/ShaderBinaries` (key: the
  source text + the driver; a rejected file is deleted, a driver without a format compiles every time).
- **Frame uniform buffer**: the camera / light / shadow / fog / sky values of the mesh shaders in one std140 block
  (`ZaminFrame`, `UniformBuffer`, `Shader::BindUniformBlock`) - one upload per frame.
- **Culling in the shadow pass**: casters whose shadow cannot fall where the camera looks are not drawn either
  (`Renderer3D::ShadowReachesVolume`), statistics per cascade.
- **Parallel**: one large particle system is simulated in chunks on worker threads, marking the animators'
  visibility is parallel (the result is the same). **Editor**: the hierarchy and the content browser cells use
  `ImGuiListClipper` (10 000 entities, 5 000 files).
- **Startup time** (`StartupTimer`, `ZAMIN_STARTUP_PROFILE`, `Tests/startup_bench.py`): the editor and the player
  log the time to the first frame and its parts. Only the used icons are in the editor's atlas (`IconRanges.inl`,
  `Tools/gen_icon_ranges.py`), the Scenes panel reads the files in parallel and opens the pictures in the
  background, the player pre-reads the scene's images in parallel: the editor (Showcase3D) 1 094 -> 750 ms.
- **Memory**: the CPU copies of the ImGui atlas are freed and the atlas is smaller - editor RAM 451 -> 325 MB; the
  player logs its memory on exit (`ZAMIN_PLAYER_STATS`), the startup time is in the Statistics panel.
- **Sample check and report**: the 60 FPS requirement by CPU time (a small window, Low) - 8 / 9 samples were within
  16.6 ms, EndlessRunner was not (155K triangles) - with **LODs of the primitives** (a sphere / cylinder / cone that
  is small on the screen uses a simpler copy) 67K triangles, mean 23 -> 15.3 ms;
  [docs/Performance.md](docs/Performance.md) - the heaviest spots from profiler captures, what was fixed, the
  remaining limits.
- **Translations**: 259 new English pairs, terminology (color), the `EditorTranslationKeysComplete` test (every
  translatable label of the editor code has an English text).
- **Fixes after the review**: in background loading the worker thread does not read the asset registry (import
  settings are taken on the main thread at load time), a queued GPU upload holds its texture and GL objects are
  deleted on the main thread only, `Reload` / `Reimport` wait for a load in progress; a background texture that
  could not be read is let go by sprites and tilemaps (not black); prefab and scene pictures are drawn with fully
  loaded assets (`AsyncLoader::Immediate`); `LoadNow` does not decode images twice; `Tests/bench.sh --compare`
  measures a benchmark that looked slow again (`--repeat`); build folders other than `build/` write game modules to
  their own `GameModules/`.
- **Final regression**: gcc Debug / Release, clang, ASan + UBSan (`Tests/sanitize.sh address,undefined`), all the
  test suites - [docs/Quality.md](docs/Quality.md).

## M24 Sample games

2026-11-08 · tasks 461–480 · 18 commits (`5623496` … `37d2916`)

- New sample projects (each with its own `.zproject`, `Assets/` and C++ script module `Source/`, in the root build):
  **Neon Arena** (`Projects/TopDownShooter`: a twin-stick ship, a dash, 5 kinds of enemies, waves, score and combo,
  bonuses), **Zamin Breakout** (`Projects/Breakout`: a paddle, Box2D ball physics, plain / hard / steel / gold /
  bomb bricks, 6 bonuses, 6 levels) and **FPS Arena** (`Projects/FPSArena`: mouse look, sprint and stamina, jump,
  crouch, a jump pad, a parkour course and a lap record).
- In every game: a main menu (a bot plays behind it), a pause menu, a game-over panel, a SaveData record, project
  input actions (keyboard + mouse + gamepad), Uzbek / English texts (localization) and a demo mode (`ZAMIN_DEMO=1` —
  a bot plays, `Demo: ...` lines are written to the log).
- **FPS Arena** gained raycast shooting (the Blaster: ammo, reload, recoil, a beam trail, sparks), targets
  (standing, sliding, pop-up, a flying drone) and a 60-second "Target practice" mode (centre x2, streak, accuracy,
  record).
- Three more samples: **Warehouse Keeper** (`Projects/Sokoban`: 3D Sokoban, 10 levels, undo, a level menu, a BFS
  solver bot), **Silk Road** (`Projects/EndlessRunner`: a 3D endless runner - three lanes, jump, slide, procedural
  obstacles, coins, a magnet and a shield, growing speed) and **Valley Race** (`Projects/Racing`: arcade car
  physics - steering, grip and drift, a circuit, checkpoints, lap time, 3 bot opponents).
- The editor's launcher shows the sample games as cards with pictures: the new `Description` and `Thumbnail` keys
  of `.zproject` (Project settings > General; `ProjectSerializer::ReadSummary`); the pictures are taken from real
  headless screenshots of the games with `Tools/samples/make_thumbnails.py`.
- All the assets are made by code: `Tools/samples/gen_*.py` (the shared `samplekit.py`) writes the textures, sprite
  atlases, normal maps, `.obj` track meshes, WAV sounds and music, the scene and project files
  ([Tools/samples/README.md](Tools/samples/README.md)). The scenes are compact JSON (a list of numbers on one line).
  The assets of each game are under 2 MiB (Valley Race went from 2.2 MB down to 1.9 MiB).
- Each sample (all nine) has a `README.md`: controls, gameplay, the features shown, a tour of the code, assets and
  tests.
- Tests of the sample games (ctest label `samples`): `Tests/samples_test.py` runs every game headless in
  `ZaminPlayer` and checks four kinds of cases:
  - demo: a bot plays and the log shows a result (score, wave, level, lap, distance, undo);
  - menus: `ZAMIN_PLAYER_INPUT` goes through the main menu → game → pause → continue → main menu flow, and in some
    games the results panel opens too;
  - smoke: the older samples start;
  - in every run: the exit code, no error in the log, the script module loaded, the picture is not a single color.

  `Tests/samples_assets.py` (`SampleAssets`) checks the budget, `.zmeta`, PNG / WAV and references, and with
  `--regen` compares the generator's output byte for byte.
- Engine: `Time::SetCaptureFrameRate` / `ZAMIN_CAPTURE_FPS` — the game clock is fixed (every frame exactly 1/N s),
  so the tests pass the same way on every machine. `Input::SimulateKey` — polling the keyboard does not clear a
  simulated key. The player's `ZAMIN_PLAYER_INPUT` script really holds a key down with it and applies the `hold=` /
  `release=` actions.
- Menus: `Menu: ...` is written to the log for the panels of every game. Fixes:
  - in the main menu of Silk Road and Valley Race "Play" stayed unselected; now it starts with Enter / A;
  - Valley Race can be paused during the start countdown too;
  - Neon Arena plays a sound when the game ends;
  - the Silk Road bot computes the jump point from the speed and the length of the obstacle.
- Records: `SaveData::SubmitRecord(key, result[, RecordOrder::Lower])` and `IsNewRecord` — written when the result
  is better. Six games save their record with it: when the game ends, when leaving from the pause, when restarting
  and when the game is closed too (Valley Race — every lap). `Records: ...` / `New record: ...` are written to the
  log; with `ZAMIN_DEMO_RECORDS=1` the demo's result becomes a record too. `samples_test.py` checks after every demo
  that the record was written to the SaveData file and is read on the next run.
- Control hints: `Input::GetActiveDevice` (the device used last, `Input device: ...` on a switch),
  `Input::GetBindingText`, `Input::ExpandBindings` (`[Jump]`, `[Look|Mouse]`, `[kb:...]`, `[pad:...]`) and the
  **Control hints** (`InputHints`) checkbox of the text component: the text shows the keys of the input map and is
  updated when the device changes; the key names use the `input.<id>` keys of the language files. The main menus of
  the six games work this way. The player's `ZAMIN_PLAYER_INPUT` presses a simulated gamepad too (`pad=A`,
  `padhold=`, `stick=LeftX,0.8`); the `gamepad` cases of `samples_test.py` play the six games with the gamepad only,
  `samples_assets.py` checks the input map (a keyboard and a gamepad binding for every action, scripts read only
  from the map).
- Export: `Tests/samples_export.py` (ctest `SampleExports`) exports the nine samples with the editor
  (`export_test.sh`) and plays the exported games with `samples_test.py --exported`. The bug it found: Neon Arena
  and Zamin Breakout call sounds by their short name (`Sfx("hit")`), and export dropped them as unused — the
  exported game had no sound. `Export.AlwaysInclude: ["Audio/*.wav"]` was added to the two projects, and
  `samples_assets.py` now checks it.
- [docs/Samples.md](docs/Samples.md) — the gallery of the sample games (pictures by `Tools/samples/make_gallery.py`),
  records, controls, tests, export and performance.
- Fixes after the review: the editor's launcher shows the recent scenes and projects before the sample cards again
  (with a history the cards are on one row, with **Show all**); in Warehouse Keeper "Play" opens the player's level,
  not the level of the bot behind the main menu, and presses during the step animation are queued (the
  `Sokoban/menuwait` case of `samples_test.py`); the Silk Road magnet does not depend on the frame rate; Neon Arena
  switches to mouse aiming with the mouse button of "Fire"; the hints of `TextComponent` are updated after an empty
  `Text` too; Project settings > General sees a change of the description and the picture; a dark plate
  (`samplekit.ui_backdrop`) under the tagline and the control hints of four games' main menus, the Breakout hints
  inside the field; clang warnings (unused fields) removed.
- Performance: `Tests/samples_bench.py` (Release, llvmpipe) — frame time, the slowest frame, the number of
  entities, the CPU time of the game code, budgets; the player's `--benchmark` logs the profile of the slowest frame
  and `ZAMIN_PLAYER_STATS` the scene of the last frame, the post-processing passes are separate in the profiler.
  The hitches found were fixed: text is drawn in `Renderer2D` in its own batch with a single-sampler shader (a new
  font atlas no longer makes the driver recompile the 16-slot sprite shader — the slowest frame in Breakout
  2993 → 141 ms), up to 16 font atlases are kept, SSAO reconstructs the view position without a matrix inverse.

## M23 Documentation

2026-11-08 · tasks 441–460 · 10 commits (`a95a849` … `0ecc1ee`)

- The files of `docs/` moved to one naming scheme (PascalCase: `AI.md`, `Animation.md`, `Core.md`, `Prefabs.md`,
  `ProjectSettings.md`, `Runtime.md`, `Scenes.md`, `Testing.md` ...); all links and the comments in the code were
  updated.
- New guides: [Scripting](docs/Scripting.md) (all the public functions of `ScriptableEntity`),
  [Components](docs/Components.md) (79 components; the field tables are generated from the source by
  `Tests/docs_components.py`), [Editor](docs/Editor.md), the [2D](docs/Tutorial-2D.md) and [3D](docs/Tutorial-3D.md)
  first-game tutorials (done in the editor, checked in the player and in an export), [Physics](docs/Physics.md),
  [Rendering](docs/Rendering.md), [UI](docs/UI.md), [Audio](docs/Audio.md), [Architecture](docs/Architecture.md),
  [BuildAndExport](docs/BuildAndExport.md), [FAQ](docs/FAQ.md); [Animation](docs/Animation.md) was extended.
- API reference: the `Doxyfile` (output in `build/docs`, the `docs` target in CMake) and Doxygen comments in the
  main headers (`Application`, `Entity`, `Scene`, `ScriptableEntity`, `SceneManager`, `Renderer2D` / `Renderer3D`,
  `AudioEngine`, `PhysicsWorld3D`, `Project` and the main components).
- Documentation checks: `Tests/docs_check.py` (ctest `DocsCheck`: links and anchors, components, the script API,
  player options, the messages of the FAQ in the source, CMake options, the CHANGELOG, the documentation index,
  image sizes) and `Tests/docs_snippets.py` (ctest `DocsSnippets`: the whole script classes of the documentation
  compile).
- The bugs the checks found were fixed: the missing OGG decoder (the documentation and the comment of
  `AudioSourceComponent::Path`), a wrong sample scene name, a `GetTransform()` that scripts do not have, examples
  that gave warnings.
- [CONTRIBUTING.md](CONTRIBUTING.md), this CHANGELOG, the [documentation index](docs/README.md); the README became
  a short front page (the full feature list moved to [docs/Features.md](docs/Features.md)); headless editor / player
  screenshots in the guides.

## M22 Quality and tests

2026-11-08 · tasks 421–440 · 16 commits (`f5c652c` … `9cdfff1`)

- Sanitizer builds: `ZAMIN_SANITIZE=address|undefined|leak|thread`, the presets of `CMakePresets.json`,
  `Tests/sanitize.sh` (the unit tests; with `--smoke` 3 games and the editor). ASan found a heap-use-after-free in
  the audio mixer (the children of a deleted group); Clang UBSan — the miniaudio implementation moved to its own TU.
- Our targets are free of warnings with `-Wall -Wextra -Wpedantic` on GCC (Debug / Release) and Clang.
- The rendering regression test in CI and with a local script (`Tests/render_tests.sh`), the editor smoke test
  (`ZAMIN_EDITOR_OPEN_ALL_PANELS`), the script hot reload test, the export test (the exported game with a
  screenshot), the physics determinism test (Box2D and Jolt bit for bit the same), the render benchmark (10 000
  sprites, 1 000 meshes).
- Test framework: a filter by name (glob, excluding with `-`), `--list`, a timing report, JSON and JUnit reports,
  `--fail-fast`. `ZaminBench --ecs` and an extended `--serialize`, `Tests/bench.sh --compare` (the quadratic search
  in the `DestroyEntityDeferred` queue was fixed).
- Code coverage (`ZAMIN_COVERAGE`, `Tests/coverage.sh`, a report by module), `.clang-format` and
  `Tests/format_check.sh` (changed lines only), the `sanitizers`, `format` and `coverage` jobs in CI and the game
  build artifact (`Tests/package_games.sh`).
- [docs/Testing.md](docs/Testing.md) (all the tests, the catalogue of regression tests) and
  [docs/Quality.md](docs/Quality.md) (the measured results).
- Fixes: `Scene::Copy` copies the components in hierarchy order (the order of the scripts on Play in the editor is
  the same as in an exported game), the script module copies of dead processes are cleaned up.

## M21 Prefabs and serialization II

2026-11-07 – 2026-11-08 · tasks 401–420 · 22 commits (`1d18e96` … `bf6c809`)

- Prefab instances are linked to the prefab (`PrefabLinkComponent`): overrides are marked in the inspector, Apply /
  Revert at every level, unlinking, nested prefabs (`PrefabDatabase`, `PrefabUtility`, `PrefabOverrides`).
- Prefab mode (separate editing: a breadcrumb, Save / Close, nested levels), prefab variants, prefab thumbnails in
  the content browser, dragging several prefabs in together.
- `EntityRef` references are remapped to the new copy on duplication / in a prefab; scene format v5 and the
  migration chain; partial recovery of a broken scene (`SceneRecovery`).
- The serialization fuzz test (`SerializationFuzz`), `PrefabCache` (a prefab file is read once) and
  `ZaminBench --serialize --prefabs`.
- Prefab hot reload (a file changed outside is carried over to the instances), the clipboard format is the same as
  a prefab, the prefab check on export (`PrefabExport::Prepare`, rules R1–R10), [docs/Prefabs.md](docs/Prefabs.md).

## M20 Navigation and AI

2026-11-07 · tasks 381–400 · 18 commits (`01667d6` … `764a9ab`)

- The AI module: NavGrid (cell cost, height, erosion) and A* (a binary heap, partial paths), path smoothing;
  `NavGrid2DComponent` (from tilemaps and colliders), `NavGrid3DComponent` (the floor by rays), `NavAgentComponent`.
- Dynamic obstacles (`NavObstacleComponent`, repathing), steering behaviours and obstacle avoidance with rays, the
  AI state machine, `SightSensorComponent` (a view cone and occluders), `PatrolPathComponent`, `FormationComponent`
  (line, column, wedge, circle), a minimal behavior tree.
- Navigation debug drawing (Gizmos > Navigation in the editor, `--debug-nav` in the player), nav paths in parallel
  on the job system, `ZaminBench --nav`, saving the bake result in a `.znav` file.
- Samples: AI3D, Squad3D (Showcase3D), Chase2D (Platformer2D), the island guard of Adventure3D;
  [docs/AI.md](docs/AI.md).

## M19 Math and core

2026-11-07 · tasks 361–380 · 12 commits (`ffc14bd` … `70bbb3b`)

- The noise module (Perlin, Simplex, Value, fBm, ridged, turbulence), the `AnimationCurve` type (script field,
  scene file, inspector), splines (`SplineComponent`, `SplineFollowerComponent`, the editor gizmo), color utilities.
- Math helpers (`Remap`, `InverseLerp`, `SmoothDamp`, `MoveTowards`, angles) and quaternions (`LookRotation`,
  `FromToRotation`, `AngleAxis` ...), `Math/Geometry.h` (AABB, sphere, ray, plane, intersections).
- The job system (`JobSystem`, `ParallelFor`; `--jobs`, `ZAMIN_JOBS`) — particles and animator poses on worker
  threads; memory statistics (`MemoryStats`).
- Log levels (per logger, `--log-level`, `ZAMIN_LOG_LEVEL`), asserts with messages (`ZM_ASSERT`, `ZM_VERIFY`),
  `Stopwatch` / `ScopedTimer`, `StringUtils`, file system helpers, `Scene::ScreenPointToRay` and `GetMouseRay` in
  scripts; the Splines sample scene, [docs/Core.md](docs/Core.md).

## M18 Runtime player

2026-11-07 · tasks 341–360 · 12 commits (`1fb9950` … `16cedfc`)

- The player's window settings with an order of precedence (command line > what the player saved > the project;
  `PlayerLaunchSettings::Resolve`), F11 / Alt+Enter fullscreen, the FPS limit (`FramePacer`, `--fps`), a splash
  screen, the command line (`--help`).
- The player's log file (`LogFile`, `latest.log`, `--log-file`), the crash handler (`CrashHandler`: signals, a
  report, a dialog), the `Cursor` API for scripts, window resizing and letterboxing, pause on focus loss, gamma and
  brightness.
- Export: unused assets are left out (`ExportAssets::Plan`), the script module is built in Release and stripped, a
  relocatable `.desktop` and 16…256 px icons, the export report dialog (`export-report.json` / `.txt`).
- The headless performance test (`--benchmark N`), the automatic export test, a game menu sample
  (`Prefabs/GameMenu.zprefab`), version information, [docs/Runtime.md](docs/Runtime.md).

## M17 Project settings

2026-11-07 · tasks 321–340 · 10 commits (`d845846` … `d72dd56`)

- The project settings as a window split into sections (with search): the input map, tags and layers, presets of
  the physics layers, quality levels (Low … Ultra), the player window, the game icon, company / product / version,
  the start and build scenes, a versioned `.zproject`.
- Graphics context settings (OpenGL version, MSAA, sRGB, debug context; `--gl`, `--msaa`, `--gl-debug`, `--srgb`),
  time settings and the `Time` API, default gravity, audio defaults.
- Localization: `Assets/Localization/<language>.json` (nested keys, plural forms), the script API, a key in the
  text component, a table in the editor; Platformer2D in three languages.
- The language of the editor's interface (Uzbek / English, `EditorText::Tr`),
  [docs/ProjectSettings.md](docs/ProjectSettings.md).

## M16 Editor II

2026-11-06 – 2026-11-07 · tasks 301–320 · 9 commits (`4195bb4` … `85f8c51`)

- A color tint of the editor in play mode, size presets of the game view (letterbox), search in the console (text /
  regex) and collapsing identical messages, the Settings window (accent color, font size, camera defaults).
- The keyboard shortcut table (rebinding, conflicts), autosave and recovery, recent scenes, the undo history window
  and undoing the selection.
- Window layouts (Default, 2D, Animation, 4 views and your own), additional scene views, orthographic axis views
  (numpad), the editor camera settings, entity names in the viewport.
- The scene statistics window, opening code in an external editor, the compile errors window (GCC / Clang / linker /
  CMake output is parsed), fewer frames while idle.

## M15 Scene management

2026-11-06 · tasks 281–300 · 15 commits (`8e40f55` … `58cc9bc`)

- `SceneManager`: additive scenes, `DontDestroyOnLoad`, background loading (`LoadSceneAsync`), fade transitions; the
  build scene list and loading by index (`LoadNextScene`, `ReloadScene`), the player's `--scene <index>`.
- Scene events (`OnSceneLoaded` / `OnSceneUnloaded` / `OnActiveSceneChanged`), name / tag indices, the load errors
  window, a stable file order, the scene format version and migration.
- Scene metadata (description, author, tags, picture) and the Scenes window of the editor; global state
  (`GameState`) and services (`Services`); the load time by stage in the profiler.
- Faster serialization and a binary cache (`.zsceneb`) for large scenes, sub-scenes (`SubSceneComponent`); the
  menu → loading screen → level flow in Platformer2D, [docs/Scenes.md](docs/Scenes.md).

## M14 Particles II

2026-11-06 · tasks 261–280 · 7 commits (`e09b523` … `9abd564`)

- The particle simulation in a module of its own (`ParticleSystem`): a multi-stop color gradient, a size curve,
  velocity over lifetime, texture sheet animation, cone / edge shapes.
- Emission from a mesh surface, sub-emitters, collision, noise (turbulence), trails.
- GPU instancing, sorting of transparent particles, prewarm, a burst table, simulation speed / duration / delay /
  stop action.
- A library of ready-made effects (`.zparticle`), weather around the camera (rain, snow), inspector modules; the
  ParticlesII–IV sample scenes.

## M13 Animation II

2026-11-06 · tasks 241–260 · 16 commits (`009d765` … `6c68a90`)

- Property animation clips (`.zanim`) and `AnimationPlayerComponent`, animation events (`OnAnimationEvent`), root
  motion; the Animation window (timeline, dope sheet, curves, record mode).
- Animator: the 1D blend tree, layers (avatar mask, override / additive), the Animator graph window, the live state
  in the inspector; sprite animation clips (`.zsanim`).
- Previewing a skeletal clip in the editor (scrub), `BoneAttachmentComponent`, `FootstepsComponent`, trimming and
  splitting clips, glTF morph targets, several skins in one glTF.
- Animation caching (the pose cache, culling off screen), tests, the Adventure3D gate sample,
  [docs/Animation.md](docs/Animation.md).

## M12 UI system

2026-11-06 · tasks 221–240 · 14 commits (`59d32a6` … `dbc2359`)

- UI widgets: Image, Slider, Toggle, Progress Bar, Input Field; the UI hierarchy, stretch anchors and the pivot,
  Canvas scaling, layout groups (row / column / grid).
- UI events (`OnPointerEnter` / `Exit` / `Down` / `Up` / `Click`), keyboard and gamepad navigation.
- Text: font atlases per size, alignment, word wrapping, overflow modes; UI animations (`TweenUI`, `UIScaleTo`,
  `UIFadeTo` ...).
- Selecting by the UI rectangle and the rect gizmo in the editor; UI Mask and Scroll View; a pause menu sample and
  the game time scale.

## M11 Audio

2026-11-06 · tasks 201–220 · 13 commits (`b7e1206` … `adeed7d`)

- Audio mixer groups (Master / Music / SFX / UI and the project's own: fader, mute, solo, level meter), the Audio
  Mixer window, `AudioListenerComponent`, music crossfade, streaming.
- Volume / pitch variation, the voice limit (priority), the Audio Source script API, the Doppler effect, audio clip
  import settings, fades, filters.
- The audio profiler, the waveform in the asset inspector (zoom, scrub, loop range), the directional cone for 3D
  sound, `AmbientZoneComponent`, the `OnSoundFinished` callback; the Audio sample scene.

## M10 3D physics II

2026-11-05 – 2026-11-06 · tasks 181–200 · 15 commits (`c92e002` … `a06d581`)

- 3D joints: Fixed, Hinge, Distance, Slider, Cone (breaking and `OnJointBreak3D`), editing the anchors in the
  viewport.
- Mesh Collider 3D, 3D collision layers (the matrix shared with 2D), overlap and shape cast queries (`Raycast3DAll`,
  `SphereCast3D` ...), CCD, the 3D sleep API, 3D physics materials (`.zphysmat`).
- The physics debug view: contact points (normal, depth, impulse), joints, velocities.
- Samples: Queries3D, Physics3D, Ragdoll3D, PhysicsDebug3D, Joints3D.

## M09 2D physics II

2026-11-05 · tasks 161–180 · 16 commits (`4208631` … `262f0a0`)

- 2D physics was split out into `PhysicsWorld2D`; 2D joints (Distance, Revolute, Prismatic, Weld, Wheel), breaking
  and `OnJointBreak`.
- Polygon / Edge Collider 2D (editing the points in the viewport), the physics material asset (`.zphysmat`), 2D
  collision layers, Platform / Area / Buoyancy Effector 2D.
- `OverlapCircle2D` / `OverlapBox2D` / `OverlapPoint2D`, `Raycast2DAll`; Box2D sub-steps and sleep settings.
- Samples: Joints2D, Shapes2D, Effectors2D, Ragdoll2D.

## M08 2D improvements

2026-11-05 · tasks 141–160 · 17 commits (`4c05130` … `c1a688c`)

- The sprite editor and the sprite atlas (named frames in `.zmeta`), 9-slice and tiled sprites, sorting layers,
  parallax.
- `Camera2DFollowComponent` and camera shake (`ShakeCamera`), tilemap layers, auto-tile rules, painting tools and
  the palette, tile properties (collision, one-way, animated tiles).
- Sprite flash and outline, color tint animation (`TintAnimationComponent`), 2D lighting (`Light2DComponent`), the
  pixel-perfect camera, sorting by Y; the Tilemap2D and TopDown2D samples.

## M07 Debug draw and visualization

2026-11-05 · tasks 121–140 · 8 commits (`5deeafd` … `6418441`)

- The `DebugDraw` API (line, ray, arrow, box, sphere, circle, path, text; color, duration, depth test).
- Editor gizmos: the camera frustum, the light direction, 3D audio distances, the gizmo size, the shader-based
  selection outline, bounds (bounding box), skeleton bones, vertex normals.
- The viewport statistics overlay (FPS graph, frame time, draw calls, culling).

## M06 Rendering I

2026-11-05 · tasks 101–120 · 7 commits (`a9e3ae6` … `df7b5ae`)

- The spot light, up to 32 point + spot lights, FXAA, the render scale, auto exposure.
- Wireframe and the debug views (lighting only, normals, albedo, roughness, metallic), mesh and 2D frustum culling,
  GPU instancing, render statistics, shadow quality settings.
- Several suns, the sky gradient and the sun disc, chromatic aberration, film grain, bloom tint and lens dirt; the
  rendering regression test (`ZaminRenderTests`).

## M05 Materials (asset)

2026-11-05 · tasks 081–100 · 9 commits (`ebb68c7` … `7210b63`)

- Material assets (`.zmat`: shader, blending, alpha cutoff, double-sided, PBR values, textures by UUID),
  `MaterialAsset` and `MaterialLibrary` (a cache, reloading in place).
- Surface types: transparent (sorted back to front), cutout, double-sided; the priority of transparents.
- Dragging a material onto the viewport / hierarchy, a new material in the content browser, exporting glTF
  materials to `.zmat`, material instances in scripts (`GetMaterial` / `GetSharedMaterial`), the library of default
  materials.

## M04 Asset system

2026-11-05 · tasks 061–080 · 16 commits (`847d99e` … `c8a6ee0`)

- The asset module: `AssetHandle` with a UUID, `.zmeta` files (UUID, type, import settings), `AssetRegistry`, the
  file watcher (inotify) and reloading images / fonts / HDRIs / models / materials in place.
- Asset references in scene and prefab files by UUID (a moved file is found), the registry cache
  (`.zamin/AssetRegistry.json`, `AssetRegistry.zreg` in an export).
- The asset inspector (image, model and audio previews and import settings), the index of usages, unused assets, a
  warning before deleting, import errors (`AssetImportLog`).
- Search by the full path and a thumbnail cache in the content browser.

## M03 Active/inactive entities

2026-11-04 – 2026-11-05 · tasks 041–060 · 5 commits (`3c48c13` … `b8f593a`)

- `TagComponent::Active` and activity along the hierarchy: an inactive entity is not drawn, is taken out of physics
  and its script gets `OnDisable`; `SetActive`, `IsActive`, `IsActiveInHierarchy`, `IsActiveAndEnabled` in scripts.
- Particles, audio, the Animator, UI buttons, cameras, lights, tilemap collision and the Character Controller stop
  on inactive entities; prefab instances keep the active state; `Alt+Shift+A` in the editor.

## M02 Editor UX I

2026-11-04 · tasks 021–040 · 5 commits (`224ea5a` … `42d17b3`)

- Multi-selection (`Ctrl` / `Shift`), reordering by dragging in the hierarchy, the Transform menu (reset / copy /
  paste).
- Snapping and grid settings, camera bookmarks (`Ctrl+1..5` / `1..5`), `Shift+F`, a copy with `Alt`+drag.
- The order of the components in the inspector and copy / paste, the eye and the lock in the hierarchy (`H` /
  `Alt+H`).
- Content browser: moving by dragging onto a folder (references are updated), the list view, the type filter,
  importing from outside; the status bar.

## M01 Scripting and gameplay API

2026-11-04 · tasks 001–020 · 6 commits (`12d1b95` … `dda0c61`)

- The 500-task plan ([docs/TASKS.md](docs/TASKS.md)); `EntityRef` fields and their inspector, timers (`Invoke`,
  `InvokeRepeating`) and tweens.
- The input action map (in the project settings), `Input::IsActionPressed` / `IsActionJustPressed` / `GetAxis`, the
  key state between frames, `SaveData`.
- The `Random` API (PCG32), tags, messages and the event bus (`SendMessage`, `Broadcast`, `Emit`), hierarchy
  queries, the `FindEntity` cache.
- The script life cycle (`OnEnable` / `OnStart` / `OnDisable`), `OnTriggerBegin` / `OnTriggerEnd`, field attributes
  (`ZM_FIELD_ENUM`, `ZM_FIELD_COLOR`, `ZM_FIELD_RANGE`, `.Tooltip`), new-script templates.

## M00 The first version

2026-11-04 · 13 commits (`62eaca8` … `1c8492e`)

- The first complete version for Linux: the editor, the 2D / 3D renderer, 2D physics (Box2D), audio, C++ scripts and
  hot reload, export.
- The hierarchy, prefabs, Undo / Redo, 3D physics (Jolt), sprite animation; the particle system, post-processing
  (bloom), screen UI and buttons.
- The HDR pipeline, glTF models, normal maps, the tilemap, 3D sound; skeletal animation, the Animator, the CPU
  profiler.
- Character Controller 3D, animation crossfade and the Adventure3D game; cascaded shadow maps and fog, SSAO, the
  animation state machine, the HDRI sky and IBL.
