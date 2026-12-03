#!/usr/bin/env python3
"""The signed engine package and its update / rollback (docs/Release.md), end to end with the real tools:

  1. two throw-away Ed25519 keys (the release key and an "attacker" key) in a temp folder - never in the repository;
  2. CPack builds Zamin-<version>-linux-x86_64.tar.gz signed with the release key (ZAMIN_RELEASE_SIGNING_KEY), with
     its .sha256; the package's manifest covers every file, RUNPATH is $ORIGIN only, THIRD_PARTY_LICENSES is in it;
  3. the zamin-release from inside the package (not the build tree's) verifies it, and refuses it with the attacker
     key only;
  4. install v1 into a fresh root (--trust the release public key), then update to a re-signed v2 (.tar.gz);
  5. refused, current unchanged: a tampered v3 (a file changed after signing), an unsigned v3, a v3 signed by the
     attacker key, an archive with a symbolic link escaping the package;
  6. a signed but broken v4 (ZaminPlayer exits 3): its health check fails, the root rolls back to v2 by itself;
  7. an explicit rollback (v2 -> v1) and back, verify-installed, status --json and the bin/ launcher.

    Tests/release_package_test.py --build build
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
problems = []


def check(condition, message):
    if not condition:
        problems.append(message)
        print("PROBLEM: " + message, flush=True)
    return condition


def run(args, expect=0, env=None, **kw):
    p = subprocess.run([str(a) for a in args], capture_output=True, text=True, env=env, **kw)
    out = p.stdout + p.stderr
    if expect is not None and p.returncode != expect:
        check(False, f"{' '.join(map(str, args[:3]))}... exited {p.returncode}, expected {expect}:\n{out[-3000:]}")
    return p.returncode, out


def make_tar(folder, archive):
    with tarfile.open(archive, "w:gz", compresslevel=1) as tar:
        tar.add(folder, arcname=os.path.basename(folder))


def current_version(root):
    link = os.path.join(root, "current")
    return os.path.basename(os.readlink(link)) if os.path.islink(link) else ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--keep", action="store_true", help="keep the temp folder")
    args = parser.parse_args()
    build = os.path.abspath(args.build)
    work = tempfile.mkdtemp(prefix="zamin-release-package-")
    env = dict(os.environ, HOME=os.path.join(work, "home"))
    os.makedirs(env["HOME"])
    try:
        tool = os.path.join(build, "bin", "zamin-release")
        keys = os.path.join(work, "keys")
        os.makedirs(keys)
        run([tool, "keygen", os.path.join(keys, "release")], env=env)
        run([tool, "keygen", os.path.join(keys, "attacker")], env=env)
        check(oct(os.stat(os.path.join(keys, "release.key")).st_mode & 0o777) == "0o600", "the secret key file is not 0600")
        release_pub, attacker_pub = os.path.join(keys, "release.pub"), os.path.join(keys, "attacker.pub")

        # ---- 2. the CPack package, signed
        cpack_env = dict(env, ZAMIN_RELEASE_SIGNING_KEY=os.path.join(keys, "release.key"), ZAMIN_RELEASE_REQUIRE_SIGNATURE="1")
        code, out = run(["cpack", "--config", os.path.join(build, "CPackConfig.cmake"), "-B", os.path.join(work, "cpack")], env=cpack_env)
        packages = [f for f in os.listdir(os.path.join(work, "cpack")) if f.endswith(".tar.gz")]
        if not check(len(packages) == 1, f"cpack made {packages}:\n{out[-2000:]}"):
            return 1
        package = os.path.join(work, "cpack", packages[0])
        check(packages[0].startswith("Zamin-") and packages[0].endswith("-linux-x86_64.tar.gz"), f"package name {packages[0]}")
        digest = hashlib.sha256(open(package, "rb").read()).hexdigest()
        sha_file = package + ".sha256"
        check(os.path.exists(sha_file) and open(sha_file).read().split()[0] == digest, "the .sha256 file does not match the package")
        print(f"package {packages[0]}: {os.path.getsize(package) // 1024} KiB", flush=True)

        extract = os.path.join(work, "v1")
        os.makedirs(extract)
        with tarfile.open(package) as tar:
            names = tar.getnames()
            check(all(not n.startswith("/") and ".." not in n.split("/") for n in names), "unsafe paths in the package")
            check(not any(m.issym() or m.islnk() for m in tar.getmembers()), "links in the package")
            tar.extractall(extract, filter="data")
        top = os.listdir(extract)
        check(len(top) == 1, f"the package has {len(top)} top-level folders")
        v1 = os.path.join(extract, top[0])
        boot = os.path.join(v1, "zamin-release")  # from here on: the packaged tool, not the build tree's
        manifest = json.load(open(os.path.join(v1, "release-manifest.json")))
        listed = {f["Path"] for f in manifest["Files"]}
        on_disk = set()
        for base, _, files in os.walk(v1):
            for f in files:
                on_disk.add(os.path.relpath(os.path.join(base, f), v1))
        check(on_disk - listed == {"release-manifest.json", "release-manifest.sig"}, f"files outside the manifest: {sorted(on_disk - listed)[:5]}")
        check(listed <= on_disk, f"manifest files missing: {sorted(listed - on_disk)[:5]}")
        for need in ("ZaminEditor", "ZaminPlayer", "libZamin.so", "zamin-release", "LICENSE", "THIRD_PARTY_LICENSES",
                     "Resources/fonts/Inter-Regular.ttf", "Projects/Brookside2D/Brookside2D.zproject"):
            check(need in listed, f"{need} is not in the package")
        check(not any(p.startswith(("include/", "lib/")) for p in listed), "vendor headers / libraries leaked into the package")
        check("libsodium" in open(os.path.join(v1, "THIRD_PARTY_LICENSES")).read(), "THIRD_PARTY_LICENSES lacks libsodium")
        version = manifest["Version"]
        for prog in ("ZaminEditor", "ZaminPlayer", "libZamin.so"):
            _, dyn = run(["readelf", "-d", os.path.join(v1, prog)])
            check("[$ORIGIN]" in dyn and ROOT not in dyn and build not in dyn, f"{prog}: RUNPATH is not $ORIGIN only")

        # ---- 3. verify
        code, out = run([boot, "verify", "--key", release_pub, package], env=env)
        check("OK" in out, f"verify of the package: {out}")
        code, out = run([boot, "verify", "--key", attacker_pub, package], expect=1, env=env)
        check("not trusted" in out, f"verify with the wrong key: {out}")

        # ---- 4. install v1, update to v2
        root = os.path.join(work, "root")
        code, out = run([boot, "install", "--root", root, "--trust", release_pub, package], env=env)
        check(current_version(root) == version, f"after install current is {current_version(root)}: {out}")
        v2 = os.path.join(work, "v2", "Zamin-v2")
        shutil.copytree(v1, v2, symlinks=True)
        with open(os.path.join(v2, "Resources", "release-note.txt"), "w") as f:
            f.write("v2\n")
        run([boot, "manifest", v2, "--version", "0.9.2"], env=env)
        run([boot, "sign", "--key", os.path.join(keys, "release.key"), v2], env=env)
        v2_archive = os.path.join(work, "Zamin-0.9.2.tar.gz")
        make_tar(v2, v2_archive)
        code, out = run([boot, "update", "--root", root, v2_archive], env=env)
        check(current_version(root) == "0.9.2" and f"updated {version} -> 0.9.2" in out, f"update to v2: {out}")
        check(os.path.basename(os.readlink(os.path.join(root, "previous"))) == version, "previous is not v1 after the update")

        # ---- 5. refused packages
        def refused(folder, why, needle):
            code, out = run([boot, "update", "--root", root, folder], expect=1, env=env)
            check("REFUSED" in out and needle in out, f"{why}: not refused for '{needle}': {out}")
            check(current_version(root) == "0.9.2", f"{why}: current changed to {current_version(root)}")
            check(not os.path.exists(os.path.join(root, "versions", "0.9.3")), f"{why}: left versions/0.9.3 behind")

        v3 = os.path.join(work, "v3", "Zamin-v3")
        shutil.copytree(v2, v3, symlinks=True)
        run([boot, "manifest", v3, "--version", "0.9.3"], env=env)
        run([boot, "sign", "--key", os.path.join(keys, "release.key"), v3], env=env)
        with open(os.path.join(v3, "Resources", "release-note.txt"), "a") as f:
            f.write("tampered\n")
        refused(v3, "tampered", "changed: Resources/release-note.txt")
        tampered_archive = os.path.join(work, "tampered.tar.gz")
        make_tar(v3, tampered_archive)
        refused(tampered_archive, "tampered archive", "changed: Resources/release-note.txt")
        run([boot, "manifest", v3, "--version", "0.9.3"], env=env)  # a new manifest drops the signature
        refused(v3, "unsigned", "not signed")
        run([boot, "sign", "--key", os.path.join(keys, "attacker.key"), v3], env=env)
        refused(v3, "attacker-signed", "not trusted")
        run([boot, "sign", "--key", os.path.join(keys, "release.key"), v3], env=env)
        os.symlink("/etc/passwd", os.path.join(v3, "Resources", "escape"))
        refused(v3, "symbolic link", "symbolic link")
        os.remove(os.path.join(v3, "Resources", "escape"))

        # ---- 6. a signed v4 that does not start: automatic rollback
        v4 = os.path.join(work, "v4", "Zamin-v4")
        shutil.copytree(v2, v4, symlinks=True)
        with open(os.path.join(v4, "ZaminPlayer"), "w") as f:
            f.write("#!/bin/sh\necho 'broken build' >&2\nexit 3\n")
        os.chmod(os.path.join(v4, "ZaminPlayer"), 0o755)
        run([boot, "manifest", v4, "--version", "0.9.4"], env=env)
        run([boot, "sign", "--key", os.path.join(keys, "release.key"), v4], env=env)
        code, out = run([boot, "update", "--root", root, v4], expect=1, env=env)
        check("ROLLED BACK" in out and "health check" in out, f"broken v4: {out}")
        check(current_version(root) == "0.9.2", f"after the failed v4 current is {current_version(root)}")
        check(os.path.basename(os.readlink(os.path.join(root, "previous"))) == version, "the failed update lost previous")
        failed = [d for d in os.listdir(os.path.join(root, "versions")) if d.startswith("0.9.4.failed-")]
        check(len(failed) == 1, f"the failed version is not kept aside: {os.listdir(os.path.join(root, 'versions'))}")
        log = open(os.path.join(root, "install.log")).read()
        check("broken build" in log or "exit" in log, "install.log does not show the failed health check")

        # ---- 7. explicit rollback and back
        code, out = run([boot, "rollback", "--root", root], env=env)
        check(current_version(root) == version and f"rolled back 0.9.2 -> {version}" in out, f"rollback: {out}")
        code, out = run([boot, "rollback", "--root", root], env=env)
        check(current_version(root) == "0.9.2", f"second rollback (back to v2): {out}")
        run([boot, "verify-installed", "--root", root], env=env)
        code, out = run([boot, "status", "--root", root, "--json"], env=env)
        try:
            status = json.loads(out[out.index("{"):])
            check(status["Current"] == "0.9.2" and status["Previous"] == version, f"status: {status}")
            check(any(v["Failed"] for v in status["Versions"]), "status does not list the failed version")
            check(len(status["TrustedKeys"]) == 1, "status: trusted keys")
        except (ValueError, KeyError) as e:
            check(False, f"status --json: {e}: {out}")
        # a damaged installed file is found
        with open(os.path.join(root, "versions", "0.9.2", "LICENSE"), "a") as f:
            f.write("x")
        code, out = run([boot, "verify-installed", "--root", root], expect=1, env=env)
        check("changed: LICENSE" in out, f"verify-installed missed a changed file: {out}")
        code, out = run([os.path.join(root, "bin", "zamin-player"), "--version"], env=env)
        check("Zamin" in out, f"bin/zamin-player --version: {out}")
        code, out = run([os.path.join(root, "bin", "zamin-release"), "version"], env=env)
        check(version in out, f"bin/zamin-release version: {out}")
        # usage errors are exit code 2
        run([boot, "install"], expect=2, env=env)
    finally:
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"{len(problems)} problem(s)")
        return 1
    print("release package: signed package, verify, install, update, refusals, automatic and explicit rollback all OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
