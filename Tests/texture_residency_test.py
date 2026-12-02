#!/usr/bin/env python3
"""Texture residency on real Player runs (ctest TextureResidency, labels "gui;render"): the two samples whose textures
exceed their budget many times over (Projects/TextureResidency2D, Projects/TextureResidency3D) run in ZaminPlayer under
xvfb with background loading on and their residency statistics logged (ZAMIN_TEXTURE_STATS), and the 3D sample is
exported by the editor (its textures cooked to BC1 mip chains) and run from the export:

  - every logged frame: resident + transient bytes within the active quality level's budget, never a frame over it
    (`over`), the peak within it, no failed transition;
  - the textures whole exceed the budget (285 / 252 MB against 24 - 64 MiB), mips were streamed in and dropped, and no
    residency update stalled the main thread (100 ms, a Debug build on llvmpipe);
  - no hole: no draw of a texture still waiting for its first mips (`holes` 0), and the last frame shows a picture
    (Tests/png_check.py);
  - the same at the Low quality level (a smaller budget);
  - the export: cook-manifest.json lists every texture as a BC1 chain of 12 levels with its exact GPU bytes, the
    exported game stays within the Low level's budget.

    Tests/texture_residency_test.py [--build build] [--out DIR] [--frames 900] [--no-export]

Screenshots and logs go to <build>/TextureResidency (--out). Exit code 0 when every check passed, 1 otherwise, 2 when
the player / editor or xvfb-run are missing.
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
STATS = re.compile(r"Texture residency: (.*)")

failures = []


def check(ok, what, detail=""):
    print(("  [ OK ] " if ok else "  [FAIL] ") + what + (f" ({detail})" if detail else ""), flush=True)
    if not ok:
        failures.append(what)
    return ok


def parse(log):
    rows = []
    for line in open(log, encoding="utf-8", errors="replace"):
        m = STATS.search(line)
        if m:
            row = {}
            for item in m.group(1).replace("(final)", "").split():
                key, _, value = item.partition("=")
                row[key] = float(value) if "." in value else int(value)
            rows.append(row)
    return rows


def run(command, env, log, timeout=900):
    with open(log + ".stdout", "w") as out:
        return subprocess.run(command, env=env, stdout=out, stderr=subprocess.STDOUT, timeout=timeout).returncode


def judge(name, rows, shot, code, log, pressure=True):
    check(code == 0, f"{name}: exit code 0", str(code))
    if not check(len(rows) >= 3, f"{name}: residency statistics logged", f"{len(rows)} lines"):
        return
    budget = rows[-1]["budget"]
    worst = max(r["resident"] + r["transient"] for r in rows)
    check(budget > 0, f"{name}: a texture budget is set", f"{budget / 1048576:.0f} MiB")
    check(worst <= budget, f"{name}: resident + transient within the budget on every logged frame",
          f"worst {worst / 1048576:.1f} of {budget / 1048576:.1f} MiB")
    last = rows[-1]
    check(last["peak"] <= budget and last["over"] == 0, f"{name}: never over the budget", f"peak {last['peak'] / 1048576:.1f} MiB, {last['over']} frames over")
    whole = max(r["whole"] for r in rows)
    check(whole > budget, f"{name}: the textures whole exceed the budget", f"{whole / 1048576:.1f} MiB whole, wanted up to "
          f"{max(r['wanted'] for r in rows) / 1048576:.1f} MiB")
    check(last["in"] > 0, f"{name}: mips streamed in", f"{last['in']} in, {last['dropped']} dropped")
    if pressure:
        check(last["dropped"] > 0, f"{name}: mips dropped under the budget", f"{last['dropped']} dropped")
    check(last["max_update_ms"] < 100.0, f"{name}: no stall: the residency update never took 100 ms", f"max {last['max_update_ms']:.2f} ms")
    check(last["failed"] == 0, f"{name}: no failed transition")
    check(last["holes"] == 0, f"{name}: no hole (no draw waited for its first mips)", f"{last['holes']}")
    errors = [line for line in open(log, encoding="utf-8", errors="replace") if " ERROR " in line or " CRITICAL " in line]
    check(not errors, f"{name}: no errors in the log", errors[0].strip()[:120] if errors else "")
    picture = subprocess.run([sys.executable, os.path.join(ROOT, "Tests/png_check.py"), shot, "--size", "1280x720"], capture_output=True, text=True)
    check(picture.returncode == 0, f"{name}: the last frame shows a picture", picture.stdout.strip().splitlines()[-1] if picture.stdout.strip() else "")
    print(f"    {name}: {len(rows)} samples, budget {budget / 1048576:.0f} MiB, peak {last['peak'] / 1048576:.1f} MiB, "
          f"{last['in']} streamed in, {last['dropped']} dropped, update max {last['max_update_ms']:.2f} ms", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.environ.get("ZAMIN_BUILD_DIR", os.path.join(ROOT, "build")))
    ap.add_argument("--out", default=None)
    ap.add_argument("--frames", type=int, default=900)
    ap.add_argument("--no-export", action="store_true")
    args = ap.parse_args()
    build = os.path.abspath(args.build)
    out = os.path.abspath(args.out or os.path.join(build, "TextureResidency"))
    player, editor = os.path.join(build, "bin/ZaminPlayer"), os.path.join(build, "bin/ZaminEditor")
    xvfb = shutil.which("xvfb-run")
    if not os.path.exists(player) or not xvfb:
        print("ZaminPlayer or xvfb-run missing")
        return 2
    os.makedirs(out, exist_ok=True)
    runner = [xvfb, "-a", "-s", "-screen 0 1600x1000x24 -nolisten tcp"]
    work = tempfile.mkdtemp(prefix="zamin-texture-residency-")
    base = dict(os.environ, LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe", ZAMIN_ASYNC_LOAD="1", ZAMIN_TEXTURE_STATS="30",
                ZAMIN_CAPTURE_FPS="30", ZAMIN_MAX_FRAMES=str(args.frames))
    try:
        for sample in ("TextureResidency2D", "TextureResidency3D"):
            for quality in ("High", "Low"):
                name = f"{sample} ({quality})"
                print(f"== {name}", flush=True)
                tag = f"{sample}-{quality.lower()}"
                log, shot = os.path.join(out, tag + ".log"), os.path.join(out, tag + ".png")
                home = os.path.join(work, tag)
                os.makedirs(home, exist_ok=True)
                env = dict(base, HOME=home, ZAMIN_SCREENSHOT=shot)
                code = run(runner + [player, os.path.join(ROOT, "Projects", sample), "--windowed", "--resolution", "1280x720", "--no-splash",
                                     "--quality", quality, "--log-file", log], env, log)
                judge(name, parse(log) if os.path.exists(log) else [], shot, code, log)
        if not args.no_export and os.path.exists(editor):
            print("== TextureResidency3D exported (cooked to BC1 chains)", flush=True)
            project = os.path.join(work, "TextureResidency3D")
            shutil.copytree(os.path.join(ROOT, "Projects/TextureResidency3D"), project, ignore=shutil.ignore_patterns(".zamin", "Build"))
            export = os.path.join(work, "export")
            home = os.path.join(work, "export-home")
            os.makedirs(home, exist_ok=True)
            env = dict(os.environ, LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe", HOME=home, ZAMIN_EDITOR_EXPORT=export, ZAMIN_MAX_FRAMES="8")
            code = run(runner + [editor, project], env, os.path.join(out, "export-editor.log"), timeout=1200)
            check(code == 0, "export: the editor exported", str(code))
            manifest_path = os.path.join(export, "Game/cook-manifest.json")
            if check(os.path.exists(manifest_path), "export: cook-manifest.json written"):
                manifest = json.load(open(manifest_path))
                textures = [t for t in manifest["Textures"] if t["Path"].startswith("Textures/")]
                bc1 = [t for t in textures if t.get("Format") == "BC1" and t.get("Levels") == 12 and t.get("GPUBytes") == 2796216]
                check(len(textures) == 15 and len(bc1) == 15, "export: every texture cooked to a BC1 chain of 12 levels, 2796216 GPU bytes each",
                      f"{len(bc1)} of {len(textures)}")
                shutil.copy(manifest_path, os.path.join(out, "cook-manifest.json"))
            launcher = os.path.join(export, "TextureResidency3D.sh")
            if check(os.path.exists(launcher), "export: the launcher"):
                log, shot = os.path.join(out, "exported-low.log"), os.path.join(out, "exported-low.png")
                env = dict(base, HOME=home, ZAMIN_SCREENSHOT=shot)
                code = run(runner + [launcher, "--windowed", "--resolution", "1280x720", "--no-splash", "--quality", "Low", "--log-file", log], env, log)
                rows = parse(log) if os.path.exists(log) else []
                judge("exported (Low)", rows, shot, code, log, pressure=False)
                if rows:
                    check(all(r["resident"] <= 32 << 20 for r in rows), "export: BC1 keeps it within 32 MiB",
                          f"peak {rows[-1]['peak'] / 1048576:.1f} MiB")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"\n{'All checks passed' if not failures else str(len(failures)) + ' check(s) failed'} (logs and screenshots: {out})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
