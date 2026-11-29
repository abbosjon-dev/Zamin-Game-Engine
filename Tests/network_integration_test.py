#!/usr/bin/env python3
"""The networking integration test (ctest: NetworkIntegration; docs/Networking.md, docs/Testing.md).

A real dedicated server and two headless bot clients of Projects/NetArena run as separate ZaminPlayer processes on
localhost, every side's packets through the link conditioner (latency 50 +- 10 ms each way: about 100 +- 20 ms of
round trip, 5% loss each way). The game starts in the Lobby; once both clients are in, the server loads the Arena on
every side (a networked scene change: generation 1) and every 9 s a new round (the Arena again: generation 2, 3 ...).
The bots collect coins (a server RPC the server checks; the server multicasts a burst
effect back). Midway one client is killed with SIGKILL and started again with its saved session file: it must resume
its session (the same client id, its player and score kept). The session is encrypted (transport version 2): the
server has an identity key file and a password, the clients pin its public key (--server-key <server.pub>) and give
the password; two more clients are refused - one with the wrong password, one pinning another key. Checks:

  - every process exits 0, no crash, no ERROR line;
  - state agreement: the server and both clients log the server's state every 30 ticks (ZAMIN_NET_STATE_LOG): every
    tick logged on more than one side has byte-identical state on all of them (positions, owners, scores), at least
    20 such ticks;
  - RPC effects: coins were collected (server), and the multicast bursts reached both clients;
  - the graph: the replicated Joins counter's Event.Rep ran on the clients (BLUEPRINT_NET joins=...);
  - reconnect: the restarted client resumed the same client id;
  - lag compensation: the bots fire hitscan shots at each other (a server RPC); the server checks each against the
    players where the shooter saw them (rewound by its view: the round trip plus the interpolation delay, capped at
    300 ms) and logs the verdict next to the uncompensated one: at least one compensated hit that would have missed
    without compensation, and the rewind times in summary.json;
  - scene changes: the server told both clients of the Arena (generation 1) and each loaded it and said it was ready
    (the time from "load" to "ready" is in summary.json), the rounds changed the scene again on every side, and the
    killed client - restarted in the Lobby, its start scene - was told the server's current scene and loaded it;
  - RTT 60..250 ms and a bandwidth figure per client are reported (summary.json);
  - security: the server says its packets are encrypted and names the key the clients pinned; the wrong password and
    the wrong pinned key are refused with their reasons (exit code 4).

    Tests/network_integration_test.py [--build build] [--out <dir>] [--seconds 30]
Exit code 0 when every check holds, 1 otherwise, 2 when the player or the sample module is missing.
"""
import argparse
import json
import os
import re
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJECT = os.path.join(ROOT, "Projects", "NetArena")


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--build", default=os.environ.get("ZAMIN_BUILD_DIR", os.path.join(ROOT, "build")))
    parser.add_argument("--out", default=None)
    parser.add_argument("--seconds", type=float, default=30.0)
    args = parser.parse_args()
    player = os.path.join(args.build, "bin", "ZaminPlayer")
    if not os.path.isfile(player) or not os.path.isfile(os.path.join(PROJECT, "Binaries", "libNetArena.so")):
        print("SKIP-ERROR: ZaminPlayer or libNetArena.so missing (build the engine with the samples)")
        return 2
    out = os.path.abspath(args.out or os.path.join(args.build, "NetworkIntegration"))
    os.makedirs(out, exist_ok=True)
    for name in os.listdir(out):
        if name.endswith((".log", ".json", ".session")):
            os.remove(os.path.join(out, name))
    home = os.path.join(out, "home")
    os.makedirs(home, exist_ok=True)
    env = dict(os.environ, HOME=home, ZAMIN_NET_STATE_LOG="30", NETARENA_ROUND_SECONDS="9")
    port = free_port()
    seconds = args.seconds
    conditioner = "latency=50,jitter=10,loss=5"
    procs = {}

    def start(name, extra, quit_after):
        log = open(os.path.join(out, f"{name}.log"), "w")
        cmd = [player, PROJECT, "--no-log-file", "--no-crash-dialog", "--quit-after", str(quit_after),
               "--net-report", os.path.join(out, f"{name}.json")] + extra
        procs[name] = (subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=out), log)
        return procs[name][0]

    identity = os.path.join(out, "server.key")
    public = os.path.join(out, "server.pub")
    password = os.path.join(out, "password")
    for name in (identity, public):
        if os.path.exists(name):
            os.remove(name)
    with open(password, "w") as f:
        f.write("arena night\n")

    def client(name, seed, quit_after, security=None):
        return start(name, ["--headless", "--connect", f"127.0.0.1:{port}", "--net-bot",
                            "--net-conditioner", f"{conditioner},seed={seed}",
                            "--net-session-file", os.path.join(out, f"{name[0]}.session")] +
                     (security if security is not None else ["--server-key", public, "--password-file", password]), quit_after)

    began = time.time()
    start("server", ["--server", "--port", str(port), "--net-conditioner", f"{conditioner},seed=1",
                     "--server-identity", identity, "--password-file", password], seconds + 8)
    until = time.time() + 20
    while not os.path.exists(public) and time.time() < until:
        time.sleep(0.2)
    time.sleep(0.5)
    client("A", 11, seconds)
    client("B1", 22, seconds)
    # Midway: B is killed (no goodbye) and comes back with its session file.
    time.sleep(seconds * 0.4)
    procs["B1"][0].send_signal(signal.SIGKILL)
    procs["B1"][0].wait()
    time.sleep(2.0)
    client("B2", 23, seconds * 0.5)
    # Refused: the wrong password; a client that pins another server's key (as a man in the middle would show).
    client("WrongPassword", 31, 10, ["--server-key", public, "--password", "not the password"])
    client("WrongKey", 32, 10, ["--server-key", "ab" * 32, "--password-file", password])
    codes = {}
    for name, (proc, log) in list(procs.items()):
        try:
            codes[name] = proc.wait(timeout=seconds + 30)
        except subprocess.TimeoutExpired:
            proc.kill()
            codes[name] = "timeout"
        log.close()
    elapsed = time.time() - began

    logs = {name: open(os.path.join(out, f"{name}.log"), errors="replace").read() for name in procs}
    reports = {}
    for name in ("server", "A", "B2"):
        try:
            reports[name] = json.load(open(os.path.join(out, f"{name}.json")))
        except (OSError, ValueError):
            reports[name] = None
    results = []

    def check(description, ok, detail=""):
        results.append({"check": description, "ok": bool(ok), "detail": detail})
        print(f"  [{'PASS' if ok else 'FAIL'}] {description}{': ' + detail if detail else ''}")

    print(f"NetArena: server and 2 clients on 127.0.0.1:{port}, {conditioner} on every side, {elapsed:.0f} s")
    check("the server and the clients exit 0", all(codes[n] == 0 for n in ("server", "A", "B2")), str(codes))
    for name, text in logs.items():
        if name.startswith("Wrong"):
            continue
        bad = re.findall(r".*(?:ERROR|CRITICAL|CRASH).*", text)
        check(f"{name}: no error or crash in the log", not bad, bad[0][:160] if bad else "")
        check(f"{name}: the game's C++ module loaded", "Script module loaded: libNetArena.so" in text)

    # State agreement on the ticks logged by more than one side.
    states = {}
    for name in ("server", "A", "B1", "B2"):
        for m in re.finditer(r"NETSTATE tick=(\d+)(.*)", logs[name]):
            states.setdefault(int(m.group(1)), {})[name] = m.group(2).strip()
    common = {t: v for t, v in states.items() if "server" in v and len(v) >= 2}
    disagree = [t for t, v in common.items() if len(set(v.values())) != 1]
    check("state agreement: the same state on every side for the same tick", len(common) >= 20 and not disagree,
          f"{len(common)} ticks compared, {len(disagree)} differ" + (f" (first: {min(disagree)})" if disagree else ""))
    three = sum(1 for v in common.values() if {"server", "A"} <= set(v) and ("B1" in v or "B2" in v))
    check("state agreement includes ticks seen by all three", three >= 10, f"{three} ticks")

    collected = len(re.findall(r"NETARENA collect by client", logs["server"]))
    check("RPC: the server accepted Collect calls", collected >= 3, f"{collected} coins collected")
    for name in ("A", "B2"):
        bursts = len(re.findall(r"NETARENA burst #", logs[name]))
        check(f"RPC: {name} got the multicast bursts", bursts >= 1, f"{bursts} bursts")
    check("graph: the replicated Joins counter reached the clients (Event.Rep)", "BLUEPRINT_NET joins=" in logs["A"] and "BLUEPRINT_NET joins=" in logs["B2"])

    first = re.search(r"Connected to \S+ as client (\d+)", logs["B1"])
    again = re.search(r"Connected to \S+ as client (\d+) \(session resumed\)", logs["B2"])
    check("reconnect: the killed client resumed its session (same client id)", first and again and first.group(1) == again.group(1),
          f"{first.group(1) if first else '?'} -> {again.group(1) if again else 'no resume'}")
    if again and reports.get("B2"):
        mine = [e for e in reports["B2"]["Entities"] if e["Name"] == "Player" and str(e["Owner"]) == again.group(1)]
        check("reconnect: its player came back with it", len(mine) == 1, json.dumps(mine)[:120])

    # Networked scene changes: lobby -> arena with both clients, the rounds, the restarted client into the changed scene.
    told = re.search(r"Scene generation 1: Scenes/Arena.zscene - (\d+) client\(s\) told", logs["server"])
    check("scenes: the server loaded the Arena on every side once both clients were in the lobby", told and told.group(1) == "2",
          told.group(0) if told else "no scene change")
    loads = {}
    for name in ("A", "B1"):
        m = re.search(r"Scene generation 1 loaded \((\d+) ms since the server said so\)", logs[name])
        loads[name] = int(m.group(1)) if m else None
    check("scenes: both clients loaded generation 1 and said they were ready", all(v is not None for v in loads.values()) and
          len(re.findall(r"Client \d+ is ready for scene generation 1 ", logs["server"])) >= 2, str(loads))
    generations = [int(g) for g in re.findall(r"Scene generation (\d+) is in on the server", logs["server"])]
    rounds = [int(g) for g in re.findall(r"Scene generation (\d+) loaded", logs["A"])]
    check("scenes: the rounds changed the scene again on every side", len(generations) >= 2 and len(rounds) >= 2 and max(rounds) >= 2,
          f"server {generations}, A {rounds}")
    late = re.search(r"Loading the server's scene Scenes/Arena.zscene \(generation (\d+)\)", logs["B2"])
    check("scenes: the restarted client (in the Lobby at its start) was told the server's scene and loaded it",
          late is not None and re.search(r"Scene generation \d+ loaded", logs["B2"]) is not None, late.group(0) if late else "")
    check("scenes: no client was kicked for a slow load", "did not load scene generation" not in logs["server"])

    # Lag compensation: hitscan shots checked where the shooter saw the target.
    shots = re.findall(r"NETARENA shot by client \d+: (hit|miss)(?: client \d+)? \(rewound (\d+) ms(, capped)?(?:; without compensation: (hit|miss))?\)", logs["server"])
    saved = [s for s in shots if s[0] == "hit" and s[3] == "miss"]
    rewinds = [int(s[1]) for s in shots]
    check("lag compensation: a hit where the shooter saw the target that would have missed without compensation", len(saved) >= 1,
          f"{len(shots)} shots, {sum(1 for s in shots if s[0] == 'hit')} hits, {len(saved)} only with compensation; rewound "
          f"{min(rewinds) if rewinds else 0}-{max(rewinds) if rewinds else 0} ms")
    check("lag compensation: the rewinds are the view's lag (round trip + interpolation), at most the 300 ms cap",
          rewinds and 150 <= sorted(rewinds)[len(rewinds) // 2] <= 300 and max(rewinds) <= 300, f"median {sorted(rewinds)[len(rewinds) // 2] if rewinds else 0} ms")

    summary = {"Seconds": round(elapsed, 1), "Conditioner": conditioner, "Collected": collected, "ComparedTicks": len(common), "Clients": {},
               "SceneLoadMs": loads, "SceneGenerations": max(generations) if generations else 0,
               "Shots": len(shots), "Hits": sum(1 for s in shots if s[0] == "hit"), "HitsOnlyWithCompensation": len(saved),
               "RewindMsMedian": sorted(rewinds)[len(rewinds) // 2] if rewinds else 0}
    for name in ("A", "B2"):
        r = reports.get(name)
        if not r or "Connection" not in r:
            check(f"{name}: a report with its connection", False)
            continue
        c = r["Connection"]
        summary["Clients"][name] = {"RttMs": round(c["RttMs"], 1), "LossPercent": round(c["LossPercent"], 1),
                                     "DownKBps": round(c["ReceivedBytesPerSecond"] / 1024, 2), "UpKBps": round(c["SentBytesPerSecond"] / 1024, 2),
                                     "Corrections": r["Stats"]["Corrections"], "SnapshotsReceived": r["Stats"]["SnapshotsReceived"]}
        check(f"{name}: RTT through the conditioner is 60..250 ms", 60 <= c["RttMs"] <= 250, f"{c['RttMs']:.0f} ms, loss {c['LossPercent']:.1f}%, "
              f"down {c['ReceivedBytesPerSecond'] / 1024:.2f} KB/s, up {c['SentBytesPerSecond'] / 1024:.2f} KB/s")
    pub = open(public).read().strip() if os.path.exists(public) else ""
    check("security: the server's packets are encrypted, under the identity the clients pinned",
          "Encrypted (X25519 + ChaCha20-Poly1305); server key " + pub in logs["server"] and len(pub) == 64, pub[:16])
    check("security: the clients pinned the server key", all("server key pinned: " + pub[:8] in logs[n] for n in ("A", "B1", "B2")) and pub != "")
    check("security: the wrong password is refused", codes.get("WrongPassword") == 4 and "Could not connect: wrong password" in logs["WrongPassword"],
          str(codes.get("WrongPassword")))
    check("security: a pinned key that is not the server's is refused", codes.get("WrongKey") == 4 and "the server's key is not the pinned one" in logs["WrongKey"],
          str(codes.get("WrongKey")))
    session = open(os.path.join(out, "B.session")).read().split() if os.path.exists(os.path.join(out, "B.session")) else []
    check("security: the session file holds a 256-bit resume secret, readable by its owner only",
          len(session) == 2 and len(session[1]) == 64 and (os.stat(os.path.join(out, "B.session")).st_mode & 0o077) == 0)
    if reports.get("server"):
        s = reports["server"]["Stats"]
        summary["Server"] = {"AverageTickMs": round(s["AverageTickMs"], 3), "MaxTickMs": round(s["MaxTickMs"], 3), "SnapshotsSent": s["SnapshotsSent"]}
        check("server: the tick cost is reported", s["SnapshotsSent"] > 0, f"avg {s['AverageTickMs']:.3f} ms, max {s['MaxTickMs']:.3f} ms a tick")
    json.dump({"Summary": summary, "Checks": results}, open(os.path.join(out, "summary.json"), "w"), indent=2)
    failed = [r for r in results if not r["ok"]]
    print(f"{len(results) - len(failed)}/{len(results)} checks passed; logs and reports in {out}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
