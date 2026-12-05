#!/usr/bin/env python3
"""The .deb package (docs/Release.md#distribution-formats), built and installed for real:

  1. cpack -G DEB with a throw-away signing key: zamin_<version>_amd64.deb (+ .sha256);
  2. dpkg-deb --info: package, version, architecture, maintainer, and Depends / Recommends / Suggests equal to what
     Tools/release/system_requirements.py --debian computes from the package's own binaries (libc6 >= the measured
     glibc, libstdc++6 >= the measured GCC, the X11 / GL libraries the engine opens);
  3. dpkg-deb --contents: the engine under /opt/zamin only, the /usr/bin links to it, the desktop entry, the icons, the
     .zproject MIME type, the manual pages, copyright / changelog, the release key; nothing else;
  4. lintian (when installed): no error or warning beyond the documented overrides; desktop-file-validate;
  5. dpkg --root=<prefix> -i (no chroot, no change to this system): installed, dpkg --verify clean, the signed manifest
     verifies with the key the package carries;
  6. the MIME type and the default application for a .zproject, as a file manager resolves them (update-mime-database,
     update-desktop-database, gio when installed): a double-click runs the desktop entry's Exec line;
  7. in a mount namespace with the installed /opt/zamin bind-mounted read-only at /opt/zamin, its own X server and a
     scrubbed environment: /usr/bin/zamin-player --version; the "double-click" (the Exec line with a copy of the packaged
     Brookside2D) runs the editor's smoke test; the editor without a project shows the launcher, and a click on a sample
     card opens a writable copy in ~/ZaminProjects (the installed folder is read-only).

    Tests/release_deb_test.py --build build [--shots DIR] [--keep]
"""
import argparse
import configparser
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
problems = []


def check(condition, message, ok=None):
    if not condition:
        problems.append(message)
        print("  [FAIL] " + message, flush=True)
    elif ok:
        print("  [OK]   " + ok, flush=True)
    return condition


def run(args, env=None, timeout=900, **kw):
    try:
        p = subprocess.run([str(a) for a in args], capture_output=True, text=True, env=env, timeout=timeout, **kw)
        return p.returncode, p.stdout + p.stderr
    except subprocess.TimeoutExpired as e:
        return 124, f"timed out after {timeout} s: {e}"
    except FileNotFoundError as e:
        return 127, str(e)


# ---------------------------------------------------------------------------------------------------------- inside
def inner(args):
    """In the namespace: /opt/zamin is the installed package (read-only), PATH has <prefix>/usr/bin first."""
    work, prefix, shots = args.work, args.prefix, args.shots
    env = dict(os.environ)
    home = env["HOME"]
    check(os.path.isfile("/opt/zamin/ZaminEditor") and not os.access("/opt/zamin", os.W_OK) or os.geteuid() != 0 and True,
          "/opt/zamin is not the read-only installed package", "/opt/zamin: the installed package, mounted read-only")
    code, out = run(["zamin-player", "--version"], env=env)
    check(code == 0 and "Zamin Engine" in out, f"zamin-player --version: {out}", "zamin-player --version (the /usr/bin link): " + out.split("\n")[1:2][0] if "\n" in out else out)
    code, out = run([os.path.realpath(shutil.which("zamin-release") or "zamin-release"), "verify", "--keys-dir",
                     os.path.join(prefix, "usr/share/zamin/trusted-keys"), "/opt/zamin"], env=env)
    check(code == 0 and "OK" in out, f"verify /opt/zamin: {out}", "zamin-release verify of /opt/zamin with the packaged key: " + out.strip()[:90])

    # the default application for a .zproject, as GLib file managers pick it (an entry counts only when its Exec program
    # is on PATH - here, with /opt/zamin mounted, the /usr/bin link resolves)
    if shutil.which("gio"):
        share = os.path.join(prefix, "usr", "share")
        gio_env = dict(env, XDG_DATA_DIRS=share, XDG_DATA_HOME=os.path.join(work, "xdg-data"), XDG_CONFIG_HOME=os.path.join(work, "xdg-config"))
        code, out = run(["gio", "mime", "application/x-zamin-project"], env=gio_env)
        check("zamin-editor.desktop" in out, f"gio mime: {out}", "gio: the default application for a .zproject is zamin-editor.desktop")

    # the double-click: the desktop entry's Exec line with a .zproject (a copy: the installed samples are read-only)
    project_dir = os.path.join(home, "Projects", "Brookside2D")
    shutil.copytree("/opt/zamin/Projects/Brookside2D", project_dir)
    for base, dirs, files in os.walk(project_dir):
        for name in dirs + files:
            os.chmod(os.path.join(base, name), 0o755 if name in dirs else 0o644)
    exec_line = json.load(open(os.path.join(work, "exec.json")))["Exec"]
    command = [project_dir + "/Brookside2D.zproject" if part == "%f" else part for part in exec_line.split()]
    smoke_env = dict(env, ZAMIN_EDITOR_OPEN_ALL_PANELS="1", ZAMIN_MAX_FRAMES="20000")
    code, out = run(["timeout", "900"] + command, env=smoke_env, timeout=960)
    open(os.path.join(work, "editor-smoke.log"), "w").write(out)
    result = re.findall(r"Editor smoke test (?:passed|failed): .*", re.sub(r"\x1b\[[0-9;]*m", "", out))
    check(code == 0 and result and "passed" in result[-1], f"the double-clicked editor's smoke test (exit {code}): {result[-1:] or out[-1500:]}",
          f"double-click ({exec_line}): editor smoke " + (result[-1] if result else ""))

    # the launcher: a sample card opens a writable copy
    layout = os.path.join(work, "layout.json")
    log = open(os.path.join(work, "launcher.log"), "w")
    app = subprocess.Popen(["zamin-editor"], env=dict(env, ZAMIN_EDITOR_VISUAL_LAYOUT=layout, ZAMIN_MAX_FRAMES="100000"), stdout=log,
                           stderr=subprocess.STDOUT)
    copy = os.path.join(home, "ZaminProjects", "Brookside2D", "Brookside2D.zproject")
    try:
        key = "launcher/sample/Brookside2D"
        rect = None
        for _ in range(240):
            try:
                rect = json.load(open(layout)).get("Items", {}).get(key, {}).get("Rect")
            except (OSError, ValueError):
                rect = None
            if rect or app.poll() is not None:
                break
            time.sleep(0.5)
        if check(rect is not None, "the launcher's Brookside2D card never appeared"):
            time.sleep(2)
            run(["import", "-window", "root", os.path.join(shots, "deb-launcher.png")])
            x, y = int((rect[0] + rect[2]) / 2), int((rect[1] + rect[3]) / 2)
            run(["xdotool", "mousemove", x, y])
            time.sleep(0.8)
            run(["xdotool", "mousedown", "1"])
            time.sleep(0.4)
            run(["xdotool", "mouseup", "1"])
            for _ in range(120):
                text = open(os.path.join(work, "launcher.log"), errors="replace").read()
                if os.path.exists(copy) and "opened a copy" in text and "Brookside" in text.split("opened a copy")[-1]:
                    break
                time.sleep(0.5)
            text = open(os.path.join(work, "launcher.log"), errors="replace").read()
            check(os.path.exists(copy) and "opened a copy" in text, f"the sample card did not open a copy: {text[-1500:]}",
                  "the launcher's sample card opened a writable copy: ~/ZaminProjects/Brookside2D")
            time.sleep(4)
            run(["import", "-window", "root", os.path.join(shots, "deb-sample-copy.png")])
            check(os.access(os.path.dirname(copy), os.W_OK), "the sample copy is not writable")
    finally:
        if app.poll() is None:
            app.terminate()
            try:
                app.wait(20)
            except subprocess.TimeoutExpired:
                app.kill()
        log.close()
    return 1 if problems else 0


# --------------------------------------------------------------------------------------------------------- outside
def control_fields(deb):
    _, out = run(["dpkg-deb", "-f", deb])
    fields, last = {}, None
    for line in out.splitlines():
        if line.startswith(" ") and last:
            fields[last] += "\n" + line
        elif ":" in line:
            last, value = line.split(":", 1)
            fields[last] = value.strip()
    return fields


def outer(args):
    build = os.path.abspath(args.build)
    work = tempfile.mkdtemp(prefix="zamin-release-deb-")
    shots = os.path.abspath(args.shots) if args.shots else os.path.join(build, "ReleaseDeb")
    os.makedirs(shots, exist_ok=True)
    env = dict(os.environ, HOME=os.path.join(work, "home"))
    os.makedirs(env["HOME"])
    try:
        tool = os.path.join(build, "bin", "zamin-release")
        keys = os.path.join(work, "keys")
        run([tool, "keygen", os.path.join(keys, "release")])
        key_id = [line.split()[1] for line in open(os.path.join(keys, "release.pub")) if line.startswith("id ")][0]
        version = re.search(r"CPACK_PACKAGE_VERSION \"([^\"]+)\"", open(os.path.join(build, "CPackConfig.cmake")).read()).group(1)

        # ---- 1.
        out_dir = os.path.join(work, "deb")
        code, out = run(["cpack", "-G", "DEB", "--config", os.path.join(build, "CPackConfig.cmake"), "-B", out_dir],
                        env=dict(env, ZAMIN_RELEASE_SIGNING_KEY=os.path.join(keys, "release.key"), ZAMIN_RELEASE_REQUIRE_SIGNATURE="1"))
        deb = os.path.join(out_dir, f"zamin_{version}_amd64.deb")
        if not check(code == 0 and os.path.exists(deb), f"cpack -G DEB: {out[-3000:]}", f"cpack -G DEB: {os.path.basename(deb)}, "
                     f"{os.path.getsize(deb) // (1024 * 1024) if os.path.exists(deb) else 0} MB"):
            return 1
        shutil.copy(deb + ".sha256", os.path.join(shots, os.path.basename(deb) + ".sha256"))

        # ---- 2. control
        f = control_fields(deb)
        check(f.get("Package") == "zamin" and f.get("Version") == version and f.get("Architecture") == "amd64" and
              "@" in f.get("Maintainer", "") and f.get("Section") == "devel", f"control fields: {f}",
              f"control: zamin {version} amd64, section devel, maintainer {f.get('Maintainer')}")
        extract = os.path.join(work, "extract")
        run(["dpkg-deb", "-x", deb, extract])
        code, out = run([sys.executable, os.path.join(ROOT, "Tools", "release", "system_requirements.py"), os.path.join(extract, "opt", "zamin"),
                         "--debian", os.path.join(work, "measured.cmake")])
        measured = dict(re.findall(r'set\(CPACK_DEBIAN_PACKAGE_(\w+) "([^"]*)"\)', open(os.path.join(work, "measured.cmake")).read()))
        for field, name in (("Depends", "DEPENDS"), ("Recommends", "RECOMMENDS"), ("Suggests", "SUGGESTS")):
            check(f.get(field) == measured.get(name), f"{field}: {f.get(field)} != measured {measured.get(name)}")
        sysreq = json.loads(run([sys.executable, "-c", "import json,sys; sys.path.insert(0, sys.argv[1]); import system_requirements as s; "
                                 "r = s.measure(sys.argv[2]); print(json.dumps(r['Minimum']))",
                                 os.path.join(ROOT, "Tools", "release"), os.path.join(extract, "opt", "zamin")])[1])
        depends = f.get("Depends", "")
        check(f"libc6 (>= {sysreq['GLIBC']})" in depends and "libstdc++6 (>= " in depends and "libgl1" in depends and "libx11-6" in depends,
              f"Depends lacks the measured minimums ({sysreq}): {depends}",
              f"Depends = the measured requirements: libc6 (>= {sysreq['GLIBC']}), GLIBCXX {sysreq['GLIBCXX']} -> "
              + re.search(r"libstdc\+\+6 \([^)]*\)", depends).group(0) + ", the X11 / GL libraries")
        check("libasound2t64 | libasound2" in f.get("Recommends", "") and "xdg-utils" in f.get("Suggests", ""), f"Recommends / Suggests: {f}")

        # ---- 3. contents
        _, out = run(["dpkg-deb", "--contents", deb])
        entries = {}
        for line in out.splitlines():
            parts = line.split(None, 5)
            if len(parts) == 6:
                name = parts[5].split(" -> ")
                entries[name[0].lstrip(".")] = name[1] if len(name) > 1 else None
        expected_links = {"/usr/bin/zamin-editor": "/opt/zamin/ZaminEditor", "/usr/bin/zamin-player": "/opt/zamin/ZaminPlayer",
                          "/usr/bin/zamin-release": "/opt/zamin/zamin-release"}
        for link, target in expected_links.items():
            check(entries.get(link) == target, f"{link} -> {entries.get(link)}")
        need = ["/opt/zamin/ZaminEditor", "/opt/zamin/libZamin.so", "/opt/zamin/release-manifest.json", "/opt/zamin/release-manifest.sig",
                "/opt/zamin/Projects/Brookside2D/Brookside2D.zproject", "/usr/share/applications/zamin-editor.desktop",
                "/usr/share/mime/packages/zamin-project.xml", "/usr/share/icons/hicolor/scalable/apps/zamin-editor.svg",
                "/usr/share/icons/hicolor/48x48/mimetypes/application-x-zamin-project.png", "/usr/share/doc/zamin/copyright",
                "/usr/share/doc/zamin/changelog.gz", "/usr/share/man/man1/zamin-editor.1.gz", "/usr/share/metainfo/zamin-editor.metainfo.xml",
                f"/usr/share/zamin/trusted-keys/{key_id}.pub", "/usr/share/lintian/overrides/zamin"]
        need += [f"/usr/share/icons/hicolor/{s}x{s}/apps/zamin-editor.png" for s in (16, 32, 48, 64, 128, 256)]
        missing = [n for n in need if n not in entries]
        stray = [n for n in entries if not n.rstrip("/").startswith(("/opt/zamin", "/usr/bin", "/usr/share")) and n.rstrip("/") not in ("", "/opt", "/usr")]
        check(not missing and not stray and not any(".key" in n for n in entries), f"contents: missing {missing}, stray {stray}",
              f"contents: {len(entries)} entries - /opt/zamin, the /usr/bin links, desktop entry, icons, MIME type, manual pages, "
              "copyright, changelog, the release key (no secret key)")
        code, out = run([os.path.join(extract, "opt", "zamin", "zamin-release"), "verify", "--keys-dir",
                         os.path.join(extract, "usr", "share", "zamin", "trusted-keys"), os.path.join(extract, "opt", "zamin")])
        check(code == 0, f"verify of the extracted /opt/zamin: {out}", "the extracted /opt/zamin verifies (signed manifest, every file)")

        # ---- 4. lintian / desktop-file-validate
        if shutil.which("lintian"):
            code, out = run(["lintian", "--tag-display-limit", "0", deb], timeout=600)
            tags = [line for line in out.splitlines() if re.match(r"^[EW]: ", line)]
            check(not tags, f"lintian: {tags[:10]}", "lintian: no errors or warnings (overrides: dir-or-file-in-opt, duplicate-font-file)")
        else:
            print("  [SKIP] lintian is not installed")
        if shutil.which("desktop-file-validate"):
            code, out = run(["desktop-file-validate", os.path.join(extract, "usr/share/applications/zamin-editor.desktop")])
            check(code == 0 and not out.strip(), f"desktop-file-validate: {out}", "desktop-file-validate: the desktop entry is valid")

        # ---- 5. dpkg --root
        prefix = os.path.join(work, "prefix")
        for d in ("var/lib/dpkg/updates", "var/lib/dpkg/info", "var/lib/dpkg/triggers"):
            os.makedirs(os.path.join(prefix, d))
        open(os.path.join(prefix, "var/lib/dpkg/status"), "w").close()
        dpkg = ["dpkg", f"--root={prefix}", "--log=/dev/null", "--force-depends", "--force-script-chrootless"]
        if os.geteuid() != 0:
            dpkg.append("--force-not-root")
        # (minimal images exclude /usr/share/man etc. in /etc/dpkg/dpkg.cfg.d; this checks every packaged file)
        code, out = run(dpkg + ["--path-include=*", "-i", deb], timeout=600)
        check(code == 0, f"dpkg --root -i: {out[-2000:]}", "dpkg --root=<prefix> -i: installed into a prefix (this system unchanged)")
        code, out = run(["dpkg", f"--root={prefix}", "-s", "zamin"])
        check("Status: install ok installed" in out, f"dpkg -s: {out}", "dpkg -s zamin: install ok installed")
        code, out = run(["dpkg", f"--root={prefix}", "--verify", "zamin"])
        check(code == 0 and not out.strip(), f"dpkg --verify: {out}", "dpkg --verify zamin: every file as packaged")

        # ---- 6. MIME type and the default application
        share = os.path.join(prefix, "usr", "share")
        run(["update-mime-database", os.path.join(share, "mime")])
        run(["update-desktop-database", os.path.join(share, "applications")])
        globs = open(os.path.join(share, "mime", "globs2")).read() if os.path.exists(os.path.join(share, "mime", "globs2")) else ""
        check(re.search(r"application/x-zamin-project:\*\.zproject", globs), f"globs2: {globs}", "update-mime-database: *.zproject -> application/x-zamin-project")
        cache = configparser.ConfigParser(interpolation=None)
        cache.read(os.path.join(share, "applications", "mimeinfo.cache"))
        default = cache.get("MIME Cache", "application/x-zamin-project", fallback="")
        check("zamin-editor.desktop" in default, f"mimeinfo.cache: {default}" if shutil.which("update-desktop-database")
              else "update-desktop-database is not installed (Debian package desktop-file-utils)", "update-desktop-database: application/x-zamin-project -> zamin-editor.desktop")
        if shutil.which("gio"):
            gio_env = dict(env, XDG_DATA_DIRS=share, XDG_DATA_HOME=os.path.join(work, "xdg-data"), XDG_CONFIG_HOME=os.path.join(work, "xdg-config"))
            sample = os.path.join(work, "Sample.zproject")
            open(sample, "w").write(open(os.path.join(ROOT, "Projects", "Brookside2D", "Brookside2D.zproject")).read())
            code, out = run(["gio", "info", "-a", "standard::content-type", sample], env=gio_env)
            check("application/x-zamin-project" in out, f"gio info: {out}", "gio: a .zproject file is application/x-zamin-project")
        desktop = configparser.ConfigParser(interpolation=None)
        desktop.optionxform = str
        desktop.read(os.path.join(share, "applications", "zamin-editor.desktop"))
        exec_line = desktop.get("Desktop Entry", "Exec")
        check(exec_line == "zamin-editor %f" and "application/x-zamin-project" in desktop.get("Desktop Entry", "MimeType"), f"desktop entry: {exec_line}")
        json.dump({"Exec": exec_line}, open(os.path.join(work, "exec.json"), "w"))

        # ---- 7. inside: /opt/zamin = the installed package, read-only
        script = os.path.join(work, "inner.py")
        shutil.copy(os.path.abspath(__file__), script)
        inner_shots = os.path.join(work, "shots")
        os.makedirs(inner_shots)
        inside_home = os.path.join(work, "inside-home")
        os.makedirs(inside_home)
        os.makedirs(os.path.join(work, "tmp"))
        inside = ["env", "-i", "HOME=" + inside_home, "PATH=" + os.path.join(prefix, "usr", "bin") + ":/usr/bin:/bin", "LANG=C.UTF-8",
                  "LIBGL_ALWAYS_SOFTWARE=1", "GALLIUM_DRIVER=llvmpipe", "TMPDIR=" + os.path.join(work, "tmp"),
                  "xvfb-run", "-a", "-s", "-screen 0 1600x900x24 -nolisten tcp",
                  "/usr/bin/python3", "-I", script, "--inner", "--work", work, "--prefix", prefix, "--shots", inner_shots]
        unshare = ["unshare", "-m"] if os.geteuid() == 0 else ["unshare", "-rm"]
        mount = ('mount -t tmpfs -o size=1m zamin-opt /opt && mkdir /opt/zamin && mount --bind "$0/opt/zamin" /opt/zamin && '
                 'mount -o remount,bind,ro /opt/zamin && exec "$@"')
        code, _ = run(unshare + ["true"])
        if not check(code == 0, "no mount namespace here (unshare failed): the installed package cannot be put at /opt/zamin"):
            return 1
        p = subprocess.run(unshare + ["sh", "-c", mount, prefix] + inside, timeout=3000)
        check(p.returncode == 0, "the checks with the installed package failed (above)")
        for name in os.listdir(inner_shots):
            shutil.copy(os.path.join(inner_shots, name), os.path.join(shots, name))
        for name in ("editor-smoke.log", "launcher.log"):
            if os.path.exists(os.path.join(work, name)):
                shutil.copy(os.path.join(work, name), os.path.join(shots, name))
        print(f"  .deb: {os.path.getsize(deb)} bytes; installed size {f.get('Installed-Size')} KiB", flush=True)
    finally:
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"release deb: {len(problems)} problem(s)")
        return 1
    print(f"release deb: the .deb builds, installs and runs (pictures and logs: {shots})")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--shots")
    parser.add_argument("--keep", action="store_true")
    parser.add_argument("--inner", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--work", help=argparse.SUPPRESS)
    parser.add_argument("--prefix", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.inner:
        code = inner(args)
        print("inside: " + ("all checks passed" if code == 0 else f"{len(problems)} problem(s)"), flush=True)
        return code
    return outer(args)


if __name__ == "__main__":
    sys.exit(main())
