#!/usr/bin/env python3
"""Full-content roundtrip of the authored samples (ctest ContentRoundtrip, labels "gui;render"): Projects/Brookside2D and
Projects/Brookside3D are copied, their atlas pages deleted, and the real editor (xvfb, llvmpipe) drives every step through
its content script (ZAMIN_EDITOR_SCRIPT, Editor/src/EditorContentScript.cpp):

  1. import (a first editor session): the editor rebuilds the atlas pages from their source sprites - byte for byte the
     committed pages - and every registered asset loads through its importer (counts per type against the files on
     disk, no failure); in the second session the 3D terrain's heightmap is imported again and reproduces the saved
     terrain exactly (no undo step);
  2. edit with undo / redo (the second session): texture import settings (max size, BC5 compression), a model's import scale, a sound's
     volume, a material's roughness / metallic (the asset inspector's Apply / Save) and an entity moved - one Undo step
     each; undoing them all gives the project's files byte for byte, redoing them all the edited files again;
  3. save: only the scene changes on disk; the .zmat / .zmeta files hold the edits;
  4. export / cook: three exports - the cook cache removed before the second - give identical Game/ folders (cooked
     ZTEX mip chains, atlas UV table, binary scene, asset registry), the second cooks everything again, the third takes
     everything from the cache; the cook manifest lists every texture with the edited formats and sizes;
  5. the exported game runs under xvfb (fixed 30 fps capture) and its frame matches Tests/Reference/ContentRoundtrip/
     <sample>.png within the render tests' thresholds (a channel differs by more than 8 in at most 0.5 % of pixels);
  6. undo after save: every step undone and the scene saved again - every file of the project is byte-identical to the
     committed sample (SHA-256).

    Tests/content_roundtrip_test.py [--build build] [--out DIR] [--sample Brookside2D] [--update]

--update rewrites the reference pictures. Logs, hashes, cook manifests, screenshots and difference pictures go to
<build>/ContentRoundtrip (--out). Exit code 0 when every check passed, 1 otherwise, 2 when the editor / player or
xvfb-run are missing.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "Tests"))
from png_check import read_png  # noqa: E402

THRESHOLD, MAX_PERCENT = 8, 0.5  # Tests/RenderTests.cpp defaults
SHOT_SIZE = (640, 360)
SHOT_FRAMES = 90
TYPES = {".png": "Texture", ".gltf": "Model", ".obj": "Model", ".zmat": "Material", ".wav": "Audio", ".zsanim": "SpriteAnimation",
         ".zgraph": "VisualGraph", ".zscene": "Scene"}

# What each sample's editor session edits: (asset, command, arguments, the file it writes).
EDITS = {
    "Brookside2D": {
        "steps": [
            ("Textures/Pond/water-normal.png", "import", "Compression=BC5", "Assets/Textures/Pond/water-normal.png.zmeta"),
            ("Textures/Plaza/flagstones-albedo.png", "import", "Compression=BC1", "Assets/Textures/Plaza/flagstones-albedo.png.zmeta"),
            ("Audio/brook.wav", "import", "Volume=0.6", "Assets/Audio/brook.wav.zmeta"),
            ("Materials/Plaza.zmat", "material", "Roughness=0.55,NormalStrength=1.6", "Assets/Materials/Plaza.zmat"),
        ],
        "move": ("Lantern 2", "0.5,0,0"),
        "heightmap": None,
        "cooked": {"Textures/Pond/water-normal.png": ("BC5", None), "Textures/Plaza/flagstones-albedo.png": ("BC1", [64, 64])},
        "atlases": {"Sprites/Tiles.zatlas": 18, "Sprites/Props.zatlas": 11},
    },
    "Brookside3D": {
        "steps": [
            ("Textures/Props/crate-albedo.png", "import", "MaxSize=64", "Assets/Textures/Props/crate-albedo.png.zmeta"),
            ("Textures/Terrain/grass-normal.png", "import", "Compression=BC5", "Assets/Textures/Terrain/grass-normal.png.zmeta"),
            ("Models/Rock.obj", "import", "Scale=1.25", "Assets/Models/Rock.obj.zmeta"),
            ("Audio/wind.wav", "import", "Volume=0.5", "Assets/Audio/wind.wav.zmeta"),
            ("Materials/Crate.zmat", "material", "Roughness=0.35,Metallic=0.2", "Assets/Materials/Crate.zmat"),
        ],
        "move": ("Crate 1", "0.6,0,0"),
        "heightmap": ("Terrain", "Terrain/clearing-height.png"),
        "cooked": {"Textures/Props/crate-albedo.png": (None, [64, 64]), "Textures/Terrain/grass-normal.png": ("BC5", None)},
        "atlases": {"Sprites/Flowers.zatlas": 4},
    },
}

failures = []


def check(ok, what, detail=""):
    print(("  [ OK ] " if ok else "  [FAIL] ") + what + (f" ({detail})" if detail else ""), flush=True)
    if not ok:
        failures.append(what)
    return ok


def sha_tree(root, skip_dirs=(".zamin", "Build")):
    """path -> SHA-256 of every file below root (the project's caches and the editor's hidden scene thumbnails left out)."""
    out = {}
    for base, dirs, files in os.walk(root):
        rel_base = os.path.relpath(base, root)
        dirs[:] = [d for d in dirs if not (rel_base == "." and d in skip_dirs) and d != ".zamin"]
        for f in files:
            if f.startswith(".") and f.endswith(".png"):
                continue
            path = os.path.join(base, f)
            out[os.path.relpath(path, root).replace(os.sep, "/")] = hashlib.sha256(open(path, "rb").read()).hexdigest()
    return out


def changed(a, b):
    return sorted(k for k in set(a) | set(b) if a.get(k) != b.get(k))


def compare_png(expected, actual, diff_path):
    """(differing pixels, total) like ZaminRenderTests: a pixel differs when a channel differs by more than THRESHOLD."""
    w1, h1, c1, rows1 = read_png(expected)
    w2, h2, c2, rows2 = read_png(actual)
    if (w1, h1) != (w2, h2):
        return None, w2 * h2
    bad = 0
    diff_rows = []
    for r1, r2 in zip(rows1, rows2):
        line = bytearray()
        for x in range(w1):
            p1, p2 = r1[x * c1:x * c1 + 3], r2[x * c2:x * c2 + 3]
            d = max(abs(p1[i] - p2[i]) for i in range(3))
            if d > THRESHOLD:
                bad += 1
                line += b"\xff\x30\x30"
            else:
                line += bytes((p2[0] // 4, p2[1] // 4, p2[2] // 4))
        diff_rows.append(bytes(line))
    if bad:
        write_png_rgb(diff_path, w1, h1, diff_rows)
    return bad, w1 * h1


def write_png_rgb(path, w, h, rows):
    import struct
    import zlib

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + r for r in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def run(command, env, log, timeout=1500):
    with open(log, "w") as out:
        try:
            return subprocess.run(command, env=env, stdout=out, stderr=subprocess.STDOUT, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            return -1


def content_lines(log):
    text = open(log, encoding="utf-8", errors="replace").read()
    return [re.sub(r"\x1b\[[0-9;]*m", "", line) for line in text.splitlines() if "CONTENT" in line]


def editor_session(editor, runner, env, project_file, script_lines, work, tag, out):
    script = os.path.join(work, tag + ".txt")
    with open(script, "w") as f:
        f.write("\n".join(script_lines) + "\n")
    log = os.path.join(out, tag + "-editor.log")
    code = run(runner + [editor, project_file], dict(env, ZAMIN_EDITOR_SCRIPT=script, ZAMIN_MAX_FRAMES="20000"), log)
    lines = content_lines(log)
    done = [line for line in lines if "CONTENT done" in line]
    failed = [line for line in lines if "FAILED" in line]
    check(code == 0 and done and not failed, f"{tag}: the editor ran every step of the script",
          (failed[0].split("APP: ")[-1][:160] if failed else done[0].split("APP: ")[-1] if done else f"exit {code}, no 'CONTENT done'"))
    return lines


def roundtrip(sample, args, editor, runner, base_env, out, work):
    print(f"== {sample}", flush=True)
    spec = EDITS[sample]
    source = os.path.join(ROOT, "Projects", sample)
    project = os.path.join(work, sample)
    shutil.copytree(source, project, ignore=shutil.ignore_patterns(".zamin", "Build"))
    original = sha_tree(project)
    # The atlas pages go: the editor has to make them again from the sources (its import path for atlases).
    pages = {}
    for atlas, sprites in spec["atlases"].items():
        definition = json.load(open(os.path.join(project, "Assets", atlas)))
        pages[definition["Output"]] = sprites
        os.remove(os.path.join(project, "Assets", definition["Output"]))
    project_file = os.path.join(project, sample + ".zproject")
    j = lambda name: os.path.join(work, f"{sample}-{name}.json")  # noqa: E731
    export = lambda n: os.path.join(work, f"{sample}-export{n}")  # noqa: E731

    # ---- session 1: the project opened without its atlas pages - they are built again - and every asset imported
    lines = editor_session(editor, runner, base_env, project_file, ["import-all", "quit"], work, sample + "-import", out)
    # ---- session 2: edit, undo / redo, save, three exports, undo everything, save again
    script = [f"hash {j('imported')}"]
    if spec["heightmap"]:
        script += [f"heightmap {spec['heightmap'][0]},{spec['heightmap'][1]}"]
    script += [f"history {j('history-imported')}"]
    for asset, command, arguments, _ in spec["steps"]:
        script += [f"asset {asset}", f"{command} {arguments}"]
    script += [f"move {spec['move'][0]},{spec['move'][1]}", f"hash {j('edited')}", f"history {j('history-edited')}"]
    steps = len(spec["steps"]) + 1
    script += [f"undo {steps}", f"hash {j('undone')}", f"redo {steps}", f"hash {j('redone')}", "save", f"hash {j('saved')}",
               f"export {export(1)}", "remove Build/CookCache", f"export {export(2)}", f"export {export(3)}",
               f"undo {steps}", "save", f"hash {j('restored')}", f"history {j('history-restored')}", "quit"]
    editor_session(editor, runner, base_env, project_file, script, work, sample + "-edit", out)

    # 1. import
    for page, sprites in pages.items():
        path = os.path.join(project, "Assets", page)
        same = os.path.exists(path) and hashlib.sha256(open(path, "rb").read()).hexdigest() == original.get("Assets/" + page)
        check(same, f"import: {page} rebuilt from its {sprites} sources, byte-identical to the committed page")
    imported = [line for line in lines if "CONTENT imported:" in line]
    if check(bool(imported), "import: every asset imported"):
        counts = dict(re.findall(r"(\w+)=(\d+)", imported[0].split("CONTENT imported:")[1]))
        expected = {}
        for rel in original:
            if rel.startswith("Assets/") and not rel.endswith(".zmeta"):
                kind = TYPES.get(os.path.splitext(rel)[1])
                if kind and os.path.exists(os.path.join(project, rel + ".zmeta")):
                    expected[kind] = expected.get(kind, 0) + 1
        got = {k: int(v) for k, v in counts.items() if k in expected}
        check(got == expected and counts.get("failed") == "0" and int(counts.get("Atlas", 0)) == len(spec["atlases"]),
              "import: assets per type match the files on disk, none failed, no stale atlas",
              ", ".join(f"{k} {v}" for k, v in sorted(got.items())) + f", {counts.get('Atlas')} atlases, total {counts.get('total')}")
    hist = json.load(open(j("history-imported"))) if os.path.exists(j("history-imported")) else {"Steps": [{}, {}]}
    if spec["heightmap"]:
        check(len(hist["Steps"]) == 1, "import: the heightmap import reproduces the saved terrain exactly (no undo step)",
              f"{len(hist['Steps']) - 1} steps")

    # 2. edits, undo / redo
    hashes = {name: json.load(open(j(name))) for name in ("imported", "edited", "undone", "redone", "saved", "restored") if os.path.exists(j(name))}
    if not check(len(hashes) == 6, "edit: every hash snapshot written"):
        return
    edited_files = sorted(step[3] for step in spec["steps"])
    check(changed(hashes["imported"], hashes["edited"]) == edited_files, "edit: the import settings / material edits wrote exactly their files",
          ", ".join(os.path.basename(f) for f in edited_files))
    history = json.load(open(j("history-edited")))
    names = [s["Name"] for s in history["Steps"][1:]]
    check(len(names) == steps and all(s["Files"] == 1 for s in history["Steps"][1:steps]) and history["Steps"][-1]["Files"] == 0,
          f"edit: {steps} Undo steps (asset edits with their file, the move)", "; ".join(names))
    check(changed(hashes["imported"], hashes["undone"]) == [], f"undo: {steps} steps undone - every file byte-identical to the imported project")
    check(changed(hashes["edited"], hashes["redone"]) == [], f"redo: {steps} steps redone - every file as edited")
    scene = [k for k in hashes["saved"] if k.endswith(".zscene")]
    check(changed(hashes["redone"], hashes["saved"]) == scene, "save: only the scene file changed", scene[0] if scene else "")

    # 4. exports / cook determinism
    trees = []
    for n in (1, 2, 3):
        game = os.path.join(export(n), "Game")
        trees.append(sha_tree(game, skip_dirs=()) if os.path.isdir(game) else {})
    reports = [json.load(open(os.path.join(export(n), "export-report.json"))) if os.path.exists(os.path.join(export(n), "export-report.json")) else {}
               for n in (1, 2, 3)]
    if check(all(trees) and all(r.get("Succeeded") for r in reports), "export: three exports succeeded"):
        diff12, diff13 = changed(trees[0], trees[1]), changed(trees[0], trees[2])
        cook = [r["Cook"] for r in reports]
        check(not diff12, "cook: two cooks from scratch give identical Game/ folders (cooked textures, atlas table, scene cache, registry)",
              f"{len(trees[0])} files" + (f"; differ: {diff12[:4]}" if diff12 else ""))
        check(cook[1]["CacheHits"] == 0 and cook[2]["CacheHits"] == len(cook[2]["Textures"]),
              "cook: the second export cooked everything again, the third took everything from the cache",
              f"{len(cook[1]['Textures'])} textures, cache hits {cook[1]['CacheHits']} / {cook[2]['CacheHits']}")
        # (the cook manifest says which textures came from the cache: its CacheHit fields are the one expected difference)
        diff13 = [d for d in diff13 if d != "cook-manifest.json"]
        strip = lambda m: [{k: v for k, v in t.items() if k != "CacheHit"} for t in m["Textures"]]  # noqa: E731
        manifests = [json.load(open(os.path.join(export(n), "Game/cook-manifest.json"))) for n in (1, 3)]
        check(not diff13 and strip(manifests[0]) == strip(manifests[1]), "cook: the cached export is identical too (but the manifest's CacheHit flags)",
              f"differ: {diff13[:4]}" if diff13 else "")
        manifest = json.load(open(os.path.join(export(1), "Game/cook-manifest.json")))
        textures = {t["Path"]: t for t in manifest["Textures"]}
        expected_textures = sorted(k[len("Assets/"):] for k in original if k.startswith("Assets/") and k.endswith(".png") and "/." not in k)
        reachable = [p for p in expected_textures if p in textures]
        excluded = open(os.path.join(export(1), "excluded-assets.txt")).read()
        left_out = [p for p in expected_textures if p not in textures]
        cooked = [t for t in textures.values() if t["Action"] == "cooked"]
        kept = [t for t in textures.values() if t["Action"] == "kept"]  # (a pixel-art source smaller than any cooked form)
        check(all(p in excluded for p in left_out) and len(cooked) + len(kept) == len(textures),
              "cook: every used texture cooked (or its smaller source kept), every unused one listed as left out",
              f"{len(cooked)} cooked ({', '.join(sorted(set(t.get('Format', '') for t in cooked)))}), {len(kept)} kept, "
              f"{len(left_out)} left out (atlas sources / heightmap)")
        for path, (fmt, size) in spec["cooked"].items():
            t = textures.get(path, {})
            ok = (fmt is None or t.get("Format") == fmt) and (size is None or t.get("Size") == size)
            check(ok, f"cook: the edited import settings reached the cook: {path}", f"{t.get('Format')} {t.get('Size')} ({t.get('Levels')} levels)")
        atlases = {a["Atlas"]: len(a["Sprites"]) for a in manifest.get("Atlases", [])}
        check(atlases == spec["atlases"], "cook: the atlas UV table lists every atlas with its sprites", str(atlases))
        shutil.copy(os.path.join(export(1), "Game/cook-manifest.json"), os.path.join(out, sample + "-cook-manifest.json"))

    # 5. the exported game, its frame against the reference
    launcher = os.path.join(export(1), sample + ".sh")
    shot = os.path.join(out, sample + "-exported.png")
    reference = os.path.join(ROOT, "Tests/Reference/ContentRoundtrip", sample + ".png")
    if check(os.path.exists(launcher), "player: the exported launcher"):
        env = dict(base_env, ZAMIN_SCREENSHOT=shot, ZAMIN_MAX_FRAMES=str(SHOT_FRAMES), ZAMIN_CAPTURE_FPS="30")
        if os.path.exists(shot):
            os.remove(shot)
        code = run(runner + [launcher, "--windowed", "--resolution", f"{SHOT_SIZE[0]}x{SHOT_SIZE[1]}", "--no-splash", "--log-file",
                             os.path.join(out, sample + "-player.log")], env, os.path.join(out, sample + "-player.stdout"))
        log = open(os.path.join(out, sample + "-player.log"), errors="replace").read() if os.path.exists(os.path.join(out, sample + "-player.log")) else ""
        errors = [line for line in log.splitlines() if " ERROR " in line or "failed to load" in line or "not found" in line]
        check(code == 0 and os.path.exists(shot) and not errors, "player: the exported game ran headless (xvfb) without errors",
              errors[0][:140] if errors else f"exit {code}")
        if os.path.exists(shot):
            if args.update:
                os.makedirs(os.path.dirname(reference), exist_ok=True)
                shutil.copy(shot, reference)
                print(f"  [ .. ] reference updated: {reference}")
            elif check(os.path.exists(reference), "render: a reference picture exists", reference):
                bad, total = compare_png(reference, shot, os.path.join(out, sample + "-diff.png"))
                percent = 100.0 * bad / total if bad is not None else 100.0
                check(bad is not None and percent <= MAX_PERCENT, f"render: the exported frame matches the reference (channel > {THRESHOLD} in at most {MAX_PERCENT} %)",
                      f"{percent:.3f} % of {total} pixels differ")

    # 6. undo after save
    check(changed(hashes["imported"], hashes["restored"]) == [], f"undo after save: {steps} steps undone and saved - the editor sees the imported project")
    final = sha_tree(project)
    diff = changed(original, final)
    check(not diff, "undo after save: every file of the project byte-identical to the committed sample (SHA-256)",
          f"{len(final)} files" + (f"; differ: {diff[:4]}" if diff else ""))
    for name in ("history-edited", "edited", "restored"):
        if os.path.exists(j(name)):
            shutil.copy(j(name), os.path.join(out, f"{sample}-{name}.json"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.environ.get("ZAMIN_BUILD_DIR", os.path.join(ROOT, "build")))
    ap.add_argument("--out", default=None)
    ap.add_argument("--sample", action="append", choices=sorted(EDITS))
    ap.add_argument("--update", action="store_true", help="rewrite Tests/Reference/ContentRoundtrip/*.png")
    args = ap.parse_args()
    build = os.path.abspath(args.build)
    out = os.path.abspath(args.out or os.path.join(build, "ContentRoundtrip"))
    editor, player = os.path.join(build, "bin/ZaminEditor"), os.path.join(build, "bin/ZaminPlayer")
    xvfb = shutil.which("xvfb-run")
    if not os.path.exists(editor) or not os.path.exists(player) or not xvfb:
        print("ZaminEditor / ZaminPlayer or xvfb-run missing")
        return 2
    os.makedirs(out, exist_ok=True)
    runner = [xvfb, "-a", "-s", "-screen 0 1600x1000x24 -nolisten tcp"]
    work = tempfile.mkdtemp(prefix="zamin-content-roundtrip-")
    home = os.path.join(work, "home")
    os.makedirs(home, exist_ok=True)
    env = dict(os.environ, HOME=home, LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe")
    try:
        for sample in args.sample or sorted(EDITS):
            roundtrip(sample, args, editor, runner, env, out, work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"\n{'All checks passed' if not failures else str(len(failures)) + ' check(s) failed'} (logs, hashes and pictures: {out})")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
