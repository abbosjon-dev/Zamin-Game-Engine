#!/usr/bin/env python3
"""The installed engine on a "clean machine" (docs/Release.md#clean-machine-test): the release package is installed into a
fresh prefix and used from there with no way back into the source tree or the build folder.

Outside (with the build):
  1. cmake --install <build> --component Engine --strip into a stage folder, signed with a throw-away key made here,
     installed with the staged zamin-release into a fresh root (versions/<v>, current, bin/ launchers);
  2. Tools/release/system_requirements.py measures the installed binaries and checks docs/Release.md states them.
Inside - a private mount namespace (unshare) with an empty tmpfs mounted over the repository, a scrubbed environment
(env -i: a new HOME, PATH=/usr/bin:/bin, nothing from the build) and its own X server (xvfb-run):
  3. the repository is not reachable; ldd of every installed program and library resolves without "not found" and
     without a path into the repository; verify-installed;
  4. the editor's smoke test (ZAMIN_EDITOR_OPEN_ALL_PANELS) on a copy of the packaged Brookside2D sample;
  5. the editor exports Brookside2D (ZAMIN_EDITOR_EXPORT); the exported game answers --version and runs a benchmark,
     its files resolve with ldd;
  6. the exported game crashes on purpose (ZAMIN_PLAYER_CRASH_TEST): the report lands in ~/.local/share/zamin/crashes,
     `zamin-release crashes` lists it with the build ID of the libZamin.so that ran (readelf -n);
  7. crash upload is off by default (a submit does nothing); once allowed, the local test sink gets a scrubbed copy
     (no home folder, no user name) - nothing goes over the network;
  8. the editor with the Crash Reports window open lists that report; its picture is saved.

    Tests/release_install_test.py --build build [--shots DIR] [--keep]
"""
import argparse
import json
import os
import re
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


def build_id(path):
    _, out = run(["readelf", "-n", path])
    m = re.search(r"Build ID: ([0-9a-f]+)", out)
    return m.group(1) if m else ""


# ---------------------------------------------------------------------------------------------------------- inside
def inner(args):
    root, work, repo, shots = args.root, args.work, args.repo, args.shots
    env = dict(os.environ)
    home = env["HOME"]
    print(f"inside: HOME={home}, PATH={env.get('PATH')}, DISPLAY={env.get('DISPLAY')}", flush=True)
    current = os.path.join(root, "current")
    bin_ = os.path.join(root, "bin")
    tool = os.path.join(bin_, "zamin-release")

    # 3. nothing from the build
    hidden = not os.path.exists(os.path.join(repo, "build")) and not os.path.exists(os.path.join(repo, "CMakeLists.txt"))
    check(hidden or args.no_hide, f"the repository {repo} is still visible", f"the repository is not reachable ({repo} is empty)")
    leaked = sorted(k for k in env if k.startswith(("ZAMIN_", "LD_")))
    check(not leaked, f"environment variables leaked in: {leaked}", "a scrubbed environment (no ZAMIN_* / LD_* variables)")
    elf = [n for n in sorted(os.listdir(current)) if n in ("ZaminEditor", "ZaminPlayer", "zamin-release") or n.startswith("libZamin")]
    for name in elf:
        _, out = run(["ldd", os.path.join(current, name)])
        bad = [line.strip() for line in out.splitlines() if "not found" in line or repo in line]
        check(not bad, f"ldd {name}: {bad}", f"ldd {name}: {len(out.splitlines())} libraries, none from the repository")
    code, out = run([tool, "verify-installed", "--root", root])
    check(code == 0, f"verify-installed: {out}", "verify-installed: " + out.strip().splitlines()[0] if out.strip() else "")

    # 4. editor smoke on the packaged sample
    projects = os.path.join(work, "projects")
    project = os.path.join(projects, "Brookside2D")
    shutil.copytree(os.path.join(current, "Projects", "Brookside2D"), project)
    smoke_env = dict(env, ZAMIN_EDITOR_OPEN_ALL_PANELS="1", ZAMIN_GL_DEBUG="1", ZAMIN_MAX_FRAMES="20000")
    code, out = run(["timeout", "900", os.path.join(bin_, "zamin-editor"), project], env=smoke_env, timeout=960)
    with open(os.path.join(work, "editor-smoke.log"), "w") as f:
        f.write(out)
    result = re.findall(r"Editor smoke test (?:passed|failed): .*", re.sub(r"\x1b\[[0-9;]*m", "", out))
    check(code == 0 and result and "passed" in result[-1], f"editor smoke (exit {code}): {result[-1:] or out[-1500:]}",
          "editor smoke: " + (result[-1] if result else ""))

    # 5. export
    export = os.path.join(work, "export")
    code, out = run([os.path.join(bin_, "zamin-editor"), project], env=dict(env, ZAMIN_EDITOR_EXPORT=export, ZAMIN_MAX_FRAMES="8"), timeout=900)
    with open(os.path.join(work, "editor-export.log"), "w") as f:
        f.write(out)
    report = os.path.join(export, "export-report.json")
    succeeded = os.path.exists(report) and json.load(open(report)).get("Succeeded") is True
    check(code == 0 and succeeded, f"export (exit {code}): {out[-1500:]}", "the installed editor exported Brookside2D")
    launcher = os.path.join(export, "Brookside2D.sh")
    code, out = run([launcher, "--version"], env=env)
    check(code == 0 and "Zamin Engine" in out, f"exported --version: {out}", "exported --version: " + " ".join(out.split("\n")[:2]))
    bench = os.path.join(work, "benchmark.json")
    code, out = run([launcher, "--benchmark", "60", "--benchmark-warmup", "5", "--benchmark-out", bench, "--log-file",
                     os.path.join(work, "player.log"), "--windowed", "--resolution", "640x360"], env=env)
    check(code == 0 and os.path.exists(bench), f"exported benchmark (exit {code}): {out[-1500:]}", "the exported game ran 60 frames")
    for name in sorted(os.listdir(export)):
        path = os.path.join(export, name)
        if os.path.isfile(path) and open(path, "rb").read(4) == b"\x7fELF":
            _, out = run(["ldd", path])
            bad = [line.strip() for line in out.splitlines() if "not found" in line or repo in line or root in line]
            check(not bad, f"ldd export/{name}: {bad}", f"ldd export/{name}: self-contained")

    # 6. a crash of the exported game
    crash_dir = os.path.join(home, ".local", "share", "zamin", "crashes")
    code, out = run([launcher, "--no-splash", "--windowed", "--resolution", "480x270", "--no-crash-dialog", "--log-file",
                     os.path.join(work, "crash.log")], env=dict(env, ZAMIN_PLAYER_CRASH_TEST="20:segv", ZAMIN_MAX_FRAMES="400"), timeout=300)
    check(code != 0, "the crash test did not crash", f"the exported game crashed on purpose (exit {code})")
    code, out = run([tool, "crashes", "--json"], env=env)
    try:
        listed = json.loads(out[out.index("["):])
    except ValueError:
        listed = []
    expected = build_id(os.path.join(export, "libZamin.so"))
    check(len(listed) == 1 and os.path.dirname(listed[0]["File"]) == crash_dir, f"crashes --json: {out[-1500:]}",
          f"zamin-release crashes: 1 report in {crash_dir}")
    if listed:
        r = listed[0]
        check("SIGSEGV" in r["Reason"], f"reason {r['Reason']}", f"reason: {r['Reason']}; where: {r['Location']}")
        check(expected and r["BuildId"] == expected, f"build ID {r['BuildId']} != readelf {expected}", f"build ID {expected} (matches readelf -n)")
        text = open(r["File"]).read()
        for section in ("Report format: 2", "--- Registers", "--- Backtrace", "--- Last log lines", "ZAMIN_PLAYER_CRASH_TEST"):
            check(section in text, f"the report lacks '{section}'")

    # 7. upload: off by default, then the local sink only
    code, out = run([tool, "crashes", "upload-status"], env=env)
    check("off (the default)" in out, f"upload-status: {out}", "crash upload is off by default")
    sink = os.path.join(work, "sink")
    code, out = run([tool, "crashes", "submit", "--sink-dir", sink], env=env)
    written = os.listdir(sink) if os.path.isdir(sink) else []
    check(not written, f"a submit without consent wrote {written}",
          "without consent a submit sends nothing: " + out.strip())
    run([tool, "crashes", "enable-upload"], env=env)
    code, out = run([tool, "crashes", "submit", "--sink-dir", sink], env=env)
    sent = [f for f in os.listdir(sink)] if os.path.isdir(sink) else []
    check(len(sent) >= 1, f"the local sink got nothing: {out}", "after opting in the local test sink got " + out.strip())
    for name in sent:
        body = open(os.path.join(sink, name), errors="replace").read()
        check(home not in body, f"sink/{name} still has the home folder in it")
    run([tool, "crashes", "disable-upload"], env=env)

    # 8. the Crash Reports window
    shot = os.path.join(shots, "crash-reports-installed.png")
    layout = os.path.join(work, "layout.json")
    code, out = run([os.path.join(bin_, "zamin-editor"), project],
                    env=dict(env, ZAMIN_EDITOR_CRASH_REPORTS="1", ZAMIN_EDITOR_VISUAL_LAYOUT=layout, ZAMIN_MAX_FRAMES="90", ZAMIN_SCREENSHOT=shot),
                    timeout=600)
    values = {}
    try:
        values = json.load(open(layout)).get("Values", {})
    except (OSError, ValueError):
        pass
    check(code == 0 and os.path.exists(shot), f"the editor with the Crash Reports window (exit {code}): {out[-1500:]}",
          f"Crash Reports window: {shot}")
    check(values.get("crashreports/count") == 1 and values.get("crashreports/selected/build-id") == expected,
          f"the window's values: { {k: v for k, v in values.items() if k.startswith('crashreports')} }",
          f"the window lists the report (build ID {values.get('crashreports/selected/build-id', '')[:12]}...)")
    return 1 if problems else 0


# --------------------------------------------------------------------------------------------------------- outside
def outer(args):
    build = os.path.abspath(args.build)
    work = tempfile.mkdtemp(prefix="zamin-release-install-")
    if work.startswith(ROOT + os.sep):
        print("the temp folder is inside the repository (TMPDIR): it would be hidden", file=sys.stderr)
        return 2
    shots = os.path.abspath(args.shots) if args.shots else os.path.join(build, "ReleaseInstall")
    os.makedirs(shots, exist_ok=True)
    try:
        tool = os.path.join(build, "bin", "zamin-release")
        keys = os.path.join(work, "keys")
        os.makedirs(keys)
        run([tool, "keygen", os.path.join(keys, "release")])
        stage = os.path.join(work, "stage")
        code, out = run(["cmake", "--install", build, "--component", "Engine", "--prefix", stage, "--strip"])
        if not check(code == 0, f"cmake --install: {out[-2000:]}", "cmake --install --component Engine --strip"):
            return 1
        staged_tool = os.path.join(stage, "zamin-release")
        code, out = run([staged_tool, "sign", "--key", os.path.join(keys, "release.key"), stage])
        check(code == 0, f"sign: {out}", "signed the staged package")
        root = os.path.join(work, "root")
        code, out = run([staged_tool, "install", "--root", root, "--trust", os.path.join(keys, "release.pub"), stage])
        if not check(code == 0, f"install: {out}", "installed: " + out.strip().splitlines()[0]):
            return 1
        shutil.rmtree(stage)  # nothing of the stage is left to lean on

        code, out = run([sys.executable, os.path.join(ROOT, "Tools", "release", "system_requirements.py"), os.path.join(root, "current"),
                         "--json", os.path.join(work, "sysreq.json"), "--check", os.path.join(ROOT, "docs", "Release.md")])
        print("\n".join("    " + line for line in out.splitlines()[:9]))
        check(code == 0, f"system requirements: {out[-1500:]}", "docs/Release.md states the measured system requirements")
        shutil.copy(os.path.join(work, "sysreq.json"), os.path.join(shots, "system-requirements.json"))

        script = os.path.join(work, "inner.py")
        shutil.copy(os.path.abspath(__file__), script)
        inner_shots = os.path.join(work, "shots")
        os.makedirs(inner_shots)
        inside_home = os.path.join(work, "home")
        os.makedirs(inside_home)
        inside = ["env", "-i", "HOME=" + inside_home, "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "LIBGL_ALWAYS_SOFTWARE=1",
                  "GALLIUM_DRIVER=llvmpipe", "TMPDIR=" + os.path.join(work, "tmp"),
                  "xvfb-run", "-a", "-s", "-screen 0 1600x900x24 -nolisten tcp",
                  "/usr/bin/python3", "-I", script, "--inner", "--root", root, "--work", work, "--repo", ROOT, "--shots", inner_shots]
        os.makedirs(os.path.join(work, "tmp"))
        unshare = ["unshare", "-m"] if os.geteuid() == 0 else ["unshare", "-rm"]
        hide = unshare + ["sh", "-c", 'mount -t tmpfs -o size=1m zamin-hidden "$0" && exec "$@"', ROOT] + inside
        code, out = run(["unshare"] + unshare[1:] + ["true"])
        no_hide = code != 0
        if no_hide:
            print("  [SKIP] no mount namespace here (unshare failed): the repository stays visible; ldd and the environment are still checked")
            command = inside[:-1] + [inner_shots, "--no-hide"]
        else:
            command = hide
        p = subprocess.run(command, timeout=3000)
        check(p.returncode == 0, "the checks inside the clean environment failed (above)")
        for name in os.listdir(inner_shots):
            shutil.copy(os.path.join(inner_shots, name), os.path.join(shots, name))
        for name in ("editor-smoke.log", "editor-export.log", "player.log", "crash.log"):
            if os.path.exists(os.path.join(work, name)):
                shutil.copy(os.path.join(work, name), os.path.join(shots, name))
    finally:
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"release install: {len(problems)} problem(s)")
        return 1
    print(f"release install: the installed engine works on its own (pictures and logs: {shots})")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--shots")
    parser.add_argument("--keep", action="store_true")
    parser.add_argument("--inner", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--no-hide", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--root", help=argparse.SUPPRESS)
    parser.add_argument("--work", help=argparse.SUPPRESS)
    parser.add_argument("--repo", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.inner:
        code = inner(args)
        print("inside: " + ("all checks passed" if code == 0 else f"{len(problems)} problem(s)"), flush=True)
        return code
    return outer(args)


if __name__ == "__main__":
    sys.exit(main())
