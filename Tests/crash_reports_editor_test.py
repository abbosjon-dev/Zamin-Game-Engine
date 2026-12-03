#!/usr/bin/env python3
"""Real X11/ImGui test of the editor's Crash Reports window (docs/Release.md#crash-reports-and-telemetry), on real reports:
  0. ZaminPlayer crashes twice on purpose (ZAMIN_PLAYER_CRASH_TEST segv, then abort) with a private crash folder
     (ZAMIN_CRASH_DIR) - two format-2 reports land there;
  1. the window (ZAMIN_EDITOR_CRASH_REPORTS) lists both, the newest (the abort) selected; upload is off and no sink is
     registered, so "Submit pending" is disabled;
  2. a click on the older row selects the SIGSEGV report: its location is the player's RunCrashTest, its build ID the
     one readelf -n reads from libZamin.so;
  3. "Allow sending crash reports (opt-in)" ticked: the consent file (ZAMIN_TELEMETRY_CONFIG) says true; unticked: false;
  4. "Delete" removes the selected report from the folder and the list.
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT); pictures go to
<build>/CrashReportsEditor (--out DIR).
"""
import argparse, json, os, re, shutil, subprocess, tempfile, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'CrashReportsEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-crash-reports-editor-')
work = Path(temporary.name)
project = work / 'Project'
shutil.copytree(repo / 'Projects/Brookside2D', project, ignore=shutil.ignore_patterns('.zamin', 'Build'))
crashes = work / 'crashes'
consent = work / 'crash-telemetry.json'
home = work / 'home'
home.mkdir()
base = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', ZAMIN_CRASH_DIR=str(crashes),
            ZAMIN_TELEMETRY_CONFIG=str(consent))

# ---- 0. two real crashes
for kind in ('segv', 'abort'):
    subprocess.run([str(build / 'bin/ZaminPlayer'), str(project), '--no-splash', '--windowed', '--resolution', '480x270', '--no-crash-dialog'],
                   env=dict(base, ZAMIN_PLAYER_CRASH_TEST=f'10:{kind}', ZAMIN_MAX_FRAMES='300'), stdout=subprocess.DEVNULL,
                   stderr=subprocess.STDOUT, timeout=300)
    time.sleep(1.1)  # the file names carry the second
reports = sorted(crashes.glob('crash-*.txt'))
assert len(reports) == 2, f'expected 2 crash reports, found {[r.name for r in reports]}'
build_id = re.search(r'Build ID: ([0-9a-f]+)', subprocess.check_output(['readelf', '-n', str(build / 'bin/libZamin.so')], text=True)).group(1)
print(f'two crash reports in {crashes}; libZamin.so build ID {build_id}', flush=True)

layout = work / 'layout.json'
log_path = work / 'editor.log'
env = dict(base, ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout), ZAMIN_EDITOR_CRASH_REPORTS='1', ZAMIN_MAX_FRAMES='100000')
app = subprocess.Popen([str(build / 'bin/ZaminEditor'), str(project / 'Brookside2D.zproject')], env=env, stdout=log_path.open('w'),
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
    raise RuntimeError('Timed out: ' + what + ' (values: ' + json.dumps({k: v for k, v in values().items() if k.startswith('crashreports')}) + ')')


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
    r = rect(key)
    press(int(r[0] + 9), int((r[1] + r[3]) / 2))


def shot(name):
    subprocess.run(['import', '-window', 'root', str(out / name)], check=True)


def consent_value():
    try:
        return json.loads(consent.read_text()).get('UploadEnabled')
    except (OSError, ValueError):
        return None


try:
    # ---- 1. the list
    wait(lambda: values().get('crashreports/count') == 2, 'two reports listed')
    rect('crashreports/row/1')
    v = values()
    assert 'SIGABRT' in v.get('crashreports/selected/reason', ''), v
    assert v.get('crashreports/upload-enabled') == 0 and v.get('crashreports/sink') == '', v
    rect('crashreports/Submit')
    print(f"UI: 2 reports listed, the newest selected ({v['crashreports/selected/reason']}); upload off, no sink", flush=True)
    time.sleep(1)
    shot('crash-reports-list.png')

    # ---- 2. the older report
    click('crashreports/row/1')
    wait(lambda: 'SIGSEGV' in values().get('crashreports/selected/reason', ''), 'the SIGSEGV report selected')
    v = values()
    assert 'RunCrashTest' in v['crashreports/selected/location'], v['crashreports/selected/location']
    assert v['crashreports/selected/build-id'] == build_id, (v['crashreports/selected/build-id'], build_id)
    print(f"UI: SIGSEGV report: where '{v['crashreports/selected/location']}', build ID matches readelf", flush=True)
    time.sleep(1)
    shot('crash-reports-segv.png')

    # ---- 3. the opt-in
    assert consent_value() is None, 'a consent file before the user chose'
    tick('crashreports/Allow upload')
    wait(lambda: values().get('crashreports/upload-enabled') == 1 and consent_value() is True, 'upload allowed')
    print(f"UI: opt-in ticked: {consent} says true ({values()['crashreports/message']})", flush=True)
    shot('crash-reports-opt-in.png')
    tick('crashreports/Allow upload')
    wait(lambda: values().get('crashreports/upload-enabled') == 0 and consent_value() is False, 'upload off again')
    print('UI: opt-in unticked: false again', flush=True)

    # ---- 4. delete
    selected_file = [r for r in reports if 'SIGSEGV' in r.read_text(errors='replace')][0]
    click('crashreports/Delete')
    wait(lambda: values().get('crashreports/count') == 1 and not selected_file.exists(), 'the report deleted')
    assert 'SIGABRT' in values().get('crashreports/selected/reason', '')
    print(f'UI: Delete removed {selected_file.name}; 1 report left', flush=True)
    text = log_path.read_text(errors='replace')
    assert 'IM_ASSERT' not in text and 'Assertion' not in text, 'an ImGui check failed'
    print('PASS crash reports editor test', flush=True)
finally:
    stop()
