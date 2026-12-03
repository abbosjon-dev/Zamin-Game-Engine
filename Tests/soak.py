#!/usr/bin/env python3
"""Long-session soak (ctest: Soak, labels soak and slow; docs/Quality.md#long-sessions): the player, the editor and a
networked session run for a set time while every process samples itself (ZAMIN_SOAK_SECONDS / ZAMIN_SOAK_FILE: resident
memory, heap in use from mallinfo2, the engine's GL objects, file descriptors, threads, entities and the frame-time
percentiles - Zamin/Core/SoakStats.h). A leak shows as a slope: a least-squares line through the samples after the
warm-up, judged against the thresholds below. A run also fails on a crash, a crash report, an ERROR / CRITICAL /
assertion line in a log, or a process that did not end as it should.

  player  - the sample games with their bots (ZAMIN_DEMO=1) on a fixed game clock: LanternKeeper and BeaconPass play
            their attract loops (menu -> levels -> victory -> menu: scene changes, shrine saves, the hero's transfer
            document saved and loaded between levels), Breakout plays its C++ module's bot.
  editor  - the editor's scripted session (ZAMIN_EDITOR_SOAK, Editor/src/EditorSoakTest.cpp) on copies of Showcase3D
            (windows opened / closed, edits with undo / redo, Play / Stop, the C++ module hot reloaded, an image
            reimported, saves and autosaves) and WorldWorkshop3D (the same plus every world cell unloaded and loaded
            again); each cycle this script also clicks the toolbar's Play and Stop buttons itself (xdotool, at the
            rectangle the layout file ZAMIN_EDITOR_VISUAL_LAYOUT gives), following the soak through the layout file's
            soak/phase value.
  net     - NetArena: a dedicated server and two headless bot clients on localhost through the link conditioner; one
            client is restarted again and again (SIGKILL and SIGTERM in turn) and comes back with its session file.

    python3 Tests/soak.py                                   every mode, the short profile (about 10 minutes)
    python3 Tests/soak.py --profile long                    every mode for 60 minutes each
    python3 Tests/soak.py --minutes 20 --only editor        one mode, 20 minutes per scenario
    python3 Tests/soak.py --only player --games Breakout    one game
    python3 Tests/soak.py --parallel                        the modes at the same time (long runs; noisier frame times)
    python3 Tests/soak.py --out DIR                         the samples, logs, report and plots there (default <build>/Soak)
    python3 Tests/soak.py --gate --minutes 1 --parallel     the quality gate's set (ctest SoakGate, docs/QualityGate.md): the slices,
                                                            Brookside2D / 3D and Night City in the player and the editor
    ZAMIN_SOAK_MINUTES=12 python3 Tests/soak.py --gate --jobs 5   its long run: 12 minutes a scenario, five at a time (~30 min)
    python3 Tests/soak.py --build build-asan --sanitizer    a sanitizer build (Tests/sanitize.sh's ASAN_OPTIONS ...): any report
                                                            fails, the RSS / heap gates are off (ASan's own allocator)

Leak thresholds (a metric fails only when both its slope and its growth over the steady window are over the limit:
the slope catches a slow leak in a long run, the growth floor keeps the noise of a short run from failing it):
  resident memory  slope > 12 MiB/h  and growth > 8 MiB
  heap in use      slope > 6 MiB/h   and growth > 4 MiB
  GL objects       slope > 30 /h     and growth > 8
  file descriptors any growth over 2 above the first steady sample (no slope: a descriptor leak is a step)
  threads          any growth over 2 above the first steady sample
  frame time p95   the last third's median over 1.5 x the first third's + 5 ms (a session that gets slower)
  GL objects by kind (textures, buffers, vertex arrays, framebuffers, programs, queries, syncs): the GL limits, per kind
  entities         per scene: growth over the steady window above 50 (or 20 % of the scene's median count); a game
                   that rebuilds its level inside one scene (PLAYER_PHASES: Breakout) is judged per level, and across
                   levels by the floor the game logs as each level starts (its entities outside the level's own
                   content, which leftovers would raise): it may rise by 10 over the run
The steady window starts after the warm-up: 20 % of the run (at least 20 s - 60 s in a run under 10 minutes -, at most
10 minutes) - first loads, shader compiles, caches filling. A run under 10 minutes (the short profile: ctest, CI) is a
smoke run: its growth floors are three times the ones above; the leak evidence is the long profile. Plots
(soak-<scenario>.png) need matplotlib; without it only the numbers are written.
Exit code: 0 passed, 1 a scenario failed, 2 a program is missing.
"""
import argparse
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True

THRESHOLDS = {
    "rss_mib": {"slope_per_hour": 12.0, "growth": 8.0, "unit": "MiB"},
    "heap_mib": {"slope_per_hour": 6.0, "growth": 4.0, "unit": "MiB"},
    "gl": {"slope_per_hour": 30.0, "growth": 8.0, "unit": "objects"},
}
STEP_LIMITS = {"fds": 2, "threads": 2}
ENTITY_GROWTH = 50  # entities a scene may gain over the steady window (or 20 % of its median count, the larger)
FORBIDDEN = re.compile(r"(\bERROR\b|\bCRITICAL\b|Assertion failed|ZM_ASSERT|Sanitizer|runtime error:|GL_INVALID_|Smoke error)")
# A short profile fits a CI job; the long one is the evidence run (docs/Quality.md).
PROFILES = {
    "short": {"player": 100, "editor": 120, "net": 75, "interval": 5, "reconnect": 15},
    "long": {"player": 3600, "editor": 3600, "net": 3600, "interval": 30, "reconnect": 120},
}
PLAYER_GAMES = {
    # game: (resolution, quality, what the bot does)
    "LanternKeeper": ("284x160", "Low", "attract loop: menu, Orchards, Crypt, victory; shrine saves, transfer save/load"),
    "BeaconPass": ("284x160", "Low", "attract loop: menu, the Pass, victory; checkpoint saves"),
    "Breakout": ("480x270", None, "C++ module bot"),
    # the P8 quality gate's samples (--gate)
    "Brookside2D": ("480x270", None, "content sample: the camera's path over the tilemap, atlas sprites and props"),
    "Brookside3D": ("480x270", None, "content sample: the orbit camera over terrain, packed foliage and PBR props"),
    "NightCity": ("480x270", None, "large scene: the fly-through; scripted keys (O, L, B, H, Space - each pressed twice) every few seconds"),
}
# Games that rebuild their level inside one scene (no scene load): the log line that starts a level. Breakout's bot
# clears the field and instantiates the next layout's bricks (62-91 of them, two entities each) in the same scene, so its
# entity count is a sawtooth - one slope over the window measures where the window starts and ends in it, not a leak.
# Such a run is judged per level, and across levels by the floor the game logs once each level is built: its
# entities outside the level's own content (the paddle, walls, HUD ...), which a leftover ball, power-up or effect
# would raise. (game: (the line that starts a level, the floor line with the count as its first group))
PLAYER_PHASES = {
    "Breakout": (r"Demo: level \d+ \(.*\) started", r"Demo: level \d+ field - (\d+) entities besides its bricks"),
}
FLOOR_GROWTH = 10  # entities the logged floor may rise over the run (a ball / effect caught mid-destruction: 1-2)
# Scripted input for a player without a bot: (keys pressed in turn, seconds between two, the keys that write a log line,
# the line they write) - L, B and Space change views / the fly-through silently.
PLAYER_INPUT = {
    "NightCity": (["o", "o", "l", "l", "b", "b", "h", "h", "space", "space"], 3.0, ("o", "h"), r"Occlusion culling (on|off)|Lamp shadows (on|off)"),
}
EDITOR_PROJECTS = {
    "Showcase3D": "panels, edits + undo/redo, Play/Stop (+ real clicks), hot reload, reimport, save/autosave",
    "WorldWorkshop3D": "the same + every world cell unloaded and loaded each cycle",
    # the P8 quality gate's projects (--gate): the slices and samples
    "LanternKeeper": "2D slice: every window, edits + undo/redo, Play/Stop (+ clicks), save, reload, scene switches (Orchards, Crypt)",
    "BeaconPass": "3D slice: the same, scene switch to the Pass",
    "NightCity": "large scene: the same; Play builds the city (C++ module, hot reloaded each cycle)",
    "Brookside2D": "2D content sample: the same, reimport of an atlas sprite",
    "Brookside3D": "3D content sample: the same, terrain / foliage scene",
}
GATE_GAMES = "LanternKeeper,BeaconPass,Brookside2D,Brookside3D,NightCity"
GATE_PROJECTS = "LanternKeeper,BeaconPass,NightCity,Brookside2D,Brookside3D"


# ------------------------------------------------------------------------------------------------ analysis
def fit(points):
    """Least squares y = a + b x; (b, a). Fewer than 3 points: (0, mean)."""
    n = len(points)
    if n < 3:
        return 0.0, (sum(y for _, y in points) / n if n else 0.0)
    mx = sum(x for x, _ in points) / n
    my = sum(y for _, y in points) / n
    sxx = sum((x - mx) ** 2 for x, _ in points)
    if sxx == 0:
        return 0.0, my
    b = sum((x - mx) * (y - my) for x, y in points) / sxx
    return b, my - b * mx


def median(values):
    v = sorted(values)
    if not v:
        return 0.0
    m = len(v) // 2
    return v[m] if len(v) % 2 else (v[m - 1] + v[m]) / 2


def warmup_seconds(duration):
    return min(max(0.2 * duration, 60.0 if duration < SHORT_RUN else 20.0), 600.0)


# A run shorter than this is a smoke run (the ctest / CI profile): a level that loads its next part, the editor's first
# visits of the other scenes and the driver's caches still land in its few minutes, so the growth floors are tripled
# there. The leak evidence is the long profile (docs/Quality.md); the crash, log, click, descriptor and thread gates are
# the same in both.
SHORT_RUN = 600.0
SHORT_FLOOR = 3.0


SANITIZER = False  # --sanitizer: ASan's allocator and quarantine make RSS / heap meaningless; their gates are reported only


def analyse(samples, duration):
    """The verdict on one process's samples: per metric slope, growth and pass / fail."""
    out = {"samples": len(samples), "metrics": {}, "failures": []}
    # (a sanitizer build is several times slower: fewer editor cycles; a short run's editor - one sample a cycle, ~50 s a
    # cycle for Beacon Pass in the Debug build next to a player - is a smoke run)
    if len(samples) < (2 if SANITIZER else 3 if duration < SHORT_RUN else 4):
        out["failures"].append(f"only {len(samples)} samples")
        return out
    warm = warmup_seconds(duration)
    steady = [s for s in samples if s["t"] >= warm]
    if len(steady) < 4:
        steady = samples[len(samples) // 3:] if len(samples) >= 6 else samples
    span_h = max((steady[-1]["t"] - steady[0]["t"]) / 3600.0, 1e-9)
    out["steady_from_s"] = round(steady[0]["t"], 1)
    out["steady_minutes"] = round(span_h * 60.0, 2)
    for key, limit in THRESHOLDS.items():
        points = [(s["t"] / 3600.0, float(s[key])) for s in steady]
        slope, intercept = fit(points)
        growth = slope * span_h
        floor = limit["growth"] * (SHORT_FLOOR if duration < SHORT_RUN else 1.0)
        failed = slope > limit["slope_per_hour"] and growth > floor and not (SANITIZER and key != "gl")
        out["metrics"][key] = {"first": round(points[0][1], 2), "last": round(points[-1][1], 2), "min": round(min(p[1] for p in points), 2),
                               "max": round(max(p[1] for p in points), 2), "slope_per_hour": round(slope, 3), "growth": round(growth, 2),
                               "limit": limit, "ok": not failed}
        if failed:
            out["failures"].append(f"{key} grows {slope:.2f} {limit['unit']}/h ({growth:.2f} {limit['unit']} over the steady window)")
    # The GL objects by kind (textures, buffers, programs, framebuffers ...): a leak of one kind can hide in the total
    # when another shrinks; the same limits as the total.
    kinds = sorted({k for s in steady for k in s.get("gl_kinds", {})})
    limit = THRESHOLDS["gl"]
    for kind in kinds:
        points = [(s["t"] / 3600.0, float(s.get("gl_kinds", {}).get(kind, 0))) for s in steady]
        slope, _ = fit(points)
        growth = slope * span_h
        floor = limit["growth"] * (SHORT_FLOOR if duration < SHORT_RUN else 1.0)
        failed = slope > limit["slope_per_hour"] and growth > floor
        out["metrics"][f"gl.{kind}"] = {"first": points[0][1], "last": points[-1][1], "max": max(p[1] for p in points),
                                        "slope_per_hour": round(slope, 3), "growth": round(growth, 2), "ok": not failed}
        if failed:
            out["failures"].append(f"GL {kind} grow {slope:.1f} /h ({growth:.1f} over the steady window)")
    check_entities(steady, out)
    for key, step in STEP_LIMITS.items():
        first = steady[0][key]
        top = max(s[key] for s in steady)
        last = steady[-1][key]
        failed = top - first > step
        out["metrics"][key] = {"first": first, "max": top, "last": last, "ok": not failed, "limit": step}
        if failed:
            out["failures"].append(f"{key} grew from {first} to {top} (limit +{step})")
    third = max(len(steady) // 3, 1)
    p95 = [s["frame_ms"]["p95"] for s in steady if s["frame_ms"]["n"] > 0]
    if len(p95) >= 3:
        early, late = median(p95[:third]), median(p95[-third:])
        failed = late > 1.5 * early + 5.0
        out["metrics"]["frame_p95_ms"] = {"early": round(early, 2), "late": round(late, 2), "ok": not failed}
        if failed:
            out["failures"].append(f"frame time p95 rose from {early:.1f} to {late:.1f} ms")
    out["metrics"]["entities"] = {"min": min(s["entities"] for s in steady), "max": max(s["entities"] for s in steady)}
    return out


def mark_phases(samples, log_text, marker):
    """Numbers each sample with the level it was taken in: the count of `marker` lines in the log before the sample's
    "SOAK frame=<n>" line (both written by the same process, in order)."""
    if not marker:
        return samples
    pattern = re.compile(marker[0])
    phase, by_frame = 0, {}
    for line in log_text.splitlines():
        if pattern.search(line):
            phase += 1
        elif (m := re.search(r"SOAK frame=(\d+) ", line)):
            by_frame[int(m.group(1))] = phase
    for s in samples:
        s["phase"] = by_frame.get(s.get("frame"), 0)
    return samples


def check_floor(log_text, marker, out):
    """Across levels: the floor the game logs as each level starts must not climb. (An exact count, not a sample of a
    moving one: no warm-up is left out.)"""
    if not marker:
        return
    floors = [int(m.group(1)) for m in re.finditer(marker[1], log_text)]
    if len(floors) < 3:
        if len(re.findall(marker[0], log_text)) >= 3:  # levels started, but their floor lines are missing
            out["failures"].append("levels started without the entity floor line the check reads (PLAYER_PHASES)")
        return
    points = [(float(n), float(v)) for n, v in enumerate(floors)]
    slope, _ = fit(points)
    growth = slope * (len(floors) - 1)
    failed = growth > FLOOR_GROWTH
    out["metrics"]["entities.floor"] = {"levels": len(floors), "first": floors[0], "last": floors[-1], "min": min(floors),
                                        "max": max(floors), "growth": round(growth, 1), "ok": not failed}
    if failed:
        out["failures"].append(f"the entity floor rises {growth:.0f} over {len(floors)} levels "
                               f"({floors[0]} -> {floors[-1]}, allowed {FLOOR_GROWTH})")


def check_entities(steady, out):
    """Entities: within one scene (and one level of it) the count may move - spawns, pickups - but must not climb."""
    def allowed_for(values):
        return max(ENTITY_GROWTH, 0.2 * median(values))

    for scene in sorted({s["scene"] for s in steady}):
        in_scene = [s for s in steady if s["scene"] == scene]
        phases = sorted({s.get("phase", 0) for s in in_scene})
        for phase in phases:
            points = [(s["t"] / 3600.0, float(s["entities"])) for s in in_scene if s.get("phase", 0) == phase]
            if len(points) < 6:
                continue
            slope, _ = fit(points)
            growth = slope * max(points[-1][0] - points[0][0], 1e-9)
            allowed = allowed_for([p[1] for p in points])
            failed = growth > allowed
            key = f"entities.{scene or '-'}" + (f".level{phase}" if len(phases) > 1 else "")
            out["metrics"][key] = {"first": points[0][1], "last": points[-1][1], "slope_per_hour": round(slope, 1),
                                   "growth": round(growth, 1), "ok": not failed}
            if failed:
                where = f"{scene} (level {phase})" if len(phases) > 1 else scene
                out["failures"].append(f"entities in {where} grow {growth:.0f} over the window (allowed {allowed:.0f})")


def read_samples(path):
    samples = []
    try:
        with open(path) as f:
            for line in f:
                line = line.strip()
                if line:
                    try:
                        samples.append(json.loads(line))
                    except ValueError:
                        pass
    except OSError:
        pass
    return samples


def log_problems(text):
    bad = [line.strip() for line in text.splitlines() if FORBIDDEN.search(line)]
    return bad


def plot(scenario, series, out_png, title):
    """RSS / heap, GL objects, descriptors / threads and the frame time p95 over time, one curve per process."""
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return False
    fig, axes = plt.subplots(2, 2, figsize=(12, 7), sharex=True)
    for name, samples in series.items():
        if not samples:
            continue
        t = [s["t"] / 60.0 for s in samples]
        axes[0][0].plot(t, [s["rss_mib"] for s in samples], label=f"{name} RSS")
        axes[0][0].plot(t, [s["heap_mib"] for s in samples], "--", label=f"{name} heap")
        axes[0][1].plot(t, [s["gl"] for s in samples], label=name)
        axes[1][0].plot(t, [s["fds"] for s in samples], label=f"{name} fds")
        axes[1][0].plot(t, [s["threads"] for s in samples], ":", label=f"{name} threads")
        axes[1][1].plot(t, [s["frame_ms"]["p95"] for s in samples], label=name)
    for ax, label in ((axes[0][0], "memory, MiB"), (axes[0][1], "GL objects"), (axes[1][0], "descriptors / threads"), (axes[1][1], "frame time p95, ms")):
        ax.set_ylabel(label)
        ax.grid(True, alpha=0.3)
        ax.legend(fontsize=7, loc="best")
    for ax in axes[1]:
        ax.set_xlabel("minutes")
    fig.suptitle(title)
    fig.tight_layout()
    fig.savefig(out_png, dpi=90)
    plt.close(fig)
    return True


# ------------------------------------------------------------------------------------------------ helpers
def base_env(home, extra=None):
    # (A sanitizer build's instrumented game modules: ZAMIN_SCRIPT_MODULE_DIR, Tests/sanitize.sh, goes through.)
    env = {k: v for k, v in os.environ.items() if not k.startswith("ZAMIN_") or k == "ZAMIN_SCRIPT_MODULE_DIR"}
    env.update(HOME=str(home), LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe")
    env.update(extra or {})
    return env


def crash_reports(*folders):
    found = []
    for folder in folders:
        if folder and Path(folder).exists():
            found += [str(p) for p in Path(folder).rglob("crash-*.txt")]
    return found


class Display:
    """An X server of its own when there is no DISPLAY (Xvfb), so the editor's clicks have a screen; `own`: always a new one
    (with --parallel the editor gets a screen of its own - a player window over its toolbar would take the Play clicks)."""

    def __init__(self, size="1280x800x24", own=False):
        self.proc = None
        self.display = None if own else os.environ.get("DISPLAY")
        if self.display:
            return
        r, w = os.pipe()
        self.proc = subprocess.Popen(["Xvfb", "-displayfd", str(w), "-screen", "0", size, "-nolisten", "tcp"], pass_fds=(w,),
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.close(w)
        number = b""
        while not number.endswith(b"\n"):
            chunk = os.read(r, 16)
            if not chunk:
                break
            number += chunk
        os.close(r)
        self.display = ":" + number.decode().strip()

    def close(self):
        if self.proc:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.proc.kill()


# ------------------------------------------------------------------------------------------------ player
def run_player(args, out, game, seconds, interval, display):
    resolution, quality, what = PLAYER_GAMES[game]
    name = f"player-{game}"
    home = out / "home" / name
    shutil.rmtree(home, ignore_errors=True)
    home.mkdir(parents=True)
    samples_file, log = out / f"{name}.jsonl", out / f"{name}.log"
    for f in (samples_file, log):
        f.unlink(missing_ok=True)
    env = base_env(home, {"DISPLAY": display, "ZAMIN_DEMO": "1", "ZAMIN_CAPTURE_FPS": "30", "ZAMIN_MAX_FRAMES": "100000000",
                          "ZAMIN_MAX_SECONDS": str(seconds), "ZAMIN_SOAK_SECONDS": str(interval), "ZAMIN_SOAK_FILE": str(samples_file),
                          "ZAMIN_RANDOM_SEED": "7"})
    cmd = [str(args.player), str(ROOT / "Projects" / game), "--no-splash", "--no-crash-dialog", "--windowed", "--resolution", resolution,
           "--log-file", str(log)] + (["--quality", quality] if quality else [])
    print(f"[soak] {name}: {seconds} s - {what}", flush=True)
    started = time.time()
    console = out / f"{name}.console.log"  # (stdout / stderr: a sanitizer's reports go there, not to the log file)
    keys_sent = 0
    with open(console, "w") as consolef:
        proc = subprocess.Popen(cmd, env=env, stdout=consolef, stderr=subprocess.STDOUT)
        script = PLAYER_INPUT.get(game)
        deadline = time.time() + seconds + 300
        next_key = time.time() + 15.0  # (after the start and the first scene)
        while proc.poll() is None and time.time() < deadline:
            if script and time.time() >= next_key:
                keys, every = script[0], script[1]
                send_key(display, proc.pid, keys[keys_sent % len(keys)])
                keys_sent += 1
                next_key = time.time() + every
            time.sleep(0.2)
        if proc.poll() is None:
            proc.kill()
        proc.wait()
    text = (log.read_text(errors="replace") if log.exists() else "") + "\n" + "\n".join(
        line for line in console.read_text(errors="replace").splitlines() if re.search(r"Sanitizer|runtime error:", line))
    samples = mark_phases(read_samples(samples_file), text, PLAYER_PHASES.get(game))
    verdict = analyse(samples, seconds)
    check_floor(text, PLAYER_PHASES.get(game), verdict)
    result = {"scenario": name, "kind": "player", "game": game, "what": what, "seconds": round(time.time() - started), "exit": proc.returncode,
              "processes": {game: verdict}, "series": {game: samples}}
    failures = list(result["processes"][game]["failures"])
    if proc.returncode != 0:
        failures.append(f"exit code {proc.returncode}")
    problems = log_problems(text)
    if problems:
        failures.append(f"{len(problems)} log problems, first: {problems[0][:200]}")
    reports = crash_reports(home)
    if reports:
        failures.append(f"crash report: {reports[0]}")
    if PLAYER_INPUT.get(game):
        keys, _, logged, line = PLAYER_INPUT[game]
        expected = sum(1 for n in range(keys_sent) if keys[n % len(keys)] in logged)
        seen = len(re.findall(line, text))
        if expected and seen < expected - 1:  # (the last one may land as the game closes)
            failures.append(f"scripted input: {expected} logged keys sent, only {seen} reached the game")
    scenes = sorted({s["scene"] for s in samples})
    result.update(keys_sent=keys_sent, scene_changes=len(re.findall(r"Scene loaded: ", text)), saves=len(re.findall(r"SaveData saved|SLICE_SAVED|Game saved", text)),
                  loads=len(re.findall(r"SLICE_RESUMED|Game loaded|SaveData loaded", text)), scenes=scenes, failures=failures)
    return result


def send_key(display, pid, key):
    """One key press to the player's window (focused first: there is no window manager on the test's X server)."""
    env = dict(os.environ, DISPLAY=display)
    found = subprocess.run(["xdotool", "search", "--pid", str(pid)], env=env, capture_output=True, text=True).stdout.split()
    if found:
        subprocess.run(["xdotool", "windowfocus", found[-1]], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["xdotool", "key", key], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


# ------------------------------------------------------------------------------------------------ editor
def xdo(display, *a):
    subprocess.run(["xdotool", *map(str, a)], env=dict(os.environ, DISPLAY=display), check=False, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def layout_data(layout):
    try:
        return json.loads(layout.read_text())
    except (OSError, ValueError):
        return None


def wait_layout(layout, test, seconds):
    until = time.time() + seconds
    while time.time() < until:
        d = layout_data(layout)
        if d and test(d):
            return d
        time.sleep(0.2)
    return None


def click_play(display, layout):
    d = wait_layout(layout, lambda d: "toolbar/Play" in d.get("Items", {}), 10)
    if not d:
        return False
    r = d["Items"]["toolbar/Play"]["Rect"]
    xdo(display, "mousemove", int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2))
    time.sleep(0.4)
    xdo(display, "mousedown", 1)
    time.sleep(0.25)
    xdo(display, "mouseup", 1)
    return True


def run_editor(args, out, project, seconds, interval, display):
    name = f"editor-{project}"
    work = Path(tempfile.mkdtemp(prefix=f"zamin-soak-{project}-"))
    try:
        copy = work / project
        shutil.copytree(ROOT / "Projects" / project, copy, ignore=shutil.ignore_patterns("Build", ".zamin"))
        home = work / "home"
        home.mkdir()
        layout = work / "layout.json"
        samples_file, log = out / f"{name}.jsonl", out / f"{name}.log"
        for f in (samples_file, log):
            f.unlink(missing_ok=True)
        env = base_env(home, {"DISPLAY": display, "ZAMIN_EDITOR_SOAK": str(seconds), "ZAMIN_EDITOR_SOAK_EXTERNAL": "90" if SANITIZER or args.jobs > 1 else "45" if args.parallel else "1",
                              "ZAMIN_EDITOR_SOAK_PLAY_FRAMES": "60", "ZAMIN_EDITOR_VISUAL_LAYOUT": str(layout), "ZAMIN_MAX_FRAMES": "100000000",
                              "ZAMIN_SOAK_FILE": str(samples_file), "ZAMIN_EDITOR_WORLD_PARTITION": "1"})
        print(f"[soak] {name}: {seconds} s - {EDITOR_PROJECTS[project]}", flush=True)
        started = time.time()
        with open(log, "w") as logf:
            proc = subprocess.Popen([str(args.editor), str(copy)], env=env, stdout=logf, stderr=subprocess.STDOUT)
            handled, clicks, missed = -1, 0, 0
            deadline = time.time() + seconds + 600
            while proc.poll() is None and time.time() < deadline:
                d = layout_data(layout)
                values = d.get("Values", {}) if d else {}
                cycle = values.get("soak/cycle")
                if values.get("soak/phase") == "external" and cycle is not None and cycle != handled:
                    handled = cycle
                    ok = click_play(display, layout) and wait_layout(layout, lambda d: d.get("Values", {}).get("soak/state") == "play", 60 if SANITIZER or args.jobs > 1 else 40 if args.parallel else 15)
                    time.sleep(1.0)
                    ok = ok and click_play(display, layout) and wait_layout(layout, lambda d: d.get("Values", {}).get("soak/state") == "edit", 60 if SANITIZER or args.jobs > 1 else 40 if args.parallel else 15)
                    clicks += 1 if ok else 0
                    missed += 0 if ok else 1
                time.sleep(0.3)
            if proc.poll() is None:
                proc.kill()
            code = proc.wait()
        text = log.read_text(errors="replace")
        samples = read_samples(samples_file)
        finished = re.search(r"Editor soak finished: (\d+) cycles", text)
        result = {"scenario": name, "kind": "editor", "project": project, "what": EDITOR_PROJECTS[project], "seconds": round(time.time() - started),
                  "exit": code, "processes": {project: analyse(samples, seconds)}, "series": {project: samples}, "external_clicks": clicks}
        failures = list(result["processes"][project]["failures"])
        if code != 0:
            failures.append(f"exit code {code}")
        if not finished:
            failures.append("the soak did not finish (no 'Editor soak finished' line)")
        problems = log_problems(text)
        if problems:
            failures.append(f"{len(problems)} log problems, first: {problems[0][:200]}")
        if missed or (samples and samples[-1].get("external_missed", 0) > 0):
            failures.append(f"external Play/Stop clicks missed: {missed} (editor: {samples[-1].get('external_missed') if samples else '?'})")
        counts = sorted({s["entities"] for s in samples})
        if len(counts) > 1:
            failures.append(f"the edit scene's entity count changed between cycles: {counts}")
        if project == "WorldWorkshop3D" and samples and samples[-1].get("world_cycles", 0) < 1:
            failures.append("no world cell cycle ran")
        last = samples[-1] if samples else {}
        result.update(cycles=int(finished.group(1)) if finished else 0, counters={k: last.get(k) for k in (
            "plays", "external_plays", "reloads", "reimports", "world_cycles", "saves", "scene_reloads", "panel_opens", "scene_switches", "undo_entries", "undo_mib")}, failures=failures)
        return result
    finally:
        shutil.rmtree(work, ignore_errors=True)


# ------------------------------------------------------------------------------------------------ net
def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def run_net(args, out, seconds, interval, reconnect):
    name = "net-NetArena"
    project = ROOT / "Projects" / "NetArena"
    work = out / "net"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    home = work / "home"
    home.mkdir()
    port = free_port()
    conditioner = "latency=30,jitter=5,loss=2"
    procs = []

    def start(label, extra, quit_after):
        samples_file = work / f"{label}.jsonl"
        log = open(work / f"{label}.log", "w")
        env = base_env(home, {"ZAMIN_SOAK_SECONDS": str(interval), "ZAMIN_SOAK_FILE": str(samples_file), "NETARENA_ROUND_SECONDS": "20"})
        cmd = [str(args.player), str(project), "--no-log-file", "--no-crash-dialog", "--quit-after", str(quit_after)] + extra
        p = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=work)
        procs.append((label, p, log))
        return p

    def client(label, seed, session, quit_after):
        return start(label, ["--headless", "--connect", f"127.0.0.1:{port}", "--net-bot", "--net-conditioner", f"{conditioner},seed={seed}",
                             "--net-session-file", str(work / f"{session}.session")], quit_after)

    print(f"[soak] {name}: {seconds} s - server + 2 bot clients, client B restarted every {reconnect} s", flush=True)
    started = time.time()
    server = start("server", ["--server", "--port", str(port), "--net-conditioner", f"{conditioner},seed=1"], seconds + 20)
    time.sleep(2.0)
    a = client("A", 11, "A", seconds + 5)
    restarts, kills, terms = 0, 0, 0
    b = client("B0", 20, "B", seconds + 5)
    while time.time() - started < seconds - reconnect / 2:
        time.sleep(min(reconnect, max(1.0, seconds - (time.time() - started))))
        if time.time() - started >= seconds - 5 or b.poll() is not None:
            break
        if restarts % 2 == 0:
            b.send_signal(signal.SIGKILL)
            kills += 1
        else:
            b.send_signal(signal.SIGTERM)
            terms += 1
        b.wait()
        restarts += 1
        time.sleep(1.0)
        remaining = max(10, int(seconds - (time.time() - started)) + 5)
        b = client(f"B{restarts}", 20 + restarts, "B", remaining)
    codes = {}
    for label, p, log in procs:
        try:
            codes[label] = p.wait(timeout=seconds + 120)
        except subprocess.TimeoutExpired:
            p.kill()
            codes[label] = "timeout"
        log.close()
    logs = {label: (work / f"{label}.log").read_text(errors="replace") for label, _, _ in procs}
    failures = []
    killed = {label for label, _, _ in procs if label.startswith("B") and label != f"B{restarts}"}
    for label, code in codes.items():
        if label in killed:
            continue
        if code != 0:
            failures.append(f"{label} exit code {code}")
    for label, text in logs.items():
        problems = log_problems(text)
        if problems:
            failures.append(f"{label}: {len(problems)} log problems, first: {problems[0][:200]}")
    resumed = sum(len(re.findall(r"Connected to \S+ as client \d+", logs[f"B{i}"])) for i in range(1, restarts + 1))
    if resumed < restarts:
        failures.append(f"only {resumed} of {restarts} restarted clients connected again")
    server_samples = read_samples(work / "server.jsonl")
    a_samples = read_samples(work / "A.jsonl")
    processes = {"server": analyse(server_samples, seconds), "client A": analyse(a_samples, seconds)}
    for who, verdict in processes.items():
        failures += [f"{who}: {f}" for f in verdict["failures"]]
    clients_seen = [s.get("clients", 0) for s in server_samples]
    for f in (work / "server.jsonl", work / "A.jsonl"):
        if f.exists():
            shutil.copyfile(f, out / f"{name}-{f.stem}.jsonl")
    reports = crash_reports(home)
    if reports:
        failures.append(f"crash report: {reports[0]}")
    return {"scenario": name, "kind": "net", "what": "server + 2 bot clients, B restarted (SIGKILL / SIGTERM in turn)", "seconds": round(time.time() - started),
            "exit": codes, "processes": processes, "series": {"server": server_samples, "client A": a_samples}, "restarts": restarts,
            "sigkill": kills, "sigterm": terms, "reconnected": resumed, "server_clients_max": max(clients_seen, default=0),
            "coins": len(re.findall(r"NETARENA collect by client", logs["server"])), "failures": failures}


# ------------------------------------------------------------------------------------------------ main
def summary_lines(results):
    lines = ["| Scenario | Time | Samples | RSS first -> last (slope/h) | Heap (slope/h) | GL | fds | threads | p95 ms | Result |",
             "|---|---|---|---|---|---|---|---|---|---|"]
    for r in results:
        for who, v in r["processes"].items():
            m = v["metrics"]
            if not m:
                lines.append(f"| {r['scenario']} ({who}) | {r['seconds']} s | {v['samples']} | - | - | - | - | - | - | FAIL |")
                continue
            rss, heap, gl = m["rss_mib"], m["heap_mib"], m["gl"]
            p95 = m.get("frame_p95_ms", {})
            lines.append(f"| {r['scenario']} ({who}) | {r['seconds']} s | {v['samples']} | {rss['first']} -> {rss['last']} ({rss['slope_per_hour']:+}) | "
                         f"{heap['first']} -> {heap['last']} ({heap['slope_per_hour']:+}) | {gl['first']} -> {gl['last']} | {m['fds']['first']} -> "
                         f"{m['fds']['max']} | {m['threads']['first']} -> {m['threads']['max']} | {p95.get('early', '-')} -> {p95.get('late', '-')} | "
                         f"{'FAIL' if r['failures'] else 'ok'} |")
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--build", type=Path, default=Path(os.environ.get("ZAMIN_BUILD_DIR", ROOT / "build")))
    p.add_argument("--out", type=Path)
    p.add_argument("--profile", choices=sorted(PROFILES), default="short")
    p.add_argument("--minutes", type=float, help="every scenario this long (overrides the profile)")
    p.add_argument("--editor-minutes", type=float, help="the editor's scenarios this long (default: --minutes; the gate's short run: "
                   "at least 2 - the editor samples once a cycle, ~10-20 s in the Debug build)")
    p.add_argument("--interval", type=float, help="seconds between samples (the profile's: 5 short, 30 long)")
    p.add_argument("--only", default="player,editor,net", help="modes: player,editor,net")
    p.add_argument("--games", default=",".join(list(PLAYER_GAMES)[:3]))
    p.add_argument("--projects", default=",".join(list(EDITOR_PROJECTS)[:2]))
    p.add_argument("--parallel", action="store_true", help="the modes at the same time")
    p.add_argument("--jobs", type=int, default=1, help="up to N scenarios at the same time, each editor on an X server of its own "
                   "(the long gate run: --gate --jobs 5, ZAMIN_SOAK_MINUTES=12)")
    p.add_argument("--sanitizer", action="store_true", help="a sanitizer build: no RSS / heap gates, longer waits; any report fails")
    p.add_argument("--gate", action="store_true", help="the P8 quality gate's set (docs/QualityGate.md): the slices, Brookside2D / 3D and "
                   "Night City in the player and the editor; ZAMIN_SOAK_MINUTES=<n> sets the time per scenario (the long run)")
    args = p.parse_args()
    if args.gate:
        if args.games == ",".join(list(PLAYER_GAMES)[:3]):
            args.games = GATE_GAMES
        if args.projects == ",".join(list(EDITOR_PROJECTS)[:2]):
            args.projects = GATE_PROJECTS
        if args.only == "player,editor,net":
            args.only = "player,editor"
    if os.environ.get("ZAMIN_SOAK_MINUTES"):  # (wins over --minutes: the long run of a ctest entry such as SoakGate)
        args.minutes = float(os.environ["ZAMIN_SOAK_MINUTES"])
    global SANITIZER
    SANITIZER = args.sanitizer
    args.build = args.build.resolve()
    args.player, args.editor = args.build / "bin" / "ZaminPlayer", args.build / "bin" / "ZaminEditor"
    out = (args.out or args.build / "Soak").resolve()
    out.mkdir(parents=True, exist_ok=True)
    modes = [m.strip() for m in args.only.split(",") if m.strip()]
    for exe in ([args.player] if {"player", "net"} & set(modes) else []) + ([args.editor] if "editor" in modes else []):
        if not exe.exists():
            print(f"missing: {exe}")
            return 2
    profile = dict(PROFILES[args.profile])
    if args.minutes:
        for k in ("player", "editor", "net"):
            profile[k] = int(args.minutes * 60)
    if args.gate and not args.editor_minutes and profile["editor"] < 120:
        args.editor_minutes = 2.0
    if args.editor_minutes:
        profile["editor"] = int(args.editor_minutes * 60)
    interval = args.interval or profile["interval"]
    display = Display()
    editor_display = Display(own=True) if args.parallel and "editor" in modes and len(modes) > 1 else display
    results = []
    try:
        jobs = []
        if "player" in modes:
            jobs.append(lambda: [run_player(args, out, g, profile["player"], interval, display.display) for g in args.games.split(",") if g])
        if "editor" in modes:
            jobs.append(lambda: [run_editor(args, out, pr, profile["editor"], interval, editor_display.display) for pr in args.projects.split(",") if pr])
        if "net" in modes:
            jobs.append(lambda: [run_net(args, out, profile["net"], interval, profile["reconnect"])])
        if args.jobs > 1:
            # Every scenario on its own, up to --jobs at a time; each editor gets an X server of its own (its clicks).
            import concurrent.futures

            def editor_alone(pr):
                own = Display(own=True)
                try:
                    return run_editor(args, out, pr, profile["editor"], interval, own.display)
                finally:
                    own.close()
            single = []
            if "player" in modes:
                single += [lambda g=g: run_player(args, out, g, profile["player"], interval, display.display) for g in args.games.split(",") if g]
            if "editor" in modes:
                single += [lambda pr=pr: editor_alone(pr) for pr in args.projects.split(",") if pr]
            if "net" in modes:
                single.append(lambda: run_net(args, out, profile["net"], interval, profile["reconnect"]))
            with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
                results += list(pool.map(lambda job: job(), single))
        elif args.parallel:
            import concurrent.futures
            with concurrent.futures.ThreadPoolExecutor(len(jobs)) as pool:
                for part in pool.map(lambda job: job(), jobs):
                    results += part
        else:
            for job in jobs:
                results += job()
    finally:
        display.close()
        if editor_display is not display:
            editor_display.close()
    for r in results:
        if plot(r["scenario"], r["series"], out / f"soak-{r['scenario']}.png", f"{r['scenario']} ({r['seconds']} s)"):
            r["plot"] = str(out / f"soak-{r['scenario']}.png")
    report = [{k: v for k, v in r.items() if k != "series"} for r in results]
    (out / "soak.json").write_text(json.dumps({"profile": args.profile, "interval": interval, "thresholds": THRESHOLDS, "steps": STEP_LIMITS,
                                               "results": report}, indent=1))
    lines = ["### Soak", ""] + summary_lines(results)
    for r in results:
        for f in r["failures"]:
            lines.append(f"- **{r['scenario']}**: {f}")
    (out / "summary.md").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a") as f:
            f.write("\n".join(lines) + "\n")
    failed = [r for r in results if r["failures"]]
    print(f"\nSoak: {len(results) - len(failed)} of {len(results)} scenarios passed (report: {out / 'soak.json'})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
