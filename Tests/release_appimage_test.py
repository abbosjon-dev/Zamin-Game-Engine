#!/usr/bin/env python3
"""The AppImage (docs/Release.md#distribution-formats), built and run headless:

  1. Tools/release/make_appimage.py with a throw-away signing key: the AppDir (AppRun, the desktop entry and its icon at
     the top, usr/lib/zamin = the signed package, usr/share = desktop entry / icons / MIME type / AppStream, the release
     key) and, when appimagetool or an AppImage runtime is given (--appimagetool / --runtime, $ZAMIN_APPIMAGETOOL /
     $ZAMIN_APPIMAGE_RUNTIME, appimagetool on PATH), Zamin-<version>-x86_64.AppImage: an ELF with the type 2 AppImage
     magic. With neither, only the AppDir is made and checked (said so) - the documented fallback.
  2. Through the AppImage (--appimage-extract-and-run: no FUSE needed) and through the AppDir's AppRun: --verify (the
     signed manifest against the packaged key), --player --version, --release version;
  3. the editor started through each of them under its own X server (xvfb-run) with a scrubbed environment, without a
     project: the launcher draws, a screenshot is taken (ZAMIN_SCREENSHOT) and it exits by itself (ZAMIN_MAX_FRAMES).

    Tests/release_appimage_test.py --build build [--appimagetool PATH] [--runtime PATH] [--shots DIR] [--keep]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
problems = []


def check(condition, message, ok=None):
    if not condition:
        problems.append(message)
        print("  [FAIL] " + message, flush=True)
    elif ok:
        print("  [OK]   " + ok, flush=True)
    return condition


def run(args, env=None, timeout=600, **kw):
    try:
        p = subprocess.run([str(a) for a in args], capture_output=True, text=True, env=env, timeout=timeout, **kw)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        return 124, f"timed out after {timeout} s: {e}"
    except FileNotFoundError as e:
        return 127, str(e)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--appimagetool", default=os.environ.get("ZAMIN_APPIMAGETOOL", ""))
    parser.add_argument("--runtime", default=os.environ.get("ZAMIN_APPIMAGE_RUNTIME", ""))
    parser.add_argument("--shots")
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    build = os.path.abspath(args.build)
    work = tempfile.mkdtemp(prefix="zamin-appimage-test-")
    home = os.path.join(work, "home")
    os.makedirs(home)
    shots = os.path.abspath(args.shots) if args.shots else os.path.join(build, "ReleaseAppImage")
    os.makedirs(shots, exist_ok=True)
    tool = os.path.join(build, "bin", "zamin-release")
    try:
        # ---- 1. the AppDir and the AppImage
        print("1. make_appimage.py", flush=True)
        code, text = run([tool, "keygen", os.path.join(work, "keys", "release")])
        if not check(code == 0, "keygen: " + text):
            return 1
        env = dict(os.environ, HOME=home, ZAMIN_RELEASE_SIGNING_KEY=os.path.join(work, "keys", "release.key"))
        for name in ("ZAMIN_APPIMAGETOOL", "ZAMIN_APPIMAGE_RUNTIME"):
            env.pop(name, None)
        command = [sys.executable, os.path.join(ROOT, "Tools", "release", "make_appimage.py"), "--build", build,
                   "--out", os.path.join(work, "dist"), "--json", os.path.join(work, "result.json")]
        for option, value in (("--appimagetool", args.appimagetool), ("--runtime", args.runtime)):
            if value and os.path.isfile(value):
                command += [option, value]
        code, text = run(command, env=env, timeout=900)
        print("     " + text.strip().replace("\n", "\n     "), flush=True)
        if not check(code == 0, "make_appimage.py failed"):
            return 1
        result = json.load(open(os.path.join(work, "result.json")))
        appdir = result["AppDir"]
        check(result.get("Signed"), "the package inside is not signed", "the package inside is signed")
        for path in ("AppRun", "zamin-editor.desktop", "zamin-editor.png", ".DirIcon", "usr/lib/zamin/ZaminEditor",
                     "usr/lib/zamin/ZaminPlayer", "usr/lib/zamin/zamin-release", "usr/lib/zamin/release-manifest.json",
                     "usr/lib/zamin/release-manifest.sig", "usr/share/applications/zamin-editor.desktop",
                     "usr/share/mime/packages/zamin-project.xml", "usr/share/metainfo/zamin-editor.appdata.xml",
                     "usr/share/icons/hicolor/256x256/apps/zamin-editor.png",
                     "usr/share/icons/hicolor/scalable/mimetypes/application-x-zamin-project.svg"):
            check(os.path.lexists(os.path.join(appdir, path)), "the AppDir has no " + path)
        keys = os.listdir(os.path.join(appdir, "usr/share/zamin/trusted-keys"))
        check(len(keys) == 1 and keys[0].endswith(".pub"), f"trusted-keys: {keys}")
        check(os.access(os.path.join(appdir, "AppRun"), os.X_OK), "AppRun is not executable", "the AppDir is complete")
        if shutil.which("desktop-file-validate"):
            code, text = run(["desktop-file-validate", os.path.join(appdir, "zamin-editor.desktop")])
            check(code == 0 and not text.strip(), "desktop-file-validate: " + text, "desktop-file-validate: clean")
        runners = [("AppRun", [os.path.join(appdir, "AppRun")])]
        image = result.get("AppImage", "")
        if image:
            head = open(image, "rb").read(16)
            check(head[:4] == b"\x7fELF" and head[8:11] == b"AI\x02", "not a type 2 AppImage: " + repr(head),
                  f"{os.path.basename(image)}: {result['Size'] // (1024 * 1024)} MB, type 2 AppImage ({result['Tool']})")
            runners.insert(0, ("AppImage", [image, "--appimage-extract-and-run"]))
        else:
            print("  [NOTE] no appimagetool / AppImage runtime: only the AppDir was made and is tested", flush=True)

        # ---- 2. the AppImage / AppRun commands
        clean = {"HOME": home, "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "TMPDIR": work,
                 "LIBGL_ALWAYS_SOFTWARE": "1", "GALLIUM_DRIVER": "llvmpipe"}
        version = json.load(open(os.path.join(appdir, "usr/lib/zamin/release-manifest.json")))["Version"]
        for label, prefix in runners:
            print(f"2. {label}", flush=True)
            code, text = run(prefix + ["--verify"], env=clean, cwd=work)
            check(code == 0 and "OK" in text, f"{label} --verify: {text}", f"{label} --verify: " + text.strip().splitlines()[-1])
            code, text = run(prefix + ["--player", "--version"], env=clean, cwd=work)
            check(code == 0 and version in text, f"{label} --player --version: {text}", f"{label} --player --version: " + text.strip().splitlines()[-1])
            code, text = run(prefix + ["--release", "version"], env=clean, cwd=work)
            check(code == 0, f"{label} --release version: {text}", f"{label} --release version: " + text.strip().splitlines()[-1])

        # ---- 3. the editor, headless
        if not shutil.which("xvfb-run"):
            print("  [NOTE] no xvfb-run: the editor launch is skipped", flush=True)
        else:
            for label, prefix in runners:
                print(f"3. the editor through the {label}", flush=True)
                shot = os.path.join(shots, f"appimage-{label.lower()}-launcher.png")
                if os.path.exists(shot):
                    os.remove(shot)
                env = dict(clean, ZAMIN_SCREENSHOT=shot, ZAMIN_MAX_FRAMES="90")
                code, text = run(["xvfb-run", "-a", "-s", "-screen 0 1600x900x24"] + prefix, env=env, cwd=work, timeout=600)
                check(code == 0 and os.path.exists(shot) and os.path.getsize(shot) > 10000,
                      f"the editor through the {label} (exit {code}): {text[-1500:]}",
                      f"the editor through the {label} drew the launcher and exited: {shot}")
    finally:
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"FAIL: {len(problems)} problem(s)")
        return 1
    print("PASS AppImage test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
