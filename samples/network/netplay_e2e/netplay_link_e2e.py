#!/usr/bin/env python3
"""RetroArch processes in netplay whose cores are joined by a link cable.

Each runs netplay_link_core with the Link Cable setting on. Passes when:

  - two find each other, and every message one sent lands at the other,
    in order, the same time after it was sent throughout: no later than
    on a cable for a protocol that clocks bits, some milliseconds later
    for one of packets
  - of three, one quits: the other two are off the cable for a moment and
    then on one of two, and go on
  - with the setting off the core is offered no link

Usage: netplay_link_e2e.py /path/to/retroarch /path/to/netplay_link_libretro.so
"""

import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

from netplay_e2e import START_S, free_port, write_config

FRAMES = 400
RATE   = 8000040


def read_log(path):
    """The buses in turn: (self, count, sent, got, frames); then what was
    wrong, and whether there was a link at all"""
    buses, bad, offered = [], [], True
    if os.path.exists(path):
        with open(path) as f:
            for line in f.read().split("\n")[:-1]:
                p = line.split()
                if p[0] == "join":
                    buses.append([int(p[1]), int(p[2]), [], [], 0])
                elif p[0] == "sent":
                    buses[-1][2].append((int(p[1]), p[2]))
                elif p[0] == "got":
                    buses[-1][3].append((int(p[1]), int(p[2]), p[3]))
                elif p[0] == "frame" and buses:
                    buses[-1][4] = int(p[2])
                elif p[0] == "bad":
                    bad.append(line.strip())
                elif p[0] == "none":
                    offered = False
    return buses, bad, offered


def run(retroarch, core, label, players=2, protocol="gb-sio", quits=0, setting="true"):
    d     = tempfile.mkdtemp(prefix="netplay_link_")
    port  = free_port(socket.SOCK_STREAM)
    fails, procs, logs = [], [], []
    try:
        for i in range(players):
            name = "player%d" % i
            cfg  = write_config(d, name, {"netplay_link": setting})
            logs.append(os.path.join(d, name + ".log"))
            env  = dict(os.environ, NETPLAY_LINK_LOG=logs[i], NETPLAY_LINK_PROTOCOL=protocol)
            if quits and i == players - 1:
                env["NETPLAY_LINK_QUIT"] = str(quits)
            where = ["--connect", "127.0.0.1"] if i else ["--host"]
            procs.append(subprocess.Popen(
                [retroarch, "-v", "-c", cfg, "-L", core] + where + ["--port", str(port)],
                env=env, stdout=open(os.path.join(d, name + ".txt"), "w"),
                stderr=subprocess.STDOUT))
            deadline = time.time() + START_S
            while time.time() < deadline and not (
                    os.path.exists(logs[i]) and os.path.getsize(logs[i]) > 0):
                time.sleep(0.05)

        stay     = players - 1 if quits else players
        deadline = time.time() + START_S
        t0       = time.time()
        while time.time() < deadline:
            time.sleep(0.2)
            if setting != "true":
                if time.time() - t0 > 2:
                    break
                continue
            got = [read_log(l)[0] for l in logs[:stay]]
            if all(b and b[-1][1] == stay and b[-1][4] >= FRAMES for b in got):
                break
        else:
            fails.append("%s: not joined for %d frames" % (label, FRAMES))
        for i, p in enumerate(procs[:stay]):
            if p.poll() is not None:
                fails.append("%s: player %d quit early (%d)" % (label, i, p.returncode))
        for p in procs:
            if p.poll() is None:
                p.terminate()
        for p in procs:
            try:
                p.wait(timeout=10)
            except subprocess.TimeoutExpired:
                fails.append("%s: a retroarch does not end" % label)
                p.kill()

        seen = [read_log(l) for l in logs]
        for i, (buses, bad, offered) in enumerate(seen):
            for b in bad[:3]:
                fails.append("%s: player %d: %s" % (label, i, b))
            if offered != (setting == "true"):
                fails.append("%s: player %d %s a link" % (label, i,
                             "was offered" if offered else "was not offered"))
        if setting == "true" and not fails:
            last = [s[0][-1] for s in seen[:stay]]
            late = set()
            for a in range(stay):
                for b in range(stay):
                    if a == b:
                        continue
                    sent = last[a][2]
                    got  = [(t, h) for f, t, h in last[b][3] if f == last[a][0]]
                    n    = min(len(sent), len(got))
                    if n < FRAMES * 4 - 40:
                        fails.append("%s: %d messages from player %d to %d" % (label, n, a, b))
                    if [h for _, h in sent[:n]] != [h for _, h in got[:n]]:
                        fails.append("%s: player %d did not get what %d sent" % (label, b, a))
                    late |= set(g[0] - s[0] for s, g in zip(sent[:n], got[:n]))
            print("[info] %s: %s frames, landing %s ms late" % (label,
                  " ".join(str(b[4]) for b in last),
                  " ".join("%.2f" % (t * 1000.0 / RATE) for t in sorted(late))))
            if len(late) != 1:
                fails.append("%s: the messages land %d different times late" % (label, len(late)))
            elif protocol == "gb-sio" and late != {0}:
                fails.append("%s: a clocked cable is late" % label)
            elif protocol != "gb-sio" and not 0 < min(late) <= RATE * 33 // 1000 + 1:
                fails.append("%s: the packets' delay is not there" % label)
            if quits and not any(b[0] == -1 for b in seen[0][0][1:]):
                fails.append("%s: nobody saw the cable go" % label)
        if fails:
            for i in range(players):
                with open(os.path.join(d, "player%d.txt" % i), errors="replace") as f:
                    lines = [l.rstrip() for l in f if "[Netplay]" in l or "rror" in l]
                print("  player %d, %s:" % (i, [(b[0], b[1], b[4]) for b in seen[i][0]]))
                for l in lines[-15:]:
                    print("    " + l)
    finally:
        for p in procs:
            if p.poll() is None:
                p.kill()
        shutil.rmtree(d, ignore_errors=True)
    return fails


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    retroarch, core = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    fails  = run(retroarch, core, "two on a cable")
    fails += run(retroarch, core, "two on a network", protocol="psp-adhoc")
    fails += run(retroarch, core, "three, and one quits", players=3, quits=150)
    fails += run(retroarch, core, "the setting off", setting="false")
    for f in fails:
        print("[FAIL] " + f)
    print("%s netplay_link_e2e" % ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
