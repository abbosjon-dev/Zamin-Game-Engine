#!/usr/bin/env python3
"""The plugins GUI test (docs/Plugins.md, docs/Testing.md): the real editor under xvfb on a private copy of
Projects/PluginWorkshop with its two built plugins (Spinner: editor + game; SpinnerTools: editor only, depends on
Spinner) and two broken ones added by the test (Legacy: built for another plugin engine ABI; Orphan: needs a plugin the
project does not have). Widgets are found through the layout file the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never
at fixed coordinates.

Phase 1 - the Plugins window: Spinner and SpinnerTools are loaded, Legacy and Orphan failed and the window says why;
the inspector shows the selected entity's Spin component bound; the Plugins menu opens SpinnerTools' Spinners panel and
runs its menu item; the palette importer turns Data/Workshop.gpl into three materials.
Phase 2 - unload / load / reload without a restart: Unload Spinner asks first (the scene uses Spin and SpinnerTools
depends on it) - "Keep data" unloads both, the panel closes, the inspector shows Spin unbound with its values; Load
brings it back bound; Reload loads it again; "Strip components and unload" removes the components (the saved scene has
none), Ctrl+Z brings them back (saved again: they are there); disabling SpinnerTools is written to the project.
Phase 3 - export: the editor exports the game (ZAMIN_EDITOR_EXPORT): Game/Plugins has Spinner only, the report lists
SpinnerTools as left out, and the exported player loads Spinner and turns the three cubes.

    xvfb-run -a -s '-screen 0 1600x1000x24 -nolisten tcp' python3 Tests/plugin_editor_test.py
Requires xdotool and ImageMagick (import). ZAMIN_BUILD_DIR chooses the build (default build). Screenshots and the
editor logs go to <build>/PluginEditorTest (and --shots DIR copies the screenshots there).
"""
import argparse
import json
import os
import shutil
import subprocess
import tempfile
import time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--shots", help="also copy the screenshots to this folder")
args = parser.parse_args()

repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get("ZAMIN_BUILD_DIR", str(repo / "build"))).resolve()
out = build / "PluginEditorTest"
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix="zamin-plugin-ui-")
work = Path(temporary.name)
project = work / "PluginWorkshop"
shutil.copytree(repo / "Projects/PluginWorkshop", project, ignore=shutil.ignore_patterns(".zamin", "Build"))
for plugin in ("Spinner", "SpinnerTools"):
    library = project / "Plugins" / plugin / "Binaries" / f"lib{plugin}.so"
    if not library.exists():
        raise SystemExit(f"{library} is missing: build the engine (the PluginWorkshop plugins) first")
# Two broken plugins: another plugin engine ABI, and a dependency the project does not have.
for name, extra in (("Legacy", '"EngineABI": 99'), ("Orphan", '"EngineABI": 1, "Dependencies": [ "Ghost" ]')):
    folder = project / "Plugins" / name
    folder.mkdir(parents=True)
    shutil.copyfile(project / "Plugins/Spinner/Binaries/libSpinner.so", folder / f"lib{name}.so")
    (folder / f"{name}.zplugin").write_text(f'{{ "Name": "{name}", "Version": "1.0.0", {extra}, "Module": "lib{name}.so" }}\n')
(work / "home").mkdir()
layout = work / "layout.json"
scene_file = project / "Assets/Scenes/Spinners.zscene"
shots = []


def x(*a):
    subprocess.run(["xdotool", *map(str, a)], check=True, stdout=subprocess.DEVNULL)


def click(px, py):
    x("mousemove", px, py)
    time.sleep(.6)
    x("mousedown", 1)
    time.sleep(.5)
    x("mouseup", 1)
    time.sleep(1.2)


def key(*keys):
    for k in keys:
        x("key", k)
        time.sleep(.6)


def data():
    for _ in range(30):
        try:
            return json.loads(layout.read_text())
        except (OSError, ValueError):
            time.sleep(.3)
    raise RuntimeError("no layout file")


def find(name, seconds=16):
    until = time.time() + seconds
    while time.time() < until:
        items = data()["Items"]
        match = [v["Rect"] for k, v in items.items() if k == name or k.endswith("/" + name)]
        if match:
            r = match[0]
            return int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2)
        time.sleep(.4)
    raise RuntimeError("widget not found: " + name)


def press(name):
    click(*find(name))


def value(name):
    return data().get("Values", {}).get(name)


def wait_value(name, test, seconds=30):
    until = time.time() + seconds
    while time.time() < until:
        v = value(name)
        if v is not None and test(v):
            return v
        time.sleep(.4)
    raise RuntimeError(f"{name} never satisfied the check (last: {value(name)})")


def press_until(name, value_name, test, tries=3):
    """Clicks a widget until a value shows its effect (a click right after another window took the focus can be lost)."""
    for attempt in range(tries):
        press(name)
        try:
            return wait_value(value_name, test, 8)
        except RuntimeError:
            if attempt == tries - 1:
                raise


inspector_point = None


def scroll_inspector(clicks=12):
    """Scrolls the inspector down to the Plugin components section (below Transform and Mesh Renderer)."""
    global inspector_point
    if inspector_point is None:
        ix, iy = find("inspector/AddComponent")
        inspector_point = (ix - 120, iy + 400)
    x("mousemove", *inspector_point)
    time.sleep(.4)
    for _ in range(clicks):
        x("click", 5)
        time.sleep(.15)
    time.sleep(.8)


def shot(name):
    path = out / name
    subprocess.run(["import", "-window", "root", str(path)], check=True)
    shots.append(path)


def log_text(name):
    return (work / name).read_text(errors="replace")


def start_editor(env_extra, log_name):
    env = dict(os.environ, HOME=str(work / "home"), ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout), ZAMIN_MAX_FRAMES="100000", **env_extra)
    log = (work / log_name).open("w")
    app = subprocess.Popen([str(build / "bin/ZaminEditor"), str(project / "PluginWorkshop.zproject")], env=env, stdout=log,
                           stderr=subprocess.STDOUT)
    for _ in range(300):
        if app.poll() is not None:
            raise RuntimeError("the editor exited early:\n" + log_text(log_name)[-3000:])
        if "Scene opened:" in log_text(log_name):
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


def spins_in_file():
    scene = json.loads(scene_file.read_text())
    return {e["Tag"]: e["PluginComponents"]["Spinner.Spin"]["Speed"]["Value"] for e in scene["Entities"]
            if "Spinner.Spin" in e.get("PluginComponents", {})}


passed = []
# ---------------------------------------------------------------- phases 1 and 2: the Plugins window
app, log = start_editor({"ZAMIN_EDITOR_PLUGINS": "1", "ZAMIN_EDITOR_SELECT": "Slow spinner"}, "editor-plugins.log")
try:
    wait_value("plugins/Spinner/state", lambda v: v == "Loaded")
    assert value("plugins/SpinnerTools/state") == "Loaded", value("plugins/SpinnerTools/state")
    assert value("plugins/Legacy/state") == "Failed" and "plugin engine ABI 99" in value("plugins/Legacy/error"), value("plugins/Legacy/error")
    assert value("plugins/Orphan/state") == "Failed" and "needs the plugin Ghost" in value("plugins/Orphan/error"), value("plugins/Orphan/error")
    assert value("inspector/plugin/Spinner.Spin/bound") == 1, value("inspector/plugin/Spinner.Spin/bound")
    assert value("inspector/plugin/Spinner.Spin/Speed") == 45, value("inspector/plugin/Spinner.Spin/Speed")
    passed.append("Spinner and SpinnerTools loaded; Legacy (ABI 99) and Orphan (no Ghost) refused with the reason; Spin bound")
    press("plugins/row/Spinner")
    scroll_inspector()
    shot("plugins-window.png")
    press("plugins/row/Legacy")
    shot("plugins-version-mismatch.png")
    # SpinnerTools' panel and menu item through the Plugins menu.
    press("menu/Plugins")
    press("plugins/menu/panel/Spinners")
    wait_value("plugins/panel/Spinners", lambda v: v == 1)
    press("menu/Plugins")
    press("plugins/menu/group/Spinner")
    press("plugins/menu/item/Spinner/Double all speeds")
    until = time.time() + 10
    while "doubled the speed of 3 spinners" not in log_text("editor-plugins.log") and time.time() < until:
        time.sleep(.3)
    assert "doubled the speed of 3 spinners" in log_text("editor-plugins.log")
    passed.append("the Plugins menu opened SpinnerTools' Spinners panel and ran its menu item (3 spinners)")
    shot("plugins-panel-and-menu.png")
    # The palette importer.
    press("plugins/import/path")
    x("type", "--delay", "40", str(project / "Plugins/SpinnerTools/Data/Workshop.gpl"))
    time.sleep(.5)
    press("plugins/import/run")
    wait_value("plugins/import/written", lambda v: v == 3)
    materials = sorted(p.name for p in (project / "Assets/Imported/Workshop").glob("*.zmat"))
    assert materials == ["Ember.zmat", "Sky.zmat", "Sun.zmat"], materials
    assert json.loads((project / "Assets/Imported/Workshop/Ember.zmat").read_text())
    passed.append("the .gpl importer wrote Ember, Sky and Sun materials")

    # Unload Spinner: it asks (3 entities use Spin; SpinnerTools depends on it); keep the data.
    press_until("plugins/unload/Spinner", "plugins/confirm/uses", lambda v: v == 3)
    shot("plugins-unload-confirm.png")
    press("plugins/confirm/keep")
    wait_value("plugins/Spinner/state", lambda v: v == "Not loaded")
    assert value("plugins/SpinnerTools/state") == "Not loaded", value("plugins/SpinnerTools/state")
    wait_value("plugins/panels", lambda v: v == 0)
    wait_value("inspector/plugin/Spinner.Spin/bound", lambda v: v == 0)
    assert value("plugins/components") == 0
    passed.append("Unload Spinner (keep data): SpinnerTools unloaded first, its panel closed, Spin shown unbound")
    scroll_inspector()
    shot("plugins-unloaded-unbound.png")
    # Load and reload without a restart.
    press("plugins/load/Spinner")
    wait_value("plugins/Spinner/state", lambda v: v == "Loaded")
    wait_value("inspector/plugin/Spinner.Spin/bound", lambda v: v == 1)
    assert value("inspector/plugin/Spinner.Spin/Speed") == 90, value("inspector/plugin/Spinner.Spin/Speed")  # doubled, kept while unbound
    press("plugins/load/SpinnerTools")
    wait_value("plugins/SpinnerTools/state", lambda v: v == "Loaded")
    loads = value("plugins/Spinner/loads")
    press("plugins/reload/Spinner")
    wait_value("plugins/Spinner/loads", lambda v: v == loads + 1)
    wait_value("plugins/SpinnerTools/state", lambda v: v == "Loaded")
    passed.append("Load brought Spin back bound with its values; Reload loaded Spinner (and SpinnerTools) again")
    # Strip: the components go (the saved scene has none), Ctrl+Z brings them back.
    press_until("plugins/unload/Spinner", "plugins/confirm/uses", lambda v: v == 3)
    press("plugins/confirm/strip")
    wait_value("plugins/Spinner/state", lambda v: v == "Not loaded")
    time.sleep(1.5)
    key("ctrl+s")
    until = time.time() + 10
    while spins_in_file() and time.time() < until:
        time.sleep(.3)
    assert spins_in_file() == {}, spins_in_file()
    key("ctrl+z")
    time.sleep(1)
    key("ctrl+s")
    until = time.time() + 10
    while len(spins_in_file()) != 3 and time.time() < until:
        time.sleep(.3)
    assert len(spins_in_file()) == 3, spins_in_file()
    passed.append("Strip removed the Spin components (saved scene: none); Ctrl+Z brought all 3 back")
    press("plugins/load/Spinner")
    wait_value("plugins/Spinner/state", lambda v: v == "Loaded")
    # Disable SpinnerTools: written to the project, the plugin unloads.
    press("plugins/enabled/SpinnerTools")
    wait_value("plugins/SpinnerTools/state", lambda v: v == "Disabled")
    settings = json.loads((project / "Plugins/PluginSettings.json").read_text())
    assert settings["Disabled"] == ["SpinnerTools"], settings
    press("plugins/enabled/SpinnerTools")
    wait_value("plugins/SpinnerTools/state", lambda v: v == "Loaded")
    assert json.loads((project / "Plugins/PluginSettings.json").read_text())["Disabled"] == []
    passed.append("disabling SpinnerTools unloaded it and was written to Plugins/PluginSettings.json; enabling loaded it again")
    press("plugins/row/Spinner")
    shot("plugins-window-final.png")
    log_now = log_text("editor-plugins.log")
    assert "Plugin unloaded: Spinner" in log_now and "Spinner stopped" in log_now
except BaseException:
    shot("plugins-failure.png")
    raise
finally:
    stop_editor(app, log, "editor-plugins.log")

# ---------------------------------------------------------------- phase 3: export
shutil.rmtree(project / "Plugins/Legacy")
shutil.rmtree(project / "Plugins/Orphan")
export_dir = work / "Export"
env = dict(os.environ, HOME=str(work / "home"), ZAMIN_EDITOR_EXPORT=str(export_dir), ZAMIN_MAX_FRAMES="8")
result = subprocess.run([str(build / "bin/ZaminEditor"), str(project / "PluginWorkshop.zproject")], env=env, stdout=subprocess.PIPE,
                        stderr=subprocess.STDOUT, text=True, timeout=600)
(out / "editor-export.log").write_text(result.stdout)
assert result.returncode == 0, result.stdout[-3000:]
report = json.loads((export_dir / "export-report.json").read_text())
assert report["Succeeded"], report.get("Errors")
assert report.get("Plugins") == ["Spinner"] and report.get("PluginsLeftOut") == ["SpinnerTools (editor only)"], report
game = export_dir / "Game"
assert (game / "Plugins/Spinner/Spinner.zplugin").exists() and (game / "Plugins/Spinner/Binaries/libSpinner.so").exists()
assert not (game / "Plugins/SpinnerTools").exists()
run = subprocess.run([str(export_dir / "ZaminPlayer"), str(game / "PluginWorkshop.zproject"), "--headless", "--quit-after", "2"],
                     env=dict(os.environ, HOME=str(work / "home")), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=120)
(out / "player-export.log").write_text(run.stdout)
assert run.returncode == 0, run.stdout[-3000:]
assert "Plugin loaded: Spinner 1.0.0" in run.stdout and "Spinner: turning 3 entities" in run.stdout, run.stdout[-3000:]
assert "SpinnerTools" not in run.stdout
passed.append("export: Game/Plugins has Spinner only (SpinnerTools left out, in the report); the exported player turned 3 cubes")

if args.shots:
    Path(args.shots).mkdir(parents=True, exist_ok=True)
    for path in shots:
        shutil.copyfile(path, Path(args.shots) / path.name)
for line in passed:
    print("PASS:", line)
print(f"plugin_editor_test: {len(passed)} checks passed; screenshots in {out}")
