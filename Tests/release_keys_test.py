#!/usr/bin/env python3
"""Key rotation and revocation (docs/Release.md#key-rotation-and-revocation), end to end with zamin-release:

  1. keys A (the first release key), B (its successor), C (B's successor), X (an attacker's) in a temp folder;
     0.1.0 signed by A installed with --trust A.pub;
  2. 0.2.0 signed by B: refused while B is unknown; a rotation statement A -> B (signed by A) is added to the trust
     store; now 0.2.0 is accepted;
  3. forged rotation statements refused: one made by X that claims to come from A, B's statement with X's key swapped
     in, one signed by X under its own name;
  4. a revocation list (serial 1, signed by B) revokes A: a package signed by A is refused ("revoked"), so is the
     rollback to 0.1.0 (signed by A), `verify --keys-dir` of the trust store, a rotation statement signed by A and
     trusting A.pub again with --trust;
  5. revocation lists only grow: the same serial again changes nothing, an older serial is refused;
  6. a feed (a local file) signed by the new key C carries the rotation B -> C: check-update accepts it, update
     installs 0.3.0 (signed by C) and keeps C in the trust store.

    Tests/release_keys_test.py --build build [--keep]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tarfile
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


def run(args, expect=0):
    p = subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=300)
    out = p.stdout + p.stderr
    if expect is not None and p.returncode != expect:
        check(False, f"{' '.join(map(str, args[1:3]))}... exited {p.returncode}, expected {expect}:\n{out[-2500:]}")
    return p.returncode, out


def key_id(pub):
    return [line.split()[1] for line in open(pub) if line.startswith("id ")][0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    tool = os.path.join(os.path.abspath(args.build), "bin", "zamin-release")
    work = tempfile.mkdtemp(prefix="zamin-release-keys-")
    os.environ["HOME"] = os.path.join(work, "home")
    os.makedirs(os.environ["HOME"])
    os.environ.pop("ZAMIN_UPDATE_FEED", None)
    try:
        keys = os.path.join(work, "keys")
        for name in ("A", "B", "C", "X", "X2"):
            run([tool, "keygen", os.path.join(keys, name)])
        k = {name: os.path.join(keys, name) for name in ("A", "B", "C", "X", "X2")}
        ids = {name: key_id(path + ".pub") for name, path in k.items()}

        def package(version, signer):
            folder = os.path.join(work, "packages", version)
            os.makedirs(folder)
            with open(os.path.join(folder, "ZaminPlayer"), "w") as f:
                f.write(f"#!/bin/sh\necho 'Zamin Engine {version}'\n")
            os.chmod(os.path.join(folder, "ZaminPlayer"), 0o755)
            run([tool, "manifest", folder, "--version", version])
            run([tool, "sign", "--key", k[signer] + ".key", folder])
            return folder

        root = os.path.join(work, "root")
        trust = os.path.join(root, "trusted-keys")

        # ---- 1.
        run([tool, "install", "--root", root, "--trust", k["A"] + ".pub", package("0.1.0", "A")])
        v2 = package("0.2.0", "B")

        # ---- 2. rotation A -> B
        code, out = run([tool, "update", "--root", root, v2], expect=1)
        check("not trusted" in out, f"0.2.0 (B) before the rotation: {out}", "0.2.0 signed by B is refused while B is unknown")
        rotation = os.path.join(work, "rotation-A-B.json")
        run([tool, "rotate-key", "--old", k["A"] + ".key", "--new", k["B"] + ".pub", "--out", rotation, "--reason", "yearly rotation"])
        statement = json.load(open(rotation))
        check(statement["Statement"]["OldKey"] == ids["A"] and statement["Statement"]["NewKey"] == ids["B"] and
              statement["Signatures"][0]["Key"] == ids["A"], f"rotation statement: {statement}")
        code, out = run([tool, "trust", "--root", root, "add-rotation", rotation])
        check("trusted the new key " + ids["B"] in out and os.path.exists(os.path.join(trust, ids["B"] + ".pub")) and
              os.path.exists(os.path.join(trust, "rotations", ids["B"] + ".json")), f"add-rotation: {out}", "the rotation A -> B is accepted: " + out.strip())
        code, out = run([tool, "update", "--root", root, v2])
        check("updated 0.1.0 -> 0.2.0" in out, f"0.2.0 after the rotation: {out}", "the package signed by the rotated-in key B is accepted")

        # ---- 3. forged statements
        def forged(why, statement_json, needle):
            path = os.path.join(work, "forged.json")
            json.dump(statement_json, open(path, "w"))
            code, out = run([tool, "trust", "--root", root, "add-rotation", path], expect=1)
            check("REFUSED" in out and needle in out, f"{why}: {out}", f"forged rotation refused ({why}): {out.strip()[9:]}")

        x_rotation = os.path.join(work, "rotation-X.json")
        run([tool, "rotate-key", "--old", k["X"] + ".key", "--new", k["X2"] + ".pub", "--out", x_rotation])
        x = json.load(open(x_rotation))
        claim = json.loads(json.dumps(x))
        claim["Statement"]["OldKey"] = ids["A"]
        claim["Signatures"][0]["Key"] = ids["A"]
        forged("made by X, claims to come from A", claim, "does not match")
        swapped = json.loads(json.dumps(statement))
        x2_key = [line.split()[1] for line in open(k["X2"] + ".pub") if line.startswith("ed25519 ")][0]
        swapped["Statement"]["NewKey"] = ids["X2"]
        swapped["Statement"]["NewPublicKey"] = x2_key
        forged("A's statement with another new key swapped in", swapped, "does not match")
        forged("signed by X under its own name", x, "not trusted")
        check(not os.path.exists(os.path.join(trust, ids["X2"] + ".pub")), "a forged statement added a key")

        # ---- 4. revoke A
        revocations = os.path.join(work, "revocations-1.json")
        run([tool, "revoke-keys", "--key", k["B"] + ".key", "--serial", "1", "--out", revocations, f"{ids['A']}=compromised"])
        code, out = run([tool, "trust", "--root", root, "revoke", revocations])
        check("revoked " + ids["A"] in out, f"revoke: {out}", "revocation list 1 (signed by B) revokes A")
        code, out = run([tool, "trust", "--root", root, "list"])
        check(f"key {ids['A']}  REVOKED: compromised" in out and f"key {ids['B']}  trusted" in out, f"trust list: {out}")
        code, out = run([tool, "update", "--root", root, package("0.2.1", "A")], expect=1)
        check("signed by the revoked key " + ids["A"] in out, f"a package signed by A after the revocation: {out}",
              "a package signed by the revoked key A is refused")
        code, out = run([tool, "rollback", "--root", root], expect=1)
        check("REFUSED" in out and "revoked" in out, f"rollback to 0.1.0 (signed by A): {out}", "the rollback to 0.1.0 (signed by A) is refused")
        code, out = run([tool, "verify", "--keys-dir", trust, os.path.join(root, "versions", "0.1.0")], expect=1)
        check("revoked" in out, f"verify --keys-dir of 0.1.0: {out}", "verify --keys-dir refuses 0.1.0")
        run([tool, "verify-installed", "--root", root])
        a_rotation = os.path.join(work, "rotation-A-X.json")
        run([tool, "rotate-key", "--old", k["A"] + ".key", "--new", k["X"] + ".pub", "--out", a_rotation])
        code, out = run([tool, "trust", "--root", root, "add-rotation", a_rotation], expect=1)
        check("revoked" in out, f"a rotation signed by the revoked A: {out}", "a rotation statement signed by the revoked key A is refused")
        code, out = run([tool, "install", "--root", root, "--trust", k["A"] + ".pub", package("0.2.2", "A")], expect=1)
        check("is revoked" in out, f"--trust A.pub again: {out}", "trusting the revoked key again with --trust is refused")

        # ---- 5. serials
        code, out = run([tool, "trust", "--root", root, "revoke", revocations])
        check("already applied" in out, f"the same list again: {out}", "the same revocation list again: no change")
        second = os.path.join(work, "revocations-2.json")
        run([tool, "revoke-keys", "--key", k["B"] + ".key", "--serial", "2", "--out", second, f"{ids['X']}=attacker"])
        run([tool, "trust", "--root", root, "revoke", second])
        older = os.path.join(work, "revocations-1b.json")
        run([tool, "revoke-keys", "--key", k["B"] + ".key", "--serial", "1", "--out", older, f"{ids['X2']}=other"])
        code, out = run([tool, "trust", "--root", root, "revoke", older], expect=1)
        check("older" in out, f"an older serial: {out}", "an older revocation list (serial 1 after 2) is refused")
        code, out = run([tool, "status", "--root", root, "--json"])
        status = json.loads(out[out.index("{"):])
        check(set(status["RevokedKeys"]) == {ids["A"], ids["X"]} and status["TrustedKeys"] == [ids["B"]], f"status: {status}",
              "status: trusted B; revoked A and X")

        # ---- 6. a feed signed by C that carries the rotation B -> C
        site = os.path.join(work, "site")
        os.makedirs(site)
        v3 = package("0.3.0", "C")
        archive = os.path.join(site, "Zamin-0.3.0-linux-x86_64.tar.gz")
        with tarfile.open(archive, "w:gz") as tar:
            tar.add(v3, arcname="Zamin-0.3.0")
        rotation_bc = os.path.join(work, "rotation-B-C.json")
        run([tool, "rotate-key", "--old", k["B"] + ".key", "--new", k["C"] + ".pub", "--out", rotation_bc])
        feed = os.path.join(site, "feed.json")
        run([tool, "feed", "create", "--key", k["C"] + ".key", "--out", feed, "--serial", "10", "--rotation", rotation_bc, archive])
        code, out = run([tool, "check-update", "--root", root, "--feed", feed])
        check("trusted the new key " + ids["C"] in out and "update available: 0.3.0" in out, f"check-update (C): {out}",
              "check-update applies the feed's rotation B -> C, then accepts the feed signed by C")
        check(not os.path.exists(os.path.join(trust, ids["C"] + ".pub")), "check-update wrote to the trust store")
        code, out = run([tool, "update", "--root", root, "--feed", feed])
        check("updated 0.2.0 -> 0.3.0" in out and os.path.exists(os.path.join(trust, ids["C"] + ".pub")), f"update (C): {out}",
              "update installs 0.3.0 (signed by C) and keeps C in the trust store")
        run([tool, "feed", "create", "--key", k["X"] + ".key", "--out", feed, "--serial", "11", "--rotation", x_rotation, archive])
        code, out = run([tool, "check-update", "--root", root, "--feed", feed], expect=1)
        check("revoked" in out, f"a feed signed by the revoked X: {out}", "a feed signed by the revoked key X is refused")
    finally:
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"release keys: {len(problems)} problem(s)")
        return 1
    print("release keys: rotation, forged statements, revocation and the feed's rotation all OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
