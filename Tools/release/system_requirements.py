#!/usr/bin/env python3
"""The system requirements of a Zamin package, measured from its binaries (docs/Release.md#system-requirements).

    Tools/release/system_requirements.py <package folder>            a report on stdout
    Tools/release/system_requirements.py <folder> --json out.json    the same as JSON
    Tools/release/system_requirements.py <folder> --check docs/Release.md
                                         exit code 1 when a measured minimum is newer than the one the document states
                                         (the <!-- sysreq:... --> markers) or a binary needs a library the document
                                         does not list

What it measures, for every ELF file of the folder (programs, libZamin.so):
  - the newest symbol version each one needs from glibc (GLIBC_x.y), libstdc++ (GLIBCXX_x.y.z, CXXABI_1.3.x) and
    libgcc_s (GCC_x.y) - objdump -T, the undefined (*UND*) symbols: the oldest distribution that can run the package;
  - the libraries it links (readelf -d NEEDED) and its RUNPATH (must be $ORIGIN only: nothing from a build folder);
  - the libraries it opens at run time (dlopen: libGL, X11, Wayland, the audio back-ends) - the "lib*.so.N" names
    in its read-only data;
  - the OpenGL version it asks for: the engine's context request (4.1 core; 4.3 for the compute passes).
Standard library + binutils (objdump, readelf) only.
"""
import argparse
import json
import os
import re
import subprocess
import sys

SYMBOL_FAMILIES = ("GLIBC", "GLIBCXX", "CXXABI", "GCC")


def is_elf(path):
    try:
        with open(path, "rb") as f:
            return f.read(4) == b"\x7fELF"
    except OSError:
        return False


def version_key(text):
    return tuple(int(p) for p in re.findall(r"\d+", text))


def needed_versions(path):
    """{family: newest version} of the undefined dynamic symbols."""
    out = subprocess.run(["objdump", "-T", path], capture_output=True, text=True).stdout
    newest = {}
    for line in out.splitlines():
        if "*UND*" not in line:
            continue
        m = re.search(r"\b(GLIBC|GLIBCXX|CXXABI|GCC)_([0-9][0-9.]*)\b", line)
        if not m:
            continue
        family, version = m.group(1), m.group(2)
        if family not in newest or version_key(version) > version_key(newest[family]):
            newest[family] = version
    return newest


def dynamic_section(path):
    out = subprocess.run(["readelf", "-d", path], capture_output=True, text=True).stdout
    needed = re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", out)
    runpath = re.findall(r"\((?:RUNPATH|RPATH)\)\s+Library r(?:un)?path: \[([^\]]*)\]", out)
    return needed, runpath


def dlopened(path):
    """The shared library names in the read-only data (what GLFW, miniaudio and glad open at run time)."""
    with open(path, "rb") as f:
        data = f.read()
    names = set(m.decode() for m in re.findall(rb"(lib[A-Za-z0-9_+-]+\.so(?:\.[0-9]+)+)\x00", data))
    return sorted(names)


def measure(folder):
    report = {"Files": {}, "Minimum": {}, "Needed": set(), "Dlopen": set(), "Runpaths": set()}
    for base, dirs, files in os.walk(folder):
        dirs[:] = [d for d in dirs if d not in ("Projects", "Resources")]
        for name in sorted(files):
            path = os.path.join(base, name)
            if os.path.islink(path) or not is_elf(path):
                continue
            rel = os.path.relpath(path, folder)
            versions = needed_versions(path)
            needed, runpath = dynamic_section(path)
            report["Files"][rel] = {"Versions": versions, "Needed": needed, "Runpath": runpath}
            for family, version in versions.items():
                if family not in report["Minimum"] or version_key(version) > version_key(report["Minimum"][family]):
                    report["Minimum"][family] = version
            report["Needed"].update(needed)
            report["Runpaths"].update(runpath)
            if name.startswith("libZamin"):
                report["Dlopen"].update(dlopened(path))
    own = {os.path.basename(f) for f in report["Files"]}
    report["Needed"] = sorted(n for n in report["Needed"] if n not in own)
    report["Dlopen"] = sorted(report["Dlopen"] - set(report["Needed"]) - own)
    report["Runpaths"] = sorted(report["Runpaths"])
    report["OpenGL"] = "4.1 core (4.3 for the compute passes: light cluster build, GPU occlusion test, foliage culling; 4.1 falls back to the CPU)"
    return report


def format_report(r):
    lines = ["Zamin package system requirements (measured from the binaries)", ""]
    for family in SYMBOL_FAMILIES:
        if family in r["Minimum"]:
            lines.append(f"  {family:8} {r['Minimum'][family]}")
    lines.append("  linked:   " + ", ".join(r["Needed"]))
    lines.append("  dlopen:   " + ", ".join(r["Dlopen"]))
    lines.append("  RUNPATH:  " + ", ".join(r["Runpaths"]))
    lines.append("  OpenGL:   " + r["OpenGL"])
    lines.append("")
    for rel, info in sorted(r["Files"].items()):
        versions = ", ".join(f"{k} {v}" for k, v in sorted(info["Versions"].items()))
        lines.append(f"  {rel}: {versions}")
    return "\n".join(lines)


def check(r, document):
    """The document's stated minimums (<!-- sysreq:GLIBC=2.34 --> ...) must not be older than measured, and every
    linked / dlopened library must be named in it."""
    text = open(document, encoding="utf-8").read()
    problems = []
    stated = dict(re.findall(r"<!-- sysreq:([A-Z]+)=([0-9.]+) -->", text))
    for family, measured in r["Minimum"].items():
        if family not in stated:
            problems.append(f"{document}: no <!-- sysreq:{family}=... --> marker (measured {measured})")
        elif version_key(measured) > version_key(stated[family]):
            problems.append(f"{document}: states {family} {stated[family]}, the binaries need {measured}")
    for lib in r["Needed"] + r["Dlopen"]:
        if lib.split(".so")[0] + ".so" not in text:
            problems.append(f"{document}: the library {lib} (needed by the package) is not listed")
    for runpath in r["Runpaths"]:
        if any(part != "$ORIGIN" for part in runpath.split(":")):
            problems.append(f"RUNPATH {runpath}: only $ORIGIN is allowed in a package")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("--json")
    parser.add_argument("--check")
    args = parser.parse_args()
    r = measure(args.folder)
    if not r["Files"]:
        print(f"no ELF files in {args.folder}", file=sys.stderr)
        return 2
    print(format_report(r))
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(r, f, indent=2)
    if args.check:
        problems = check(r, args.check)
        for p in problems:
            print("PROBLEM: " + p)
        if problems:
            return 1
        print(f"\n{args.check}: the stated requirements cover the measured ones")
    return 0


if __name__ == "__main__":
    sys.exit(main())
