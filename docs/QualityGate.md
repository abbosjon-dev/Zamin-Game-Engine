# The final quality gate (P8)

The P8 row of the roadmap ([TASKS.md](TASKS.md)): long sessions, resource leaks, recovery and fuzzing, and a stable
frame time in the reference scenes. This page is how each gate works, how to run it, and what it measured on this
computer. Earlier measurements of the same kind are in [Quality.md](Quality.md); the test list is in
[Testing.md](Testing.md).

**Where it was measured:** one Linux container: 4 vCPU (Intel Xeon @ 2.10 GHz), 15 GB RAM, Ubuntu 24.04, GCC 13.3.
There is **no GPU**. Mesa 25.2 **llvmpipe** (LLVM 20.1.2, 256 bits) is the software rasterizer, running under Xvfb.
On llvmpipe the "GPU" work (vertex and pixel shaders, shadow maps, post effects) runs on the same four cores as the
engine. Every frame time below is an llvmpipe frame time, not a GPU frame time. A physical GPU is not measured
(see [What is left](#what-is-left)).

| Gate | Run it | ctest | Time |
|---|---|---|---|
| Long sessions | `python3 Tests/soak.py --gate --minutes 1 --parallel` (long: `ZAMIN_SOAK_MINUTES=12 python3 Tests/soak.py --gate --jobs 5`) | `SoakGate` (`soak;gui;slow`, Debug `build/`) | ~13 minutes (long: ~30 minutes) |
| Leak checks | `Tests/sanitize.sh address --no-build` (`--smoke`, `--editor-smoke`), `Tests/soak.py --build build-asan --sanitizer` | - (by hand, `build-asan`) | 10-40 minutes |
| File format fuzzing | `./build/bin/ZaminTests --filter 'FormatFuzz*'`, long: `python3 Tests/fuzz.py --seconds 60` | `FormatFuzz` (`fuzz`) | ~2 minutes (long: ~35 minutes) |
| Stable frame time | `python3 Tests/frame_time_gate.py --build build-release --compare Tests/Baselines/frametime-release.json` | `FrameTimeGate` (`perf;gui;slow`, Release builds only) | ~13 minutes |

## Long sessions

`Tests/soak.py --gate` ([Testing.md](Testing.md#5b-long-session-soak---testssoakpy)) runs the slices and the samples
twice: in the player for a set time and in the editor under a scripted session. Every process samples itself every few
seconds (`ZAMIN_SOAK_SECONDS` / `ZAMIN_SOAK_FILE`, `Zamin/Core/SoakStats.h`): resident memory, the heap in use, the
engine's GL objects by kind (textures, buffers, vertex arrays, framebuffers, programs, queries, syncs), file
descriptors, threads, the active scene's entities and the frame-time percentiles.

| Scenario | What runs |
|---|---|
| player LanternKeeper, BeaconPass | the slices' demo pilots (`ZAMIN_DEMO=1`) on a fixed game clock: menu, levels, victory, menu; scene changes, saves, the hero's transfer document |
| player Brookside2D, Brookside3D | the content samples: the camera's path over the tilemap / the orbit over terrain, foliage and PBR props |
| player NightCity | the fly-through, with scripted keys sent by `xdotool` every 3 s: O (occlusion culling), L (cluster heatmap), B (occlusion boxes), H (lamp shadows), Space (stop / go), each twice; the O and H presses must reach the game's log |
| editor (the same five projects) | `ZAMIN_EDITOR_SOAK` cycles (`Editor/src/EditorSoakTest.cpp`): every window of the Window menu, the visual script profiler, the Plugins / Network / World streaming / Texture residency / World partition panels and every extra scene view opened together, then put back; an entity moved and duplicated, undone, redone and undone again; Play / Stop; the toolbar's Play and Stop buttons clicked by the test; the C++ module hot reloaded (Night City); an image reimported; prefab mode, the code editor, a visual graph; save and autosave; **the saved scene opened again from its file** (the same number of entities must come back); another scene of the project, then back |

A leak is judged by slope. A least-squares line is fitted through the samples after the warm-up (20 % of the run, at
least 20 s, at least 60 s in a run under 10 minutes). The thresholds are those of
[Quality.md](Quality.md#long-sessions---method):
- resident memory: 12 MiB/h **and** 8 MiB over the window;
- heap: 6 MiB/h and 4 MiB;
- GL objects: 30 /h and 8, **for the total and for each kind on its own**, so a leak of textures cannot hide behind
  buffers that are freed;
- descriptors and threads: a step of more than 2;
- entities: growth above 50, or above 20 % of the scene's median, while one scene (and one level of it) stays open.
  Breakout rebuilds its level inside one scene: it clears the field and instantiates the next layout's 62-91 bricks,
  two entities each, so its count is a sawtooth. A single slope over that window measured only where the window began
  and ended in it: the first gate run failed the ctest `Soak` with "entities in Breakout grow 110" (102 at the end of
  level 2, 272 at the start of level 4, 91 bricks). It was not a leak: `ClearField` destroys every ball, brick, power-up
  and effect. Such a game is now judged per level (`PLAYER_PHASES` in `Tests/soak.py`: the log line that starts a
  level), and across levels by a floor the game logs two frames after each level is built: its entities outside the
  Bricks parent (paddle, walls, HUD, camera), which anything a level left behind would raise. That floor may rise by at
  most 10 over the run;
- frame p95: the last third over 1.5x the first third + 5 ms.

A run under 10 minutes is a smoke run: its growth floors are tripled. Any of these also fails the run:
- a crash, or a crash report;
- an ERROR / CRITICAL / assertion line in a log;
- a missed click;
- a scripted key that did not arrive.

- **Short (ctest `SoakGate`, `soak;gui;slow`):** `--gate --minutes 1 --parallel`. Each player scenario runs for
  1 minute and each editor scenario for 2 minutes (the editor samples once a cycle). The player runs next to the editor,
  and the editor has an X server of its own: a player window over its toolbar would take its clicks. It takes about
  13 minutes.
- **Long:** `ZAMIN_SOAK_MINUTES=12 python3 Tests/soak.py --gate --jobs 5`. Each scenario runs for 12 minutes, five at a
  time, so the run takes about 30 minutes. `ZAMIN_SOAK_MINUTES` also works with the ctest entry.

### Long sessions - results

**The long run** (2026-12-03, Debug `build/`, llvmpipe, Xvfb): `ZAMIN_SOAK_MINUTES=12 Tests/soak.py --gate --jobs 5
--interval 10`. The five players ran together for 12 minutes, then the five editors together, each on an X server of
its own. The whole run took 26 minutes. Five processes shared four cores, so the frame times below are those of a loaded
machine; the leak gates do not depend on them. The steady window is the last ~9.5 minutes of each run.

| Scenario | Samples | RSS over the window, slope | Heap slope | GL objects (worst kind's slope) | fds / threads | Entities (per scene) | What it did |
|---|---|---|---|---|---|---|---|
| player LanternKeeper | 71 | 344.3 -> 345.9 MiB, +2.1 MiB/h | +0.6 MiB/h | 95 -> 96 (textures +1.9 /h) | 11-12 / 19 | Orchards 211, Crypt 224: flat | 14 scene changes, 52 saves, 5 transfer loads |
| player BeaconPass | 71 | 301.3 -> 308.0 MiB, +34.5 MiB/h | +8.2 MiB/h | 509 -> 511 (textures +4.9 /h) | 11-12 / 22 | Pass 377: flat | 7 scene changes, 27 checkpoint saves |
| player Brookside2D | 72 | 301.1 -> 301.1 MiB, 0.0 MiB/h | +0.1 MiB/h | 129 -> 129 | 10 / 19 | 44: flat | the camera path, 12 minutes |
| player Brookside3D | 71 | 316.4 -> 316.4 MiB, 0.0 MiB/h | -1.4 MiB/h | 241 -> 241 | 10 / 19 | 27: flat | the orbit, 12 minutes |
| player NightCity | 71 | 333.3 -> 333.1 MiB, +10.9 MiB/h | +11.8 MiB/h | 184 -> 186 (buffers +2.3 /h) | 10 / 19 | 5 545: flat | 231 scripted keys (O / L / B / H / Space), all logged ones arrived |
| editor LanternKeeper | 16 | 450.7 -> 457.7 MiB, +41.8 MiB/h | +0.2 MiB/h | 314 -> 314 | 13 / 23 | Menu 57: flat | 16 cycles: 16 Play / Stop + 16 clicked, 16 reimports, 16 saves + reopens, panels, scene switches |
| editor BeaconPass | 7 | 484.0 -> 489.8 MiB, +44.4 MiB/h | -4.0 MiB/h | 779 -> 779 | 13 / 23 | Menu 278: flat | 7 cycles (~110 s each next to four other editors) |
| editor NightCity | 18 | 432.4 -> 436.0 MiB, +22.4 MiB/h | +17.7 MiB/h | 385 -> 385 | 13 / 23 | City 2 (built at Play): flat | 18 cycles, 18 hot reloads of the C++ module |
| editor Brookside2D | 22 | 405.9 -> 405.9 MiB, +0.1 MiB/h | +0.2 MiB/h | 335 -> 335 | 13 / 23 | 44: flat | 22 cycles |
| editor Brookside3D | 10 | 418.8 -> 422.4 MiB, +26.0 MiB/h | +4.6 MiB/h | 481 -> 481 | 13 / 23 | 27: flat | 10 cycles |

**All 10 scenarios passed.** Over the whole run there was:
- no GL object leak of any kind: the largest per-kind slope was BeaconPass's textures, +2 objects over the window,
  where the limit is 8;
- no descriptor or thread step, and no entity growth;
- no crash, no error line and no missed click;
- every saved scene reopened with the same entities.

Five RSS slopes are over the 12 MiB/h line: BeaconPass's player, and the LanternKeeper, BeaconPass, NightCity and
Brookside3D editors. Each one passed only because its growth over the window stayed under the 8 MiB floor (at most
+7.1 MiB). In all of them except the NightCity editor the heap stayed flat while RSS rose. That is the same shape as
BeaconPass's earlier 40-minute run ([Quality.md](Quality.md#long-sessions---results)): new shader variants and driver
memory in the first minutes, then a plateau. A 12-minute run cannot tell a plateau from a slow leak, so the longer runs
are listed as left. The NightCity editor's heap (+17.7 MiB/h, 2.8 MiB over the window, floor 4 MiB) comes with its
18 hot reloads of the game's C++ module. It is a candidate for the 60-minute run. Plots:
`soak-player-<game>.png` / `soak-editor-<project>.png`.

**The short run** (ctest `SoakGate`, 1 / 2 minutes a scenario, the player next to the editor): 10 of 10 passed in
~12 minutes after two fixes to the test. Before them it failed:
- the player windows sat on the editor's screen and took its Play clicks, so the editor now has an X server of its own;
- the Night City key check counted keys that write no log line, so only O and H presses are counted now.

## Leak checks

Measured on 2026-12-03 with `build-asan` (`-DZAMIN_SANITIZE=address`, Debug; ASan with LeakSanitizer at exit,
`Tests/sanitize.sh`'s options; llvmpipe under Xvfb).

| Run | Command | Result |
|---|---|---|
| unit tests | `Tests/sanitize.sh address --no-build` (all 1 604, slow ones too) | 0 sanitizer reports, 0 leaks; one test failed on its own assumption (below) |
| smoke runs | `--smoke`: five sample players, the editor, the residency GPU test | clean |
| editor smoke test | `--editor-smoke`: every window, menu, popup and inspector of Showcase3D (232 steps) and Platformer2D (274 steps) | clean, 0 GL / ImGui errors |
| player sessions | `Tests/soak.py --build build-asan --sanitizer --gate --only player --games LanternKeeper,NightCity,BeaconPass --minutes 4` | clean after one driver suppression |

What the checks found:
- **A use-after-free in a test** (`AtlasPackerBleedAndMipSafety`): it kept a reference to a placement across a second
  `Pack`, which reallocates the vector. The test now re-reads it.
- **A deep-nesting slowdown and crash** (`FormatFuzzProject` took 11 s under ASan): see
  [the fuzzing findings](#fuzzing-the-file-formats). The JSON readers now refuse more than 512 levels.
- **`CrashHandlerReports` failed in the sanitizer build:** `WriteReport` now goes through an internal writer, so its
  named frame is the third line of the backtrace there. The test looks at three lines now.
- **Night City's player leaked 2 x 56 bytes at exit**: indirect `calloc` blocks under 18 frames of the unloaded Mesa
  driver, called from `glDrawElementsInstanced` (the shadow casters' instanced draw). It is the same llvmpipe 25.2.8
  JIT retention already suppressed for `DrawIndexed` and `DrawArrays`; the wrapper only binds a VAO and calls GL. It is
  suppressed by that one function name, with the evidence, in `Tests/sanitizers/lsan.supp`. The repeat run of Night
  City and Beacon Pass was clean.

No leak in Zamin's own code was found. In an ASan build RSS means little (the allocator's quarantine holds freed
memory), so the sanitizer sessions only gate reports, GL objects, descriptors and threads: all flat.

## Fuzzing the file formats

`Tests/FormatFuzzTests.cpp` has one test per file format that the earlier fuzz tests did not cover.
`SerializationFuzz` already covers scenes, prefabs and the binary scene cache, and the network decoder tests cover
packets. There are 33 `FormatFuzz<Format>` tests:
- **project and assets:** the project file and each of its sections; materials; sprite and property clips; physics
  materials; particle presets; sprite atlases; tile and sprite-sheet settings; `.zmeta`; the registry snapshot;
  localization tables; cooked textures and the cook manifest;
- **scripting and plugins:** visual graphs and their cooked bytecode; plugin manifests;
- **worlds:** world definitions, tours and checkpoints; HLOD proxies; terrain tiles and tile sets; baked navigation;
- **games:** game saves, transfers and checkpoints;
- **release:** release manifests, feeds and trust statements (keys, rotation, revocation); crash reports;
- **network and editor:** network session files; the editor's preference, layout and recent-files files.

How a test works:
- **Seeds:** the sample projects' own files, or files the test writes with the engine's writers.
- **Mutations:** a seeded generator mutates them in two ways.
  - Bytes: flips, cuts, splices, inserted tokens and interesting integers.
  - JSON: values of the wrong type, numbers beyond a float, deleted / repeated / deeply nested members, members of
    other seeds.
- **Failure:** an input fails the test if any of these happens:
  - an exception escapes the reader;
  - one input takes over 5 s;
  - a watchdog sees a hang (the process aborts with the input saved);
  - for a format with a writer, the reader accepts an input whose own re-written text it then refuses.
- **Corpus:** `Tests/Fixtures/FuzzCorpus/<Format>/` runs first. It holds every input that once failed.

How to run them:

| Run | Command | Inputs | Time |
|---|---|---|---|
| unit test | `ZaminTests` (150 inputs a format, `FormatFuzz*`) | 4 950 | ~15 s |
| ctest `FormatFuzz` (`fuzz`) | `ZaminTests --filter 'FormatFuzz*'`, `ZAMIN_FUZZ_ITERATIONS=2500` | 82 500 | ~2 minutes (Debug) |
| long | `python3 Tests/fuzz.py --seconds 60` (`--build build-asan` for a sanitizer build) | a fresh seed, one process per format, SerializationFuzz too; a crash keeps its input in `<out>/<format>/crash-input` | ~35 minutes |

What the fuzzing found, all fixed:

| Format | Found | Fix |
|---|---|---|
| tile / sprite-sheet settings | 2 500 frames of one name took minutes: the unique-name search was cubic (`SpriteSheet::FromJson`, then the same in `AutoTileSet::FromJson`); found as a hang | linear naming, at most 65 536 frames / 4 096 rules; pixel rectangles clamped before the float-to-int conversion |
| materials, sprite clips, property clips, the project's quality levels | a value of the wrong type (a hand-edited file) threw out of the reader | refused with a reason |
| release trust (key rotation / revocation statements) | wrong value types threw **before the signature was checked**: anyone's feed could stop the updater | refused as a damaged statement |
| particle presets (and scene particle systems), terrain tile sets | a number too large for a float became infinity, was written back as `null`, and the file no longer loaded | non-finite values fall back to the default / are clamped; a non-number is still refused |
| 13 JSON formats: the project and its sections, particle presets, sprite atlases, tile / sheet settings, `.zmeta`, the registry snapshot, plugin manifests, terrain tiles and tile sets, release manifests, feeds and trust statements | a document of 100 000 nested brackets (200 KB) parsed fine (nlohmann parses iteratively), then ran the stack out (a crash) in the first copy, comparison or write-back, which recurse once per level. A 6 000-deep project section took 11 s under ASan | `ParseJson` (`Zamin/Core/JsonParse.h`) refuses a document nested deeper than 512 levels before parsing it, as a syntax error; the 95 `json::parse` calls of the engine and the editor use it. The deep-nesting probe (a whole deep document, and a deep member in each seed) now runs in every `FormatFuzz` test |
| the fuzz harness itself | under ASan, `FormatFuzzCookManifest` overflowed the stack in the harness's own copy of a mutated tree: two 3 000-level nestings had stacked up in one input (the reader had refused it) | the very deep nesting happens once per input; deeper documents come from the deep probe, as text |
| visual graphs | `Parse` throws by contract (every caller catches it) | the test counts a throw as a refusal |

**The long run** (2026-12-03, `build-asan`, ASan + LSan, `python3 Tests/fuzz.py --build build-asan --seconds 60`, seed
`0x9d9b50c9f7f`): 34 processes (the 33 formats and `SerializationFuzz`), about 49 minutes, **7.57 million inputs**
(from 3 825 registry snapshots to 4.48 million cooked textures; the deep probe makes the slow formats overrun their
minute, up to 207 s for terrain tiles). 33 of 34 passed with no sanitizer report, no hang and no escaped exception. The
one failure was the harness's (the row above), not a reader's. After the fix, `CookManifest`, `SpriteClip` and
`Material` ran a minute each with that seed and two more (`--seed 1`, `--seed 2`) under ASan: clean.

## Stable frame time

`Tests/frame_time_gate.py` runs a fixed set of reference scenes in the Release `ZaminPlayer --benchmark`. It starts its
own Xvfb and uses a 640x360 window. Each run has 90 warm-up frames and then 300 measured frames on a fixed game clock
(`ZAMIN_CAPTURE_FPS=30`), so every run simulates the same frames. The demo pilot plays the slices; the samples move
their own cameras.

| Scene | What it is |
|---|---|
| `LanternKeeper.Orchards` | 2D slice level, the demo pilot plays it |
| `BeaconPass.Pass` | 3D slice level, the demo pilot plays it |
| `Brookside2D` | 2D content sample: atlas sprites, tilemap, the camera's path |
| `Brookside3D` | 3D content sample: terrain, PBR props, packed foliage, the orbit camera |
| `NightCity` | large scene: 1 598 lamps (clustered lights), occlusion culling, the fly-through |

Every measured frame's wall time comes from the report's `Frames`. For each run the gate computes:
- p50, p95 and p99;
- the slowest frame;
- **hitches:** frames over 2x the run's median and at least 4 ms over it;
- **severe hitches:** frames over 4x the median and at least 8 ms over it;
- hitches per 1 000 frames, and hitch clusters (hitches in a row count as one stall).

A scene runs three times in one HOME and the gate takes the median of the three runs. The first run's slowest frame is
reported as "cold" (the driver compiles its shader variants then).

**The baseline** (`Tests/Baselines/frametime-release.json`) was measured on 2026-12-03 (Release, llvmpipe,
640x360, 300 frames, 3 runs):

| Scene | p50 ms | p95 ms | p99 ms | slowest ms (cold run) | hitches / 1 000 | severe / 1 000 |
|---|---|---|---|---|---|---|
| LanternKeeper.Orchards | 19.3 | 22.6 | 29.0 | 30.3 (123) | 0.0 | 0.0 |
| BeaconPass.Pass | 92.9 | 108.7 | 126.3 | 1 125.6 (1 426) | 6.7 | 6.7 |
| Brookside2D | 10.8 | 13.4 | 15.1 | 26.4 (18) | 3.3 | 0.0 |
| Brookside3D | 57.5 | 68.2 | 73.5 | 77.4 (77) | 0.0 | 0.0 |
| NightCity | 89.2 | 105.5 | 113.8 | 119.8 (125) | 0.0 | 0.0 |

The plot of every scene's last run: `frametime-gate.png` (with `--plot`).

**The gate against that baseline** (2026-12-03, the same machine, after the profile scopes and the JSON depth check
were in; `python3 Tests/frame_time_gate.py --build build-release --compare Tests/Baselines/frametime-release.json`):
**5 of 5 scenes passed.**

| Scene | p50 ms | p95 ms | p99 ms | slowest ms (cold run) | hitches / 1 000 | severe / 1 000 |
|---|---|---|---|---|---|---|
| LanternKeeper.Orchards | 18.6 | 21.7 | 23.5 | 36.8 (81) | 3.3 | 0.0 |
| BeaconPass.Pass | 90.4 | 114.7 | 142.5 | 1 082.7 (1 570) | 3.3 | 3.3 |
| Brookside2D | 10.7 | 15.4 | 17.3 | 18.9 (18) | 0.0 | 0.0 |
| Brookside3D | 55.1 | 66.8 | 76.0 | 82.3 (81) | 0.0 | 0.0 |
| NightCity | 90.8 | 107.2 | 115.5 | 122.2 (118) | 0.0 | 0.0 |

The p50s stayed within 5 % of the baseline, and the p95s and p99s within 15 % (Brookside2D's tail, 2 ms). The hitch counts moved by one frame
in 300, which is the noise the tolerances allow for.

**A hitch found: Beacon Pass's text draw.** In about two of three runs, one Beacon Pass frame took 0.5-1.4 s right
after the demo pilot picked something up. It was a driver shader compile caused by the 2D batch's leftover texture
bindings, and it is fixed: see [The Beacon Pass text draw stall](#the-beacon-pass-text-draw-stall). The baseline above
is the one measured before the fix; the Beacon Pass row of `Tests/Baselines/frametime-release.json` has been measured
again since.

### The Beacon Pass text draw stall

**What it was.** The 2D batch's shader has 16 samplers, one per texture unit (`Renderer2D.cpp`). Mesa llvmpipe
compiles a *variant* of a program for each combination of the textures bound on its units: their formats, targets and
sizes. That includes the units the batch does not use. A flush bound only the textures it drew (a text batch: the font
atlas and one more) and left the other units as the 3D pass and the post effects had left them: material maps, a
post-effect target, or nothing, depending on what was drawn before. So the same two-texture batch met a new
combination now and then, and llvmpipe stopped for 0.5-1.4 s to compile one more variant inside `glDrawElements`.

**The fix** (`Renderer2D.cpp`, the flush): the units a batch does not use get the white texture. A batch's variant now
depends only on the textures it draws, and those are met in the first frames.

**How it was confirmed.**
- **The frame-time gate before and after**, Release, llvmpipe, Beacon Pass only, 6 runs each
  (`frame_time_gate.py --only BeaconPass.Pass --runs 6`). The text stall fell on measured frames 139-154.

  | | runs with a frame over 4x the median | frames 139-154: slowest, per run (ms) | slowest frame (median of 6) | severe / 1 000 | p50 / p95 / p99 ms |
  |---|---|---|---|---|---|
  | before | 5 of 6 | 1 110, 124, 1 355, 1 032, 128, 148 | 773 | 3.3 (7 frames in 1 800) | 89.2 / 107.8 / 131.3 |
  | after | 3 of 6 (all at frame 287, below) | 196, 137, 164, 149, 176, 151 | 305 | 1.7 (3 frames in 1 800) | 92.0 / 110.1 / 122.7 |

- **A probe, removed afterwards:** each main pass draw over 40 ms was logged with the program and the textures bound
  on all 16 units. The slow draws of the first frames came in pairs: the same program and the same material, slow
  again after only units 6-14 had changed (from no texture to a texture). The program did not use those units.

**What it costs.** Nothing measurable. The flush binds up to 15 more units, and a rebind of the same texture is cheap
in the driver. `ZaminBench --render --case 2d` (Release, 200 frames, 3 runs each,
`Tests/render_bench.sh`): `mixed2d-sorted` (670 draw calls a frame, the worst case for flushes) took 16.6-17.2 ms a
frame before and 14.5-15.2 ms after. `mixed2d` (65 calls) took 8.9-9.7 ms before and 8.7-9.2 ms after. It is, if
anything, faster: the driver finds the same variant every time. The render reference tests (`Tests/render_tests.sh`,
26 cases) pass unchanged.

**Frame 287, fixed later (2026-12-05).** In 3 of 6 runs, before and after the fix above alike, one frame took 430-510 ms
at measured frame 287 (the `Main pass (opaque)` scope): the first draw of a mesh whose albedo texture had not been
drawn with that program before, as the camera turns towards new scenery. It is the same llvmpipe mechanism, but for a
real first use. The fix is a material warm-up ([Rendering.md](Rendering.md#15-performance-and-quality-levels)): when
a game starts, the first frame with the loads done and the one after it draw every mesh with no culling - the first
with instancing, the second without. One unculled frame was not enough: the stall stayed in 3 of 6 runs, because
the warm-up drew the copies of a mesh as one instanced draw, and at frame 287 the camera sees one of them alone, drawn
by the non-instanced program. Release, llvmpipe, `frame_time_gate.py --only BeaconPass.Pass --runs 6`:

| | runs with the frame-287 stall | frame 287 per run (ms) | slowest frame per run (ms) | severe / 1 000 |
|---|---|---|---|---|
| no warm-up (`ZAMIN_MATERIAL_WARMUP=0`) | 3 of 6 | 506, 615, 94, 112, 97, 491 | 506, 615, 128, 183, 157, 491 | 1.7 |
| one frame, instanced | 3 of 6 | 567, 455, 94, 93, 125, 537 | 567, 455, 130, 172, 147, 537 | 1.7 |
| two frames (the fix) | 0 of 6 | 102, 91, 99, 106, 117, 99 | 251, 125, 291, 152, 190, 189 | 0.0 |

The two warm-up frames come before the measured ones (the cold frame in the table above). The gate's baseline is
kept: its slowest frame (482 ms) still allows a run that meets a stall like frame 287's.

**The new baseline.** Only the Beacon Pass row of `Tests/Baselines/frametime-release.json` changed (the other scenes
do not draw text over 3D):
- p50 / p95 / p99: 92.0 / 110.1 / 122.7 ms, the medians of the six runs after the fix. They are within the noise of the
  old row (92.9 / 108.7 / 126.3);
- the slowest frame: 482.1 ms, from 1 125.6 ms. This is the worst frame-287 stall seen after the fix: a run that meets
  it must still pass. The gate allows max(3 x p99, 1.5 x 482) = 723 ms, so the old 1.1 s text stall fails it again;
- hitches and severe hitches: 3.33 / 1 000 (the one frame-287 stall in a run), from 6.67.

The gate against it (`--only BeaconPass.Pass --compare`, 3 runs): p50 / p95 / p99 90.9 / 108.8 / 124.5 ms, slowest
493.4 ms (the frame-287 stall in two of the three runs), 3.3 severe / 1 000: passed.

### Why the thresholds on llvmpipe

- **p50 +15 %, p95 +20 %, p99 +30 %, each at least +2 ms.** Repeated runs of the same scene differ by 2-6 % at the
  median and by up to 15 % at p99. The cause is that llvmpipe rasterizes on the same four cores as the engine, the job
  system and Xvfb, so any other process on the machine moves the numbers. A tighter tolerance fails on noise. The
  +2 ms floor covers the 2D scenes, whose 10-20 ms frames move by 1-2 ms with nothing changed.
- **Median of three runs.** One run is not stable enough. Its first frames of new content include the driver's work,
  and Beacon Pass's intermittent stall lands in one run's p99 (300 frames: the 3rd-slowest frame). The median of three
  keeps one bad run from deciding. This is why the ctest takes ~13 minutes and is labelled `slow`.
- **Hitches over 2x the median, at most the baseline's + max(5, 50 %) per 1 000 frames.** On llvmpipe a frame is
  "slow" relative to its own scene: 2x is a stall a player feels, and the 4 ms floor keeps a 10 ms 2D frame that takes
  15 ms from counting. Five per 1 000 is 1.5 frames in a run of 300: one new stall passes, two fail.
- **Severe (4x) at most the baseline's + 2 per 1 000.** A new long stall (a load on the main thread, a synchronous
  compile) fails the gate unless it is already in the baseline.
- **Slowest frame at most max(3x the baseline's p99, the baseline's slowest + 50 %).** It catches a stall that the
  counts miss. It is loose on purpose for Beacon Pass, whose baseline was measured with the frame-287 first-use stall (0.5 s; fixed since by the material warm-up).
- **Not gated:** the cold run's slowest frame (driver shader compiles), the absolute numbers on another machine (the
  baseline is per machine: write a new one with `--write-baseline` on new hardware), and GPU time (on llvmpipe there is
  none apart from the CPU).

On a physical GPU the same gate works with a new baseline. The tolerances could then be tighter: the rasterizer no
longer competes with the engine for the CPU.

## Review of the two sample games

Lantern Keeper (2D) and Beacon Pass (3D) were played on 2026-12-04 through their whole automated workflow
(`python3 Tests/slice_workflow_test.py --game <Game> --build build`, Debug, llvmpipe under Xvfb). That covers the
keyboard tape, the demo pilot's full run, damaged saves, resume to victory, no replay after victory, the lose plan, the
gamepad tape, Editor Play and determinism. Each phase's last frame was looked at by hand.

| Game | Phases | Result | Time |
|---|---|---|---|
| Lantern Keeper (960x540) | P0, P1, C, P2, P3, P4, P6, E0, E1, E2, D | 11 of 11 passed; D: 23 / 23 trace events equal | ~22 minutes |
| Beacon Pass (640x360, Low) | P0, P1, C, P2, P3, P4, P6, E0, E2, D | 10 of 10 passed; D: the player's 12 events are the first 12 of the headless trace's 26 (P1 stops at the courtyard, by design) | ~18 minutes |

The demo pilot finishes both games (victory with 0 deaths: Lantern Keeper 02:43, 850 XP, level 4; Beacon Pass
01:13, 800 XP, level 4). The saves resume in a fresh process, and a damaged save falls back to its backup with a visible
banner. The game logs had no warning or error lines; the only noise was the container's lack of an audio device and
`XDG_RUNTIME_DIR`.

**Fixed:**
- **The D-pad half moved the hero (both games).** The movement axes bound D-pad up, left and right, but D-pad down is
  the potion. So the D-pad moved the hero in three directions and drank a potion in the fourth. The gamepad hint read
  `left stick / D-pad / D-pad up move`. The games' READMEs give the left stick for movement and D-pad down for the
  potion, so the D-pad is now off the movement axes (`Tools/samples/gen_lantern_keeper.py`, `gen_beacon_pass.py`, the
  projects regenerated). The hint reads `left stick move`, and P0 / P6 of both games pass again.
- **Locked abilities looked ready** (Lantern Keeper's Light wave and Mend at level 1, Beacon Pass's Ground slam). A
  HUD binding of kind 8 now also takes an image and greys the slot's icon out while the ability is locked, and the new
  kind 10 (*Ability lock*) shows a padlock over it until the ability opens (both games; `GameUIHUDKinds789FollowEnergyCooldownsUnlocksAndLevels`).
- **The combat feed's colours.** A feed draws the damage its actor took from another in its `Taken` colour (a new pin
  of `Gameplay.UICombatFeed`, red by default); the games draw the damage dealt in gold and the damage taken in red
  (`CombatHUDFeedRowsFadeAndRestoreAuthoredText`).
- **Lantern Keeper's victory toast.** Opening the victory panel hides the banner, so the last quest's
  `Quest complete!` no longer sits on the panel's top edge (both games; `LanternKeeperOracleHeadless` checks that no
  banner shows while the victory panel is open).
- **The focus frame at 640x360.** The selection's outline is never thinner, nor closer to the widget, than 2 screen
  pixels (it was 3 layout px, about one pixel at a third of a 1920x1080 canvas); all four edges show
  (`UISliderValueMapping`).
- **Editor Play:** the docked viewport keeps a band at its top for its toolbar while playing and draws the game below
  it, so the toolbar no longer covers the HUD; Stop and Pause stay in the band (the editor smoke test checks it).
- **Beacon Pass's text draw stall:** [above](#the-beacon-pass-text-draw-stall); its frame-287 first draw of a material
  too (a material warm-up when a game starts).
- **Beacon Pass's quest text at 640x360** (its test size, a third of the 1920x1080 reference canvas) was about 8
  screen pixels high. The quest tracker's rows are 32 layout px (about 11 screen pixels) and its title 34, in a wider
  panel (640x350) that fits the longest English and Uzbek objective (`Tools/samples/beacon_graphs.py`, the project
  regenerated; `slice_ui_test.py` U1 audits it).
- `ZaminBench --render` printed its counters in Uzbek (`chaqiriq, kvad ... uchburchak`); they are English now.

**Found, not fixed** (none blocks a run):
- Each game is short: one sitting of 2-3 minutes for the pilot. Neither has been played by a person
  ([What is left](#what-is-left)).

The workflow writes each phase's screenshot and log to its `--out` folder; they are not kept in the repository.

## What is left

- **Usability tests with people.** No one has used the editor or the games for these gates; every session here is
  scripted.
- **Frame times on a physical GPU.** Every number here is llvmpipe. That covers the gate's baseline, the material warm-up's
  effect on a GPU driver (it fixed Beacon Pass's frame-287 stall on llvmpipe, [above](#the-beacon-pass-text-draw-stall))
  and the long sessions' GPU memory: the GL objects are counted, but VRAM is not measured.
- **Longer soaks.** Each scenario here ran for 12 minutes. The earlier 60-minute runs ([Quality.md](Quality.md)) cover
  the older samples only.
