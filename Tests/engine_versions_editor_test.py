#!/usr/bin/env python3
"""Real X11/ImGui test of the launcher's engine versions (docs/Release.md#the-editors-engine-versions):
  0. an install root made with zamin-release from small signed packages: 0.1.0 then 0.2.0 (current 0.2.0, previous
     0.1.0); a signed update feed offering 0.3.0 served by a local HTTP server (127.0.0.1) and set with set-feed;
  1. the editor started without a project (the launcher) with ZAMIN_INSTALL_ROOT: the sidebar lists both versions,
     0.2.0 current, and "Update available: 0.3.0" from the feed;
  2. "Use" on 0.1.0 asks first: Cancel changes nothing; confirmed, <root>/current points to 0.1.0;
  3. "Roll back" (confirmed): back to 0.2.0;
  4. "Install" (confirmed): 0.3.0 is downloaded, checked, health-checked and becomes current; the feed then has
     nothing newer ("Up to date").
Run under xvfb-run with a 1600x1000x24 screen. Requires xdotool and ImageMagick. ZAMIN_BUILD_DIR chooses the build
(default build). Widgets are found through the rectangles the editor writes (ZAMIN_EDITOR_VISUAL_LAYOUT); pictures go to
<build>/EngineVersionsEditor (--out DIR).
"""
import argparse, http.server, json, os, subprocess, tarfile, tempfile, threading, time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('--out', default=None)
args = parser.parse_args()
repo = Path(__file__).resolve().parent.parent
build = Path(os.environ.get('ZAMIN_BUILD_DIR', str(repo / 'build'))).resolve()
out = Path(args.out).resolve() if args.out else build / 'EngineVersionsEditor'
out.mkdir(parents=True, exist_ok=True)
temporary = tempfile.TemporaryDirectory(prefix='zamin-engine-versions-editor-')
work = Path(temporary.name)
home = work / 'home'
home.mkdir()
tool = str(build / 'bin/zamin-release')
base = dict(os.environ, HOME=str(home), LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe')
base.pop('ZAMIN_UPDATE_FEED', None)


def release(*a):
    p = subprocess.run([tool, *map(str, a)], capture_output=True, text=True, env=base)
    assert p.returncode == 0, f'zamin-release {a[:2]}: {p.stdout}{p.stderr}'
    return p.stdout


# ---- 0. the install root and the feed
release('keygen', work / 'keys/release')
key = work / 'keys/release.key'
site = work / 'site'
site.mkdir()
packages = {}
for version in ('0.1.0', '0.2.0', '0.3.0'):
    folder = work / 'packages' / f'Zamin-{version}'
    folder.mkdir(parents=True)
    (folder / 'ZaminPlayer').write_text(f"#!/bin/sh\necho 'Zamin Engine {version}'\n")
    (folder / 'ZaminPlayer').chmod(0o755)
    (folder / 'README.txt').write_text(f'Zamin Engine {version} (a test package)\n')
    release('manifest', folder, '--version', version)
    release('sign', '--key', key, folder)
    archive = site / f'Zamin-{version}-linux-x86_64.tar.gz'
    with tarfile.open(archive, 'w:gz') as tar:
        tar.add(folder, arcname=folder.name)
    packages[version] = archive
root = work / 'root'
release('install', '--root', root, '--trust', work / 'keys/release.pub', packages['0.1.0'])
release('update', '--root', root, packages['0.2.0'])
release('feed', 'create', '--key', key, '--out', site / 'feed.json', '--serial', '1', '--notes', 'Test release with a newer engine',
        packages['0.3.0'])


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), lambda *a, **k: Quiet(*a, directory=str(site), **k))
threading.Thread(target=server.serve_forever, daemon=True).start()
release('set-feed', '--root', root, f'http://127.0.0.1:{server.server_address[1]}/feed.json')
print(f'install root {root}: 0.1.0, 0.2.0 (current); feed {release("status", "--root", root).splitlines()[-1]}', flush=True)

layout = work / 'layout.json'
log_path = work / 'editor.log'
env = dict(base, ZAMIN_EDITOR_VISUAL_LAYOUT=str(layout), ZAMIN_INSTALL_ROOT=str(root), ZAMIN_MAX_FRAMES='100000')
app = subprocess.Popen([str(build / 'bin/ZaminEditor')], env=env, stdout=log_path.open('w'), stderr=subprocess.STDOUT)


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
    raise RuntimeError('Timed out: ' + what + ' (values: ' + json.dumps({k: v for k, v in values().items() if k.startswith('engineversions')}) + ')')


def rect(key):
    wait(lambda: key in items(), 'the widget ' + key)
    return items()[key]['Rect']


def click(key):
    r = rect(key)
    x('mousemove', int((r[0] + r[2]) / 2), int((r[1] + r[3]) / 2))
    time.sleep(.8)
    x('mousedown', 1)
    time.sleep(.5)
    x('mouseup', 1)
    time.sleep(1.2)


def shot(name):
    subprocess.run(['import', '-window', 'root', str(out / name)], check=True)


def current():
    return os.path.basename(os.readlink(root / 'current'))


def v(key):
    return values().get('engineversions/' + key)


try:
    # ---- 1. the list and the update
    wait(lambda: v('count') == 2 and v('available') == '0.3.0', 'two versions and the update from the feed')
    assert v('current') == '0.2.0' and v('previous') == '0.1.0' and v('root') == str(root), values()
    rect('engineversions/switch/0.1.0')
    rect('engineversions/Install update')
    assert 'engineversions/switch/0.2.0' not in items(), 'the current version has a switch button'
    print(f"UI: launcher lists 0.1.0 and 0.2.0 (current); feed says: {v('update')}", flush=True)
    time.sleep(1)
    shot('launcher-engine-versions.png')

    # ---- 2. switch, cancelled then confirmed
    click('engineversions/switch/0.1.0')
    wait(lambda: v('confirm') == '0.1.0', 'the confirmation')
    time.sleep(.5)
    shot('launcher-switch-confirm.png')
    click('engineversions/confirm/Cancel')
    wait(lambda: v('confirm') == '', 'the confirmation closed')
    assert current() == '0.2.0', 'Cancel switched the version'
    print('UI: "Use" on 0.1.0 asks first; Cancel changes nothing', flush=True)
    click('engineversions/switch/0.1.0')
    wait(lambda: v('confirm') == '0.1.0', 'the confirmation again')
    click('engineversions/confirm/Yes')
    wait(lambda: current() == '0.1.0' and v('current') == '0.1.0' and v('busy') == 0, 'current -> 0.1.0')
    print(f"UI: confirmed: current -> 0.1.0 ({v('message')})", flush=True)
    time.sleep(.5)
    shot('launcher-switched.png')

    # ---- 3. roll back
    click('engineversions/Roll back')
    wait(lambda: v('confirm') == '0.2.0', 'the rollback confirmation')
    click('engineversions/confirm/Yes')
    wait(lambda: current() == '0.2.0' and v('current') == '0.2.0' and v('busy') == 0, 'rolled back to 0.2.0')
    print(f"UI: Roll back (confirmed): current -> 0.2.0 ({v('message')})", flush=True)

    # ---- 4. install the update
    wait(lambda: v('available') == '0.3.0', 'the update offered again')
    click('engineversions/Install update')
    wait(lambda: v('confirm') == '0.3.0', 'the update confirmation')
    shot('launcher-update-confirm.png')
    click('engineversions/confirm/Yes')
    wait(lambda: current() == '0.3.0' and v('current') == '0.3.0' and v('busy') == 0, 'updated to 0.3.0')
    wait(lambda: v("update") and 'up to date' in v('update') and v('available') == '', 'up to date after the update')
    assert (root / 'versions/0.3.0/README.txt').exists()
    print(f"UI: Install (confirmed): 0.3.0 downloaded, checked and current ({v('message')}); then {v('update')}", flush=True)
    time.sleep(1)
    shot('launcher-updated.png')
    text = log_path.read_text(errors='replace')
    assert 'IM_ASSERT' not in text and 'Assertion' not in text, 'an ImGui check failed'
    log = (root / 'install.log').read_text()
    assert 'switch 0.2.0 -> 0.1.0' in log and 'rollback 0.1.0 -> 0.2.0' in log and 'installed 0.3.0' in log, log
    print('PASS engine versions editor test', flush=True)
finally:
    stop()
    server.shutdown()
