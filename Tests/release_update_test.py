#!/usr/bin/env python3
"""Update feeds (docs/Release.md#update-feeds), end to end with zamin-release and a local HTTP server started here
(Python's http.server on 127.0.0.1 - nothing leaves the computer):

  1. small signed packages 0.1.0 ... 0.4.0 (each with 2 MB of data, so a download can be cut in the middle), throw-away
     keys made in a temp folder; 0.1.0 installed from its file;
  2. a signed feed offering 0.2.0: check-update says "update available", set-feed remembers the URL (through an HTTP
     redirect), update downloads, checks and installs it; a second update is "already up to date";
  3. refused, nothing changed: a feed signed by a wrong key, a feed changed after signing, a feed without a signature, a
     downgrade (accepted with --allow-downgrade: the installed version is switched to), a replayed older feed (serial),
     a feed that needs a newer updater;
  4. a download cut off once: the next request continues it (HTTP Range) and the update succeeds;
  5. a download cut off every time: refused after the attempts, the partial file kept; once the server is fixed the
     update continues that partial file;
  6. a download whose bytes differ from the feed's SHA-256: refused (downloaded twice), nothing installed;
  7. a signed release whose health check fails: installed, rolled back by itself (the v1 health check).

    Tests/release_update_test.py --build build [--keep]
"""
import argparse
import http.server
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
problems = []


def check(condition, message, ok=None):
    if not condition:
        problems.append(message)
        print("  [FAIL] " + message, flush=True)
    elif ok:
        print("  [OK]   " + ok, flush=True)
    return condition


def run(args, expect=0, env=None):
    p = subprocess.run([str(a) for a in args], capture_output=True, text=True, env=env, timeout=300)
    out = p.stdout + p.stderr
    if expect is not None and p.returncode != expect:
        check(False, f"{' '.join(map(str, args[1:3]))}... exited {p.returncode}, expected {expect}:\n{out[-2500:]}")
    return p.returncode, out


# ------------------------------------------------------------------------------------------------- the HTTP server
class Server:
    """Serves a folder; per-path behaviour: 'cut-once' (the first GET sends half and closes), 'cut-always' (every
    response stops after 256 KiB), 'corrupt' (one byte changed); Range requests are answered with 206."""

    def __init__(self, folder):
        self.folder = folder
        self.modes = {}
        self.log = []
        self.redirects = {}
        server = self

        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def do_GET(self):
                path = self.path.split("?")[0]
                rng = self.headers.get("Range", "")
                server.log.append((path, rng))
                if path in server.redirects:
                    self.send_response(302)
                    self.send_header("Location", server.redirects[path])
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                file = os.path.join(server.folder, path.lstrip("/"))
                if not os.path.isfile(file):
                    self.send_error(404)
                    return
                data = open(file, "rb").read()
                mode = server.modes.get(path, "")
                if mode == "corrupt":
                    data = data[:1000] + bytes([data[1000] ^ 0xFF]) + data[1001:]
                start = 0
                if rng.startswith("bytes=") and rng.endswith("-"):
                    start = int(rng[6:-1])
                    if start >= len(data):
                        self.send_response(416)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    self.send_response(206)
                    self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
                else:
                    self.send_response(200)
                body = data[start:]
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Connection", "close")
                self.end_headers()
                if mode == "cut-once":
                    server.modes[path] = ""
                    self.wfile.write(body[: len(body) // 2])
                elif mode == "cut-always":
                    self.wfile.write(body[: 256 * 1024])
                else:
                    self.wfile.write(body)
                self.wfile.flush()
                self.close_connection = True

        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.httpd.server_address[1]}"
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

    def stop(self):
        self.httpd.shutdown()


# ------------------------------------------------------------------------------------------------------- packages
def make_package(work, tool, key, version, broken=False):
    folder = os.path.join(work, "packages", f"Zamin-{version}")
    os.makedirs(os.path.join(folder, "Resources"))
    with open(os.path.join(folder, "ZaminPlayer"), "w") as f:
        f.write(f"#!/bin/sh\necho 'Zamin Engine {version}'\n" + ("echo 'broken build' >&2\nexit 3\n" if broken else "exit 0\n"))
    os.chmod(os.path.join(folder, "ZaminPlayer"), 0o755)
    with open(os.path.join(folder, "Resources", "data.bin"), "wb") as f:
        f.write(os.urandom(2 * 1024 * 1024))  # does not compress: the archive is about 2 MB
    run([tool, "manifest", folder, "--version", version])
    run([tool, "sign", "--key", key, folder])
    archive = os.path.join(work, "site", "stable", f"Zamin-{version}-linux-x86_64.tar.gz")
    os.makedirs(os.path.dirname(archive), exist_ok=True)
    with tarfile.open(archive, "w:gz", compresslevel=1) as tar:
        tar.add(folder, arcname=os.path.basename(folder))
    return archive


def current(root):
    link = os.path.join(root, "current")
    return os.path.basename(os.readlink(link)) if os.path.islink(link) else ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=os.path.join(ROOT, "build"))
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    tool = os.path.join(os.path.abspath(args.build), "bin", "zamin-release")
    work = tempfile.mkdtemp(prefix="zamin-release-update-")
    os.environ["HOME"] = os.path.join(work, "home")
    os.makedirs(os.environ["HOME"])
    os.environ.pop("ZAMIN_UPDATE_FEED", None)
    server = None
    try:
        keys = os.path.join(work, "keys")
        run([tool, "keygen", os.path.join(keys, "release")])
        run([tool, "keygen", os.path.join(keys, "attacker")])
        key, attacker = os.path.join(keys, "release.key"), os.path.join(keys, "attacker.key")
        site = os.path.join(work, "site")
        stable = os.path.join(site, "stable")
        packages = {v: make_package(work, tool, key, v, broken=(v == "0.4.0")) for v in ("0.1.0", "0.2.0", "0.3.0", "0.3.1", "0.3.2", "0.4.0")}
        server = Server(site)
        feed_url = server.url + "/stable/feed.json"
        root = os.path.join(work, "root")

        def feed(serial, versions, signer=key, extra=None):
            out = os.path.join(stable, "feed.json")
            run([tool, "feed", "create", "--key", signer, "--out", out, "--channel", "stable", "--serial", serial,
                 "--notes", "test release"] + (extra or []) + [packages[v] for v in versions])
            return out

        # ---- 1. the first install, from a file
        code, out = run([tool, "install", "--root", root, "--trust", os.path.join(keys, "release.pub"), packages["0.1.0"]])
        check(current(root) == "0.1.0", f"install 0.1.0: {out}", "0.1.0 installed from its file")

        # ---- 2. a feed with 0.2.0
        feed_file = feed(1, ["0.1.0", "0.2.0"])
        j = json.load(open(feed_file))
        check(j["Releases"][1]["Url"] == "Zamin-0.2.0-linux-x86_64.tar.gz" and len(j["Releases"][1]["Sha256"]) == 64 and
              j["Releases"][1]["Size"] == os.path.getsize(packages["0.2.0"]), f"feed entries: {j['Releases']}",
              "feed create: versions, relative URLs, sizes and SHA-256 from the packages")
        check(os.path.exists(feed_file + ".sig"), "no feed.json.sig")
        code, out = run([tool, "check-update", "--root", root, "--feed", feed_url, "--json"])
        try:
            c = json.loads(out[out.index("{"):])
            check(c["Ok"] and c["Available"] and c["Newest"] == "0.2.0" and c["Current"] == "0.1.0", f"check-update: {c}",
                  "check-update: " + c["Message"])
        except (ValueError, KeyError) as e:
            check(False, f"check-update --json: {e}: {out}")
        server.redirects["/latest/feed.json"] = "/stable/feed.json"
        server.redirects["/latest/feed.json.sig"] = "/stable/feed.json.sig"
        run([tool, "set-feed", "--root", root, server.url + "/latest/feed.json"])
        code, out = run([tool, "status", "--root", root])
        check("update feed: " + server.url + "/latest/feed.json" in out, f"status does not show the feed: {out}", "set-feed: status shows the feed")
        code, out = run([tool, "update", "--root", root])
        check(current(root) == "0.2.0" and "updated 0.1.0 -> 0.2.0" in out, f"update from the feed: {out}",
              "update (configured feed, through a redirect): 0.1.0 -> 0.2.0")
        check(not os.listdir(os.path.join(root, "downloads")), f"downloads left behind: {os.listdir(os.path.join(root, 'downloads'))}")
        code, out = run([tool, "update", "--root", root, "--feed", feed_url])
        check("already up to date" in out and current(root) == "0.2.0", f"second update: {out}", "a second update: already up to date")
        run([tool, "set-feed", "--root", root, feed_url])

        def refused(why, needle, extra=None, expect_current="0.2.0"):
            code, out = run([tool, "update", "--root", root] + (extra or []), expect=1)
            check("REFUSED" in out and needle in out and current(root) == expect_current,
                  f"{why}: not refused with '{needle}' (current {current(root)}): {out}", f"refused, {why}: " + needle)
            return out

        # ---- 3. refusals
        feed(2, ["0.3.0"], signer=attacker)
        refused("a feed signed by a wrong key", "signed by a key that is not trusted")
        code, out = run([tool, "check-update", "--root", root], expect=1)
        check("not trusted" in out, f"check-update with the wrong key: {out}")
        feed_file = feed(2, ["0.3.0"])
        text = open(feed_file).read().replace('"stable"', '"stab1e"')
        open(feed_file, "w").write(text)
        refused("a feed changed after signing", "does not match")
        os.remove(feed_file + ".sig")
        refused("a feed without a signature", "no signature")
        check(not os.path.exists(os.path.join(root, "versions", "0.3.0")), "a refused feed installed 0.3.0")

        feed(3, ["0.1.0"])
        refused("a downgrade", "refusing to downgrade from 0.2.0 to 0.1.0")
        code, out = run([tool, "update", "--root", root, "--allow-downgrade"])
        check(current(root) == "0.1.0" and "switched 0.2.0 -> 0.1.0" in out, f"--allow-downgrade: {out}",
              "--allow-downgrade: the installed 0.1.0 is switched to (verified)")
        feed(1, ["0.2.0"])
        refused("a replayed older feed", "older than the one used last", expect_current="0.1.0")
        feed(4, ["0.2.0"], extra=["--minimum-updater", "99.0"])
        refused("a feed that needs a newer updater", "older than the feed needs", expect_current="0.1.0")
        feed(4, ["0.2.0"])
        code, out = run([tool, "update", "--root", root])
        check(current(root) == "0.2.0", f"back to 0.2.0: {out}")

        # ---- 4. cut off once: resumed
        feed(5, ["0.3.0"])
        name = "/stable/Zamin-0.3.0-linux-x86_64.tar.gz"
        server.modes[name] = "cut-once"
        server.log.clear()
        code, out = run([tool, "update", "--root", root])
        ranges = [r for p, r in server.log if p == name and r]
        check(current(root) == "0.3.0" and ranges and "continued a cut-off transfer" in out, f"cut-off download: {out} {server.log}",
              f"a download cut off in the middle was continued ({ranges[0] if ranges else '-'}) and installed")

        # ---- 5. cut off every time: refused, then resumed from the partial file
        feed(6, ["0.3.1"])
        name = "/stable/Zamin-0.3.1-linux-x86_64.tar.gz"
        server.modes[name] = "cut-always"
        out = refused("a download cut off every time", "cannot download 0.3.1", extra=["--attempts", "3"], expect_current="0.3.0")
        part = os.path.join(root, "downloads", "Zamin-0.3.1-linux-x86_64.tar.gz.part")
        kept = os.path.getsize(part) if os.path.exists(part) else 0
        check(kept == 3 * 256 * 1024, f"the partial download: {kept} bytes", f"the partial file is kept ({kept} bytes after 3 cut-off attempts)")
        server.modes[name] = ""
        server.log.clear()
        code, out = run([tool, "update", "--root", root])
        ranges = [r for p, r in server.log if p == name]
        check(current(root) == "0.3.1" and ranges and ranges[0] == f"bytes={kept}-", f"resume after the fix: {out} {server.log}",
              f"after the fix the update continued the partial file ({ranges[0] if ranges else '-'})")

        # ---- 6. corrupt bytes
        feed(7, ["0.3.2"])
        name = "/stable/Zamin-0.3.2-linux-x86_64.tar.gz"
        server.modes[name] = "corrupt"
        server.log.clear()
        refused("a download that does not match the feed's SHA-256", "SHA-256 differs", expect_current="0.3.1")
        check(len([p for p, _ in server.log if p == name]) == 2, f"corrupt download requests: {server.log}", "the corrupt download was fetched twice, then refused")
        check(not os.path.exists(os.path.join(root, "versions", "0.3.2")), "a corrupt download was installed")
        server.modes[name] = ""

        # ---- 7. a release whose health check fails
        feed(8, ["0.4.0"])
        code, out = run([tool, "update", "--root", root], expect=1)
        failed = [d for d in os.listdir(os.path.join(root, "versions")) if d.startswith("0.4.0.failed-")]
        check("ROLLED BACK" in out and current(root) == "0.3.1" and failed, f"broken 0.4.0: {out}",
              "0.4.0 failed its health check and was rolled back to 0.3.1 by itself")
        log = open(os.path.join(root, "install.log")).read()
        check("REFUSED update from feed" in log and "ROLLBACK 0.4.0" in log, "install.log lacks the feed refusals / the rollback")
        check(all(r.startswith("bytes=") or r == "" for _, r in server.log), "unexpected requests")
    finally:
        if server:
            server.stop()
        if args.keep:
            print("kept " + work)
        else:
            shutil.rmtree(work, ignore_errors=True)
    if problems:
        print(f"release update: {len(problems)} problem(s)")
        return 1
    print("release update: feed, refusals, resumed downloads, corrupt download, rollback all OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
