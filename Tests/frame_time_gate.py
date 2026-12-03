#!/usr/bin/env python3
"""The reference-scene frame-time gate (P8 quality gate, docs/QualityGate.md#stable-frame-time).

A fixed set of scenes runs in the Release ZaminPlayer --benchmark under its own Xvfb (Mesa llvmpipe unless a GPU is
there) on a fixed game clock (ZAMIN_CAPTURE_FPS=30: every run simulates the same frames), the slices played by their demo
pilots, Night City flying its route, the Brookside samples orbiting their cameras. Every measured frame's wall time comes
back in the report; from it each run gives the median (p50), p95, p99, the slowest frame and the hitches: frames over 2x the
run's median (and at least 4 ms over it) and severe ones over 4x. A scene runs --runs times in one HOME (the first run
compiles the driver's shader variants: its slowest frame is reported as "cold" and never gated); the gate takes the
median of the runs' numbers.

    python3 Tests/frame_time_gate.py --build build-release                       every scene, the table, frametime.json
    python3 Tests/frame_time_gate.py --build build-release --compare Tests/Baselines/frametime-release.json
                                                                                  fail (exit 1) when a scene is over its tolerance
    python3 Tests/frame_time_gate.py --build build-release --write-baseline Tests/Baselines/frametime-release.json
    python3 Tests/frame_time_gate.py --only NightCity --runs 5 --frames 600       one scene, longer
    python3 Tests/frame_time_gate.py --plot out.png                              the frame times of every scene's last run

Tolerances against the baseline (why these: docs/QualityGate.md#why-the-thresholds-on-llvmpipe): p50 +15 %, p95 +20 %,
p99 +30 % (each also at least +2 ms), hitches over 2x the median at most the baseline's + max(5, 50 %) per 1 000 frames,
severe hitches (4x) at most the baseline's + 2 per 1 000 frames, the slowest frame at most max(3 x the baseline's p99,
the baseline's slowest + 50 %; with --runs 1 - ctest FrameTimeGate - only reported: that run is cold). A run also fails on a non-zero exit, a missing report or an ERROR / GL error line in its log.
Exit code: 0 passed, 1 a scene failed or is over its tolerance, 2 the player is missing.
"""
import argparse
import json
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# (name, project, scene or None for the start scene, demo pilot, what moves)
SCENES = [
    ("LanternKeeper.Orchards", "LanternKeeper", "Orchards", True, "2D slice level, the demo pilot plays it"),
    ("BeaconPass.Pass", "BeaconPass", "Pass", True, "3D slice level, the demo pilot plays it"),
    ("Brookside2D", "Brookside2D", None, False, "2D content sample: atlas sprites, tilemap, the camera's path"),
    ("Brookside3D", "Brookside3D", None, False, "3D content sample: terrain, PBR props, packed foliage, the orbit camera"),
    ("NightCity", "NightCity", None, False, "large-scene sample: 1 598 lamps (clustered), occlusion culling, the fly-through"),
]
RESOLUTION = "640x360"
TOLERANCE = {"p50": (0.15, 2.0), "p95": (0.20, 2.0), "p99": (0.30, 2.0)}
FORBIDDEN = re.compile(r"(\bERROR\b|\bCRITICAL\b|GL_INVALID_|Assertion failed|Script module failed)")


def percentile(values, p):
    """Nearest-rank, as PlayerBenchmark does."""
    if not values:
        return 0.0
    v = sorted(values)
    k = max(0, min(len(v) - 1, int(round(p / 100.0 * len(v) + 0.5)) - 1))
    return v[k]


def analyse(frames):
    p50 = statistics.median(frames)
    hitch = [i for i, f in enumerate(frames) if f > 2.0 * p50 and f > p50 + 4.0]
    severe = [i for i, f in enumerate(frames) if f > 4.0 * p50 and f > p50 + 8.0]
    per_k = 1000.0 / max(len(frames), 1)
    # hitches in a row are one stall: count the clusters too
    clusters = sum(1 for n, i in enumerate(hitch) if n == 0 or hitch[n - 1] != i - 1)
    return {"frames": len(frames), "mean": round(statistics.fmean(frames), 3), "p50": round(p50, 3), "p95": round(percentile(frames, 95), 3),
            "p99": round(percentile(frames, 99), 3), "max": round(max(frames), 3), "hitches": len(hitch), "severe": len(severe),
            "hitch_clusters": clusters, "hitches_per_1000": round(len(hitch) * per_k, 2), "severe_per_1000": round(len(severe) * per_k, 2),
            "worst_frames": sorted(((round(f, 1), i) for i, f in enumerate(frames)), reverse=True)[:5]}


def run_scene(args, out, home, display, entry, run):
    name, project, scene, demo, _ = entry
    tag = f"{name}-{run + 1}"
    log, report = out / f"{tag}.log", out / f"{tag}.json"
    env = {k: v for k, v in os.environ.items() if not k.startswith("ZAMIN_")}
    env.update(HOME=str(home), DISPLAY=display, ZAMIN_CAPTURE_FPS="30", ZAMIN_RANDOM_SEED="7")
    if demo:
        env["ZAMIN_DEMO"] = "1"
    cmd = [str(args.player), str(ROOT / "Projects" / project), "--benchmark", str(args.frames), "--benchmark-warmup", str(args.warmup),
           "--benchmark-out", str(report), "--log-file", str(log), "--windowed", "--resolution", RESOLUTION, "--no-crash-dialog"]
    if scene:
        cmd += ["--scene", scene]
    proc = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    row = {"run": run + 1, "exit": proc.returncode}
    text = log.read_text(errors="replace") if log.exists() else ""
    row["log_problems"] = [line.strip()[:200] for line in text.splitlines() if FORBIDDEN.search(line)][:3]
    try:
        data = json.loads(report.read_text())
        row.update(analyse(data["Frames"]))
        row["renderer"] = data.get("Renderer", "")
        row["series"] = data["Frames"]
    except (OSError, ValueError, KeyError):
        row["error"] = "no report"
    return row


def combine(entry, runs):
    name, project, scene, demo, what = entry
    good = [r for r in runs if "p50" in r]
    out = {"scene": name, "project": project, "what": what, "runs": len(runs), "resolution": RESOLUTION,
           "failures": [f"run {r['run']}: exit {r['exit']}" for r in runs if r["exit"] != 0] +
                       [f"run {r['run']}: {r['error']}" for r in runs if "error" in r] +
                       [f"run {r['run']}: log: {r['log_problems'][0]}" for r in runs if r.get("log_problems")]}
    if not good:
        return out
    for key in ("mean", "p50", "p95", "p99", "max", "hitches_per_1000", "severe_per_1000", "hitch_clusters"):
        out[key] = round(statistics.median(r[key] for r in good), 3)
    out["cold_max"] = good[0]["max"]
    out["max_all"] = max(r["max"] for r in good)
    out["renderer"] = good[0].get("renderer", "")
    out["per_run"] = [{k: r[k] for k in ("p50", "p95", "p99", "max", "hitches", "severe")} for r in good]
    out["series"] = good[-1]["series"]
    return out


def compare(row, base, gate_max=True):
    """The scene against its baseline row: a list of what is over the tolerance. With one run (gate_max False) the slowest
    frame is the cold run's - the driver compiling its shader variants - and is reported, not gated."""
    over = []
    for key, (rel, floor) in TOLERANCE.items():
        limit = max(base[key] * (1.0 + rel), base[key] + floor)
        if row[key] > limit:
            over.append(f"{key} {row[key]:.1f} ms > {limit:.1f} ms (baseline {base[key]:.1f})")
    limit = base["hitches_per_1000"] + max(5.0, 0.5 * base["hitches_per_1000"])
    if row["hitches_per_1000"] > limit:
        over.append(f"hitches (>2x median) {row['hitches_per_1000']:.1f} / 1 000 frames > {limit:.1f} (baseline {base['hitches_per_1000']:.1f})")
    limit = base["severe_per_1000"] + 2.0
    if row["severe_per_1000"] > limit:
        over.append(f"severe hitches (>4x median) {row['severe_per_1000']:.1f} / 1 000 frames > {limit:.1f}")
    limit = max(3.0 * base["p99"], 1.5 * base["max"])
    if gate_max and row["max"] > limit:
        over.append(f"slowest frame {row['max']:.0f} ms > {limit:.0f} ms")
    return over


class Display:
    def __init__(self):
        self.proc = None
        self.display = os.environ.get("DISPLAY")
        if self.display and not os.environ.get("ZAMIN_FRAME_GATE_OWN_X"):
            return
        r, w = os.pipe()
        self.proc = subprocess.Popen(["Xvfb", "-displayfd", str(w), "-screen", "0", "1280x800x24", "-nolisten", "tcp"], pass_fds=(w,),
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
            self.proc.wait(timeout=10)


def plot(rows, png):
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        return False
    rows = [r for r in rows if r.get("series")]
    fig, axes = plt.subplots(len(rows), 1, figsize=(11, 2.1 * len(rows)), squeeze=False)
    for ax, r in zip(axes[:, 0], rows):
        s = r["series"]
        p50 = statistics.median(s)
        ax.plot(s, linewidth=0.8, color="#2a6fb0")
        ax.axhline(p50, color="#555555", linewidth=0.8, linestyle=":", label=f"p50 {p50:.1f}")
        ax.axhline(r["p99"], color="#b07a2a", linewidth=0.8, linestyle="--", label=f"p99 {r['p99']:.1f}")
        ax.axhline(2 * p50, color="#b02a2a", linewidth=0.8, label="hitch (2x p50)")
        ax.set_title(f"{r['scene']} - {RESOLUTION}, llvmpipe (last run)", fontsize=9)
        ax.set_ylabel("ms")
        ax.legend(fontsize=7, loc="upper right")
        ax.grid(True, alpha=0.3)
    axes[-1, 0].set_xlabel("measured frame")
    fig.tight_layout()
    fig.savefig(png, dpi=80)
    plt.close(fig)
    return True


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--build", type=Path, default=Path(os.environ.get("ZAMIN_BUILD_DIR", ROOT / "build-release")))
    p.add_argument("--frames", type=int, default=300)
    p.add_argument("--warmup", type=int, default=90)
    p.add_argument("--runs", type=int, default=3)
    p.add_argument("--only", help="scene names, comma separated")
    p.add_argument("--out", type=Path)
    p.add_argument("--compare", type=Path, help="a baseline: fail when a scene is over its tolerance")
    p.add_argument("--write-baseline", type=Path)
    p.add_argument("--plot", type=Path, help="a PNG of every scene's frame times (matplotlib)")
    p.add_argument("--timeout", type=int, default=600)
    args = p.parse_args()
    build = args.build if args.build.is_absolute() else ROOT / args.build
    args.player = build / "bin" / "ZaminPlayer"
    if not args.player.exists():
        print(f"missing: {args.player}")
        return 2
    cache = build / "CMakeCache.txt"
    build_type = re.search(r"CMAKE_BUILD_TYPE:STRING=(\w*)", cache.read_text()).group(1) if cache.exists() else "?"
    if build_type != "Release":
        print(f"note: a {build_type or 'default'} build - the gate and its baseline are for Release")
    entries = [e for e in SCENES if not args.only or e[0] in args.only.split(",")]
    out = (args.out or build / "FrameTimeGate").resolve()
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    display = Display()
    rows = []
    try:
        for entry in entries:
            home = Path(tempfile.mkdtemp(prefix="zamin-frame-gate-"))
            try:
                runs = [run_scene(args, out, home, display.display, entry, r) for r in range(args.runs)]
            finally:
                shutil.rmtree(home, ignore_errors=True)
            row = combine(entry, runs)
            rows.append(row)
            if "p50" in row:
                print(f"[frame-gate] {row['scene']:24s} p50 {row['p50']:6.1f}  p95 {row['p95']:6.1f}  p99 {row['p99']:6.1f}  max {row['max']:6.1f} "
                      f"(cold {row['cold_max']:.0f})  hitches {row['hitches_per_1000']:5.1f}/k  severe {row['severe_per_1000']:4.1f}/k", flush=True)
            else:
                print(f"[frame-gate] {row['scene']}: {row['failures']}", flush=True)
    finally:
        display.close()
    baseline = None
    if args.compare:
        baseline = json.loads(args.compare.read_text())
        for row in rows:
            base = baseline["Scenes"].get(row["scene"])
            if base is None:
                row["failures"].append("not in the baseline")
            elif "p50" in row:
                row["over"] = compare(row, base, gate_max=args.runs > 1)
                row["failures"] += row["over"]
    if args.plot and plot(rows, args.plot):
        print(f"plot: {args.plot}")
    report = {"Build": build_type, "Resolution": RESOLUTION, "Frames": args.frames, "Warmup": args.warmup, "Runs": args.runs,
              "Machine": f"{platform.machine()}, {os.cpu_count()} CPUs", "Scenes": {}}
    for row in rows:
        report["Scenes"][row["scene"]] = {k: v for k, v in row.items() if k not in ("series", "scene")}
    (out / "frametime.json").write_text(json.dumps(report, indent=1))
    if args.write_baseline:
        base = {"Build": build_type, "Resolution": RESOLUTION, "Frames": args.frames, "Runs": args.runs,
                "Renderer": next((r.get("renderer") for r in rows if r.get("renderer")), ""), "Scenes": {}}
        for row in rows:
            if "p50" in row:
                base["Scenes"][row["scene"]] = {k: row[k] for k in ("p50", "p95", "p99", "max", "hitches_per_1000", "severe_per_1000")}
        args.write_baseline.write_text(json.dumps(base, indent=1) + "\n")
        print(f"baseline written: {args.write_baseline}")
    lines = ["| Scene | p50 | p95 | p99 | max (cold) | hitches / 1 000 (>2x) | severe / 1 000 (>4x) | Result |", "|---|---|---|---|---|---|---|---|"]
    for row in rows:
        if "p50" not in row:
            lines.append(f"| {row['scene']} | - | - | - | - | - | - | FAIL |")
            continue
        lines.append(f"| {row['scene']} | {row['p50']:.1f} | {row['p95']:.1f} | {row['p99']:.1f} | {row['max']:.1f} ({row['cold_max']:.0f}) | "
                     f"{row['hitches_per_1000']:.1f} | {row['severe_per_1000']:.1f} | {'FAIL' if row['failures'] else 'ok'} |")
    for row in rows:
        for f in row["failures"]:
            lines.append(f"- **{row['scene']}**: {f}")
    (out / "summary.md").write_text("\n".join(lines) + "\n")
    print("\n".join(lines))
    failed = [r for r in rows if r["failures"]]
    print(f"\nFrame-time gate: {len(rows) - len(failed)} of {len(rows)} scenes passed (report: {out / 'frametime.json'})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
