#!/usr/bin/env python3
"""Check the shipping 3DS joypad driver's motion sensors."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "input/drivers_joypad/ctr_joypad.c").read_text(encoding="utf-8")

def function(source, signature):
    """The definition, not a prototype ahead of it"""
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]

def span(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-ctr-sensors-") as directory:
    temp = Path(directory)
    (temp / "sensors.inc").write_text("\n".join((
        span(driver, "#define CTR_ACCEL_PER_G", "#define CTR_DEG_TO_RAD       0.017453292519943295f\n"),
        span(driver, "static struct\n{\n   float value[6];", "} ctr_sensors;"),
        function(driver, "static void ctr_joypad_poll_sensors("),
        function(driver, "static bool ctr_joypad_set_sensor_state("),
        function(driver, "static bool ctr_joypad_get_sensor_input("))),
        encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("sensors_ctr.exe" if os.name == "nt" or "mingw" in cc[0] else "sensors_ctr")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("sensors_ctr_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
