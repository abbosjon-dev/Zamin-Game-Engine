#!/usr/bin/env python3
"""Real X11/ImGui regression of compute passes in the render graph (docs/Rendering.md#compute-passes) in the editor's
Render Graph window:
  1. a private copy of Projects/NightCity (its C++ module from the engine build) in Play mode: the "Light cluster build"
     pass is a compute pass with its own GPU timer and a memory barrier after it (texture fetch: the mesh passes read
     the lists through a buffer texture); the occlusion pyramid and test are compute passes too; the window counts the
     graph's compute passes and barriers;
  2. "Build clusters on the GPU" unticked: the compute pass leaves the graph, the CPU builds the lists (the lights are
     still clustered); ticked again: the pass is back;
  3. a private copy of Projects/FoliageWorkshop (the packed forest): the "Foliage culling" compute pass runs before
     the shadow and opaque passes, with a barrier for their instanced, indirect draws (vertex attrib, command).
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/ComputePassesEditor (--out DIR).
"""
import argparse, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'ComputePassesEditor'
out.mkdir(parents=True, exist_ok=True)
module = repo / 'Projects/NightCity/Binaries/libNightCity.so'
if not module.exists():
    raise SystemExit(f'{module} is missing: build the engine with the samples first (cmake --build {build})')
temporary = tempfile.TemporaryDirectory(prefix='zamin-compute-passes-editor-')
work = Path(temporary.name)
layout = work / 'layout.json'
log_path = work / 'editor.log'
home = work / 'home'
home.mkdir()
app = None


def start(sample, project_file, extra):
    global app
    project = work / sample
    shutil.copytree(repo / 'Projects' / sample, project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
    if layout.exists():
        layout.unlink()
    env = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
               ZAMIN_EDITOR_RENDER_GRAPH='1', ZAMIN_MAX_FRAMES='100000', **extra)
    app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / project_file)], env=env, stdout=log_path.open('w'),
                           stderr=subprocess.STDOUT)


def stop():
    if app is not None and app.poll() is None:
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


def wait(condition, what, seconds=240):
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


def toggle(key, want):
    """Ticks a checkbox until its recorded value reads `want` (a click lost while the editor is busy is repeated)."""
    for _ in range(4):
        tick('rendergraph/' + key)
        for _ in range(40):
            if value(key) == want:
                return
            time.sleep(.25)
    raise RuntimeError(f'the checkbox {key} does not read {want}')


def shot(name):
    subprocess.run(['import', '-window', 'root', str(out / name)], check=True)


def has(key):
    return 'rendergraph/' + key in items()


def value(key, default=None):
    return values().get('rendergraph/' + key, default)


def compute_pass(name):
    """A running compute pass with a GPU time of its own: its barrier's names ('' for none)."""
    wait(lambda: has('pass/' + name) and value('pass-compute/' + name) == 1 and value('pass-gpu-timed/' + name) == 1,
         f'the compute pass "{name}" timed on the GPU')
    return value('pass-barrier/' + name, '')


def check_log():
    text = log_path.read_text(errors='replace')
    assert 'without declaring it' not in text, 'a pass used a resource it did not declare'
    assert 'was not run' not in text, 'a render graph failed to compile'
    assert 'compile error' not in text, 'a shader did not compile'


try:
    # ---- 1. the city in Play: the light cluster build and the occlusion passes are compute passes
    start('NightCity', 'NightCity.zproject', {'ZAMIN_EDITOR_PLAY': '1'})
    wait(lambda: value('passes', 0) > 0, 'the graph')
    for _ in range(5):  # the window's 'Light clusters and occlusion' section (its switches and numbers)
        if has('cluster-gpu'):
            break
        click('rendergraph/largescene')
        time.sleep(2)
    wait(lambda: value('clustered-lights', 0) > 100 and value('cluster-gpu-builds', 0) > 0, 'the city with clusters built on the GPU', 300)
    barrier = compute_pass('Light cluster build')
    assert 'texture fetch' in barrier and 'command' not in barrier, f'the cluster build is followed by "{barrier}" (texture fetch, no command expected)'
    pyramid, test = compute_pass('Occlusion pyramid'), compute_pass('Occlusion test')
    assert 'command' in test, f'the occlusion test is followed by "{test}" (command expected: indirect draws)'
    assert value('pass-compute/Light clusters') is None, 'the cluster upload is a graphics pass'
    wait(lambda: value('compute-passes', 0) >= 3 and value('barrier-passes', 0) >= 3, 'the compute pass counts')
    assert value('cluster-gpu') == 1
    print(f"UI: NightCity: {int(value('compute-passes'))} compute passes, {int(value('barrier-passes'))} followed by a barrier; "
          f"Light cluster build -> {barrier}; Occlusion pyramid -> {pyramid}; Occlusion test -> {test}; "
          f"{int(value('clustered-lights'))} lights clustered", flush=True)
    time.sleep(2)
    shot('compute-passes-city.png')

    # ---- 2. the GPU build off: the CPU lists the lights, the compute pass leaves the graph; on again
    toggle('cluster-gpu', 0)
    wait(lambda: value('cluster-gpu') == 0 and not has('pass/Light cluster build') and value('cluster-gpu-builds', 1) == 0, 'the CPU cluster build')
    wait(lambda: value('clustered-lights', 0) > 100, 'the lights clustered on the CPU')
    print(f"UI: GPU cluster build off: no Light cluster build pass, {int(value('clustered-lights'))} lights clustered on the CPU", flush=True)
    shot('compute-passes-city-cpu.png')
    toggle('cluster-gpu', 1)
    wait(lambda: value('cluster-gpu') == 1 and has('pass/Light cluster build') and value('cluster-gpu-builds', 0) > 0, 'the GPU cluster build back')
    print('UI: GPU cluster build on again: the compute pass is back', flush=True)
    check_log()
    stop()

    # ---- 3. the packed forest: foliage culling in its own compute pass
    start('FoliageWorkshop', 'FoliageWorkshop.zproject', {'ZAMIN_EDITOR_CAMERA': '32,0,32,55,30,220', 'ZAMIN_EDITOR_COLLIDERS': '0'})
    barrier = compute_pass('Foliage culling')
    assert 'vertex attrib' in barrier and 'command' in barrier, f'foliage culling is followed by "{barrier}" (vertex attrib, command expected)'
    wait(lambda: has('pass/Opaque') and value('compute-passes', 0) >= 1, 'the forest graph')
    print(f"UI: FoliageWorkshop: Foliage culling is a compute pass -> {barrier}; {int(value('compute-passes'))} compute passes", flush=True)
    time.sleep(2)
    shot('compute-passes-foliage.png')
    check_log()
    print('PASS compute passes editor test', flush=True)
finally:
    stop()
