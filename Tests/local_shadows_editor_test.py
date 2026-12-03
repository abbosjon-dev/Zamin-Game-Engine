#!/usr/bin/env python3
"""Real X11/ImGui regression of point and spot light shadows (docs/Rendering.md#local-light-shadows) in the editor, on a
private copy of Projects/Showcase3D's Lights scene with the "Spot White" spot light selected:
  1. the Spot Light inspector: "Casts shadows" off (the default) - no "Local shadows" pass in the Render Graph window;
  2. "Casts shadows" ticked: the light's status reads "in the atlas", the graph gets the "Local shadows" pass and the
     "Local shadow atlas" resource, the window's numbers count one shadowed light;
  3. "Static shadow" ticked: the light's tiles are kept (status "kept", the window counts it as cached);
  4. the "Local shadow atlas" target in the intermediate target viewer: a depth picture with real content and the
     light's tiles outlined over it;
  5. "Casts shadows" unticked again: the pass leaves the graph.
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/LocalShadowsEditor (--out DIR).
"""
import argparse, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'LocalShadowsEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-local-shadows-editor-')
work = Path(temporary.name)
project = work / 'Project'
shutil.copytree(repo / 'Projects/Showcase3D', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
layout = work / 'layout.json'
log_path = work / 'editor.log'
home = work / 'home'
home.mkdir()
env = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
           ZAMIN_EDITOR_RENDER_GRAPH='1', ZAMIN_EDITOR_SCENE='Scenes/Lights.zscene', ZAMIN_EDITOR_SELECT='Spot White',
           ZAMIN_EDITOR_INSPECTOR_BOTTOM='1', ZAMIN_MAX_FRAMES='100000')
app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'Showcase3D.zproject')], env=env, stdout=log_path.open('w'),
                       stderr=subprocess.STDOUT)


def stop():
    if app.poll() is None:
        app.terminate()
        try:
            app.wait(20)
        except subprocess.TimeoutExpired:
            app.kill()


def x(*a):
    subprocess.run(['xdotool', *map(str, a)], check=True, stdout=subprocess.DEVNULL)


def data():
    for _ in range(30):
        try:
            return json.loads(layout.read_text())
        except (OSError, ValueError):
            time.sleep(.3)
    return {}


def items():
    return data().get('Items', {})


def values():
    return data().get('Values', {})


def wait(condition, what, seconds=180):
    for _ in range(int(seconds * 4)):
        if condition():
            return
        if app.poll() is not None:
            raise RuntimeError('Editor exited early: ' + log_path.read_text(errors='replace')[-2000:])
        time.sleep(.25)
    raise RuntimeError('Timed out: ' + what + ' (values: ' +
                       json.dumps({k: v for k, v in values().items() if k.startswith('rendergraph') or k.startswith('light')}) + ')')


def rect(key):
    wait(lambda: key in items(), 'the widget ' + key)
    return items()[key]['Rect']


def press(px, py):
    x('mousemove', px, py)
    time.sleep(.8)
    x('mousedown', 1)
    time.sleep(.6)
    x('mouseup', 1)
    time.sleep(1.5)


def click(key):
    r = rect(key)
    press(int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2))


def tick(key):
    """A checkbox: a click on its box (the left end of the recorded rectangle)."""
    r = rect(key)
    press(int(r[0] + 9), int((r[1] + r[3]) / 2))


def click_target(name):
    """A target of the (scrolling) targets table: scrolled into its visible part first."""
    key = 'rendergraph/target/' + name
    for _ in range(60):
        table, row = rect('rendergraph/targets'), rect(key)
        if row[1] >= table[1] + 26 and row[3] <= table[3] - 4:
            break
        x('mousemove', int((table[0] + table[2]) / 2), int((table[1] + table[3]) / 2))
        time.sleep(.3)
        x('click', 5 if row[1] >= table[1] + 26 else 4)
        time.sleep(1.0)
    click(key)


def shot(name):
    subprocess.run(['import', '-window', 'root', str(out / name)], check=True)


def spread(name, key):
    """The standard deviation of the grey levels inside a recorded widget's rectangle of a screenshot (0: flat)."""
    r = [int(v) for v in rect(key)]
    value = subprocess.check_output(['convert', str(out / name), '-crop', f'{r[2] - r[0]}x{r[3] - r[1]}+{r[0]}+{r[1]}', '+repage', '-colorspace', 'gray',
                                     '-format', '%[fx:standard_deviation]', 'info:'], text=True)
    return float(value)


def has(key):
    return 'rendergraph/' + key in items()


try:
    # ---- 1. the spot light selected, no shadow (the default): no local shadow pass
    rect('light/cast-shadows')
    click('rendergraph/largescene')  # the window's section with the lights' numbers
    wait(lambda: values().get('light/cast-shadows') == 0 and values().get('rendergraph/passes', 0) > 0, 'the spot light inspector and the graph')
    time.sleep(2)
    assert not has('pass/Local shadows'), 'a local shadow pass without a shadowed light'
    assert values().get('rendergraph/local-shadow-lights', 0) == 0
    print('UI: Spot White selected, Casts shadows off: no Local shadows pass', flush=True)
    shot('local-shadows-off.png')

    # ---- 2. Casts shadows on: the light gets its tile, the graph its pass and atlas
    tick('light/cast-shadows')
    wait(lambda: values().get('light/cast-shadows') == 1 and values().get('light/shadow-status') == 'shadowed', 'the light in the atlas')
    wait(lambda: has('pass/Local shadows') and has('target/Local shadow atlas') and values().get('rendergraph/local-shadow-lights', 0) >= 1,
         'the Local shadows pass')
    rect('light/shadow-priority')
    rect('light/static-shadow')
    v = values()
    print(f"UI: Casts shadows on: status '{v['light/shadow-status']}', {int(v['light/shadow-tile'])} px tile; the graph: Local shadows pass, "
          f"{int(v['rendergraph/local-shadow-lights'])} shadowed light(s), {int(v['rendergraph/local-shadow-views'])} view(s) drawn", flush=True)
    time.sleep(2)
    shot('local-shadows-on.png')

    # ---- 3. Static shadow: the tiles are kept from the frame before
    tick('light/static-shadow')
    wait(lambda: values().get('light/shadow-status') == 'cached' and values().get('rendergraph/local-shadow-cached', 0) >= 1, 'the static tile kept')
    print(f"UI: Static shadow on: status 'cached', {int(values()['rendergraph/local-shadow-cached'])} light(s) kept", flush=True)

    # ---- 4. the atlas in the viewer, the light's tiles outlined (the numbers' section closed: more room for the picture)
    click('rendergraph/largescene')
    click_target('Local shadow atlas')
    wait(lambda: values().get('rendergraph/view-target') == 'Local shadow atlas' and values().get('rendergraph/view-texture') == 1, 'the atlas picture')
    wait(lambda: values().get('rendergraph/local-atlas-blocks', 0) >= 1, 'the tiles outlined')
    # The window scrolled to its end (the viewer below the tables), over a spot outside the scrolling tables.
    r = rect('rendergraph/viewer')
    x('mousemove', int(r[0] + 4), int(min(r[1], 980) - 30))
    for _ in range(12):
        x('click', 5)
        time.sleep(.2)
    time.sleep(2)
    shot('local-shadows-atlas.png')
    deviation = spread('local-shadows-atlas.png', 'rendergraph/viewer')
    assert deviation > 0.01, deviation
    print(f"UI: Local shadow atlas in the viewer (grey level spread {deviation:.3f}), "
          f"{int(values()['rendergraph/local-atlas-blocks'])} light block(s) outlined", flush=True)

    # ---- 5. off again: the pass leaves the graph
    tick('light/cast-shadows')
    wait(lambda: values().get('light/cast-shadows') == 0 and not has('pass/Local shadows'), 'the Local shadows pass gone')
    print('UI: Casts shadows off again: no Local shadows pass', flush=True)
    text = log_path.read_text(errors='replace')
    assert 'without declaring it' not in text, 'a pass used a resource it did not declare'
    assert 'was not run' not in text, 'a render graph failed to compile'
    assert 'compile error' not in text, 'a shader did not compile'
    print('PASS local shadows editor test', flush=True)
finally:
    stop()
