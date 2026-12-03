#!/usr/bin/env python3
"""The long mode of the file format fuzz tests (Tests/FormatFuzzTests.cpp, docs/QualityGate.md#fuzzing-the-file-formats).

Every FormatFuzz<Format> test (and SerializationFuzz: scenes and prefabs) runs in a process of its own for a set time with
a fresh seed, so a crash in one format does not stop the others; the input that crashed a process is kept (the test writes
each input to ZAMIN_FUZZ_CURRENT before it runs it) together with the seed, the log and a one-line verdict.

    python3 Tests/fuzz.py                                      every format, 60 s each, the Debug build
    python3 Tests/fuzz.py --build build-asan --seconds 120     a sanitizer build (any report fails the format)
    python3 Tests/fuzz.py --only Material,VisualGraph --seed 7 two formats, a chosen seed
    python3 Tests/fuzz.py --list                               the formats

A failing input goes to <out>/<format>/ (default <build>/FuzzLong); copy it into Tests/Fixtures/FuzzCorpus/<format>/ once the
bug is fixed - every run replays that folder first. Exit code: 0 every format passed, 1 a format failed, 2 no test binary.
"""
import argparse
import json
import os
import random
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SANITIZER = re.compile(r"(AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer|runtime error:)")


def formats(tests):
    out = subprocess.run([str(tests), "--list", "FormatFuzz*"], capture_output=True, text=True, timeout=120).stdout.split()
    return [name[len("FormatFuzz"):] for name in out if name.startswith("FormatFuzz")]


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("--build", type=Path, default=Path(os.environ.get("ZAMIN_BUILD_DIR", ROOT / "build")))
    p.add_argument("--seconds", type=float, default=60.0, help="time per format")
    p.add_argument("--seed", type=lambda v: int(v, 0), help="one seed for every format (default: a new random one per run)")
    p.add_argument("--only", help="formats, comma separated (Material,VisualGraph ...); 'Serialization' is the scene/prefab fuzz")
    p.add_argument("--no-scenes", action="store_true", help="leave SerializationFuzz out")
    p.add_argument("--out", type=Path)
    p.add_argument("--list", action="store_true")
    args = p.parse_args()
    tests = (args.build if args.build.is_absolute() else ROOT / args.build) / "bin" / "ZaminTests"
    if not tests.exists():
        print(f"missing: {tests}")
        return 2
    names = formats(tests)
    if not args.no_scenes:
        names.append("Serialization")
    if args.list:
        print("\n".join(names))
        return 0
    if args.only:
        wanted = [n.strip() for n in args.only.split(",") if n.strip()]
        names = [n for n in names if n in wanted]
    out = (args.out or tests.parent.parent / "FuzzLong").resolve()
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    home = out / "home"
    home.mkdir()
    seed = args.seed if args.seed is not None else random.SystemRandom().randrange(1, 2**48)
    print(f"[fuzz] {len(names)} formats, {args.seconds:.0f} s each, seed 0x{seed:x} -> {out}", flush=True)
    results = []
    for name in names:
        folder = out / name
        folder.mkdir()
        current = folder / "current-input"
        test = "SerializationFuzz" if name == "Serialization" else f"FormatFuzz{name}"
        env = dict(os.environ, HOME=str(home), ZAMIN_FUZZ_SEED=str(seed), ZAMIN_FUZZ_SECONDS=str(args.seconds), ZAMIN_FUZZ_CURRENT=str(current),
                   ZAMIN_FUZZ_FINDINGS=str(folder))
        if name == "Serialization":
            # (SerializationFuzz counts iterations: about 400 inputs a second in the Debug build)
            env["ZAMIN_FUZZ_ITERATIONS"] = str(int(args.seconds * 300))
        started = time.time()
        try:
            proc = subprocess.run([str(tests), "--filter", test], env=env, capture_output=True, text=True, timeout=args.seconds * 4 + 300)
            code, text = proc.returncode, proc.stdout + proc.stderr
        except subprocess.TimeoutExpired as e:
            code, text = "timeout", (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        took = time.time() - started
        (folder / "log.txt").write_text(text)
        inputs = re.search(r"fuzz \S+: seed=\S+, (\d+) inputs", text)
        sanitizer = [line for line in text.splitlines() if SANITIZER.search(line)]
        failed = code != 0 or bool(sanitizer)
        verdict = {"format": name, "exit": code, "seconds": round(took, 1), "inputs": int(inputs.group(1)) if inputs else None,
                   "sanitizer_lines": sanitizer[:5], "failed": failed}
        if failed and current.exists():
            crash = folder / "crash-input"
            shutil.copyfile(current, crash)
            verdict["crash_input"] = str(crash)
        if current.exists():
            current.unlink()
        results.append(verdict)
        print(f"[fuzz] {name:24s} {'FAIL' if failed else 'ok  '} {verdict['inputs'] or '?':>7} inputs  {took:6.1f} s  exit {code}", flush=True)
    (out / "fuzz.json").write_text(json.dumps({"seed": seed, "seconds": args.seconds, "results": results}, indent=1))
    failed = [r for r in results if r["failed"]]
    total = sum(r["inputs"] or 0 for r in results)
    print(f"\nFuzz: {len(results) - len(failed)} of {len(results)} formats passed, {total} inputs, seed 0x{seed:x} (report: {out / 'fuzz.json'})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
