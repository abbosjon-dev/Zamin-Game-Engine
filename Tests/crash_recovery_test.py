#!/usr/bin/env python3
"""Crash and recovery: fault injection against the real editor and player (ctest: CrashRecovery; docs/Quality.md#fault-injection).

Every case runs in a private copy of a project with its own HOME, under a private X server (Xvfb) when there is no
display. A file system fault is made with an LD_PRELOAD library (Tests/fault/enospc_preload.c, compiled here): writes
to the chosen paths fail with ENOSPC ("No space left on device") - a full disk in the middle of a save - or go slowly,
64 KiB at a time, so a kill lands while a save is half written. With --tmpfs (root only: mount) the full-disk case also
runs on a real 1 MiB tmpfs.

  kill-mid-save        the editor saves a large scene again and again (ZAMIN_EDITOR_SOAK_STEPS=edit,save); it is
                       killed with SIGKILL while the temporary file of a save is half written: the scene file is the old
                       one or the new one - valid JSON with all its entities -, never a torn one; the next start deletes
                       the temporary file the kill left behind
  kill-autosave        an unsaved edit and its autosave copy, then SIGKILL: the scene file is untouched; the next start
                       says the last session did not close, offers the copy (screenshot: the recovery prompt) and
                       restores it; saved, the file has the edit
  game-crash-segv      the game's C++ module (Tests/Fixtures/CrashProbe, built by the editor) writes to an invalid
                       address during Play, after an unsaved edit: the editor dies with SIGSEGV, a crash report is written
                       (reason, context "Play mode ...", the probe's frame in the backtrace, the log's last lines), the
                       scene file is untouched; the next start offers the copy written before Play; restored and saved:
                       the edit is there and the game's movement is not (play state discarded)
  game-crash-throw     the module throws a C++ exception out of OnUpdate: the editor survives - Play stops, an error
                       says why, the editor goes on and closes normally, no crash report, the scene file is untouched
  game-crash-abort     the module calls abort(): a crash report with SIGABRT
  player-crash-report  ZaminPlayer's crash handler (ZAMIN_PLAYER_CRASH_TEST segv / exception / assert): every report
                       section is there, the reason names what happened; the crash window rendered (screenshot)
  disk-full-save       the scene's folder is full: Ctrl+S fails with a clear error (log and the viewport message), the
                       scene file and the autosave copy stay whole, the editor goes on
  disk-full-export     the export's folder fills up after 64 KiB: the export fails with a clear error and the project's
                       files are untouched
  corrupt-files        a corrupt project file (the player and the editor: a clear error, no crash), a cut scene file
                       (the editor's partial recovery salvages the entities that parse, the broken file copied aside), a
                       corrupt visual graph (a clear error when opened, the editor goes on), a corrupt world file (the
                       World panel and the player: a clear error, no crash)
  kill-import          the editor is killed while it imports a project without .zmeta files: every .zmeta written is
                       whole JSON, the next start completes the import and keeps the UUIDs of the files written before
  kill-cell-save       WorldWorkshop3D's cells are saved slowly and the editor is killed mid-write: every cell file is
                       valid; the next start loads the world
  kill-cook            an export with graph cooking is killed while it writes the cook cache: the next export succeeds

    python3 Tests/crash_recovery_test.py [--build build] [--out DIR] [--only kill-mid-save,...] [--tmpfs] [--shots DIR]
Exit code: 0 every case passed, 1 a case failed, 2 the editor / player / a compiler is missing.
"""
import argparse
import hashlib
import json
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from soak import Display  # noqa: E402  (the private X server)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest() if Path(path).exists() else None


def strip(text):
    return re.sub(r"\x1b\[[0-9;]*m", "", text)


class Context:
    def __init__(self, args, display):
        self.args = args
        self.display = display
        self.editor = args.build / "bin" / "ZaminEditor"
        self.player = args.build / "bin" / "ZaminPlayer"
        self.out = args.out
        self.shots = args.shots
        self.shim = None
        self.work = Path(tempfile.mkdtemp(prefix="zamin-crash-recovery-"))

    def env(self, home, extra=None, fault=None):
        env = {k: v for k, v in os.environ.items() if not k.startswith(("ZAMIN_", "CRASH_PROBE"))}
        env.update(HOME=str(home), DISPLAY=self.display, LIBGL_ALWAYS_SOFTWARE="1", GALLIUM_DRIVER="llvmpipe")
        if fault:
            env["LD_PRELOAD"] = str(self.shim)
            env.update(fault)
        env.update(extra or {})
        return env

    def start_editor(self, project, home, log, extra=None, fault=None):
        logf = open(log, "w")
        proc = subprocess.Popen([str(self.editor), str(project)], env=self.env(home, extra, fault), stdout=logf, stderr=subprocess.STDOUT)
        proc.logf = logf
        proc.logpath = log
        return proc

    def run_editor(self, project, home, log, extra=None, fault=None, timeout=300):
        proc = self.start_editor(project, home, log, extra, fault)
        try:
            code = proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            proc.kill()
            code = "timeout"
        proc.logf.close()
        return code, strip(Path(log).read_text(errors="replace"))

    def screenshot(self, name):
        if not self.shots:
            return None
        self.shots.mkdir(parents=True, exist_ok=True)
        target = self.shots / name
        subprocess.run(["import", "-window", "root", str(target)], env=dict(os.environ, DISPLAY=self.display), check=False,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return str(target) if target.exists() else None


def wait_for(proc, pattern, seconds):
    until = time.time() + seconds
    while time.time() < until:
        text = strip(Path(proc.logpath).read_text(errors="replace"))
        if re.search(pattern, text):
            return text
        if proc.poll() is not None:
            return None
        time.sleep(0.2)
    return None


def kill9(proc):
    if proc.poll() is None:
        proc.send_signal(signal.SIGKILL)
    proc.wait()
    proc.logf.close()


def make_project(folder, name, entities, extra_files=None):
    """A project without C++ code: a camera and `entities` sprites in Scenes/Main.zscene."""
    (folder / "Assets/Scenes").mkdir(parents=True)
    (folder / f"{name}.zproject").write_text(json.dumps({"Version": 2, "Project": {"Name": name, "StartScene": "Scenes/Main.zscene",
                                                                                   "AssetDirectory": "Assets"}}, indent=1))
    ents = [{"Entity": 1, "Tag": "Camera", "Transform": {"Translation": [0, 0, 10], "Rotation": [0, 0, 0], "Scale": [1, 1, 1]},
             "Camera": {"ProjectionType": 1, "OrthographicSize": 30, "OrthographicNear": -100, "OrthographicFar": 100, "Primary": True}}]
    for i in range(entities):
        ents.append({"Entity": 1000 + i, "Tag": f"Prop {i}", "Transform": {"Translation": [(i % 50) * 1.2 - 30, (i // 50) * 1.2 - 20, 0],
                                                                         "Rotation": [0, 0, 0], "Scale": [1, 1, 1]},
                     "SpriteRenderer": {"Color": [0.2 + (i % 7) * 0.1, 0.5, 0.8, 1]}})
    scene = folder / "Assets/Scenes/Main.zscene"
    scene.write_text(json.dumps({"Scene": "Main", "Version": 5, "Entities": ents}, indent=1))
    for rel, text in (extra_files or {}).items():
        (folder / rel).parent.mkdir(parents=True, exist_ok=True)
        (folder / rel).write_text(text)
    return folder / f"{name}.zproject", scene


def scene_entities(path):
    try:
        data = json.loads(Path(path).read_text())
        return len(data["Entities"])
    except (OSError, ValueError, KeyError, TypeError):
        return None


def crash_reports(home):
    return sorted(Path(home).rglob("crash-*.txt"))


# ------------------------------------------------------------------------------------------------ cases
def case_kill_mid_save(ctx, check):
    project, scene = make_project(ctx.work / "MidSave", "MidSave", 2500)
    home = ctx.work / "MidSave-home"
    home.mkdir()
    rounds, torn, cleaned, valid = 6, 0, 0, 0
    counts = set()
    original = scene_entities(scene)
    for i in range(rounds):
        log = ctx.out / f"kill-mid-save-{i + 1}.log"
        proc = ctx.start_editor(project, home, log, {"ZAMIN_MAX_FRAMES": "100000000", "ZAMIN_EDITOR_SOAK": "600", "ZAMIN_EDITOR_SOAK_STEPS": "edit,save"},
                                fault={"ZAMIN_FAULT_SLOW": "/Assets/Scenes/Main.zscene.tmp", "ZAMIN_FAULT_SLOW_US": "60000"})
        text = wait_for(proc, r"Editor soak:", 240)
        if i > 0 and text and "Temporary files of interrupted saves deleted" in text:
            cleaned += 1
        # The kill lands while a save's temporary file is being written (it grows 64 KiB at a time).
        temp = None
        until = time.time() + 120
        skip = random.Random(i).randint(0, 2)  # (not always the first save)
        seen = set()
        while time.time() < until and proc.poll() is None:
            temps = [p for p in scene.parent.glob("Main.zscene.tmp-*")]
            fresh = [p for p in temps if p.name not in seen]
            if fresh and fresh[0].stat().st_size > 0:
                if skip <= 0:
                    temp = fresh[0]
                    time.sleep(random.Random(100 + i).uniform(0.05, 0.4))
                    break
                seen.add(fresh[0].name)
                skip -= 1
            time.sleep(0.02)
        kill9(proc)
        n = scene_entities(scene)
        counts.add(n)
        if n is not None and n >= original:
            valid += 1
        leftovers = list(scene.parent.glob("Main.zscene.tmp-*"))
        torn += 1 if temp is not None and leftovers else 0
    # One more start: the leftover of the last kill is deleted.
    code, text = ctx.run_editor(project, home, ctx.out / "kill-mid-save-final.log", {"ZAMIN_MAX_FRAMES": "60"})
    if "Temporary files of interrupted saves deleted" in text:
        cleaned += 1
    check("kill-mid-save", "the scene file is whole after every SIGKILL in the middle of a save", valid == rounds,
          f"{valid} of {rounds} kills left valid JSON with all entities (counts {sorted(c for c in counts if c is not None)}), "
          f"{torn} kills landed while a temporary file was half written")
    check("kill-mid-save", "the kills really interrupted writes", torn >= rounds - 1, f"{torn} of {rounds}")
    check("kill-mid-save", "the next start deletes the temporary files the kills left", cleaned >= 1 and not list(scene.parent.glob("Main.zscene.tmp-*")),
          f"cleaned on {cleaned} starts, left now: {len(list(scene.parent.glob('Main.zscene.tmp-*')))}")
    check("kill-mid-save", "the editor started normally after the kills", code == 0, f"exit {code}")


def case_kill_autosave(ctx, check):
    project, scene = make_project(ctx.work / "Autosave", "Autosave", 40)
    home = ctx.work / "Autosave-home"
    home.mkdir()
    before = sha(scene)
    proc = ctx.start_editor(project, home, ctx.out / "kill-autosave-1.log",
                            {"ZAMIN_MAX_FRAMES": "100000", "ZAMIN_EDITOR_UNDO": "move=Prop 3,7,0,0", "ZAMIN_EDITOR_AUTOSAVE": "now"})
    ok = wait_for(proc, r"A copy of the scene was saved", 120) is not None
    time.sleep(1.0)
    kill9(proc)
    check("kill-autosave", "the edit's autosave copy was written before the kill", ok)
    check("kill-autosave", "SIGKILL left the scene file untouched", sha(scene) == before)
    # The next start: the crashed session is noticed and the copy offered (a screenshot of the prompt).
    proc = ctx.start_editor(project, home, ctx.out / "kill-autosave-2.log", {"ZAMIN_MAX_FRAMES": "100000"})
    text = wait_for(proc, r"An autosaved copy of the scene 'Main' was found", 120)
    time.sleep(4.0)
    shot = ctx.screenshot("recovery-prompt-after-kill9.png")
    kill9(proc)
    check("kill-autosave", "the next start says the editor did not close and offers the copy",
          text is not None and "stopped last time without closing" in text, shot or "")
    code, text = ctx.run_editor(project, home, ctx.out / "kill-autosave-3.log", {"ZAMIN_MAX_FRAMES": "90", "ZAMIN_EDITOR_RECOVER": "1",
                                                                                  "ZAMIN_EDITOR_SAVE": "40"})
    data = json.loads(scene.read_text())
    prop = [e for e in data["Entities"] if e["Tag"] == "Prop 3"]
    moved = prop and abs(prop[0]["Transform"]["Translation"][0] - (3 * 1.2 - 30 + 7)) < 1e-3
    check("kill-autosave", "restored and saved: the scene file has the edit made before the kill",
          code == 0 and "was restored" in text and moved, f"exit {code}, Prop 3 x = {prop[0]['Transform']['Translation'][0] if prop else '?'}")


def crash_probe_project(ctx):
    """Tests/Fixtures/CrashProbe copied once; the editor builds its module on the first start."""
    folder = ctx.work / "CrashProbe"
    if not folder.exists():
        shutil.copytree(ROOT / "Tests/Fixtures/CrashProbe", folder)
    return folder, folder / "Assets/Scenes/Main.zscene"


def probe_position(scene):
    data = json.loads(Path(scene).read_text())
    return [e for e in data["Entities"] if e["Tag"] == "Probe"][0]["Transform"]["Translation"]


def case_game_crash_segv(ctx, check):
    project, scene = crash_probe_project(ctx)
    home = ctx.work / "CrashProbe-home"
    home.mkdir(exist_ok=True)
    before = sha(scene)
    # The editor builds the module, plays the scene after it loaded (ZAMIN_EDITOR_HOT_RELOAD_TEST plays after every load);
    # the unsaved edit (Probe up by 4) came first; the probe crashes 30 frames into Play.
    code, text = ctx.run_editor(project, home, ctx.out / "game-crash-segv.log",
                                {"ZAMIN_MAX_FRAMES": "100000", "ZAMIN_EDITOR_HOT_RELOAD_TEST": "100000", "ZAMIN_EDITOR_UNDO": "move=Probe,0,4,0",
                                 "CRASH_PROBE": "segv", "CRASH_PROBE_FRAME": "30"}, timeout=900)
    reports = crash_reports(home)
    report = reports[-1].read_text(errors="replace") if reports else ""
    check("game-crash-segv", "the module was built and Play reached the probe", "CrashProbe: failing now (segv)" in text, f"exit {code}")
    check("game-crash-segv", "the editor ended with SIGSEGV", code in (-signal.SIGSEGV, 128 + signal.SIGSEGV), f"exit {code}")
    check("game-crash-segv", "a crash report: SIGSEGV, the Play-mode context, the probe in the backtrace, the last log lines",
          bool(reports) and "Reason: SIGSEGV" in report and "Context: Play mode" in report and "CrashProbe" in report.split("--- Last log")[0]
          and "CrashProbe: failing now" in report and "=== End of report ===" in report, str(reports[-1]) if reports else "no report")
    if reports and ctx.out:
        shutil.copyfile(reports[-1], ctx.out / "editor-crash-report.txt")
    check("game-crash-segv", "the safety copy was written before Play", "Scene autosaved" in text)
    check("game-crash-segv", "the scene file is untouched", sha(scene) == before)
    # The crash window the report gets (the player's --crash-dialog), rendered for the record.
    if reports and ctx.shots:
        shot = ctx.shots / "editor-crash-dialog.png"
        subprocess.run([str(ctx.player), "--crash-dialog", str(reports[-1])], env=ctx.env(home, {"ZAMIN_MAX_FRAMES": "40", "ZAMIN_SCREENSHOT": str(shot)}),
                       stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, timeout=120)
    # The next start offers the copy; restored and saved, the edit is there and the game's movement (x) is not.
    proc = ctx.start_editor(project, home, ctx.out / "game-crash-segv-recovery-prompt.log", {"ZAMIN_MAX_FRAMES": "100000"})
    prompt = wait_for(proc, r"An autosaved copy of the scene 'Main' was found", 180)
    time.sleep(4.0)
    ctx.screenshot("recovery-prompt-after-game-crash.png")
    kill9(proc)
    code, text = ctx.run_editor(project, home, ctx.out / "game-crash-segv-recover.log", {"ZAMIN_MAX_FRAMES": "90", "ZAMIN_EDITOR_RECOVER": "1",
                                                                                         "ZAMIN_EDITOR_SAVE": "40"})
    position = probe_position(scene)
    check("game-crash-segv", "the next start offers the copy written before Play", prompt is not None and "stopped last time without closing" in prompt)
    check("game-crash-segv", "restored: the edit is back (y = 4) and the play state is not (x = 0)",
          code == 0 and "was restored" in text and abs(position[1] - 4) < 1e-4 and abs(position[0]) < 1e-4, f"exit {code}, position {position}")


def case_game_crash_throw(ctx, check):
    project, scene = crash_probe_project(ctx)
    home = ctx.work / "CrashProbe-home"
    home.mkdir(exist_ok=True)
    for r in crash_reports(home):
        r.unlink()
    before = sha(scene)
    code, text = ctx.run_editor(project, home, ctx.out / "game-crash-throw.log",
                                {"ZAMIN_MAX_FRAMES": "100000", "ZAMIN_EDITOR_HOT_RELOAD_TEST": "100000", "ZAMIN_EDITOR_PLAY": "1",
                                 "CRASH_PROBE": "throw", "CRASH_PROBE_FRAME": "20", "ZAMIN_MAX_SECONDS": "60"}, timeout=900)
    check("game-crash-throw", "the exception stopped Play with a clear error",
          "The game's code threw an exception during Play (update): CrashProbe: the game's code threw on purpose" in text)
    after = text.split("The game's code threw an exception", 1)[-1]
    check("game-crash-throw", "the editor survived: it went on and closed normally (exit 0, no crash report)",
          code == 0 and not crash_reports(home) and "ZAMIN_MAX_SECONDS" in after, f"exit {code}")
    check("game-crash-throw", "the scene file is untouched", sha(scene) == before)


def case_game_crash_abort(ctx, check):
    project, scene = crash_probe_project(ctx)
    home = ctx.work / "CrashProbe-home"
    home.mkdir(exist_ok=True)
    for r in crash_reports(home):
        r.unlink()
    code, text = ctx.run_editor(project, home, ctx.out / "game-crash-abort.log",
                                {"ZAMIN_MAX_FRAMES": "100000", "ZAMIN_EDITOR_HOT_RELOAD_TEST": "100000", "ZAMIN_EDITOR_PLAY": "1", "CRASH_PROBE": "abort",
                                 "CRASH_PROBE_FRAME": "20", "ZAMIN_MAX_SECONDS": "240"}, timeout=900)
    reports = crash_reports(home)
    report = reports[-1].read_text(errors="replace") if reports else ""
    check("game-crash-abort", "abort() in the module: SIGABRT and a crash report in Play mode",
          code in (-signal.SIGABRT, 128 + signal.SIGABRT) and "Reason: SIGABRT" in report and "Context: Play mode" in report, f"exit {code}")


def case_player_crash_report(ctx, check):
    home = ctx.work / "PlayerCrash-home"
    home.mkdir()
    for kind, reason in (("segv", "Reason: SIGSEGV"), ("exception", "Reason: unhandled C++ exception"), ("assert", "Reason: assert failed")):
        logdir = ctx.work / f"player-{kind}"
        logdir.mkdir()
        log = logdir / "player.log"
        proc = subprocess.run([str(ctx.player), str(ROOT / "Projects/Platformer2D"), "--no-splash", "--windowed", "--resolution", "480x270",
                               "--no-crash-dialog", "--log-file", str(log)],
                              env=ctx.env(home, {"ZAMIN_PLAYER_CRASH_TEST": f"20:{kind}", "ZAMIN_MAX_FRAMES": "400"}), stdout=subprocess.DEVNULL,
                              stderr=subprocess.STDOUT, timeout=300)
        reports = sorted(logdir.glob("crash-*.txt"))
        report = reports[-1].read_text(errors="replace") if reports else ""
        sections = ["=== Zamin crash report ===", "Program: Zamin Player", "Game: ", "Engine: ", "Time: ", reason, "Signal: ", "PID: ",
                    "--- Backtrace", "--- Last log lines ---", "ZAMIN_PLAYER_CRASH_TEST: deliberate crash", "--- Loaded modules", "=== End of report ==="]
        missing = [s for s in sections if s not in report]
        check("player-crash-report", f"{kind}: a crash report with every section ({reason})", proc.returncode != 0 and reports and not missing,
              f"exit {proc.returncode}, missing {missing}")
        if kind == "segv" and reports:
            if ctx.out:
                shutil.copyfile(reports[-1], ctx.out / "player-crash-report.txt")
            if ctx.shots:
                shot = ctx.shots / "player-crash-dialog.png"
                subprocess.run([str(ctx.player), "--crash-dialog", str(reports[-1])], env=ctx.env(home, {"ZAMIN_MAX_FRAMES": "40", "ZAMIN_SCREENSHOT": str(shot)}),
                               stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, timeout=120)


def case_disk_full_save(ctx, check):
    project, scene = make_project(ctx.work / "DiskFull", "DiskFull", 200)
    home = ctx.work / "DiskFull-home"
    home.mkdir()
    before = sha(scene)
    report = ctx.work / "disk-full-faults.txt"
    code, text = ctx.run_editor(project, home, ctx.out / "disk-full-save.log",
                                {"ZAMIN_MAX_FRAMES": "120", "ZAMIN_EDITOR_UNDO": "move=Prop 5,3,0,0", "ZAMIN_EDITOR_AUTOSAVE": "now", "ZAMIN_EDITOR_SAVE": "40",
                                 "ZAMIN_FAULT_REPORT": str(report)}, fault={"ZAMIN_FAULT_ENOSPC": "/Assets/Scenes/"})
    autosave = project.parent / ".zamin/autosave/Scenes/Main.zscene"
    check("disk-full-save", "the save failed with a clear error", "The scene was not saved" in text and "the file on disk is unchanged" in text,
          f"exit {code}; refused writes: {report.read_text().strip() if report.exists() else 'none'}")
    check("disk-full-save", "the scene file is untouched (no torn or empty file)", sha(scene) == before and not list(scene.parent.glob("*.tmp-*")))
    check("disk-full-save", "the edit is still in the autosave copy (written before the save)", "A copy of the scene was saved" in text)
    check("disk-full-save", "the editor went on and closed normally", code == 0, f"exit {code}")
    if ctx.args.tmpfs:
        tmpfs_full_save(ctx, check)


def tmpfs_full_save(ctx, check):
    """A real full file system: the project on a 1 MiB tmpfs that a filler file has almost filled."""
    mount = ctx.work / "tmpfs"
    mount.mkdir()
    if subprocess.run(["mount", "-t", "tmpfs", "-o", "size=1m", "tmpfs", str(mount)], capture_output=True).returncode != 0:
        check("disk-full-save", "tmpfs: mounted", False, "mount failed (root needed)")
        return
    try:
        project, scene = make_project(mount / "Tiny", "Tiny", 300)
        home = ctx.work / "Tmpfs-home"
        home.mkdir()
        before = sha(scene)
        free = shutil.disk_usage(mount).free
        with open(mount / "filler", "wb") as f:
            f.write(b"\0" * max(free - 8 * 1024, 0))
        code, text = ctx.run_editor(project, home, ctx.out / "disk-full-save-tmpfs.log",
                                    {"ZAMIN_MAX_FRAMES": "120", "ZAMIN_EDITOR_UNDO": "move=Prop 5,3,0,0", "ZAMIN_EDITOR_SAVE": "40"})
        check("disk-full-save", "tmpfs (a real ENOSPC): a clear error, the scene file untouched, the editor went on",
              "The scene was not saved" in text and sha(scene) == before and code == 0, f"exit {code}")
    finally:
        subprocess.run(["umount", str(mount)], capture_output=True)


def case_disk_full_export(ctx, check):
    project, scene = make_project(ctx.work / "ExportFull", "ExportFull", 50)
    home = ctx.work / "ExportFull-home"
    home.mkdir()
    before = {p: sha(p) for p in project.parent.rglob("*") if p.is_file()}
    target = ctx.work / "ExportFull-out"
    code, text = ctx.run_editor(project, home, ctx.out / "disk-full-export.log", {"ZAMIN_MAX_FRAMES": "60", "ZAMIN_EDITOR_EXPORT": str(target)},
                                fault={"ZAMIN_FAULT_ENOSPC": str(target), "ZAMIN_FAULT_ENOSPC_AFTER": "65536"}, timeout=900)
    reason = re.search(r"Export: [^\n]*No space left on device[^\n]*", text)
    after = {p: sha(p) for p in project.parent.rglob("*") if p.is_file() and p in before}
    report = target / "export-report.json"
    succeeded = json.loads(report.read_text()).get("Succeeded") if _json_ok(report) else None
    check("disk-full-export", "the export failed with a clear error (not a success with warnings)",
          reason is not None and "There were errors while exporting the game" in text and "Game exported" not in text and succeeded is not True,
          (reason.group(0)[:200] if reason else "no 'No space left' line") + f"; report Succeeded={succeeded}")
    check("disk-full-export", "the project's files are untouched", after == before)
    check("disk-full-export", "the editor did not crash", code == 0, f"exit {code}")
    # Only the launcher script cannot be written (the disk fills at the very end): still a failed export, never a
    # "successful" one with an empty launcher.
    shutil.rmtree(target, ignore_errors=True)
    code, text = ctx.run_editor(project, home, ctx.out / "disk-full-export-launcher.log", {"ZAMIN_MAX_FRAMES": "60", "ZAMIN_EDITOR_EXPORT": str(target)},
                                fault={"ZAMIN_FAULT_ENOSPC": str(target / "ExportFull.sh")}, timeout=900)
    check("disk-full-export", "the launcher script not written: the export fails and says so",
          "ExportFull.sh could not be written" in text or "ExportFull.sh yozilmadi" in text, "exported as a success" if "Game exported" in text else f"exit {code}")


def case_corrupt_files(ctx, check):
    # The project file.
    folder = ctx.work / "CorruptProject"
    project, scene = make_project(folder, "CorruptProject", 10)
    project.write_text('{"Version": 2, "Project": {"Name": "Corrupt", "StartScene": ')
    home = ctx.work / "Corrupt-home"
    home.mkdir()
    proc = subprocess.run([str(ctx.player), str(project), "--no-splash", "--windowed", "--no-crash-dialog", "--no-log-file"],
                          env=ctx.env(home, {"ZAMIN_MAX_FRAMES": "60"}), capture_output=True, text=True, timeout=120)
    out = strip(proc.stdout + proc.stderr)
    check("corrupt-files", "a corrupt project file: the player says why (its error screen), no crash",
          proc.returncode in (0, 1) and "The project file could not be read" in out and "Project failed to load" in out and not crash_reports(home),
          f"exit {proc.returncode}")
    code, text = ctx.run_editor(project, home, ctx.out / "corrupt-project.log", {"ZAMIN_MAX_FRAMES": "60"})
    project_error = re.search(r".*(project|Project)[^\n]*(could not|failed|invalid|not read)[^\n]*", text)
    check("corrupt-files", "a corrupt project file: the editor says so and stays up (the launcher)", code == 0 and project_error is not None,
          (project_error.group(0)[:160] if project_error else "no error line") + f" (exit {code})")
    # A scene cut in the middle: the partial recovery.
    folder = ctx.work / "CorruptScene"
    project, scene = make_project(folder, "CorruptScene", 60)
    text0 = scene.read_text()
    scene.write_text(text0[: len(text0) // 2])
    code, text = ctx.run_editor(project, home, ctx.out / "corrupt-scene.log", {"ZAMIN_MAX_FRAMES": "90", "ZAMIN_EDITOR_SCENE_RECOVER": "1",
                                                                                "ZAMIN_EDITOR_SAVE": "50"})
    salvaged = scene_entities(scene)
    aside = [p for p in scene.parent.iterdir() if p.name != scene.name and p.name.startswith("Main") and ".zmeta" not in p.name]
    check("corrupt-files", "a cut scene file: a clear error, the entities that parse salvaged, the broken file copied aside",
          code == 0 and salvaged is not None and 1 < salvaged < 61 and aside, f"exit {code}, {salvaged} entities, aside: {[p.name for p in aside]}")
    # A corrupt visual graph, opened in the graph editor.
    folder = ctx.work / "CorruptGraph"
    project, scene = make_project(folder, "CorruptGraph", 5, {"Assets/Scripts/Broken.zgraph": '{"Format": 9, "Nodes": [ {"Id": 1, "Type": '})
    code, text = ctx.run_editor(project, home, ctx.out / "corrupt-graph.log", {"ZAMIN_MAX_FRAMES": "90", "ZAMIN_EDITOR_VISUAL_GRAPH": "Scripts/Broken.zgraph"})
    graph_error = re.search(r".*Broken\.zgraph[^\n]*", text)
    check("corrupt-files", "a corrupt visual graph: the editor names it and stays up", code == 0 and graph_error is not None and not crash_reports(home),
          (graph_error.group(0)[:160] if graph_error else "no line names the graph") + f" (exit {code})")
    # A corrupt world file (WorldWorkshop3D's .zworld cut short): the World panel and the player.
    folder = ctx.work / "CorruptWorld"
    shutil.copytree(ROOT / "Projects/WorldWorkshop3D", folder, ignore=shutil.ignore_patterns("Build", ".zamin"))
    world = folder / "Assets/Worlds/Main.zworld"
    world.write_text(world.read_text()[:200])
    code, text = ctx.run_editor(folder, home, ctx.out / "corrupt-world.log", {"ZAMIN_MAX_FRAMES": "120", "ZAMIN_EDITOR_WORLD_PARTITION": "1"})
    world_error = re.search(r".*The world Worlds/Main.zworld could not be opened[^\n]*", text)
    check("corrupt-files", "a corrupt world file: the editor says so and stays up", code == 0 and world_error is not None,
          (world_error.group(0)[:160] if world_error else "no error line") + f" (exit {code})")
    proc = subprocess.run([str(ctx.player), str(folder), "--no-splash", "--windowed", "--resolution", "480x270", "--no-crash-dialog", "--no-log-file"],
                          env=ctx.env(home, {"ZAMIN_MAX_FRAMES": "90"}), capture_output=True, text=True, timeout=300)
    out = strip(proc.stdout + proc.stderr)
    world_error = re.search(r".*World streaming: the world Worlds/Main.zworld could not be opened[^\n]*", out)
    check("corrupt-files", "a corrupt world file: the player says so and does not crash", proc.returncode in (0, 1) and world_error is not None
          and not crash_reports(home), (world_error.group(0)[:160] if world_error else "no error line") + f" (exit {proc.returncode})")


def case_kill_import(ctx, check):
    folder = ctx.work / "Import"
    shutil.copytree(ROOT / "Projects/Showcase3D", folder, ignore=shutil.ignore_patterns("Build", ".zamin", "*.zmeta", "Binaries"))
    home = ctx.work / "Import-home"
    home.mkdir()
    proc = ctx.start_editor(folder, home, ctx.out / "kill-import-1.log", {"ZAMIN_MAX_FRAMES": "100000"},
                            fault={"ZAMIN_FAULT_SLOW": ".zmeta.tmp", "ZAMIN_FAULT_SLOW_US": "30000"})
    until = time.time() + 120
    while time.time() < until and len(list(folder.rglob("*.zmeta"))) < 8 and proc.poll() is None:
        time.sleep(0.05)
    kill9(proc)
    metas = list(folder.rglob("*.zmeta"))
    broken = [m for m in metas if not _json_ok(m)]
    uuids = {str(m): json.loads(m.read_text()).get("UUID") for m in metas if m not in broken}
    check("kill-import", "SIGKILL during the import: every .zmeta written is whole JSON", metas and not broken,
          f"{len(metas)} written before the kill, {len(broken)} broken")
    code, text = ctx.run_editor(folder, home, ctx.out / "kill-import-2.log", {"ZAMIN_MAX_FRAMES": "120"})
    metas2 = list(folder.rglob("*.zmeta"))
    kept = all(json.loads(Path(m).read_text()).get("UUID") == u for m, u in uuids.items() if Path(m).exists())
    check("kill-import", "the next start completes the import and keeps the UUIDs written before",
          code == 0 and len(metas2) > len(metas) and kept and not [m for m in metas2 if not _json_ok(m)], f"exit {code}, {len(metas2)} .zmeta files")


def _json_ok(path):
    try:
        json.loads(Path(path).read_text())
        return True
    except (OSError, ValueError):
        return False


def case_kill_cell_save(ctx, check):
    folder = ctx.work / "Cells"
    shutil.copytree(ROOT / "Projects/WorldWorkshop3D", folder, ignore=shutil.ignore_patterns("Build", ".zamin"))
    home = ctx.work / "Cells-home"
    home.mkdir()
    cells = sorted((folder / "Assets").rglob("Cells/*.zscene"))
    proc = ctx.start_editor(folder, home, ctx.out / "kill-cell-save-1.log",
                            {"ZAMIN_MAX_FRAMES": "100000000", "ZAMIN_EDITOR_SOAK": "600", "ZAMIN_EDITOR_SOAK_STEPS": "edit,save",
                             "ZAMIN_EDITOR_WORLD_PARTITION": "1"}, fault={"ZAMIN_FAULT_SLOW": ".zscene.tmp", "ZAMIN_FAULT_SLOW_US": "1500000"})
    until = time.time() + 240
    while time.time() < until and proc.poll() is None:
        if any(True for _ in (folder / "Assets").rglob("*.zscene.tmp-*")):
            break
        time.sleep(0.02)
    kill9(proc)
    interrupted = any(True for _ in (folder / "Assets").rglob("*.zscene.tmp-*"))  # (a half-written temporary file is left)
    bad = [c for c in sorted((folder / "Assets").rglob("*.zscene")) if not _json_ok(c)]
    check("kill-cell-save", "SIGKILL while cells / the anchor are written: every scene and cell file is valid", interrupted and not bad and cells,
          f"interrupted mid-write: {interrupted}, {len(cells)} cells, broken: {[b.name for b in bad]}")
    code, text = ctx.run_editor(folder, home, ctx.out / "kill-cell-save-2.log", {"ZAMIN_MAX_FRAMES": "120", "ZAMIN_EDITOR_WORLD_PARTITION": "1"})
    check("kill-cell-save", "the next start opens the world and deletes the temporary files", code == 0 and "Temporary files of interrupted saves deleted" in text
          and not list((folder / "Assets").rglob("*.tmp-*")), f"exit {code}")


def case_kill_cook(ctx, check):
    folder = ctx.work / "Cook"
    shutil.copytree(ROOT / "Projects/VisualWorkshop", folder, ignore=shutil.ignore_patterns("Build", ".zamin"))
    home = ctx.work / "Cook-home"
    home.mkdir()
    target = ctx.work / "Cook-out"
    proc = ctx.start_editor(folder, home, ctx.out / "kill-cook-1.log", {"ZAMIN_MAX_FRAMES": "600", "ZAMIN_EDITOR_EXPORT": str(target)},
                            fault={"ZAMIN_FAULT_SLOW": "/Build/", "ZAMIN_FAULT_SLOW_US": "200000"})
    until = time.time() + 600
    interrupted = False
    while time.time() < until and proc.poll() is None:
        if list((folder / "Build").rglob("*.tmp-*")) if (folder / "Build").exists() else []:
            interrupted = True
            break
        time.sleep(0.05)
    kill9(proc)
    shutil.rmtree(target, ignore_errors=True)
    code, text = ctx.run_editor(folder, home, ctx.out / "kill-cook-2.log", {"ZAMIN_MAX_FRAMES": "600", "ZAMIN_EDITOR_EXPORT": str(target)}, timeout=1200)
    report = target / "export-report.json"
    ok = report.exists() and _json_ok(report)
    check("kill-cook", "SIGKILL while the cook cache is written, then the export again: it succeeds", interrupted and code == 0 and ok,
          f"interrupted mid-write: {interrupted}, exit {code}, report: {ok}")


CASES = {
    "kill-mid-save": case_kill_mid_save,
    "kill-autosave": case_kill_autosave,
    "game-crash-segv": case_game_crash_segv,
    "game-crash-throw": case_game_crash_throw,
    "game-crash-abort": case_game_crash_abort,
    "player-crash-report": case_player_crash_report,
    "disk-full-save": case_disk_full_save,
    "disk-full-export": case_disk_full_export,
    "corrupt-files": case_corrupt_files,
    "kill-import": case_kill_import,
    "kill-cell-save": case_kill_cell_save,
    "kill-cook": case_kill_cook,
}


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--build", type=Path, default=Path(os.environ.get("ZAMIN_BUILD_DIR", ROOT / "build")))
    p.add_argument("--out", type=Path)
    p.add_argument("--only", default=",".join(CASES))
    p.add_argument("--tmpfs", action="store_true", help="also a real full tmpfs (needs root for mount)")
    p.add_argument("--shots", type=Path, help="screenshots: the recovery prompts, the crash windows")
    p.add_argument("--keep", action="store_true", help="keep the work folder")
    args = p.parse_args()
    args.build = args.build.resolve()
    args.out = (args.out or args.build / "CrashRecovery").resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    if args.shots:
        args.shots = args.shots.resolve()
    for exe in (args.build / "bin/ZaminEditor", args.build / "bin/ZaminPlayer"):
        if not exe.exists():
            print(f"missing: {exe}")
            return 2
    compiler = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not compiler:
        print("no C compiler for the fault library")
        return 2
    display = Display("1280x800x24")
    ctx = Context(args, display.display)
    ctx.shim = ctx.work / "enospc_preload.so"
    subprocess.run([compiler, "-shared", "-fPIC", "-O2", "-o", str(ctx.shim), str(ROOT / "Tests/fault/enospc_preload.c"), "-ldl"], check=True)
    results = []

    def check(case, what, ok, detail=""):
        results.append({"case": case, "check": what, "ok": bool(ok), "detail": detail})
        print(f"  [{'PASS' if ok else 'FAIL'}] {case}: {what}{' - ' + detail if detail else ''}", flush=True)

    try:
        for name in [n.strip() for n in args.only.split(",") if n.strip()]:
            print(f"[crash-recovery] {name}", flush=True)
            started = time.time()
            try:
                CASES[name](ctx, check)
            except Exception as e:  # a case that broke is a failed case, the others still run
                check(name, "the case ran to its end", False, f"{type(e).__name__}: {e}")
            print(f"[crash-recovery] {name}: {time.time() - started:.0f} s", flush=True)
    finally:
        display.close()
        if not args.keep:
            shutil.rmtree(ctx.work, ignore_errors=True)
    (args.out / "crash-recovery.json").write_text(json.dumps(results, indent=1))
    failed = [r for r in results if not r["ok"]]
    print(f"\nCrash / recovery: {len(results) - len(failed)} of {len(results)} checks passed ({args.out / 'crash-recovery.json'})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
