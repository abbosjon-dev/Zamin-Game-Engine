# Quality report

Two measurements: first the project's **final regression** (M25, task 500, 2026-11-09), then the detailed report from
the end of the M22 "Quality and tests" milestone (sanitizers, coverage, formatting statistics). Every number was
actually measured on this computer (4 vCPU, 15 GB RAM, Ubuntu 24.04, GCC 13.3, Clang 18.1, Mesa llvmpipe - no GPU).
The tests and how to run them: [Testing.md](Testing.md); performance: [Performance.md](Performance.md).

## The final quality gate (P8, 2026-12-03)

The P8 gates are described, with their results, in [QualityGate.md](QualityGate.md):
- **Long sessions:** `Tests/soak.py --gate` runs the slices, Brookside2D / 3D and Night City in the player and in the
  editor. The editor session opens every panel, edits with undo / redo, uses Play / Stop with clicks, saves, reopens
  the saved scene and switches scenes. The GL objects are judged by kind and the entities per scene. The 26-minute long
  run (12 minutes a scenario) passed 10 of 10; ctest `SoakGate` is the short run.
- **Leak checks:** LSan / ASan on all unit tests, the smoke runs, the editor smoke test and 4-minute player sessions of
  Lantern Keeper, Night City and Beacon Pass. No leak in Zamin's code; a test use-after-free and a sanitizer-only test
  assumption were fixed, and one more Mesa llvmpipe driver retention was suppressed with its evidence.
- **File format fuzzing:** 33 formats in `FormatFuzz<Format>` and ctest `FormatFuzz`, with `Tests/fuzz.py` as the
  long mode (a 49-minute ASan run: 7.57 million inputs). The reader bugs found are fixed: JSON nested 100 000 deep
  crashed 13 readers (every JSON read now refuses more than 512 levels), a cubic hang, exceptions escaping readers
  (one before a signature check), and infinities written back as `null`.
- **The reference scenes' frame time:** `Tests/frame_time_gate.py` and ctest `FrameTimeGate` (Release), against
  `Tests/Baselines/frametime-release.json`, with the thresholds explained for llvmpipe. It found an intermittent
  ~1 s UI text draw in Beacon Pass, inside the driver.

## Long sessions and crash recovery (2026-11-29)

The "Product quality" row of the roadmap ([TASKS.md](TASKS.md)): long sessions and crash / recovery measured on this
computer (GCC 13 Debug `build/`, Mesa llvmpipe, Xvfb). An OS / driver matrix is out of scope here: everything below
ran on one Linux container (Ubuntu 24.04, kernel 6.18, no GPU) - other distributions, drivers and real GPUs are not
measured.

### What existed before (audit)

| Area | Before this work | Gap found |
|---|---|---|
| Crash handler | the Player: report (reason, backtrace, modules, last log lines) + crash window (`CrashHandler`) | the **editor had none** - a crash in a game module during Play killed it without a report |
| Autosave / recovery | editor autosave every N minutes, lock file, recovery prompt on the next start | no safety copy right before Play (the moment game code starts running); an exception from game code ended the editor |
| Atomic saves | scenes, prefabs, worlds, cells, checkpoints, game saves, preferences (`WriteTextFileAtomic`) | `.zmeta` (asset UUIDs), the project settings panel's `.zproject`, materials, physics materials, localization tables, particle presets, clips, scene reference rewrites, the binary scene cache and the graph cook cache were written in place; `WriteBinaryFile` reported success before its buffered end was flushed; the autosave writer ignored a failed close; a crash left `*.tmp-*` files behind for ever |
| Corrupt files | `SceneRecovery::Salvage` (partial scene recovery), corrupt cells at run time | a corrupt `.zworld` and `.zgraph` were silent in the log (only a line inside a panel) |
| Full disk | - (never tested) | a failed Ctrl+S said nothing to the user; an export whose launcher could not be written was reported as a success |
| Sanitizers | `Tests/sanitize.sh` (ASan / UBSan / LSan): unit tests, 60-frame smoke runs | never over a long session |
| Long sessions | `Tests/slice_bench.py --soak` (the slices' attract loop: RSS only) | no heap, GL object, descriptor or thread numbers; no editor or network session; no slope analysis |

### Long sessions - method

`Tests/soak.py` ([Testing.md](Testing.md#5b-long-session-soak---testssoakpy)) runs the player (LanternKeeper,
BeaconPass, Breakout with their bots), the editor (a scripted session on Showcase3D and WorldWorkshop3D with real
Play / Stop clicks) and a server with two clients (one restarted again and again) while each process samples itself.
A leak is judged on the **steady window** - after a warm-up of 20 % of the run (at least 20 s, at most 10 minutes) - by
the slope of a least-squares line; a metric fails only when both its slope and its growth over the window pass the
limit (the slope finds a slow leak in a long run, the growth floor keeps a short run's noise from failing it):

| Metric | Fails when |
|---|---|
| resident memory (RSS) | slope > 12 MiB/h **and** growth > 8 MiB |
| heap in use (`mallinfo2`: in-use chunks + mmapped blocks) | slope > 6 MiB/h **and** growth > 4 MiB |
| GL objects (textures, buffers, VAOs, framebuffers, programs, queries, syncs the engine made and did not delete) | slope > 30 /h **and** growth > 8 |
| file descriptors | the window's maximum is more than 2 over its first sample (a descriptor leak is a step, not a slope) |
| threads | the same, more than 2 |
| frame time p95 | the last third's median over 1.5 x the first third's + 5 ms |
| (short runs) | a run under 10 minutes (the short profile of ctest `Soak` and CI) is a smoke run: a warm-up of at least 60 s and the growth floors tripled - a level loading its next part or the editor's first visit of each scene lands in its few minutes; the leak evidence is the long profile |
| also | a crash, a crash report, an ERROR / CRITICAL / assertion / sanitizer line in a log, a missed click, an entity count that changes between editor cycles |

### Long sessions - results

**The 60-minute run** (`Tests/soak.py --profile long --interval 20 --games LanternKeeper --projects Showcase3D --parallel`,
the three modes at the same time; a sanitizer build ran next to it at low priority for most of the hour, so the frame
times are a loaded machine's - the leak gates do not depend on them). The steady window is the last ~50 minutes:

| Process | Samples | RSS start -> end of window, slope | Heap, slope | GL objects | fds | threads | Frame p95 (first -> last third) | What it did |
|---|---|---|---|---|---|---|---|---|
| player, LanternKeeper | 179 | 334.8 -> 333.7 MiB, -0.56 MiB/h | 221.0 -> 220.8 MiB, +0.55 MiB/h | 80 -> 80 | 12 -> 12 | 18 -> 18 | 39.0 -> 39.7 ms | 93 scene loads, 341 saves, 31 transfer / save loads |
| editor, Showcase3D | 72 | 439.7 -> 439.4 MiB, -0.15 MiB/h | 277.8 -> 278.0 MiB, +0.25 MiB/h | 209 -> 209 (212 while one of the other scenes is open) | 13 -> 13 | 21 -> 21 | 268 -> 287 ms (Debug, llvmpipe, 1280x800) | 72 cycles: 72 Play / Stop + 72 clicked Play / Stop, 72 hot reloads, 72 reimports, 72 saves, prefab mode, code and graph editors, 72 scene switches |
| server, NetArena | 180 | 49.0 -> 48.3 MiB, -0.32 MiB/h | 3.23 -> 3.25 MiB, +0.01 MiB/h | 0 | 4 -> 4 | 1 -> 1 | 38.8 -> 39.5 ms (30 Hz ticks) | 29 client restarts (15 SIGKILL, 14 SIGTERM), all reconnected; 10 241 coins collected |
| client A, NetArena | 180 | 47.5 -> 47.0 MiB, -0.18 MiB/h | 3.24 -> 3.54 MiB, +0.36 MiB/h | 0 | 4 -> 4 | 1 -> 1 | 21.4 -> 21.6 ms | the whole hour connected |

Every slope is one to two orders of magnitude under its limit; no descriptor, thread or GL object step; no crash, no
error line. Plots: `soak-player-LanternKeeper.png`, `soak-editor-Showcase3D.png`, `soak-net-NetArena.png` (written by
the run next to its samples). The 15-minute run of every scenario (BeaconPass and WorldWorkshop3D too) was flat as
well, except that BeaconPass's RSS rose in steps (290 -> 303.5 MiB, slope 19.6 MiB/h, under the 8 MiB growth floor)
while its heap stayed flat - so a 40-minute BeaconPass run followed: RSS 299.6 -> 302.5 MiB over its window (slope +1.9
MiB/h, a plateau: new shader variants and driver memory in the first minutes), heap +3.2 MiB/h, GL objects 431 -> 431.
WorldWorkshop3D's editor (43 cycles, each unloading and loading all 36 world cells) +0.08 MiB.

**Under ASan + UBSan** (`build-asan`: `-DZAMIN_SANITIZE=address,undefined`, RelWithDebInfo; the player, the editor and
the four game modules instrumented; `Tests/sanitize.sh`'s options and suppressions, `detect_leaks=1`):
`Tests/soak.py --build build-asan --sanitizer --minutes 3 --parallel` - every mode, 3 minutes a scenario (LanternKeeper,
BeaconPass, Breakout, the editor on Showcase3D and WorldWorkshop3D with clicked Play / Stop, a server with 10 client
restarts): **0 AddressSanitizer / UndefinedBehaviorSanitizer reports, 0 LeakSanitizer reports at exit** (every process
exited 0; a report would have made it exit 1 / 23 and its line fails the run). With `--sanitizer` the RSS / heap gates
are off (ASan's allocator keeps freed memory in quarantine: RSS climbs to ~1.4 GB and `mallinfo2` reads 0); descriptors,
threads, GL objects and the click / cycle checks stay on. The build had 8 warnings, all GCC 13 false positives inside
libstdc++ at `-O2` with the sanitizers (`-Warray-bounds` in `std::vector` initializer-list assignment of one element,
`-Wmaybe-uninitialized` in `std::regex`); the Debug build has none.

### Fault-injection matrix

`Tests/crash_recovery_test.py` ([Testing.md](Testing.md#5c-crash-and-recovery---testscrash_recovery_testpy)), each case
in a private project copy. A full disk is an `LD_PRELOAD` library (`Tests/fault/enospc_preload.c`: `ENOSPC` from
`write` / `writev` / `pwrite` / `copy_file_range` / `sendfile` for chosen paths) and, once, a real 1 MiB tmpfs (root);
"mid-write" kills use the same library's slow mode (64 KiB at a time) so SIGKILL lands while a temporary file is half
written - the test checks that one was really left.

| Case | Fault | Expected | Result |
|---|---|---|---|
| `kill-mid-save` | SIGKILL x6 while the 2 500-entity scene's temporary file is half written (`ZAMIN_EDITOR_SOAK_STEPS=edit,save`) | the scene file is the old or the new one, never torn; the next start deletes the leftover | **pass**: 6 / 6 kills landed mid-write, 6 / 6 files valid JSON with all entities (2 502 / 2 504), every leftover deleted on the next start |
| `kill-autosave` | an unsaved edit + its autosave, then SIGKILL | scene file untouched; the next start offers the copy; restored + saved = the edit | **pass** (the prompt: `recovery-prompt-after-kill9.png`) |
| `game-crash-segv` | the game's C++ module writes to address 0x10 30 frames into Play, after an unsaved edit | crash report (reason, Play-mode context, the module's frame, last log lines); scene file untouched; the copy written before Play offered and restored; play state discarded | **pass**: SIGSEGV, report names `CrashProbe::OnUpdate`, restored position (0, 4, 0) = the edit without the game's movement |
| `game-crash-throw` | the module throws `std::runtime_error` out of `OnUpdate` | the editor survives: Play stops with an error, the editor goes on, no crash report | **pass** |
| `game-crash-abort` | the module calls `abort()` | SIGABRT report in Play mode | **pass** |
| `player-crash-report` | `ZAMIN_PLAYER_CRASH_TEST` segv / exception / assert | every section: program, game, engine, time, reason, signal, PID, backtrace, last log lines, modules, end marker | **pass** (3 / 3) |
| `disk-full-save` | `ENOSPC` for the scene folder (shim) and a full 1 MiB tmpfs | a clear error, the scene file and the autosave copy whole, the editor goes on | **pass** (shim and tmpfs) |
| `disk-full-export` | the export folder full after 64 KiB; only the launcher script unwritable | the export fails with the reason, the project untouched | **pass** after the fix (before: the launcher case was reported as "Game exported") |
| `corrupt-files` | a corrupt `.zproject` (player, editor), a scene cut in half, a corrupt `.zgraph`, a `.zworld` cut short (editor, player) | a clear error naming the file, salvage where it exists, no crash | **pass**: the scene salvage kept 30 of 61 entities and copied the broken file aside; graph and world errors named after the fix |
| `kill-import` | SIGKILL while Showcase3D's `.zmeta` files are written (slow) | every `.zmeta` whole; the next start finishes the import and keeps the UUIDs already written | **pass** (9 before the kill, 78 after, UUIDs kept) |
| `kill-cell-save` | SIGKILL while WorldWorkshop3D's cells / anchor are written | every cell and scene file valid; the next start opens the world and deletes the leftovers | **pass** (36 cells) |
| `kill-cook` | SIGKILL while VisualWorkshop's export writes its cook cache | the next export succeeds | **pass** |

### Bugs found and fixed

1. **The editor had no crash handler.** A crash in a game's C++ module during Play ended the editor with no report.
   Now `EditorLayer::InstallCrashHandler` writes the report next to the editor's logs and starts the crash window (the
   player's `--crash-dialog`); a new report line, `Context:` (`CrashHandler::SetContext`, async-signal-safe double
   buffer), says what the editor was doing - "Play mode: the game's code was running ... its unsaved edits are in
   .zamin/autosave/..." (screenshot `editor-crash-dialog.png`).
2. **Unsaved edits could be lost to a crash in Play.** The autosave runs every few minutes and never during Play, so a
   crash minutes after the last copy lost the edits since. `OnScenePlay` now writes the safety copy first (when the
   scene has changes the copy does not); `game-crash-segv` checks the edit comes back and the game's movement does not.
3. **An exception from game code ended the editor** (`std::terminate`). The runtime update and the scene start are
   guarded: Play stops with an error and a viewport message, the editor goes on (`game-crash-throw`).
4. **Non-atomic writers of user data**: `.zmeta` (asset UUIDs - a torn one loses the asset's identity and every
   reference to it), the project settings panel's `.zproject`, materials, physics materials, localization tables,
   particle presets, sprite / property clips, the scene-reference rewrites after a move, `AssetFiles` reference
   rewrites, the asset registry snapshot, the binary scene cache and the graph cook cache now go through
   `WriteTextFileAtomic` / the new `WriteBinaryFileAtomic`. (Found by reading every writer; `kill-import` and
   `kill-cook` guard the import and the cook.)
5. **`FileSystem::WriteBinaryFile` reported success before the data was on disk**: its `return (bool)out` came before
   the stream's destructor flushed the last buffer, so a full disk at the end of a file was a "successful" truncated
   write. It now flushes and closes first (unit test `AtomicBinaryWriteReplacesWholeOrNotAtAll`).
6. **The autosave writer ignored a failed close** (`EditorAutosave::WriteFileAtomic`): with a full disk a truncated
   copy was renamed over the previous good one. It now uses `WriteTextFileAtomic` (checks the flush and the close,
   keeps the old file on failure).
7. **A failed Ctrl+S was silent** (only a low-level "could not write" line): now an error names the file and says the
   file on disk is unchanged, plus a viewport message (`disk-full-save`).
8. **The export reported success with an unwritable launcher**: the launcher script's write was unchecked, and `strip`
   failing with "No space left on device" was a warning. Both now fail the export (`disk-full-export`; before the fix
   the case ended in "Game exported").
9. **A crash left temporary files of interrupted saves next to the originals for ever.** On a start after a crash
   (the lock file) `EditorAutosave::RemoveInterruptedWrites` deletes `<name>.tmp*` files that sit next to their
   `<name>` (never a lone `.tmp`, never under Build / Binaries); unit test and `kill-mid-save` / `kill-cell-save`.
10. **Corrupt world / graph files were silent in the log**: the World panel and the player name the `.zworld` and say
    the game runs without its cells; the graph editor names the `.zgraph` it could not open.
11. **A network client kept the id of every entity the server ever destroyed** (`Session::Impl::Gone`). Found while
    looking for the cause of the NetArena client's small heap slope in the soak (+0.36 MiB/h, under the gate): the
    client marks an id "destroyed on the server" when a snapshot removes it and drops the mark when it removes the
    entity, but the same removal comes again in the next deltas until the server has the ack, and each repeat added the
    id back after the entity was gone - nothing removed it then. Now a removal is marked only for an entity still on
    the client; `SessionStats::RemovalRecords` shows the count (`removal_records` in the soak samples: 0 for the whole
    30-minute run after the fix). Unit test `NetDestroyedEntityRecordsStayBoundedOverALongSession` (120 pickups spawned
    and destroyed under 20 % loss): before the fix **119** records were left, now **0**. It was not the main part of the
    client's slope, though: after the fix the 30-minute run still shows +0.26 MiB over its window (3.11 -> 3.37 MiB,
    decelerating). A 5-minute `valgrind --tool=massif` profile of the client puts most of what grows in the log's ring of
    the last 2 000 messages filling up (bounded by design) and in allocations inside the NetArena module's RPC handlers
    (no symbols in the sample's module); it is far under the gate and not chased further.
12. **"hozirgina" / "kecha" (just now / yesterday) were untranslated** in the English editor (the recovery prompt's
    times) - seen on the recovery prompt screenshot.
13. **`Tests/cook_export_test.sh` left its ~250 MB work folder in /tmp on every run** (16 of them, about 4 GB, filled the
    disk during this work): the folder it makes itself is deleted once every check passed (kept on a failure, its path
    printed).

### Limitations

- One machine, one OS: no OS / driver matrix, no real GPU (llvmpipe). GL object counts are the engine's own calls; the
  driver's internal allocations show only in RSS.
- The editor survives a C++ **exception** from game code; a **signal** (SIGSEGV, abort) in game code still ends the
  process - recovery is the crash report plus the safety copy written before Play, offered on the next start. Running
  game code in a separate process (as the network clients do) is not done.
- Atomic writes are rename-based without `fsync`: they survive a process crash or SIGKILL (the page cache keeps the
  data), not a power cut in the same second.
- SIGTERM still ends the editor at once (no last autosave): the lock file and the autosave copy cover it as a crash.
- The editor session is scripted inside the editor (`ZAMIN_EDITOR_SOAK`); only Play / Stop are real mouse clicks.

## Final regression (M25, 2026-11-09)

After all 500 tasks (`c2b82dd` + a hot reload fix). Every build from scratch or fully configured; the ctest suites in
the Debug build, with other builds running at the same time (so the times are longer than usual).

| Check | Result |
|---|---|
| GCC 13 Debug (`build/`) | build: **0** warnings; `ZaminTests` **651 tests, 0 failures** (53 s) |
| GCC 13 Release (a separate build folder, complete: engine, editor, player, tests, benchmarks, 9 game modules) | build: **0** warnings; `ZaminTests` **651 / 0** (12 s) |
| Clang 18 Debug (`build-clang`, complete: 437 steps) | build: **0** warnings; `ZaminTests` **651 / 0** (38 s) |
| ASan + UBSan (GCC Debug, `Tests/sanitize.sh address,undefined`) | `ZaminTests` **651 / 0, 0 sanitizer reports** (198 s) |
| Rendering references (`Tests/render_tests.sh`) | **12 / 12** - in the GCC Debug, GCC Release and Clang builds |
| Documentation (`DocsCheck`, `DocsSnippets`) | 0 problems (29 documents, 35 images); documentation code: 25 script classes, 12 files compiled |
| Benchmark smoke (`BenchEcsSmoke`, `BenchSerializeSmoke`) | passed |
| Editor smoke test (`EditorSmoke`) | Showcase3D **221 / 221**, Platformer2D **263 / 263** steps, 0 errors, 0 OpenGL flags, 0 ImGui checks |
| Script hot reload (`ScriptHotReload`) | passed (21 s) - failed on the first run, fixed (below) |
| Export test (`ExportTest`) | passed (137 s) |
| Sample games (`ctest -L samples`: `SampleAssets` + 9 games) | **10 / 10** passed |
| Exported samples (`SampleExports`) | **9 / 9** samples exported and played from the exported folder (6 bot demos, 3 smoke runs; 891 s) |
| Physics determinism (Box2D, Jolt) | inside `ZaminTests`, passed in every build |
| Formatting (`Tests/format_check.sh --base 14e8435`) | 2 hunks fixed in the changed lines, clean now |
| Code size | 528 C++ files (without vendor): engine 385 files / 122 600 lines, editor 57 900, tests 53 800, games 14 900 |

**A bug found by the regression.** `ScriptHotReload` failed under heavy load (two builds at once): the editor read the
module file before the linker had finished writing it - `Script module failed to load: ... file too short`; it loaded on
the next request, but the error in the log failed the test. A file size and time that do not change over two requests
(0.4 s) turned out not to be enough: the linker can pause that long. Now the editor also checks that the section table
in the ELF header (the linker writes it last) lies inside the file (`IsElfFileComplete`, `EditorLayer.cpp`); on a rerun
the test passed.

## M22 report: summary

| Metric | Result |
|---|---|
| Unit tests (`ZaminTests`) | **627 tests, 0 failures** - GCC Debug 39 s, ASan 107 s, Clang UBSan 48 s |
| Rendering reference tests | **12 / 12** passed (llvmpipe, 480x270, threshold 0.5 % of pixels) |
| Editor smoke test | Showcase3D **221 / 221** steps, Platformer2D **263 / 263** steps, 0 errors, 0 OpenGL errors, 0 ImGui checks |
| Script hot reload test | passed (19 s): field values are kept (`Speed=7.5`, `Count=3`), a new field `Extra=42`, the new code runs, no errors in the log |
| Export test and game builds | **3 / 3** games exported, checked and packaged (11-14 MB `.tar.gz`) |
| Physics determinism | Box2D and Jolt: 4 runs (twice, after save / load, built in reverse order) identical to the bit |
| AddressSanitizer + LeakSanitizer | **0 reports**: unit tests, 3 games, the editor, the editor smoke test (484 steps) |
| UndefinedBehaviorSanitizer | **0 reports** in our code: GCC (the previous measurement) and Clang (this measurement) |
| Code coverage (gcov) | engine **82.6 %** of lines (unit tests) / **89.3 %** (with `--gui`); editor 43.6 %; everything 70.0 % |
| Warnings (`-Wall -Wextra -Wpedantic`) | **0** - in the GCC Debug / Release, Clang Release and Clang Debug (UBSan) builds |
| Formatting (`.clang-format`) | 3.11 % of the code base's lines would change; 209 of 491 files would not change at all |
| Code size | 491 C++ files, ~233 500 lines (without vendor): engine 117 700, editor 57 300, tests 51 900 |

## Tests

| Layer | Count | Time | Note |
|---|---|---|---|
| Unit tests | 627 tests, 92 sections | 39 s (Debug) | without a GPU; the slowest: `PhysicsDeterminism2D`, `PhysicsDeterminism3D`, `SerializationFuzz` |
| Rendering references | 12 cases | 2 s (xvfb, llvmpipe) | `Tests/Reference/*.png` |
| Editor smoke test | 2 projects, 484 steps, 1 434 frames | 163 s (106 + 57 s) | every window, page, menu, popup, inspector |
| Hot reload test | 1 project, 2 versions | 19 s (editor compilation 7.9 s) | `Tests/Fixtures/HotReload` |
| Export test | 3 games x 5 stages | 84-109 s per game | the package is unpacked and run again |
| ctest | 6 tests (`gui` label - 3, `bench` - 2) | | `ctest -LE gui` in CI |
| Benchmark smoke tests | 2 | seconds | `ctest -L bench` |

How the unit test time is spread (Debug): 244 tests faster than 1 ms, 217 - 1-10 ms, 119 - 10-100 ms, 38 - 0.1-1 s,
9 - slower than 1 s (they are 60 % of the total time).

## Sanitizers

| Build | What was run | Result | Time |
|---|---|---|---|
| ASan + LSan (GCC Debug, `build-asan`) | `ZaminTests` | 627 tests, 0 failures, 0 reports | 107 s |
| | `ZaminPlayer` Platformer2D / Showcase3D / Adventure3D (60 frames, xvfb) | 0 reports | 7 / 17 / 16 s |
| | `ZaminEditor` Showcase3D (60 frames) | 0 reports | 16 s |
| | the editor smoke test (Showcase3D 221 steps, Platformer2D 263 steps) | 0 errors, 0 reports | 205 s |
| UBSan (Clang Debug, `build-ubsan`) | `ZaminTests` | 627 tests, 0 failures, 0 reports | 48 s |
| UBSan (GCC), LSan separately | `ZaminTests` (the previous measurement, 421-423) | 0 reports | |
| TSan | only its configuration was checked | not run | |

Suppression files (`Tests/sanitizers/`), each with a comment - all of it third-party code:

| File | Entries | What |
|---|---|---|
| `lsan.supp` | 3 | miniaudio's PulseAudio backend (the context is not freed when there is no server), its JACK probe, Mesa llvmpipe's cache after `glGenerateMipmap` |
| `ubsan.supp` | 1 | miniaudio's MurmurHash3 adds a negative index to a pointer (`pointer-overflow`) - found by Clang UBSan |
| `asan.supp`, `tsan.supp` | 0 | |

Bugs the sanitizers found during the milestone, all fixed:

1. **ASan, use-after-free** - deleting a mixer group (with several child groups / sounds) and `AudioEngine::Shutdown`:
   miniaudio's `ma_node_uninit` detached only the first input node. Fixed with `DetachAllInputs`, test
   `AudioMixerGroupTeardown`.
2. **UBSan** - an invalid value in a test enum (outside the enum's range); the `ZM_FIELD_ENUM` rule in [Scripting.md](Scripting.md#4-inspector-fields-zm_field).
3. **Clang UBSan, pointer-overflow** (this measurement) - the miniaudio implementation was compiled inside the engine's
   `AudioEngine.cpp`, so a report from third-party code was as fatal as one from our own code (the tests stopped at
   test 150). The implementation moved to its own translation unit (`Zamin/src/Zamin/Audio/MiniaudioImpl.cpp`, the
   configuration - `Miniaudio.h`): in a sanitizer build it is recoverable like the vendor libraries, with the report
   commented in `ubsan.supp`; in the rest of the engine's code every report is still fatal.

## Code coverage

`Tests/coverage.sh` (GCC, `--coverage -O0`), 2026-11-08 (details: [Coverage.md](Coverage.md)):

| Part | Unit tests | With `--gui` (player, editor smoke) |
|---|---|---|
| Engine (Zamin), 59 655 lines | **82.6 %** of lines / 86.3 % of functions | **89.3 %** / 92.4 % |
| Editor, 38 277 lines | - | 43.6 % / 57.5 % |
| Player | - | 33.5 % / 50.0 % |
| Sample games | - | 27.3 % / 29.3 % |
| Everything, 101 402 lines | 82.6 % | 70.0 % / 82.6 % |

The least covered engine modules (unit tests): `Zamin/Platform` 8.2 % (window, OpenGL - needs a GPU; 59.0 % with
`--gui`), `Zamin/Renderer` 56.9 % (85.3 %), `Zamin/Scripting` 67.8 % (module loading - covered by the hot reload test).

## Warnings

Our targets (engine, editor, player, tests, benchmarks, sample game modules) build with `-Wall -Wextra -Wpedantic`,
vendor headers through `-isystem` (our `Zamin/src` is never a system folder - otherwise warnings in the engine headers
would be hidden in the engine's own files; `cmake/Dependencies.cmake` checks this); only
`-Wno-missing-field-initializers` (listing the first fields of the settings structs is deliberate, ~70 places).

| Build | Steps | Warnings |
|---|---|---|
| GCC 13 Debug (`build/`) | complete | 0 |
| GCC 13 Debug (`build/`), `Zamin/src` now `-I` in the engine files too (before, `-isystem` through ImGui) | complete rebuild (498 files) | 0 |
| Clang 18 Release, in the same state | engine (`libZamin`, 193 files) | 0 |
| GCC 13 Debug + ASan (`build-asan`, this measurement) | 517 (engine, editor, player, tests, 3 modules, vendor) | 0 |
| Clang 18 Debug + UBSan (`build-ubsan`, this measurement) | 432 (engine, tests, vendor) | 0 |
| GCC Release, Clang Release (the task 424 measurement) | complete | 0 |

## Formatting

`.clang-format` describes the existing style (4 spaces, Allman braces, `namespace Zamin {`, no column limit).
`Tests/format_check.sh --stats` (clang-format 18.1.3): of 491 files and 233 505 lines **7 264 lines (3.11 %)** would
change, **209 files** would not change at all. The kinds of difference (`Tests/format_stats.py` sorts them roughly):

| Kind | Lines | Reason |
|---|---|---|
| one-line `{ ...; ...; }` blocks | 1 547 | clang-format never leaves several statements on one line |
| short one-line enums | 1 171 | with braces on a new line clang-format 18 expands every enum |
| several statements on one line (`a.X = 1; a.Y = 2;`) | 843 | (as above) |
| hand-wrapped `{...}` lists | 829 | without a column limit clang-format does not keep the breaks inside a list |
| ?: chains | 786 | it aligns every condition of the chain on its own line |
| several elements on one line (enumerators, lists) | 679 | it puts every element on its own line |
| hand-aligned case lines | 280 | the alignment style differs from file to file |
| other (wrapping, indentation) | 1 129 | partly real inconsistencies (wrong indentation) |

So the code base is not reformatted, and the CI check looks only at changed lines and only warns. While tuning,
ColumnLimit 120 / 140 / 160 were tried (21.6 / 17.3 / 16.8 % difference), `0` is the closest;
`LambdaBodyIndentation: OuterScope` was chosen - with the default value clang-format 18 pulled the closing bracket onto
the last statement's line in calls that take several multi-line lambdas (`...; }, [this]() {` - 93 lines, 6 files).

## Benchmarks (Release baseline results)

Details: [Benchmarks.md](Benchmarks.md). Rendering - llvmpipe (a software rasterizer), so the absolute ms are much
larger than on a real GPU; the numbers are for comparing changes.

| Benchmark | Result |
|---|---|
| 10 000 sprites | 24.5 ms / frame (with the GPU), 3 draw calls |
| 1 000 meshes, with / without instancing | 136.5 / 141.7 ms, 46 / 2 027 draw calls |
| ECS: 10 000 `CreateEntity` | 2.29 ms (229 ns each) |
| ECS: `Scene::Copy` of 10 000 objects (editor Play) | 6.93 ms |
| ECS: 1 000 script `OnUpdate` | 0.308 ms / frame |
| Serialization: a 2D scene with 10 000 objects, JSON save / load | 119 / 176 ms (8.8 MB) |
| Serialization: loading with the binary cache | 99 ms (3.2 MB) |
| Exported game (Debug engine, llvmpipe, 120 frames) | Platformer2D, Showcase3D, Adventure3D - `benchmark.json` in the artifact |

A problem the benchmarks found, now fixed: the scripts' `Destroy` queue was quadratic (10 000 of them - 525 ms, now
87 ms in Debug; `DeferredDestroyOnceEachAndLinear`).

## Other bugs found during the milestone

| Tool | Bug | Fix |
|---|---|---|
| Physics determinism test | bodies / joints were created in component pool order: editor Play and the exported game simulated differently | create them in scene order, `Scene::Copy` in hierarchy order |
| Clang Release build | the particles' random numbers came in a different order in GCC / Clang; an FMA contraction difference; a memory test was optimized away | expressions split, `-ffp-contract=off`, a volatile write |
| Clang build | the tests did not compile at all (`std::pair` with an incomplete type) | a `Member` struct |
| Hot reload test | a module the linker was still writing got loaded; the log to a pipe was fully buffered; a 423 MB copy in `/tmp/zamin-modules` | wait for stability, line buffering, `RemoveStaleModuleCopies` |
| Code coverage | the editor smoke test never drew the Inspector (its tab was hidden) | the tab is brought to the front: Editor/Panels coverage 21.2 → 41.6 % |
| Editor smoke test | (no bugs found - a deliberately planted log error, GL error and ImGui `End()` error were caught) | |

## CI

`.github/workflows/linux.yml` - 4 jobs: `build` (GCC and Clang, Release: unit tests, rendering, editor smoke, hot
reload, export + game builds, screenshots), `sanitizers` (`asan`, `ubsan-clang`), `format`, `coverage`. Every step
calls a script that was also run on the local computer. Artifacts: unit test results (JSON, JUnit), rendering images
and diffs, editor smoke logs and images, export logs and screenshots, **game builds** (`player-builds-<cc>`: 3
`.tar.gz` + `.sha256`, 14 days), sanitizer logs, the coverage report.

Note: the workflow was not run on GitHub Actions during this work - the YAML was checked with Python and every step's
command was run on the local computer.

## Known gaps and next steps

- **ThreadSanitizer** has not been run yet (the job system, the audio thread, the asset loading threads).
- **Editor coverage** is 43.6 %: the click / drag paths of many panels are tested only by hand; the editor smoke test
  opens the windows but does not interact with them.
- Rendering is tested only on Mesa llvmpipe (no real GPU drivers, no other OpenGL implementations); there are no
  Windows / macOS builds.
- `clang-tidy` / static analysis has not been applied yet.
- `Zamin/Events` coverage is low (18.8 %, a small module) and `Zamin/Scripting` is 67.8 %.
- The formatting check only warns: clang-format cannot express some habits of the house style.

## Measuring again

```bash
./build/bin/ZaminTests --timing --slowest 10
Tests/render_tests.sh && Tests/editor_smoke.sh && Tests/hot_reload_test.sh && Tests/package_games.sh
Tests/sanitize.sh address --smoke --editor-smoke --clean && Tests/sanitize.sh undefined --compiler clang --clean
Tests/coverage.sh --gui --clean
Tests/format_check.sh --stats --top 20
Tests/bench.sh --compare; Tests/render_bench.sh
```


## Seven items from the initial audit

1. A scene save error does not clear the dirty / history / autosave state; an export does not go on with an unsaved scene.
2. The scene and project configuration are written atomically, flush / close errors are checked; on a replace error the old file is kept.
3. The editor's script build starts through `RunProcess(argv)`, without a shell. `$()` or a backtick in a folder name is not executed.
4. Incomplete or repeated shader stages are handled: a log and an empty shader, not `std::out_of_range`.
5. Undo has a default limit of 128 MiB of stored data. Scene copies, prefab file edits, names and selections are
   counted; allocator overhead and temporary serializer memory do not count toward this limit.
   When the current state alone is larger than the limit, it stays as the only state. A stored old snapshot is remembered with a weak reference.
6. The editor services moved into a separate library; the large inspector / build modules and the editor unit tests moved into separate files.
   The monolithic `EditorLayer.cpp` and the remaining main test file can be split further in later changes; this refactor does not rewrite the whole code base.
7. The default CPU profile is x86-64/SSE2. AVX2/FMA only with an explicit opt-in; [requirements](BuildAndExport.md#the-cpu-profile-and-a-runtime-without-the-editor-services).

Regressions: `SafetyTests.cpp`, `EditorServicesTests.cpp`, `TerrainTests.cpp`. `ZAMIN_EDITOR_TERRAIN=test` also checks
inside the real editor that dirty, history and autosave are kept after a save error.


Check results (2026-11-09): 645/645 unit tests, 12/12 render cases, editor smoke 265/265
(OpenGL/ImGui errors 0), docs check 0 problems. `ZAMIN_EDITOR_TERRAIN=test` confirmed that dirty/history/autosave are
kept on a save error. With the `ZaminStandalone` library, without ImGui, the real Player opened a map of 271 objects.
Hot reload passed with two script versions in a folder with a space, an apostrophe and `$()`; no shell marker file was created.
Under QEMU x86-64/SSE2 (SSE3/SSE4/AVX/AVX2/FMA/F16C/BMI/ABM/POPCNT off) the Jolt terrain collision
regression passed. The logs and JSON/JUnit reports are in `build-review/Audit/`.


### GPU terrain PBR — 2026-11-10

696/696 unit tests, 12/12 reference renders and the OpenGL 4.1 pixel-oracle terrain test passed. The caller's framebuffer is saved before the shadow atlas is resized; float paint normalization no longer calls a control upload on a repeated validation. The editor loaded four albedo/normal/ORM layers, and a map of 271 objects ran in the runtime without ImGui. Export reachability picked up all 12 source maps; the Player passed the screenshot and relocated-folder launch checks. The native SDK sample modules were rebuilt. The reports are in `build-review/TerrainPBR/`; the GPU driver matrix and large-world performance acceptance are still open.


### SDK ABI, GPU profiling and foliage authoring — 2026-11-10

The 707/707 unit and 12/12 reference render regression passed. A native fixture checked matching / mismatching / unmarked / stripped modules; the constructors of a mismatching module did not run, and a failed dlopen kept the previous class registry. A relocated SDK configured; when its header or toolchain was changed it was refused with a clear error. Editor hot reload kept a new field's default and the previous values. The native Platformer2D export ran with 26 classes, screenshot and relocation passed; an export with a mismatching module reported `Succeeded=false`.

The GL 4.1 GPU timestamp suite recorded 34 completed samples, 1 pending, 0 dropped; this is correctness evidence on software Mesa. Foliage API: region/offset, world normal (nonuniform parent), lock/hidden, invalid/runtime state, hierarchy/save/copy tests. In the real editor 89 roots were reprojected and Undo/Redo passed. Root/module/diagnostics/profiler screenshots and logs are in `build-review/SDKQuality/`. Separate GPU foliage culling/LOD and a physical GPU budget come in the next package.


## Upstream integration — 2026-11-10

The 13 commits on GitHub `main` up to `7f71a6c` were merged with the local terrain, foliage, visual graph, C++ editor and SDK/ABI work. The original history and both lines of work were kept. The terrain shader also uses the upstream `ZaminFrame` UBO; the upstream ELF linker-completion check was added to the relocated build/hot-reload code. The new UI keys were included in the translation coverage. A detach from a zero program on a shader link error was removed; the next terrain draw and a clean GL error state were checked in the regression. The visual graph GUI test allows time for pointer and button states to be observed under slow software rendering; the node, Undo/Redo and typed wire asserts are kept.

Linux Release / GCC 13.3 / Mesa llvmpipe check:

- 730/730 unit tests; all 8 non-GUI CTests (docs/snippets, bench smoke, sample assets, native ABI and the SDK manifest) passed.
- 12/12 reference renders; GL 4.3 foliage compute and the GL 4.1 CPU fallback, 0 pixel difference on 4096 instances / five cameras / the main images.
- GL 4.1 terrain PBR/cache/reload/shadow resize and shader link failure recovery; the GPU profiler and the runtime without UI.
- Showcase3D 224/224 and Platformer2D 266/266 editor steps: 0 GL/ImGui errors.
- The visual graph's real node/wire/Undo/Redo GUI test and the C++ editor's typing/save/completion/build/error navigation/recovery test.
- Real native hot reload v1→v2: the fields were kept and the scene file did not change.
- The FoliageWorkshop and Platformer2D exports: Player, screenshot, relocation; the native export loaded 26 script classes.

The evidence is local, in `build-review/IntegrationReview/`; these results do not replace frame-time acceptance on a physical GPU or on other OSes/drivers.


### CI compiler/sanitizer follow-up — 2026-11-10

Actions run `42877104904` after the `69140f2` push showed cases the local GCC checks
did not cover: `--no-undefined` in the Clang sanitizer DSO link and configuring the new native
module with the default GCC. The sanitizer DSOs use a policy that allows only the Clang runtime's
references; the normal build's no-undefined protection is kept.
`SanitizerSharedLink` confirmed launching a Clang ASan/UBSan/combined executable and detecting a real
overflow. The production export command picked the compiler with a real Clang SDK configuration,
while an explicit wrong GCC override was refused by the ABI gate.

The 128-byte leak stack in the ASan artifact goes through GLFW `extensionSupportedGLX` to
`glXQueryExtensionsString` (Mesa `25.2.8-0ubuntu0.24.04.4`). An LSan exception was added for that vendor
query only; Zamin/GlfwWindow and Mesa allocations in general are not excepted. A minimal GLFW probe on the
local `.2` Mesa package did not produce this leak; a 713-byte application allocation deliberately left behind
under that exception still showed up in the LSan report. For `63a6f67`, in [Actions 42882285887](https://github.com/abbosjon-dev/Zamin-Game-Engine/actions/runs/42882285887),
the Clang Release (with render/editor/hot reload/export), Clang UBSan, GCC ASan (with player/editor and all-panel
smoke), coverage and format jobs finished successfully. The full matrix's result is on that run's page.


## World-cell manifest v1 — 2026-11-10

The first part of P3: shared `.zworld` metadata for 2D/3D, double bounds, layer coordinates,
stable UUIDs and a deterministic dependency order. File/cell/dependency/nesting limits, duplicate JSON
keys, cycle and traversal/symlink checks; on a parse error the previous object is kept, save is atomic.
This stage does not include entity/GPU activation, runtime streaming, an editor panel or export integration.

Checks:

- The main Release build: the engine, every target and `ZaminStandalone` built successfully.
- The shared unit suite: **735/735**; non-GUI CTest: **9/9**, including docs/snippets, SDK/ABI and the sanitizer link regression.
- The five new manifest tests passed in a GCC and a Clang 18 standalone probe; Clang compiled with `-Wall -Wextra -Wpedantic -Werror`.
- The same five tests passed on the new manifest/parser code instrumented with ASan+UBSan; 0 sanitizer reports. The probe was linked against the UUID/FileSystem functions of the existing, uninstrumented engine library; this is not a sanitizer build of the whole engine.
- A 4096-cell dependency chain in reverse order, oversized/corrupt input, atomic file IO, symlink escape, worker parsing and keeping the previous state on an error were checked.
- A probe linked against the real runtime library without UI: roundtrip and failed-load preservation passed.

Evidence: local `build-review/WorldManifestReview/`; it also holds a screenshot of the existing FoliageWorkshop editor
with 4096 instances. The manifest metadata part does not change how the UI looks. Next: bounded async IO/decode,
versioned cancel/unload and main-thread activation/residency budgets.


## World-cell CPU staging v1 — 2026-11-10

`WorldCellLoader` takes the dependency closure from the manifest; with 1–4 private workers it performs bounded `.zscene` IO,
SAX preflight and the `SceneLoadJob` parse/migration. There are generational requests, stale-result discard,
input reservation, failure propagation and explicit retry. `Poll` announces ready results limited by
count; `TakeReady` hands the job of the matching generation to the caller. This is not runtime activation/unload,
texture decode/upload or real RAM/VRAM residency management; input reservation and DOM/scratch
memory are separate concepts. The limits and the shutdown/cancellation constraints are in [Terrain.md](Terrain.md).

Checks:

- The shared Release build: every target and `ZaminStandalone`; **744/744 unit**, **9/9 non-GUI CTest**.
- The nine new tests passed in GCC and Clang 18 probes with `-Wall -Wextra -Wpedantic -Werror`.
- Worker staging, generation/cancel/retry, dependency failure, backpressure with a single reservation,
  the camera demand switching 100 times and destruction with a pending worker were checked.
- Regressions for corrupt/large JSON, node/entity/nesting limits, duplicate keys, a future version,
  symlinks, FIFOs, directories and a swapped asset root passed.
- The real Platformer2D Level1 (old v1 → v5 migration, 108 entities) and FoliageWorkshop Forest
  (v5, 5 entities / 4096 packed instances) were parsed on a worker; the results match the normal scene parser,
  and no entity/GPU was activated during staging.
- The nine tests passed in an ASan+UBSan build of the new loader/probe code: 0 sanitizer reports.
  The existing engine library it links against is not instrumented; the whole-engine sanitizer check runs separately in the new CI.
- A separate probe linked against the runtime DSO without UI: worker staging → generation transfer → main-thread scene build passed.
- The TSan probe gave no result in this environment; even a minimal hello program printed
  `FATAL: ThreadSanitizer: unexpected memory mapping` at runtime start. No TSan coverage is claimed.

All 6 jobs of the [GitHub CI](https://github.com/abbosjon-dev/Zamin-Game-Engine/actions/runs/42886580325) for the previous `06d6055` push
finished successfully. This package's new remote CI result is assessed separately.
Evidence: local `build-review/WorldCellLoaderReview/`. Next: the main-thread activation/upload budget,
the physics/script lifecycle and safely unloading active cells.


## The large world streaming package — 2026-11-11 UTC

Delivered together: camera radius/hysteresis and XY/XZ/XYZ layer selection, a precomputed dependency
closure, slot/entity/declared CPU-GPU admission, bulk import and unload at the frame boundary, shared 2D/3D physics,
Project.StreamingWorld auto-start, an editor grid/policy/retry panel and two exportable demos.

Local GCC Release / Mesa software render check:

- **753/753 unit and 9/9 non-GUI CTest**: docs/snippets, benchmark smoke, ABI/SDK and the sanitizer link regression.
- Nine world tests: radius/hysteresis, offset/unload/return, dependency/layer/budget, UUID collision/retry,
  the script lifecycle once every entity exists, Stop/Single, export reachability.
- Real shared physics: a 2D and a 3D ball stood on a streamed floor and fell once the floor was unloaded.
- With a 4096-cell manifest and a 0.1 ms soft budget the last cell still activated; the planning cost did not cause starvation.
- A FIFO/malformed definition was refused; Save does not write the original scene file to a wrong extension.
- The same **9 tests also passed with the runtime DSO without UI**.
- The existing editor smoke: **224/224 Showcase3D and 266/266 Platformer2D** steps, 0 GL/ImGui errors.
- **12/12 reference renders** passed; this is a threshold-based regression, not a 0 pixel difference in every case.
- Clang 18 `-fsyntax-only -Werror`: the new runtime/import/manager/project/export and editor panel/build code passed.
- The real Player camera path: WorldWorkshop3D 660 frames, 21 activations / 15 unloads, peak admission 10;
  WorldWorkshop2D 660 frames, 14 activations / 11 unloads, peak admission 7. Both had failed=0,
  Active=0 in the empty area and Active>0 again on the way back. The editor world panel was also checked with a screenshot.
- Both demo exports: the Release native module, the standalone Player, a screenshot and relocation to another folder passed.
  An export with a missing world-cell scene returned `Succeeded=false` and a clear error.

The evidence is local, in `build-review/WorldPackage/`. Source/declared reservations are not real RSS/VRAM;
asset cache eviction, hard timing, a physical GPU budget, floating origin and HLOD are not marked as done.
A single entity build/resolve, activation or callback is not interrupted midway. The authoring limits and save
semantics are in [Terrain.md](Terrain.md). All 6 CI jobs of the previous `9d6ec43` push passed;
the new remote matrix for this larger package starts after the push, and the local Clang syntax check
does not replace a Clang/sanitizer build of the whole engine.


## The world asset streaming package — 2026-11-23

Three items of the P3 "world and asset streaming" track: a frame-time gate with strict budgets for texture/model
decode and GPU upload, RAM/VRAM residency limits and their regressions, and a repeatable camera path and reports with a
many-cell asset demo. The structure and limits —
[Terrain.md](Terrain.md#the-asset-budget-residency-limits-and-the-camera-path), the tests —
[Testing.md](Testing.md#world-asset-streaming-budget-limit-and-demo).

What was added:

- The `AsyncLoader` upload budget (bytes and calls, chunked uploads); a texture is uploaded row by row with a
  placeholder until it is ready; `TextureLibrary::Stage/LoadStaged/ReleasePending`, `Model::Stage` — decode/parse and
  the mip chain on a worker; `WorldAssetStager` — per-file / per-cell / total staging budgets; the `Staging` stage of
  `WorldStreaming` and the `AssetStreaming` policy (off by default: old worlds do not change).
- `EvictOnPressure`: at the RSS / requested-GPU limit the farthest cell is evicted, a cell is refused up front by its
  measured GPU size, heap memory is returned to the OS on a helper thread, `MaxAssetReleaseBytesPerFrame`.
- `WorldTour` (`.ztour`), the Player's `ZAMIN_WORLD_TOUR` / `ZAMIN_WORLD_REPORT` hooks, the asset/limit section of the
  World Streaming panel, `Projects/WorldGallery3D` and `Tools/make_world_gallery.py`.

Measurements (GCC Debug engine, Mesa llvmpipe `LP_NUM_THREADS=2`, 4 CPUs, xvfb; a 1080-frame tour, 240 warm-up frames).
The heavy world: 24 cells, every texture 2048² (16 MiB with mips), a model of 5184 triangles, a 640×360 window,
an upload budget of 2 MiB / 8 calls per frame:

| | with the budget | the old path (`AssetStreaming: false`) |
|---|---|---|
| image decode / model parse on the main thread | **0 / 0** | 118 / 8 |
| streaming work in one frame (world update + upload), max | **13.99 ms** | 88.66 ms |
| frames with more than 30 ms of streaming work | 0 | 108 |
| frame time p50 / p95 / p99 | 32.79 / 44.57 / 51.53 ms | 35.57 / 68.17 / 103.11 ms |
| frames 40 ms longer than the median (of them with streaming work) | 1 (0) | 39 (38) |
| bytes / calls sent in one frame, max | 2 097 152 / 2 | — |
| RSS peak / requested GPU peak | 839 / 406 MiB | 835 / 406 MiB |
| activations / unloads | 56 / 48 | 116 / 108 |

0 uploads over the budget, a staging peak of 256 MiB (= the limit), 15 cancelled cells, 345 uploads deferred to the next
frame. The streaming work is gated in the main thread's CPU time since 2026-11-28 (wall time when the work blocked, see
Testing.md): on an idle machine the two agree (14.53 ms wall / 14.54 ms CPU at most); with 8 busy loops on the 4 vCPUs
one upload piece took 50.84 ms of wall time for 16.57 ms of CPU (5 involuntary switches, 0 voluntary). With the budget cells appear more slowly (a 16 MiB texture at 2 MiB/frame takes 8+ frames): that is why there
are fewer activations in the fast camera stage. The frame-time maximum (337 ms, 376 ms on the old path) is in both
cases the renderer compiling a shader variant for the first time — streaming work in that frame was 0.2 ms. With an
8 MiB cell budget 17 stagings were refused, 0 activations, 0 uploads.

Residency (the same heavy world):

- A two-lap tour without limits (2160 frames): 105 activations / 97 unloads, 30 cancellations, 0 failed, 0 decode/parse
  on the main thread; requested GPU in the empty area 342 → 342 MiB, lap peak 406 → 406 MiB, RSS peak
  819 → 819 MiB (no growth).
- A requested-GPU limit of 325.8 MiB (peak without a limit 406): peak **325.6 MiB** (did not reach the limit), 23 cells
  refused without loading, 2 evicted, up to 7 active cells, 0 failed.
- An RSS limit of 667 MiB (peak without a limit 819): 115 pressure frames, the heap returned to the OS 37 times (on a
  helper thread, the longest 8.4 ms), peak 709 MiB (42 MiB over the limit — work in flight when the limit was crossed),
  up to 9 active cells, 0 failed. The RSS limit is based on observation: it is not a hard ceiling.
- A broken world (256 px): a missing cell scene and corrupt cell JSON — exactly 2 failed; a corrupt and a missing texture,
  a corrupt model — 9 unreadable-file reports, the other cells active (up to 10), 0 decode/parse on the main thread.

Demo (`Projects/WorldGallery3D`, 512 px, 1280×720): two tours — the same camera path, at the rest points
(frames 239 / 419 / 659 / 919 / 1079) active cells 8 / 4 / 5 / 0 / 8, 79 activations / 71 unloads in both;
frame time p50 66.86 ms, p95 98.11, p99 111.84; streaming work at most 3.54 ms in all three tours; RSS 303 → 326 MiB, requested GPU
100 → 110 MiB. Export: 190 files, 52.4 MB; the same tour in the relocated folder — the same camera and rest points,
p50 69.91 ms, RSS peak 295 MiB, 0 unreadable files. The project is byte-identical to the generator output.

Tests: 1368/1368 unit (15 new, without GL: upload budget, stager, policy, limit, tour, the demo save/reload/export
plan), `--quick` 1356/1356; non-GUI CTest 17/17, docs 2/2; world/residency GUI CTest 11/11 — with `AssetResidencyGPU`
(real GL: row-by-row upload, a staged cell, return, cancellation, fast camera, release budget, Retry) and three
`WorldAssetStreaming_*` stages; 12/12 reference renders; EditorSmoke.

Limits: llvmpipe results are not an estimate of physical GPU speed. The byte budget bounds the work; creating /
destroying GL objects takes the driver's time (on llvmpipe a single upload chunk with a 16 MiB texture's storage takes up to 14 ms; in the GPU-limit tour
a single world update with a cache release took 13.8 ms, an upload 20.5 ms). Requested GPU bytes are not physical VRAM. The decode of terrain layer
textures, fonts, animation clips and embedded images does not count toward the budget. The remote
compiler/sanitizer matrix was not run for this package (not pushed).
Evidence: local `build/WorldAssetStreaming/Final/` (reports, logs, screenshots).

