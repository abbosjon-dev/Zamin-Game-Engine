#!/usr/bin/env python3
"""The Zamin Engine AppImage (docs/Release.md#distribution-formats): one file that runs the editor on any distribution
with glibc 2.38+ - or, when appimagetool / the AppImage runtime are not available (no network), the AppDir itself,
which runs the same way through its AppRun.

    Tools/release/make_appimage.py --build build --out dist [--package <signed folder>] [--appimagetool PATH]
                                   [--runtime PATH] [--appdir-only]

  1. the package folder: --package, else `cmake --install <build> --component Engine --strip` into a temporary folder,
     signed when ZAMIN_RELEASE_SIGNING_KEY names a secret key file (as CPack does);
  2. Zamin-<version>-x86_64.AppDir/: AppRun (the editor; `--player` / `--release` run the other two programs, `--verify`
     checks the engine folder against usr/share/zamin/trusted-keys - the signing key's .pub),
     zamin-editor.desktop and its icon at the top (the AppImage conventions), usr/lib/zamin/ = the package folder,
     untouched (its signed manifest still verifies), usr/share/ = the desktop entry, icons, the .zproject MIME type,
     the AppStream file;
  3. Zamin-<version>-x86_64.AppImage with appimagetool (--appimagetool, $ZAMIN_APPIMAGETOOL or on PATH; with --runtime /
     $ZAMIN_APPIMAGE_RUNTIME it downloads nothing), else with a runtime file and mksquashfs (runtime + squashfs image,
     the type 2 format), else only the AppDir (said so; exit code 0).
Prints the paths it wrote; --json FILE writes them as JSON.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINUX = os.path.join(ROOT, "Tools", "release", "linux")

APPRUN = """#!/bin/sh
# AppRun of the Zamin Engine AppImage (docs/Release.md#distribution-formats): runs the editor; --player and --release run
# the player and the release tool; --verify checks the engine folder (usr/lib/zamin, as packaged) against the release
# key in usr/share/zamin/trusted-keys.
HERE="${APPDIR:-$(dirname "$(readlink -f "$0")")}"
ENGINE="$HERE/usr/lib/zamin"
case "$1" in
    --verify) exec "$ENGINE/zamin-release" verify --keys-dir "$HERE/usr/share/zamin/trusted-keys" "$ENGINE" ;;
    --player) shift; exec "$ENGINE/ZaminPlayer" "$@" ;;
    --release) shift; exec "$ENGINE/zamin-release" "$@" ;;
esac
case "$(basename "${ARGV0:-$0}")" in
    zamin-player*) exec "$ENGINE/ZaminPlayer" "$@" ;;
    zamin-release*) exec "$ENGINE/zamin-release" "$@" ;;
esac
exec "$ENGINE/ZaminEditor" "$@"
"""


def run(args, **kw):
    p = subprocess.run([str(a) for a in args], capture_output=True, text=True, **kw)
    if p.returncode != 0:
        raise SystemExit(f"{' '.join(map(str, args[:3]))}... failed ({p.returncode}):\n{(p.stdout + p.stderr)[-3000:]}")
    return p.stdout + p.stderr


def stage_package(build, scratch):
    stage = os.path.join(scratch, "stage")
    run(["cmake", "--install", build, "--component", "Engine", "--prefix", stage, "--strip"])
    key = os.environ.get("ZAMIN_RELEASE_SIGNING_KEY", "")
    if key:
        run([os.path.join(stage, "zamin-release"), "sign", "--key", key, stage])
    elif os.environ.get("ZAMIN_RELEASE_REQUIRE_SIGNATURE") == "1":
        raise SystemExit("ZAMIN_RELEASE_REQUIRE_SIGNATURE=1 but ZAMIN_RELEASE_SIGNING_KEY is not set")
    else:
        print("AppImage: the package is UNSIGNED (set ZAMIN_RELEASE_SIGNING_KEY=<file.key> to sign it)")
    return stage


def make_appdir(package, appdir, public_key):
    if os.path.exists(appdir):
        shutil.rmtree(appdir)
    if public_key:
        key_id = [line.split()[1] for line in open(public_key) if line.startswith("id ")][0]
        keys = os.path.join(appdir, "usr", "share", "zamin", "trusted-keys")
        os.makedirs(keys)
        shutil.copy(public_key, os.path.join(keys, key_id + ".pub"))
    engine = os.path.join(appdir, "usr", "lib", "zamin")
    shutil.copytree(package, engine, symlinks=True)
    share = os.path.join(appdir, "usr", "share")
    for sub, name, target in (("applications", "zamin-editor.desktop", "zamin-editor.desktop"),
                              ("mime/packages", "zamin-project.xml", "zamin-project.xml"),
                              ("metainfo", "zamin-editor.metainfo.xml", "zamin-editor.appdata.xml")):
        os.makedirs(os.path.join(share, sub), exist_ok=True)
        shutil.copy(os.path.join(LINUX, name), os.path.join(share, sub, target))
    for size in (16, 32, 48, 64, 128, 256):
        for kind, name in (("apps", "zamin-editor"), ("mimetypes", "application-x-zamin-project")):
            folder = os.path.join(share, "icons", "hicolor", f"{size}x{size}", kind)
            os.makedirs(folder, exist_ok=True)
            shutil.copy(os.path.join(LINUX, "icons", f"{name}-{size}.png"), os.path.join(folder, name + ".png"))
    for kind, name in (("apps", "zamin-editor"), ("mimetypes", "application-x-zamin-project")):
        folder = os.path.join(share, "icons", "hicolor", "scalable", kind)
        os.makedirs(folder, exist_ok=True)
        shutil.copy(os.path.join(LINUX, "icons", name + ".svg"), folder)
    # the AppImage's top level: AppRun, the desktop entry and its icon
    with open(os.path.join(appdir, "AppRun"), "w") as f:
        f.write(APPRUN)
    os.chmod(os.path.join(appdir, "AppRun"), 0o755)
    shutil.copy(os.path.join(LINUX, "zamin-editor.desktop"), appdir)
    shutil.copy(os.path.join(LINUX, "icons", "zamin-editor-256.png"), os.path.join(appdir, "zamin-editor.png"))
    os.symlink("zamin-editor.png", os.path.join(appdir, ".DirIcon"))


def find_tool(given, env, names):
    for candidate in [given, os.environ.get(env, "")] + [shutil.which(n) or "" for n in names]:
        if candidate and os.path.isfile(candidate):
            return os.path.abspath(candidate)
    return ""


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--build", default=os.path.join(ROOT, "build"))
    p.add_argument("--out", required=True)
    p.add_argument("--package", help="a package folder (cmake --install of the Engine component), signed or not")
    p.add_argument("--appimagetool", default="")
    p.add_argument("--runtime", default="")
    p.add_argument("--appdir-only", action="store_true")
    p.add_argument("--public-key", default="", help="the release key's .pub (default: next to $ZAMIN_RELEASE_SIGNING_KEY)")
    p.add_argument("--json")
    a = p.parse_args()
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    scratch = tempfile.mkdtemp(prefix="zamin-appimage-")
    result = {}
    try:
        package = os.path.abspath(a.package) if a.package else stage_package(os.path.abspath(a.build), scratch)
        manifest = json.load(open(os.path.join(package, "release-manifest.json")))
        version = manifest["Version"]
        if not re.fullmatch(r"[0-9A-Za-z.+~-]+", version):
            raise SystemExit(f"unusable version {version}")
        appdir = os.path.join(out, f"Zamin-{version}-x86_64.AppDir")
        key = os.environ.get("ZAMIN_RELEASE_SIGNING_KEY", "")
        public_key = a.public_key or (key[:-4] + ".pub" if key.endswith(".key") and os.path.exists(key[:-4] + ".pub") else "")
        make_appdir(package, appdir, public_key)
        result["AppDir"] = appdir
        result["Signed"] = os.path.exists(os.path.join(package, "release-manifest.sig"))
        print(f"AppDir: {appdir}")
        image = os.path.join(out, f"Zamin-{version}-x86_64.AppImage")
        tool = "" if a.appdir_only else find_tool(a.appimagetool, "ZAMIN_APPIMAGETOOL", ["appimagetool", "appimagetool-x86_64.AppImage"])
        runtime = "" if a.appdir_only else find_tool(a.runtime, "ZAMIN_APPIMAGE_RUNTIME", [])
        squash = shutil.which("mksquashfs")
        env = dict(os.environ, ARCH="x86_64", NO_APPSTREAM="1")
        if os.path.exists(image):
            os.remove(image)
        if tool:
            # An appimagetool AppImage runs without FUSE when it is extracted first.
            command = [tool] + (["--appimage-extract-and-run"] if tool.endswith(".AppImage") else []) + ["--no-appstream"]
            if runtime:
                command += ["--runtime-file", runtime]
            run(command + [appdir, image], env=env, cwd=scratch)
            result["Tool"] = "appimagetool"
        elif runtime and squash:
            # The type 2 format by hand: the runtime ELF followed by a squashfs image of the AppDir.
            fs_image = os.path.join(scratch, "image.squashfs")
            run([squash, appdir, fs_image, "-root-owned", "-noappend", "-comp", "gzip", "-quiet"])
            with open(image, "wb") as o:
                o.write(open(runtime, "rb").read())
                with open(fs_image, "rb") as i:
                    shutil.copyfileobj(i, o)
            os.chmod(image, 0o755)
            result["Tool"] = "runtime + mksquashfs"
        else:
            print("AppImage: no appimagetool and no AppImage runtime (ZAMIN_APPIMAGETOOL / ZAMIN_APPIMAGE_RUNTIME): "
                  "made the AppDir only - run its AppRun, or pack it with appimagetool elsewhere")
        if os.path.exists(image):
            result["AppImage"] = image
            result["Size"] = os.path.getsize(image)
            print(f"AppImage: {image} ({os.path.getsize(image) // (1024 * 1024)} MB, {result['Tool']})")
        if a.json:
            json.dump(result, open(a.json, "w"), indent=2)
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
