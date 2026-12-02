#!/usr/bin/env python3
"""Real X11/ImGui regression of the Render Graph window (docs/Rendering.md#the-render-graph), on a private copy of
Projects/Showcase3D:
  1. Window > Render graph (ZAMIN_EDITOR_RENDER_GRAPH=1): the viewport's graph listed - its passes in execution order with
     GPU timer results, its targets; with temporal AA off the velocity pass is culled and its target never made;
  2. the intermediate target viewer: a click on the Velocity target asks for it, so the graph runs the velocity pass again
     (nothing culled) and the viewer shows the motion vectors' picture;
  3. a click on the SSAO target (a transient half-resolution target): the viewer shows a picture with real content (not a
     flat colour), written by the SSAO pass;
  4. temporal AA on (ZAMIN_EDITOR_TEMPORAL_AA=1, a second run): the TAA resolve pass and its history targets appear.
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/RenderGraphEditor (--out DIR).
"""
import argparse, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'RenderGraphEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-render-graph-editor-')
work = Path(temporary.name)
project = work / 'Project'
shutil.copytree(repo / 'Projects/Showcase3D', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
layout = work / 'layout.json'
app = None
log_path = work / 'editor.log'


def start(temporal):
    global app
    if layout.exists():
        layout.unlink()
    home = work / ('home-taa' if temporal else 'home')
    home.mkdir(exist_ok=True)
    env = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
               ZAMIN_EDITOR_RENDER_GRAPH='1', ZAMIN_EDITOR_TEMPORAL_AA='1' if temporal else '0', ZAMIN_MAX_FRAMES='100000')
    app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'Showcase3D.zproject')], env=env, stdout=log_path.open('w'),
                           stderr=subprocess.STDOUT)


def stop():
    if app and app.poll() is None:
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


def wait(condition, what, seconds=120):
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
    time.sleep(1.2)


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


try:
    # ---- 1. the window and the viewport's graph, temporal AA off
    start(False)
    wait(lambda: values().get('rendergraph/passes', 0) > 0 and values().get('rendergraph/gpu-timed-passes', 0) > 0, 'the viewport graph with GPU timings',
         240)
    v = values()
    assert v['rendergraph/graph-name'] == 'Viewport', v
    assert v['rendergraph/passes'] >= 12, v
    assert v['rendergraph/culled'] >= 1, v  # the velocity pass: nothing reads motion vectors without temporal AA
    for key in ('pass/Clear', 'pass/Opaque', 'pass/Tonemap', 'pass/Picking readback', 'pass/Editor overlays', 'target/Scene', 'target/Velocity'):
        rect('rendergraph/' + key)
    print(f"UI: viewport graph: {int(v['rendergraph/passes'])} passes ran, {int(v['rendergraph/culled'])} culled, "
          f"{int(v['rendergraph/transient'])} transient targets in {int(v['rendergraph/physical'])} framebuffers, "
          f"{int(v['rendergraph/gpu-timed-passes'])} passes with GPU times", flush=True)
    shot('render-graph-window.png')

    # ---- 2. the viewer asks for the velocity target: its pass runs again
    click_target('Velocity')
    wait(lambda: values().get('rendergraph/view-target') == 'Velocity' and values().get('rendergraph/view-texture') == 1, 'the velocity picture')
    wait(lambda: values().get('rendergraph/culled', 1) == 0, 'the velocity pass no longer culled')
    print('UI: Velocity selected: the pass runs for the viewer (0 culled), the viewer shows its picture', flush=True)
    shot('render-graph-velocity.png')

    # ---- 3. a transient target with real content
    click_target('SSAO')
    wait(lambda: values().get('rendergraph/view-target') == 'SSAO' and values().get('rendergraph/view-texture') == 1, 'the SSAO picture')
    time.sleep(2)
    shot('render-graph-ssao.png')
    deviation = spread('render-graph-ssao.png', 'rendergraph/viewer')
    assert deviation > 0.02, deviation
    wait(lambda: values().get('rendergraph/culled', 1) >= 1, 'the velocity pass culled again once it is not viewed')
    print(f'UI: SSAO target in the viewer (grey level spread {deviation:.3f}); the velocity pass culled again', flush=True)
    stop()

    # ---- 4. temporal AA on: the resolve and its history
    start(True)
    wait(lambda: 'rendergraph/pass/TAA resolve' in items() and 'rendergraph/target/TAA history' in items(), 'the TAA resolve pass', 240)
    wait(lambda: values().get('rendergraph/culled', 1) == 0, 'nothing culled with temporal AA')
    click_target('TAA output')
    wait(lambda: values().get('rendergraph/view-target') == 'TAA output' and values().get('rendergraph/view-texture') == 1, 'the TAA output picture')
    time.sleep(2)
    shot('render-graph-taa.png')
    assert spread('render-graph-taa.png', 'rendergraph/viewer') > 0.02
    print('UI: temporal AA on: TAA resolve, its history and output in the graph and the viewer', flush=True)
    print('PASS render graph editor test', flush=True)
finally:
    stop()
