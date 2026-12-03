#!/usr/bin/env python3
"""The system requirements of a Zamin package, measured from its binaries (docs/Release.md#system-requirements).

    Tools/release/system_requirements.py <package folder>            a report on stdout
    Tools/release/system_requirements.py <folder> --json out.json    the same as JSON
    Tools/release/system_requirements.py <folder> --check docs/Release.md
                                         exit code 1 when a measured minimum is newer than the one the document states
                                         (the <!-- sysreq:... --> markers) or a binary needs a library the document
                                         does not list
    Tools/release/system_requirements.py <folder> --debian out.cmake
                                         the .deb's Depends / Recommends / Suggests computed from the same measurement
                                         (CPack variables; cmake/CPackDebian.cmake runs it on the staged package): a
                                         library that DEBIAN_PACKAGES does not map is an error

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


# ---- Debian / Ubuntu packages for what was measured (the .deb's control fields)
# The libstdc++ symbol version -> the GCC release that introduced it (the libstdc++6 package's upstream version).
GLIBCXX_TO_GCC = {"3.4.28": "10.1", "3.4.29": "11.1", "3.4.30": "12.1", "3.4.31": "13.1", "3.4.32": "13.2", "3.4.33": "14.1",
                  "3.4.34": "15.1"}
# Linked libraries: always needed (Depends), with the version from the symbol family.
LINKED_PACKAGES = {"libc.so.6": ("libc6", "GLIBC"), "libm.so.6": ("libc6", "GLIBC"), "ld-linux-x86-64.so.2": ("libc6", "GLIBC"),
                   "libpthread.so.0": ("libc6", "GLIBC"), "libdl.so.2": ("libc6", "GLIBC"), "librt.so.1": ("libc6", "GLIBC"),
                   "libstdc++.so.6": ("libstdc++6", "GLIBCXX"), "libgcc_s.so.1": ("libgcc-s1", "GCC")}
# Libraries opened at run time: (package or "a | b" alternatives, field). Rendering through X11 is required (Depends: a
# window and libGL); Wayland, EGL, the audio back-ends are recommended; GLES / OSMesa / Vulkan probes are suggestions.
DLOPEN_PACKAGES = {
    "libGL.so": ("libgl1", "Depends"), "libGLX.so": ("libglx0", "Depends"), "libOpenGL.so": ("libopengl0", "Recommends"),
    "libEGL.so": ("libegl1", "Recommends"), "libGLESv2.so": ("libgles2", "Suggests"), "libGLES_CM.so": ("libgles1", "Suggests"),
    "libGLESv1_CM.so": ("libgles1", "Suggests"), "libOSMesa.so": ("libosmesa6", "Suggests"), "libvulkan.so": ("libvulkan1", "Suggests"),
    "libX11.so": ("libx11-6", "Depends"), "libX11-xcb.so": ("libx11-xcb1", "Depends"), "libXcursor.so": ("libxcursor1", "Depends"),
    "libXext.so": ("libxext6", "Depends"), "libXi.so": ("libxi6", "Depends"), "libXinerama.so": ("libxinerama1", "Depends"),
    "libXrandr.so": ("libxrandr2", "Depends"), "libXrender.so": ("libxrender1", "Depends"), "libXxf86vm.so": ("libxxf86vm1", "Depends"),
    "libwayland-client.so": ("libwayland-client0", "Recommends"), "libwayland-cursor.so": ("libwayland-cursor0", "Recommends"),
    "libwayland-egl.so": ("libwayland-egl1", "Recommends"), "libxkbcommon.so": ("libxkbcommon0", "Recommends"),
    "libdecor-0.so": ("libdecor-0-0", "Recommends"),
    # any one sound back-end: one alternatives group
    "libasound.so": ("libasound2t64 | libasound2 | libpulse0 | libjack-jackd2-0", "Recommends"),
    "libpulse.so": ("libasound2t64 | libasound2 | libpulse0 | libjack-jackd2-0", "Recommends"),
    "libjack.so": ("libasound2t64 | libasound2 | libpulse0 | libjack-jackd2-0", "Recommends"),
}
# Not libraries the binaries name: a Mesa driver for libGL, xdg-open (Open folder), a C++ toolchain (projects with C++ scripts).
EXTRA_PACKAGES = {"Recommends": ["libgl1-mesa-dri"], "Suggests": ["xdg-utils", "g++ (>= 4:13)", "cmake"]}


def debian_fields(r):
    """{"Depends": [...], "Recommends": [...], "Suggests": [...]} for the measurement; raises KeyError naming a library
    or symbol version the tables above do not know."""
    fields = {"Depends": [], "Recommends": [], "Suggests": []}

    def add(field, entry):
        if entry not in fields[field]:
            fields[field].append(entry)

    versions = {}
    for lib in r["Needed"]:
        if lib not in LINKED_PACKAGES:
            raise KeyError(f"the linked library {lib} has no Debian package in LINKED_PACKAGES")
        package, family = LINKED_PACKAGES[lib]
        measured = r["Minimum"].get(family)
        if family == "GLIBCXX" and measured:
            if measured not in GLIBCXX_TO_GCC:
                raise KeyError(f"GLIBCXX_{measured} has no GCC release in GLIBCXX_TO_GCC")
            measured = GLIBCXX_TO_GCC[measured]
        elif family == "GCC" and measured:
            measured = ".".join(measured.split(".")[:2])
        versions[package] = measured
    for package in sorted(versions):
        add("Depends", f"{package} (>= {versions[package]})" if versions[package] else package)
    for lib in r["Dlopen"]:
        base = lib.split(".so")[0] + ".so"
        if base not in DLOPEN_PACKAGES:
            raise KeyError(f"the run-time library {lib} has no Debian package in DLOPEN_PACKAGES")
        package, field = DLOPEN_PACKAGES[base]
        add(field, package)
    for field, packages in EXTRA_PACKAGES.items():
        for package in packages:
            add(field, package)
    # a package that Depends needs is not also recommended
    fields["Recommends"] = [p for p in fields["Recommends"] if p not in fields["Depends"]]
    return fields


def write_debian(r, path):
    fields = debian_fields(r)
    with open(path, "w", encoding="utf-8") as f:
        f.write("# Written by Tools/release/system_requirements.py --debian (measured from the staged binaries)\n")
        for field, variable in (("Depends", "DEPENDS"), ("Recommends", "RECOMMENDS"), ("Suggests", "SUGGESTS")):
            f.write(f'set(CPACK_DEBIAN_PACKAGE_{variable} "{", ".join(fields[field])}")\n')
    return fields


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
    parser.add_argument("--debian", help="write the .deb control fields (CPack variables) to this file")
    args = parser.parse_args()
    r = measure(args.folder)
    if not r["Files"]:
        print(f"no ELF files in {args.folder}", file=sys.stderr)
        return 2
    print(format_report(r))
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(r, f, indent=2)
    if args.debian:
        try:
            fields = write_debian(r, args.debian)
        except KeyError as e:
            print("PROBLEM: " + str(e.args[0]))
            return 1
        for field, packages in fields.items():
            print(f"  {field}: {', '.join(packages)}")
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
