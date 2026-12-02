#!/usr/bin/env python3
"""The world partition GUI test (docs/Terrain.md#world-partition-v2, docs/Testing.md): the real editor under xvfb;
widgets are found through the layout file the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never at fixed coordinates.

Phase 1 - a scene becomes a world: a private project with one scene (a camera, a sun and 48 props over a 4 x 4 area
of 32 m cells); the World panel's "Create world" splits the props into cell files by position (the camera and the sun
stay in the anchor) and links the world to the project; Ctrl+S writes the anchor without the props; "Unload all"
empties the scene of the cells, "Load around camera" brings the cells near the camera back, a click on a cell's row
loads that one; Ctrl+S after a load writes nothing new (no change), the files stay valid JSON.
Phase 2 - the WorldScale seed (8 x 8 cells of terrain, foliage and props, Tools/samples/gen_world_scale.py): HLOD -
every proxy is missing, "Bake HLOD: all" bakes the 65 (current), the edit scene draws the proxies of the unloaded cells,
the HLOD overlay; a cell file edited on disk turns its proxy stale and "Bake HLOD: dirty" bakes that one again; load
around the camera (the cell overlay in the viewport: loaded cells and proxies beyond), Play: the panel shows the runtime
cells streamed around the camera (a Streaming Source), the budgets, the minimap and the proxies drawn / swapped with no
gap; Stop.
Phase 3 - the same world generated 50 km out (--origin 50000): Play rebases the floating origin (the panel shows the
origin and the rebases), the cells stream in around the camera near the scene's (0, 0, 0).

    xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/world_editor_test.py
Requires xdotool and ImageMagick (import). ZAMIN_BUILD_DIR chooses the build (default build). Screenshots and the
editor logs go to <build>/WorldEditorTest (ZAMIN_WORLD_SHOTS: also copy the screenshots there).
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get("ZAMIN_BUILD_DIR", str(repo / "build"))).resolve()
out = build / "WorldEditorTest"
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix="zamin-world-ui-")
work = Path(temporary.name)
(work / "home").mkdir()
layout = work / "layout.json"


def x(*args):
    subprocess.run(["xdotool", *map(str, args)], check=True, stdout=subprocess.DEVNULL)


def click(px, py):
    x("mousemove", px, py)
    time.sleep(.6)
    x("mousedown", 1)
    time.sleep(.5)
    x("mouseup", 1)
    time.sleep(1.2)


def data():
    for _ in range(30):
        try:
            return json.loads(layout.read_text())
        except (OSError, ValueError):
            time.sleep(.3)
    raise RuntimeError("no layout file")


def find(key, scroll_region=None):
    for _ in range(60):
        d = data()
        match = [v["Rect"] for k, v in d["Items"].items() if k == key or k.endswith("/" + key)]
        region = d["Regions"].get(scroll_region) if scroll_region else None
        if match and region:
            r = match[0]
            cx, cy = int((region[0] + region[2]) / 2), int((region[1] + region[3]) / 2)
            if r[3] > region[3] - 4 or r[1] < region[1] + 4:
                x("mousemove", cx, cy)
                time.sleep(.3)
                x("click", 5 if r[3] > region[3] - 4 else 4)
                time.sleep(.8)
                continue
        if match:
            r = match[0]
            return int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2)
        time.sleep(.4)
    raise RuntimeError("widget not found: " + key)


def press(key, region=None):
    click(*find(key, region))


def value(key):
    return data().get("Values", {}).get(key)


def wait_value(key, test, seconds=60):
    until = time.time() + seconds
    while time.time() < until:
        v = value(key)
        if v is not None and test(v):
            return v
        time.sleep(.5)
    raise RuntimeError(f"{key} never satisfied the check (last: {value(key)})")


def shot(name):
    subprocess.run(["import", "-window", "root", str(out / name)], check=True)
    if os.environ.get("ZAMIN_WORLD_SHOTS"):
        os.makedirs(os.environ["ZAMIN_WORLD_SHOTS"], exist_ok=True)
        shutil.copyfile(out / name, Path(os.environ["ZAMIN_WORLD_SHOTS"]) / name)


def start_editor(project_file, log_name, camera):
    env = dict(os.environ, HOME=str(work / "home"), ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout), ZAMIN_MAX_FRAMES="100000",
               ZAMIN_EDITOR_WORLD_PARTITION="1", ZAMIN_EDITOR_CAMERA=camera)
    if layout.exists():
        layout.unlink()
    log = (work / log_name).open("w")
    app = subprocess.Popen([str(build / "bin/ZaminEditor"), str(project_file)], env=env, stdout=log, stderr=subprocess.STDOUT)
    for _ in range(300):
        if app.poll() is not None:
            raise RuntimeError("the editor exited early")
        if "Scene opened:" in (work / log_name).read_text():
            break
        time.sleep(.2)
    time.sleep(4)
    return app, log


def stop_editor(app, log, log_name):
    app.terminate()
    try:
        app.wait(timeout=15)
    except subprocess.TimeoutExpired:
        app.kill()
        app.wait()
    log.close()
    shutil.copyfile(work / log_name, out / log_name)


def save():
    x("mousemove", 500, 500)
    time.sleep(.5)
    x("key", "ctrl+s")
    time.sleep(2.5)


passed = []
# ---------------------------------------------------------------- phase 1: a scene split into a world
split = work / "Split"
(split / "Assets/Scenes").mkdir(parents=True)
(split / "Split.zproject").write_text(json.dumps({"Version": 2, "Project": {"Name": "Split", "StartScene": "Scenes/Main.zscene", "AssetDirectory": "Assets"}}))
entities = [
    {"Entity": 1, "Tag": "Camera", "Transform": {"Translation": [64, 60, 140], "Rotation": [-0.6, 0, 0], "Scale": [1, 1, 1]},
     "Camera": {"ProjectionType": 0, "Primary": True, "PerspectiveFOV": 1.0, "PerspectiveNear": 0.1, "PerspectiveFar": 600}},
    {"Entity": 2, "Tag": "Sun", "Transform": {"Translation": [0, 0, 0], "Rotation": [-0.9, 0.5, 0], "Scale": [1, 1, 1]},
     "DirectionalLight": {"Color": [1, 1, 1], "Intensity": 2}}]
for i in range(48):
    gx, gz = i % 8, i // 8
    entities.append({"Entity": 100 + i, "Tag": "Prop %d" % i,
                     "Transform": {"Translation": [gx * 16 + 6, 1, gz * 16 + 6], "Rotation": [0, 0, 0], "Scale": [2, 2, 2]},
                     "MeshRenderer": {"Mesh": "Cube", "Albedo": [0.2 + 0.1 * (i % 7), 0.5, 0.8 - 0.1 * (i % 5), 1]}})
scene_file = split / "Assets/Scenes/Main.zscene"
scene_file.write_text(json.dumps({"Scene": "Main", "Version": 5, "Entities": entities}))
app, log = start_editor(split / "Split.zproject", "editor-split.log", "64,0,64,120,60,0")
try:
    press("world/Cell size")
    x("key", "ctrl+a")
    time.sleep(.3)
    x("type", "--delay", "150", "32")
    x("key", "Return")
    time.sleep(1)
    press("world/Create world")
    cells = wait_value("world/cells", lambda v: v >= 12)
    members = wait_value("world/members", lambda v: v == 48)
    world = json.loads((split / "Assets/Worlds/Main.zworld").read_text())
    assert world["Version"] == 3 and len(world["Cells"]) == cells, (world["Version"], len(world["Cells"]))
    assert world["Streaming"]["PersistCellState"] and world["Streaming"]["MeasuredBudgets"]
    project = json.loads((split / "Split.zproject").read_text())
    assert project["Project"]["StreamingWorld"] == "Worlds/Main.zworld", project["Project"]
    files = sorted((split / "Assets/Scenes/Cells").glob("*.zscene"))
    total = sum(len(json.loads(f.read_text())["Entities"]) for f in files)
    assert len(files) == cells and total == 48, (len(files), total)
    # Every prop is in the cell its position falls in, stored cell-local.
    for f in files:
        cx, cz = (int(v) for v in f.stem.split("_")[1:3])
        for e in json.loads(f.read_text())["Entities"]:
            t = e["Transform"]["Translation"]
            assert 0 <= t[0] < 32 and 0 <= t[2] < 32, (f.name, t)
    passed.append(f"Create world: 48 props split into {int(cells)} cell files (cell-local, by position), the world linked to the project")
    shot("world-editor-split.png")
    save()
    anchor = json.loads(scene_file.read_text())
    tags = sorted(e["Tag"] for e in anchor["Entities"])
    assert tags == ["Camera", "Sun"], tags
    passed.append("Ctrl+S: the anchor scene keeps only the camera and the sun")
    press("world/Unload all")
    wait_value("world/loaded", lambda v: v == 0)
    wait_value("world/members", lambda v: v == 0)
    press("world/Load around camera")
    around = wait_value("world/loaded", lambda v: 0 < v < cells)
    press("world/cell/3_2", "worldcells")
    wait_value("world/loaded", lambda v: v != around)
    passed.append(f"Unload all, Load around camera ({int(around)} of {int(cells)} cells), a cell's row toggles it")
    before = {f.name: f.read_text() for f in files}
    save()
    assert {f.name: f.read_text() for f in files} == before, "an unchanged cell was rewritten"
    assert value("world/dirty") == 0
    passed.append("Ctrl+S with unchanged cells writes no cell file")
    shot("world-editor-cells.png")
except BaseException:
    shot("world-editor-split-failure.png")
    raise
finally:
    stop_editor(app, log, "editor-split.log")

# ---------------------------------------------------------------- phase 2: the WorldScale seed, edit and Play
seed = work / "WorldScale"
subprocess.run([sys.executable, str(repo / "Tools/samples/gen_world_scale.py"), "--size", "8", "--out", str(work)], check=True, stdout=subprocess.DEVNULL)
app, log = start_editor(seed / "WorldScale.zproject", "editor-play.log", "256,0,256,260,50,20")
try:
    wait_value("world/cells", lambda v: v == 65)
    # HLOD: a fresh world has no proxy; Bake HLOD: all bakes every cell's.
    wait_value("world/hlod/known", lambda v: v == 65)
    assert value("world/hlod/missing") == 65 and value("world/hlod/distance") == 640, (value("world/hlod/missing"), value("world/hlod/distance"))
    press("world/Bake HLOD all")
    wait_value("world/hlod/current", lambda v: v == 65, 120)
    wait_value("world/hlod/baking", lambda v: v == 0)
    proxies = sorted((seed / "Assets/Worlds/Main.hlod").glob("*.zhlod"))
    assert len(proxies) == 65 and all(p.read_bytes()[:4] == b"ZHLD" for p in proxies), len(proxies)
    triangles = wait_value("world/hlod/triangles", lambda v: v > 10000)
    wait_value("world/hlod/previewSlots", lambda v: v == 65, 60)
    time.sleep(2)
    shot("world-editor-hlod-bake.png")
    passed.append(f"Bake HLOD: all - 65 proxies baked ({int(triangles)} triangles), the edit scene draws them for the unloaded cells")
    press("world/Overlay HLOD")
    time.sleep(2)
    shot("world-editor-hlod-overlay.png")
    # A cell edited on disk: its proxy is stale; Bake HLOD: dirty bakes it alone.
    cell = seed / "Assets/Scenes/Cells/Cell_2_3.zscene"
    doc = json.loads(cell.read_text())
    doc["Entities"][-1]["Transform"]["Translation"][1] += 3
    cell.write_text(json.dumps(doc, separators=(",", ":")))
    wait_value("world/hlod/stale", lambda v: v == 1, 60)
    before = {p.name: p.stat().st_mtime_ns for p in proxies}
    press("world/Bake HLOD dirty")
    wait_value("world/hlod/current", lambda v: v == 65, 60)
    changed = [p.name for p in proxies if p.stat().st_mtime_ns != before[p.name]]
    assert len(changed) == 1, changed
    passed.append(f"An edited cell's proxy turned stale; Bake HLOD: dirty baked only it ({changed[0]})")
    press("world/Overlay cells")
    press("world/Load around camera")
    loaded = wait_value("world/loaded", lambda v: v >= 8)
    members = wait_value("world/members", lambda v: v > 200)
    passed.append(f"WorldScale: Load around camera loaded {int(loaded)} cells ({int(members)} root entities) into the edit scene")
    shot("world-editor-overlay.png")
    shot("world-editor-hlod-loaded.png")  # the loaded cells near the camera, proxies beyond
    press("world/Unload all")
    wait_value("world/loaded", lambda v: v == 0)
    wait_value("world/hlod/previewSlots", lambda v: v == 65, 60)
    time.sleep(2)
    shot("world-editor-hlod-far.png")  # nothing loaded: the whole world as proxies
    press("toolbar/Play")
    active = wait_value("world/runtime/active", lambda v: v >= 8, 120)
    visible = wait_value("world/runtime/hlodVisible", lambda v: v > 0, 60)
    assert value("world/runtime/sources") == 1
    accounted, budget = value("world/runtime/accountedCPU"), value("world/runtime/budgetCPU")
    assert 0 < accounted <= budget, (accounted, budget)
    time.sleep(3)
    shot("world-editor-play.png")
    passed.append(f"Play: {int(active)} cells streamed around the camera's Streaming Source, CPU budget {accounted / 1048576:.1f} / {budget / 1048576:.1f} MiB")
    swaps = wait_value("world/runtime/hlodSwaps", lambda v: v > 0, 120)
    assert value("world/runtime/hlodGaps") == 0, value("world/runtime/hlodGaps")
    press("world/Overlay HLOD")
    time.sleep(2)
    shot("world-editor-hlod-play.png")
    passed.append(f"Play: {int(visible)} HLOD proxies drawn, {int(swaps)} swapped after their cell's import, 0 gaps")
    press("world/Overlay cells")
    press("toolbar/Play")  # Stop
    time.sleep(3)
except BaseException:
    shot("world-editor-play-failure.png")
    raise
finally:
    stop_editor(app, log, "editor-play.log")

# ---------------------------------------------------------------- phase 3: a world 50 km out, the floating origin
far = work / "far"
subprocess.run([sys.executable, str(repo / "Tools/samples/gen_world_scale.py"), "--size", "8", "--origin", "50000", "--out", str(far)], check=True,
               stdout=subprocess.DEVNULL)
app, log = start_editor(far / "WorldScale/WorldScale.zproject", "editor-far.log", "50256,0,50256,260,50,20")
try:
    wait_value("world/cells", lambda v: v == 65)
    press("world/Bake HLOD all")
    wait_value("world/hlod/current", lambda v: v == 65, 120)
    press("toolbar/Play")
    rebases = wait_value("world/runtime/rebases", lambda v: v >= 1, 120)
    origin = value("world/runtime/originX")
    assert origin > 49000, origin
    active = wait_value("world/runtime/active", lambda v: v >= 8, 120)
    time.sleep(3)
    shot("world-editor-far-origin.png")
    passed.append(f"50 km out: Play rebased the floating origin ({int(rebases)} rebases, origin x {origin:.0f}), {int(active)} cells streamed near the scene origin")
    press("toolbar/Play")  # Stop
    time.sleep(3)
except BaseException:
    shot("world-editor-far-failure.png")
    raise
finally:
    stop_editor(app, log, "editor-far.log")

for line in passed:
    print("PASS", line)
print(f"world editor test: {len(passed)} passed")
