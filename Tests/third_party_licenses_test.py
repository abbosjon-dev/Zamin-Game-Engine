#!/usr/bin/env python3
"""The third-party licence bundle (docs/Release.md#third-party-licences), independently of the CMake check:

  1. every FetchContent_Declare of cmake/Dependencies.cmake, every vendor/ folder, the statically linked libsodium and
     every font file of Resources/fonts has an entry in cmake/ThirdPartyLicenses.cmake (fonts: an entry whose version
     field names the file or its family);
  2. every entry's licence file exists and is not empty (a FetchContent source folder under <build>/_deps);
  3. <build>/THIRD_PARTY_LICENSES has a section per entry with that licence text in it;
  4. the checker itself finds a missing entry (a fake Dependencies.cmake with one more dependency).

    Tests/third_party_licenses_test.py --build build
"""
import argparse
import fnmatch
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def registry():
    text = open(os.path.join(ROOT, "cmake", "ThirdPartyLicenses.cmake"), encoding="utf-8").read()
    block = re.search(r"set\(ZAMIN_THIRD_PARTY\s+(.*?)\n\)", text, re.S).group(1)
    entries = []
    for line in re.findall(r'"([^"]+)"', block):
        fields = line.split("|")
        assert len(fields) == 6, f"cmake/ThirdPartyLicenses.cmake: an entry needs 6 fields: {line}"
        entries.append(dict(zip(("Name", "Version", "License", "Source", "Used", "File"), fields)))
    return entries


def required(dependencies_text):
    names = re.findall(r"^\s*FetchContent_Declare\(\s*([A-Za-z0-9_]+)", dependencies_text, re.M)
    vendor = os.path.join(ROOT, "vendor")
    names += sorted(d for d in os.listdir(vendor) if os.path.isdir(os.path.join(vendor, d)))
    return names + ["libsodium"]


def missing_entries(entries, dependencies_text):
    known = {e["Name"] for e in entries}
    return [n for n in required(dependencies_text) if n not in known]


def resolve(path, build):
    def dep(m):
        return os.path.join(build, "_deps", m.group(1).lower() + "-src")
    path = path.replace("${PROJECT_SOURCE_DIR}", ROOT)
    return re.sub(r"\$\{([A-Za-z0-9]+)_SOURCE_DIR\}", dep, path)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    args = parser.parse_args()
    build = os.path.abspath(args.build)
    problems = []
    entries = registry()
    deps = open(os.path.join(ROOT, "cmake", "Dependencies.cmake"), encoding="utf-8").read()

    # 1. every component has an entry
    for name in missing_entries(entries, deps):
        problems.append(f"{name}: no entry in cmake/ThirdPartyLicenses.cmake")
    fonts = sorted(f for f in os.listdir(os.path.join(ROOT, "Resources", "fonts")) if f.endswith((".ttf", ".otf")))
    for font in fonts:
        if not any(fnmatch.fnmatch(font, pattern) for e in entries for pattern in re.findall(r"Resources/fonts/([^ )]+)", e["Version"])):
            problems.append(f"Resources/fonts/{font}: no licence entry names it")

    # 2. + 3. the licence files and the bundle
    bundle_path = os.path.join(build, "THIRD_PARTY_LICENSES")
    bundle = open(bundle_path, encoding="utf-8").read() if os.path.exists(bundle_path) else ""
    if not bundle:
        problems.append(f"{bundle_path} is missing (configure the build)")
    for e in entries:
        path = resolve(e["File"], build)
        if not os.path.isfile(path) or os.path.getsize(path) == 0:
            # ImGui / ImGuizmo are not fetched in a runtime-only configuration.
            if e["Name"] in ("imgui", "imguizmo") and not os.path.isdir(os.path.join(build, "_deps", e["Name"] + "-src")):
                continue
            problems.append(f"{e['Name']}: licence file missing or empty: {path}")
            continue
        header = f"\n{e['Name']} "
        text = open(path, encoding="utf-8", errors="replace").read().strip()
        first = next((line for line in text.splitlines() if line.strip()), "")
        if bundle and (header not in bundle or first not in bundle):
            problems.append(f"{e['Name']}: its section or licence text is not in {bundle_path}")

    # 4. the check catches a dependency added without an entry
    fake = deps + "\nFetchContent_Declare(newlib GIT_REPOSITORY https://example.invalid/newlib.git GIT_TAG v1)\n"
    if missing_entries(entries, fake) != ["newlib"]:
        problems.append("the checker did not notice a dependency without a licence entry")

    print(f"{len(entries)} third-party entries, {len(fonts)} fonts, bundle {len(bundle)} bytes")
    for p in problems:
        print("PROBLEM: " + p)
    if problems:
        return 1
    print("third-party licences: every dependency has its licence in THIRD_PARTY_LICENSES")
    return 0


if __name__ == "__main__":
    sys.exit(main())
