#!/usr/bin/env python3
"""The large world flythrough (ctest WorldScaleFlythrough, docs/Testing.md, docs/Benchmarks.md): world partition v2
end to end on a world generated at test time.

Tools/samples/gen_world_scale.py --size 32 writes a 32 x 32 WorldScale (1024 cells of 64 m: terrain tiles with mesh
colliders, packed foliage and 32 props each, ~35 000 entities, 16 always-loaded waystones) into the output folder;
ZaminBench --world --check flies its camera out along two edges, turns back half way along the first, and returns
diagonally to the start, at 4 m a frame, once with the camera alone and once with a second streaming source (a
server's second player). --check gates (exit code 3 otherwise): a prop moved and one removed in the start cell are
there as left after the cell was unloaded and loaded again; no frame ended over the CPU / GPU budget; the streaming
update never took more than --hitch-ms (30) of main-thread CPU time and its 99th percentile stayed within --p99-ms
(16.7) (ThreadClock - not wall time, which a preempted VM inflates); the 3D physics world held exactly one body per
Rigidbody3D of the loaded cells; no cell failed; cells were cancelled when the camera jumped away and back. HLOD and the
floating origin (docs/Terrain.md): the proxies are baked first (missing / stale ones), no frame had a gap (a cell in reach
drawn by neither its content nor its proxy), proxies were swapped; a third flight on the same world generated 50 km out
(--origin 50000) rebases every 1024 m: rebases happened, none over --hitch-ms, the camera never farther than the rebase
distance from the scene's origin, and the same streaming / persistence / physics gates. A real GL context: run under
xvfb (Mesa llvmpipe).

    python3 Tests/world_scale_test.py --build build --out build/WorldScale [--hitch-ms 30] [--p99-ms 16.7]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

repo = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument("--build", default=str(repo / "build"))
ap.add_argument("--out", default=None)
ap.add_argument("--size", type=int, default=32)
# A Debug build's gates (the ctest's): no streaming update over 30 ms of main-thread CPU time - the hard gate of the
# world asset streaming test too - and its 99th percentile within a 60 Hz frame. A Release build measured a 5.5-8 ms
# maximum on the same flight (docs/Benchmarks.md).
ap.add_argument("--hitch-ms", default="30")
ap.add_argument("--p99-ms", default="16.7")
args = ap.parse_args()
build = Path(args.build).resolve()
out = Path(args.out or build / "WorldScale").resolve()
if out.exists():
    shutil.rmtree(out)
out.mkdir(parents=True)
subprocess.run([sys.executable, str(repo / "Tools/samples/gen_world_scale.py"), "--size", str(args.size), "--out", str(out)], check=True)
far = out / "far"
subprocess.run([sys.executable, str(repo / "Tools/samples/gen_world_scale.py"), "--size", str(args.size), "--origin", "50000", "--out", str(far)], check=True)
env = dict(os.environ, LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe", HOME=str(out / "home"))
(out / "home").mkdir()
failures = 0
for sources, project, name in ((1, out / "WorldScale", "1"), (2, out / "WorldScale", "2"), (1, far / "WorldScale", "far")):
    report = out / f"flythrough-{name}.json"
    command = ["xvfb-run", "-a", "-s", "-screen 0 1600x900x24 -nolisten tcp", str(build / "bin/ZaminBench"), "--world", "--project",
               str(project), "--size", "320x180", "--check", "--sources", str(sources), "--hitch-ms", args.hitch_ms, "--p99-ms", args.p99_ms, "--json", str(report)]
    run = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (out / f"flythrough-{name}.log").write_text(run.stdout)
    for line in run.stdout.splitlines():
        if not line.startswith("\x1b") and not line.startswith("["):
            print(line)
    if run.returncode != 0 or not report.exists():
        print(f"FAILED: the flythrough {name} (exit {run.returncode})")
        failures += 1
        continue
    r = json.loads(report.read_text())
    assert r["Cells"] >= 1024 and r["Persisted"] and r["BudgetOvershootFrames"] == 0 and r["Hitches"] == 0, r
    h, o = r["HLOD"], r["FloatingOrigin"]
    assert h["Enabled"] and h["GapFrames"] == 0 and h["Swaps"] > 0 and h["PeakVisible"] > 0, h
    if name == "far":
        assert o["Rebases"] > 0 and o["FarthestLocal"] <= o["Distance"] + 72 and o["Origin"][0] > 49000, o
    print(f"PASS {name}: HLOD {h['PeakVisible']} proxies drawn at peak ({h['PeakTriangles']} triangles), {h['Swaps']} swaps, 0 gaps, "
          f"tick max {h['WorstTickMs']:.2f} ms; {o['Rebases']} rebases (worst {o['WorstRebaseMs']:.2f} ms, camera within {o['FarthestLocal']:.0f} m)")
    print(f"PASS {sources} source(s): {r['Loads']} loads, {r['Unloads']} unloads, {r['Cancellations']} cancelled, "
          f"{r['PriorityEvictions']} evicted by priority; streaming CPU p99 {r['Results']['world.StreamCpuP99']['Ms']:.2f} ms, "
          f"max {r['Results']['world.StreamCpuMax']['Ms']:.2f} ms; CPU budget peak {r['Results']['world.PeakAccountedCPUMiB']['Value']:.1f} MiB")
sys.exit(1 if failures else 0)
