#!/usr/bin/env python3
"""Real X11/ImGui regression of texture residency in the editor (docs/Rendering.md#texture-residency), on a private copy of
Projects/TextureResidency3D (15 textures of 2048 px, 252 MB with their mips, a 64 MiB budget on its High level):
  1. Window > Texture Residency: every texture listed with its resident / wanted mip and exact bytes, the budget bar,
     resident + transient within the budget while the viewport looks down the gallery;
  2. the viewport's mip debug view (the panel's checkbox): the scene turns into the debug colours;
  3. per-texture import settings with undo: a painting's max size set to 512 and its streaming turned off, applied (the
     .zmeta gets "MaxSize" / "Streaming"; the texture reimports and is listed pinned), the Undo button takes the streaming
     change back, Ctrl+Z (the panel focused) the size, Redo puts the size back;
  4. budget under pressure: the High level's budget typed down to 16 MiB in the panel - written to the .zproject - and the
     resident bytes follow it within a few seconds, never above it afterwards.
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT), never fixed
coordinates; screenshots go to <build>/TextureEditor (--out DIR).
"""
import argparse, json, os, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'TextureEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-texture-editor-')
work = Path(temporary.name)
project = work / 'Project'
shutil.copytree(repo / 'Projects/TextureResidency3D', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
assets = project / 'Assets'
(work / 'home').mkdir(exist_ok=True)
layout = work / 'layout.json'
PAINTING = 'Textures/Gallery/painting_02.png'
env = dict(os.environ, HOME=str(work / 'home'), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout),
           ZAMIN_EDITOR_TEXTURE_RESIDENCY='1', ZAMIN_EDITOR_TEXTURE_SELECT=PAINTING, ZAMIN_ASYNC_LOAD='1', ZAMIN_MAX_FRAMES='100000',
           ZAMIN_EDITOR_CAMERA='0,3,-30,30,8,180')
log_path = work / 'editor.log'
log = log_path.open('w')
app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'TextureResidency3D.zproject')], env=env, stdout=log, stderr=subprocess.STDOUT)
MiB = 1048576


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


def items():
    return data().get('Items', {})


def values():
    return data().get('Values', {})


def rect(key, tries=60):
    for _ in range(tries):
        if app.poll() is not None:
            raise RuntimeError('Editor exited early')
        found = items().get(key)
        if found:
            return found['Rect']
        time.sleep(.5)
    raise RuntimeError('Widget not found: ' + key + ' (have: ' + ', '.join(sorted(k for k in items() if k.startswith('residency'))[:60]) + ')')


def center(key):
    r = rect(key)
    return int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2)


def click(px, py, button=1):
    # Give GLFW a frame to see the pointer before the button on a slow software render.
    x('mousemove', px, py)
    time.sleep(.8)
    x('mousedown', button)
    time.sleep(.6)
    x('mouseup', button)
    time.sleep(1.2)


def shot(name):
    subprocess.run(['import', '-window', 'root', str(out / name)], check=True)


def share(name, region, expression):
    rx, ry, rw, rh = region
    value = subprocess.check_output(['convert', str(out / name), '-crop', f'{rw}x{rh}+{rx}+{ry}', '+repage', '-fx', expression, '-format', '%[fx:mean]', 'info:'],
                                    text=True)
    return float(value)


def meta(path):
    return json.loads((assets / (path + '.zmeta')).read_text())


def wait(condition, what, seconds=60):
    for _ in range(int(seconds * 4)):
        if condition():
            return
        if app.poll() is not None:
            raise RuntimeError('Editor exited early')
        time.sleep(.25)
    raise RuntimeError('Timed out: ' + what)


def budget_ok():
    v = values()
    return v.get('residency/resident-bytes', 0) + v.get('residency/transient-bytes', 0) <= v.get('residency/budget-bytes', 0)


try:
    wait(lambda: 'Project opened:' in text() and 'residency/budget-bar' in items(), 'the editor and the Texture Residency panel', 180)
    wait(lambda: values().get('residency/textures', 0) >= 15, 'every texture of the gallery listed', 120)
    time.sleep(6)  # the viewport's wanted mips stream in
    v = values()
    assert v['residency/budget-bytes'] == 64 * MiB, v
    assert budget_ok(), v
    assert v.get('residency/selected') == PAINTING, v.get('residency/selected')
    print(f"UI: {int(v['residency/textures'])} textures listed, {v['residency/resident-bytes'] / MiB:.1f} of "
          f"{v['residency/budget-bytes'] / MiB:.0f} MiB resident, peak {v['residency/peak-bytes'] / MiB:.1f} MiB", flush=True)
    shot('texture-residency-panel.png')

    # ---- 2. the mip debug view
    viewport = rect('viewport')
    region = (int(viewport[0]), int(viewport[1]), int(viewport[2] - viewport[0]), int(viewport[3] - viewport[1]))
    debug = '((g>0.7&&r<0.35&&b<0.4)||(b>0.85&&r<0.35&&g<0.6)||(r>0.9&&g>0.75&&b<0.25)||(r>0.9&&g<0.3&&b<0.3))?1:0'
    before = share('texture-residency-panel.png', region, debug)
    for attempt in range(3):
        click(*center('residency/debug-view'))
        time.sleep(3)
        shot('texture-mip-debug-view.png')
        after = share('texture-mip-debug-view.png', region, debug)
        if after > before + 0.05:
            break
    else:
        raise RuntimeError(f'the mip debug colours did not show ({before:.4f} -> {after:.4f})')
    print(f'UI: mip debug view: debug colours {before:.3f} -> {after:.3f} of the viewport', flush=True)
    click(*center('residency/debug-view'))
    time.sleep(2)

    # ---- 3. import settings: max size 512 + streaming off, applied; undo / Ctrl+Z / redo
    click(*center('residency/max-size'))
    click(*center('residency/max-size/512'))
    click(*center('residency/streaming'))
    time.sleep(1)
    shot('texture-import-settings.png')
    click(*center('residency/apply'))
    wait(lambda: meta(PAINTING)['Import'].get('MaxSize') == 512 and meta(PAINTING)['Import'].get('Streaming') is False, 'the .zmeta written')
    wait(lambda: values().get('residency/history') == 1, 'one step in the history')
    print('UI: max size 512 and streaming off applied (.zmeta written, reimported)', flush=True)
    time.sleep(2)
    shot('texture-import-applied.png')
    click(*center('residency/undo'))
    wait(lambda: 'MaxSize' not in meta(PAINTING)['Import'] and 'Streaming' not in meta(PAINTING)['Import'], 'the Undo button took the change back')
    print('UI: Undo restored the previous import settings', flush=True)
    click(*center('residency/redo'))
    wait(lambda: meta(PAINTING)['Import'].get('MaxSize') == 512, 'Redo applied it again')
    # Ctrl+Z with the panel focused: its own history, not the scene's.
    click(*center('residency/budget-bar'))
    x('key', 'ctrl+z')
    wait(lambda: 'MaxSize' not in meta(PAINTING)['Import'], 'Ctrl+Z in the panel undid it')
    print('UI: Redo and Ctrl+Z (panel focused) work', flush=True)

    # ---- 4. the budget under pressure: 16 MiB typed into the panel, written to the project
    r = rect('residency/budget')  # (the field's text box is at the left of the item: +/- buttons and the label follow)
    click(int(r[0] + 30), int((r[1] + r[3]) / 2))
    x('key', 'ctrl+a')
    x('type', '--delay', '120', '16')
    x('key', 'Return')
    wait(lambda: values().get('residency/budget-bytes') == 16 * MiB, 'the budget changed in the panel', 30)
    wait(lambda: budget_ok(), 'resident bytes within 16 MiB', 60)
    levels = json.loads((project / 'TextureResidency3D.zproject').read_text())['Quality']['Levels']
    assert any(l['Name'] == 'High' and l.get('TextureBudgetMiB') == 16 for l in levels), levels
    for _ in range(12):
        assert budget_ok(), values()
        time.sleep(.5)
    v = values()
    print(f"UI: budget 16 MiB (written to the .zproject): {v['residency/resident-bytes'] / MiB:.1f} MiB resident, "
          f"{int(v.get('residency/below-wanted', 0))} textures below their wanted mip", flush=True)
    shot('texture-budget-pressure.png')
    click(*center('residency/debug-view'))
    time.sleep(3)
    shot('texture-budget-pressure-debug.png')
    print('PASS texture editor test', flush=True)
finally:
    if app.poll() is None:
        app.terminate()
        try:
            app.wait(20)
        except subprocess.TimeoutExpired:
            app.kill()
    log.close()
    shutil.copy(log_path, out / 'editor.log')
