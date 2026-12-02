#!/usr/bin/env python3
"""The export of a world with HLOD proxies (ctest WorldHLODExport, docs/Terrain.md#hlod-proxies-for-unloaded-cells): a
copy of the committed WorldScale seed (8 x 8 cells, HLOD at 640 m, no proxies baked: they are not committed) is
exported by the real editor (ZAMIN_EDITOR_EXPORT, headless under xvfb). Checked:

1. the export succeeded and cooked the proxies (the editor log: "Export: HLOD proxies - 65 baked");
2. the package holds Worlds/Main.hlod/ with one current proxy per cell: 65 .zhlod files of format 1 whose scene hash
   is the FNV-1a hash of the packaged cell scene (the runtime's own staleness check);
3. the exported game, run headless for a few hundred frames (ZAMIN_PLAYER_STATS), finds all 65 proxies, draws some of
   them (its last frame's render statistics count world HLOD proxies too), with none stale or unreadable and no gap.

    xvfb-run -a -s '-screen 0 1600x900x24 -nolisten tcp' python3 Tests/world_hlod_export_test.py [--build build] [--keep]
"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

repo = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument("--build", default=os.environ.get("ZAMIN_BUILD_DIR", str(repo / "build")))
ap.add_argument("--frames", type=int, default=300)
ap.add_argument("--keep", action="store_true")
args = ap.parse_args()
build = Path(args.build).resolve()
work = Path(tempfile.mkdtemp(prefix="zamin-hlod-export-"))
(work / "home").mkdir()
runner = [] if os.environ.get("DISPLAY") else ["xvfb-run", "-a", "-s", "-screen 0 1600x900x24 -nolisten tcp"]
failures = []


def check(ok, what):
    print(("PASS " if ok else "FAIL ") + what, flush=True)
    if not ok:
        failures.append(what)


def fnv(data):
    h = 1469598103934665603
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


project = work / "WorldScale"
shutil.copytree(repo / "Projects/WorldScale", project, ignore=shutil.ignore_patterns("*.hlod", "Build"))
assert not list(project.glob("Assets/Worlds/*.hlod")), "the copy must start without proxies"
env = dict(os.environ, HOME=str(work / "home"), LIBGL_ALWAYS_SOFTWARE="1")
export = work / "export"

# 1. The export by the editor (its automation hook exports in the 5th frame, then it closes).
with (work / "editor.log").open("w") as log:
    code = subprocess.run(runner + [str(build / "bin/ZaminEditor"), str(project / "WorldScale.zproject")],
                          env=dict(env, ZAMIN_EDITOR_EXPORT=str(export), ZAMIN_MAX_FRAMES="8"), stdout=log, stderr=subprocess.STDOUT,
                          timeout=900).returncode
editor_log = (work / "editor.log").read_text(errors="replace")
report = export / "export-report.json"
check(code == 0 and report.exists() and '"Succeeded": true' in report.read_text(), f"the editor exported WorldScale (exit {code})")
cooked = re.search(r"Export: HLOD proxies - (\d+) baked, (\d+) up to date, (\d+) failed", editor_log)
check(bool(cooked) and cooked.group(1) == "65" and cooked.group(3) == "0", "the export cooked the 65 proxies: " + (cooked.group(0) if cooked else "no cook line"))

# 2. The package: one current proxy per cell.
proxies = sorted(export.rglob("Worlds/Main.hlod/*.zhlod"))
check(len(proxies) == 65, f"the package holds Worlds/Main.hlod with {len(proxies)} proxies")
current = 0
if proxies:
    assets = proxies[0].parent.parent.parent  # <assets>/Worlds/Main.hlod/x.zhlod
    world = (assets / "Worlds/Main.zworld").read_text()
    import json
    scenes = {int(c["ID"], 16): c["Scene"] for c in json.loads(world)["Cells"]}
    for p in proxies:
        head = p.read_bytes()[:104]
        version, = struct.unpack_from("<I", head, 4)
        scene_hash, cell = struct.unpack_from("<QQ", head, 16)
        scene = assets / scenes.get(cell, "missing")
        if head[:4] == b"ZHLD" and version == 1 and scene.exists() and fnv(scene.read_bytes()) == scene_hash:
            current += 1
check(current == 65, f"{current} of the packaged proxies are format 1 and current against the packaged cell scenes")

# 3. The exported game finds and draws them.
launcher = next(export.glob("*.sh"), None)
check(launcher is not None, "the package has a launcher")
if launcher:
    player_log = work / "player.log"
    with (work / "player-stdout.log").open("w") as out:
        code = subprocess.run(runner + [str(launcher), "--windowed", "--resolution", "640x360", "--log-file", str(player_log)],
                              env=dict(env, ZAMIN_MAX_FRAMES=str(args.frames), ZAMIN_PLAYER_STATS="1"), stdout=out, stderr=subprocess.STDOUT,
                              timeout=900).returncode
    text = player_log.read_text(errors="replace") if player_log.exists() else ""
    check(code == 0, f"the exported game ran {args.frames} frames (exit {code})")
    hlod = re.search(r"World HLOD: (\d+) proxies available, (\d+) resident, (\d+) drawn \((\d+) triangles\), (\d+) stale, (\d+) unreadable, (\d+) swaps, (\d+) gap frames", text)
    if hlod:
        available, resident, drawn, triangles, stale, unreadable, swaps, gaps = map(int, hlod.groups())
        check(available == 65 and resident > 0 and drawn > 0 and stale == 0 and unreadable == 0 and gaps == 0,
              f"the game's world HLOD: {hlod.group(0)}")
    else:
        check(False, "the game logged no world HLOD line")
    render = re.search(r"world HLOD: (\d+) proxies, (\d+) triangles, (\d+) calls", text)
    check(bool(render) and int(render.group(1)) > 0, "the last frame drew proxies: " + (render.group(0) if render else "no world HLOD in the render statistics"))
    errors = [line for line in text.splitlines() if re.match(r"^\[[^]]*\] (ERROR|CRITICAL) ", line)]
    check(not errors, f"no errors in the game log ({len(errors)})")

for name in ("editor.log", "player.log", "player-stdout.log"):
    if (work / name).exists():
        out = build / "WorldHLODExport"
        out.mkdir(exist_ok=True)
        shutil.copyfile(work / name, out / name)
if not args.keep:
    shutil.rmtree(work, ignore_errors=True)
else:
    print("kept:", work)
print(f"world HLOD export test: {'FAILED ' + str(len(failures)) if failures else 'passed'}")
sys.exit(1 if failures else 0)
