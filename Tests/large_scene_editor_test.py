#!/usr/bin/env python3
"""Real X11/ImGui regression of the large-scene debug views (docs/Rendering.md#clustered-lights-and-occlusion-culling) in
the Render Graph window, on a private copy of Projects/NightCity (its C++ module from the engine build) in Play mode:
  1. Window > Render graph (ZAMIN_EDITOR_RENDER_GRAPH=1), its 'Light clusters and occlusion' section opened: the city's ~2 000 lights clustered ("Light clusters" pass and its
     buffer), occlusion culling's two phases ("Opaque", "Occlusion pyramid", "Opaque (occlusion tested)") with meshes
     tested and culled;
  2. the "Light cluster heatmap" switch: the overlay pass appears, a click on its target shows the heatmap in the
     intermediate target viewer (a picture with real content);
  3. the "Occlusion boxes" switch: the overlay pass draws the tested boxes over the viewport;
  4. the "Occlusion pyramid" target in the viewer (the R32F depth pyramid);
  5. occlusion culling switched off: the pyramid pass leaves the graph and nothing is tested.
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/LargeSceneEditor (--out DIR).
"""
import argparse, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'LargeSceneEditor'
out.mkdir(parents=True, exist_ok=True)
module = repo / 'Projects/NightCity/Binaries/libNightCity.so'
if not module.exists():
    raise SystemExit(f'{module} is missing: build the engine with the samples first (cmake --build {build})')
temporary = tempfile.TemporaryDirectory(prefix='zamin-large-scene-editor-')
work = Path(temporary.name)
project = work / 'Project'
shutil.copytree(repo / 'Projects/NightCity', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
layout = work / 'layout.json'
log_path = work / 'editor.log'
home = work / 'home'
home.mkdir()
env = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
           ZAMIN_EDITOR_RENDER_GRAPH='1', ZAMIN_EDITOR_PLAY='1', ZAMIN_MAX_FRAMES='100000')
app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'NightCity.zproject')], env=env, stdout=log_path.open('w'),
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
    raise RuntimeError('Timed out: ' + what + ' (values: ' + json.dumps({k: v for k, v in values().items() if k.startswith('rendergraph')}) + ')')


def rect(key):
    wait(lambda: key in items(), 'the widget ' + key)
    return items()[key]['Rect']


def click(key):
    r = rect(key)
    px, py = int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2)
    x('mousemove', px, py)
    time.sleep(.8)
    x('mousedown', 1)
    time.sleep(.6)
    x('mouseup', 1)
    time.sleep(1.5)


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


def tick(key):
    """A checkbox: a click on its box (the left end of the recorded rectangle)."""
    r = rect(key)
    px, py = int(r[0] + 9), int((r[1] + r[3]) / 2)
    x('mousemove', px, py)
    time.sleep(.8)
    x('mousedown', 1)
    time.sleep(.6)
    x('mouseup', 1)
    time.sleep(1.5)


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
    # ---- 1. the city in Play: clustered lights and the two occlusion phases (the window's section opened first)
    for _ in range(5):  # (a click lost while the editor loads the city is repeated)
        click('rendergraph/largescene')
        time.sleep(2)
        if 'rendergraph/clustered-lights' in values():
            break
    wait(lambda: values().get('rendergraph/clustered-lights', 0) > 100 and values().get('rendergraph/occlusion-culled', 0) > 0,
         'the city with clustered lights and occlusion culling', 300)
    for key in ('pass/Light clusters', 'pass/Opaque', 'pass/Occlusion pyramid', 'pass/Opaque (occlusion tested)', 'target/Light clusters',
                'target/Occlusion pyramid', 'occlusion', 'heatmap', 'occlusion-overlay'):
        rect('rendergraph/' + key)
    assert not has('pass/Light cluster heatmap'), 'the heatmap pass is there with the overlay off'
    v = values()
    print(f"UI: {int(v['rendergraph/clustered-lights'])} lights in the clusters, {int(v['rendergraph/occlusion-tested'])} meshes tested, "
          f"{int(v['rendergraph/occlusion-culled'])} culled; {int(v['rendergraph/passes'])} passes", flush=True)
    shot('large-scene-graph.png')

    # ---- 2. the light cluster heatmap: the overlay and its target in the viewer
    tick('rendergraph/heatmap')
    wait(lambda: values().get('rendergraph/heatmap-overlay') == 1 and has('pass/Light cluster overlay'), 'the heatmap overlay pass')
    click_target('Light cluster heatmap')
    wait(lambda: values().get('rendergraph/view-target') == 'Light cluster heatmap' and values().get('rendergraph/view-texture') == 1, 'the heatmap picture')
    time.sleep(2)
    shot('large-scene-heatmap.png')
    deviation = spread('large-scene-heatmap.png', 'rendergraph/viewer')
    assert deviation > 0.02, deviation
    print(f'UI: light cluster heatmap over the viewport and in the viewer (grey level spread {deviation:.3f})', flush=True)
    tick('rendergraph/heatmap')
    wait(lambda: values().get('rendergraph/heatmap-overlay') == 0 and not has('pass/Light cluster overlay'), 'the heatmap overlay off')

    # ---- 3. the occlusion boxes over the viewport
    tick('rendergraph/occlusion-overlay')
    wait(lambda: values().get('rendergraph/occlusion-overlay') == 1 and has('pass/Occlusion overlay'), 'the occlusion overlay pass')
    time.sleep(2)
    shot('large-scene-occlusion-boxes.png')
    print('UI: occlusion boxes over the viewport (red culled, green drawn)', flush=True)
    tick('rendergraph/occlusion-overlay')
    wait(lambda: values().get('rendergraph/occlusion-overlay') == 0 and not has('pass/Occlusion overlay'), 'the occlusion overlay off')

    # ---- 4. the depth pyramid in the viewer
    click_target('Occlusion pyramid')
    wait(lambda: values().get('rendergraph/view-target') == 'Occlusion pyramid' and values().get('rendergraph/view-texture') == 1, 'the pyramid picture')
    time.sleep(2)
    shot('large-scene-pyramid.png')
    assert spread('large-scene-pyramid.png', 'rendergraph/viewer') > 0.01
    print('UI: the occlusion pyramid (R32F, a quarter of the size) in the viewer', flush=True)

    # ---- 5. occlusion culling off
    tick('rendergraph/occlusion')
    wait(lambda: not has('pass/Occlusion pyramid') and values().get('rendergraph/occlusion-tested', 1) == 0, 'occlusion culling off')
    shot('large-scene-no-occlusion.png')
    print('UI: occlusion culling off: one opaque pass, nothing tested', flush=True)
    text = log_path.read_text(errors='replace')
    assert 'without declaring it' not in text, 'a pass used a resource it did not declare'
    assert 'was not run' not in text, 'a render graph failed to compile'
    print('PASS large scene editor test', flush=True)
finally:
    stop()
