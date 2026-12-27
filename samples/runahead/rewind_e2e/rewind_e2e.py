#!/usr/bin/env python3
"""Rewind in a real RetroArch, alone and beside run-ahead.

The core's fast savestates differ from its ordinary ones, and it refuses
a state of the other kind. For rewind alone, with run-ahead (of one
instance and of two) and with Preemptive Frames, passes when:

  - going back a second reaches a frame about a second older, twice
  - the core was never handed a state it could not read
  - it was asked for no more states than the frame needs: one, also when
    run-ahead and rewind both want it

Usage: rewind_e2e.py /path/to/retroarch /path/to/rewind_e2e_libretro.so
"""

import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

LINE = re.compile(r"at (\d+) runs (\d+) saves (\d+) loads (\d+) refused (\d+)")


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def read(path):
    rows, odd = [], []
    if os.path.exists(path):
        with open(path) as f:
            for line in f:
                m = LINE.match(line)
                if m:
                    rows.append(tuple(int(v) for v in m.groups()))
                elif line.endswith("\n"):
                    odd.append(line.strip())
    return rows, odd


def run(retroarch, core, label, extra, saves_max, press=False):
    d, fails, proc = tempfile.mkdtemp(prefix="rewind_e2e_"), [], None
    port, pad = free_port(), free_port()
    log = os.path.join(d, "core.log")
    rows = {
        "video_driver": "null", "audio_driver": "null",
        "input_driver": "null", "input_joypad_driver": "null",
        "menu_driver": "null", "pause_nonactive": "false",
        "config_save_on_exit": "false",
        "core_info_savestate_bypass": "true",
        "network_cmd_enable": "true", "network_cmd_port": str(port),
        "savestate_directory": d, "savefile_directory": d,
        "system_directory": d, "cache_directory": d,
        "network_remote_enable": "true",
        "network_remote_enable_user_p1": "true",
        "network_remote_base_port": str(pad),
        "rewind_enable": "true", "rewind_granularity": "1",
    }
    rows.update(extra)
    cfg = os.path.join(d, "ra.cfg")
    with open(cfg, "w") as f:
        for k, v in rows.items():
            f.write('%s = "%s"\n' % (k, v))
    try:
        with open(os.path.join(d, "ra.txt"), "w") as text:
            proc = subprocess.Popen(
                [retroarch, "-v", "-c", cfg, "-L", core],
                env=dict(os.environ, REWIND_E2E_LOG=log),
                stdout=text, stderr=subprocess.STDOUT)

        udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

        def wait(rows_wanted):
            end = time.time() + 40
            while time.time() < end and proc.poll() is None:
                seen = len(read(log)[0])
                if seen >= rows_wanted:
                    return True
                if press:
                    # A up or down by turns: a second instance only gets
                    # a state when the input changed
                    udp.sendto(struct.pack("<iiiiH2x", 0, 1, 0, 8,
                                           (seen >> 1) & 1),
                               ("127.0.0.1", pad))
                time.sleep(0.002)
            return False

        if not wait(200):
            fails.append("the core did not run")
        for _ in range(2):
            if fails:
                break
            seen = len(read(log)[0])
            udp.sendto(b"REWIND_SECONDS 1\n", ("127.0.0.1", port))
            if not wait(seen + 90):
                fails.append("the core stopped after a rewind")
        proc.terminate()
        proc.wait(20)
        got, odd = read(log)
        back = [a[0] - b[0] for a, b in zip(got, got[1:]) if b[0] <= a[0]]
        if len(back) != 2 or not all(50 <= n <= 70 for n in back):
            fails.append("rewound by %s frames, not twice by 60" % back)
        if odd or (got and got[-1][4]):
            fails.append("a state of the wrong kind: %s" % odd[:3])
        saves = 0.0
        if len(got) > 160:
            a, b = got[60], got[160]
            saves = (b[2] - a[2]) / 100.0
            if saves > saves_max + 0.05:
                fails.append("%.2f states saved a frame, not %d"
                             % (saves, saves_max))
        print("[%s] %s: %d frames, back %s, %.2f states saved a frame"
              % ("FAIL" if fails else "info", label, len(got), back, saves))
        for f in fails:
            print("   " + f)
        if fails:
            with open(os.path.join(d, "ra.txt")) as text:
                sys.stdout.write("".join(text.readlines()[-15:]))
    finally:
        if proc and proc.poll() is None:
            proc.kill()
        shutil.rmtree(d, ignore_errors=True)
    return not fails


def main():
    retroarch, core = (os.path.abspath(p) for p in sys.argv[1:3])
    ahead = {"run_ahead_enabled": "true", "run_ahead_frames": "2",
             "run_ahead_secondary_instance": "false"}
    ok = [
        run(retroarch, core, "rewind", {}, 1),
        run(retroarch, core, "rewind, run-ahead", ahead, 1),
        run(retroarch, core, "rewind, run-ahead, two instances",
            dict(ahead, run_ahead_secondary_instance="true"), 1, True),
        run(retroarch, core, "rewind, preemptive frames",
            {"preemptive_frames_enable": "true", "run_ahead_frames": "2"}, 1),
        run(retroarch, core, "rewind every third frame, run-ahead",
            dict(ahead, rewind_granularity="3"), 1),
    ]
    print("PASS rewind_e2e" if all(ok) else "FAIL rewind_e2e")
    return 0 if all(ok) else 1


if __name__ == "__main__":
    sys.exit(main())
