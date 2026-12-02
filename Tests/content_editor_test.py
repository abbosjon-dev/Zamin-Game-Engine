#!/usr/bin/env python3
"""Real X11/ImGui regression of authored-content editing with undo (docs/Testing.md, Content roundtrip), on a private copy of
Projects/Brookside3D (hand-built models, painted PBR textures, a terrain imported from a heightmap):
  1. the asset inspector shows Materials/Crate.zmat with its material editor; a click on the Roughness slider changes the
     shared material at once (the crates in the viewport) without touching the file;
  2. the Save button writes the .zmat and adds an Undo step ("Material saved: Crate.zmat");
  3. Ctrl+Z takes it back: the .zmat is byte-identical to the original again and the inspector shows the old roughness;
     Ctrl+Y puts the saved file back, Ctrl+Z once more restores the original;
  4. the scene is untouched throughout (the asset step changes files, not the scene).
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/ContentEditor (--out DIR).
"""
import argparse, hashlib, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'ContentEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-content-editor-')
work = Path(temporary.name)
project = work / 'Brookside3D'
shutil.copytree(repo / 'Projects/Brookside3D', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
material = project / 'Assets/Materials/Crate.zmat'
scene = project / 'Assets/Scenes/Clearing.zscene'
original = material.read_bytes()
scene_original = scene.read_bytes()
(work / 'home').mkdir(exist_ok=True)
layout = work / 'layout.json'
env = dict(os.environ, HOME=str(work / 'home'), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
           ZAMIN_EDITOR_ASSET='Materials/Crate.zmat', ZAMIN_MAX_FRAMES='100000', ZAMIN_EDITOR_CAMERA='1.8,1.6,1.0,8,22,30')
log_path = work / 'editor.log'
log = log_path.open('w')
app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'Brookside3D.zproject')], env=env, stdout=log, stderr=subprocess.STDOUT)


def x(*a):
    subprocess.run(['xdotool', *map(str, a)], check=True, stdout=subprocess.DEVNULL)


def text():
    return log_path.read_text(errors='replace')


def data():
    for _ in range(30):
        try:
            return json.loads(layout.read_text())
        except (OSError, ValueError):
            time.sleep(.3)
    return {}


def values():
    return data().get('Values', {})


def rect(key, tries=60):
    for _ in range(tries):
        if app.poll() is not None:
            raise RuntimeError('Editor exited early')
        found = data().get('Items', {}).get(key)
        if found:
            return found['Rect']
        time.sleep(.5)
    raise RuntimeError('Widget not found: ' + key + ' (have: ' + ', '.join(sorted(k for k in data().get('Items', {}) if k.startswith('material'))) + ')')


def click(px, py):
    # Give GLFW a frame to see the pointer before the button on a slow software render.
    x('mousemove', int(px), int(py))
    time.sleep(.8)
    x('mousedown', 1)
    time.sleep(.6)
    x('mouseup', 1)
    time.sleep(1.2)


def shot(name):
    # (the editor's window is 1600 x 900 on the 1600 x 1000 screen)
    subprocess.run(['import', '-window', 'root', '-crop', '1600x900+0+0', '+repage', str(out / name)], check=True)


def wait(condition, what, seconds=60):
    for _ in range(int(seconds * 4)):
        if condition():
            return
        if app.poll() is not None:
            raise RuntimeError('Editor exited early')
        time.sleep(.25)
    raise RuntimeError('Timed out: ' + what)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()[:12]


try:
    wait(lambda: 'Project opened:' in text() and 'material/roughness' in data().get('Items', {}), 'the editor and the material editor', 180)
    time.sleep(4)  # textures and foliage settle
    wait(lambda: 'material/roughness' in values() and 'undo/steps' in values(), 'the material values and the Undo history recorded', 60)
    v = values()
    start_roughness, steps = v['material/roughness'], v['undo/steps']
    print(f"UI: Crate.zmat in the material editor (roughness {start_roughness:.2f}), {int(steps)} step(s) in the Undo history", flush=True)
    shot('material-editor.png')

    # ---- 1. a click on the Roughness slider at 15 % of its width: the shared material changes, the file does not
    r = rect('material/roughness')
    click(r[0] + (r[2] - r[0]) * 0.15, (r[1] + r[3]) / 2)
    wait(lambda: abs(values().get('material/roughness', start_roughness) - start_roughness) > 0.2 and values().get('material/unsaved') == 1,
         'the slider changed the roughness')
    edited = values()['material/roughness']
    assert material.read_bytes() == original, 'the .zmat changed before Save'
    print(f'UI: roughness {start_roughness:.2f} -> {edited:.2f} in the editor (live in the scene, not saved)', flush=True)
    shot('material-edited.png')

    # ---- 2. Save: the file and one Undo step (the inspector scrolled down to the save bar first)
    for _ in range(12):
        save = rect('material/save')
        if save[3] < 850:
            break
        x('mousemove', int((r[0] + r[2]) / 2), int(r[1]))
        x('click', 5)
        time.sleep(.6)
    save = rect('material/save')
    click((save[0] + save[2]) / 2, (save[1] + save[3]) / 2)
    wait(lambda: material.read_bytes() != original and values().get('undo/steps') == steps + 1, 'Save wrote the .zmat and added a step')
    saved = material.read_bytes()
    name = values().get('undo/name')
    assert name == 'Material saved: Crate.zmat', name
    assert abs(json.loads(saved)['Roughness'] - edited) < 1e-4, json.loads(saved)['Roughness']
    print(f"UI: Save wrote Crate.zmat ({digest(material)}), Undo step '{name}'", flush=True)
    time.sleep(1)
    shot('material-saved-undo-step.png')

    # ---- 3. Ctrl+Z / Ctrl+Y / Ctrl+Z (no text field active: the editor's shortcuts)
    x('key', 'ctrl+z')
    wait(lambda: material.read_bytes() == original, 'Ctrl+Z restored the .zmat')
    wait(lambda: abs(values().get('material/roughness', -1) - start_roughness) < 1e-4, 'the inspector shows the original roughness')
    print(f'UI: Ctrl+Z - Crate.zmat byte-identical to the original ({digest(material)}), roughness {start_roughness:.2f} in the inspector', flush=True)
    time.sleep(1)
    shot('material-undone.png')
    x('key', 'ctrl+y')
    wait(lambda: material.read_bytes() == saved, 'Ctrl+Y wrote the saved .zmat again')
    x('key', 'ctrl+z')
    wait(lambda: material.read_bytes() == original, 'Ctrl+Z restored it once more')
    print('UI: Ctrl+Y redid the save, Ctrl+Z undid it again (byte-identical)', flush=True)

    # ---- 4. the scene file never changed
    assert scene.read_bytes() == scene_original, 'the scene file changed'
    print('UI: the scene file is untouched', flush=True)
    print('PASS content editor test', flush=True)
finally:
    if app.poll() is None:
        app.terminate()
        try:
            app.wait(20)
        except subprocess.TimeoutExpired:
            app.kill()
    log.close()
    shutil.copy(log_path, out / 'editor.log')
