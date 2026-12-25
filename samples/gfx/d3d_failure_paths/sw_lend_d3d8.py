#!/usr/bin/env python3
"""Check the shipping D3D8 framebuffer lend on a stand-in texture."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/d3d8.c").read_text(encoding="utf-8")

def function(signature):
    start = driver.index(signature)
    while driver.index(";", start) < driver.index("{", start):
        start = driver.index(signature, start + 1)
    return driver[start:driver.index("\n}\n", start) + 3]

def span(first, last):
    start = driver.index(first)
    return driver[start:driver.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-d3d8-sw-lend-") as directory:
    temp = Path(directory)
    (temp / "sw_lend_d3d8.inc").write_text("\n".join((
        span("typedef struct d3d8_renderchain\n", "} d3d8_renderchain_t;"),
        "typedef struct { void *renderchain_data; bool needs_restore; } d3d8_video_t;",
        function("static void d3d8_sw_fb_unlock("),
        function("static void d3d8_clear_past("),
        function("static bool d3d8_sw_fb_lies_in("),
        function("static void d3d8_sw_fb_settle("),
        function("static void d3d8_blit_to_texture("),
        function("static const uint8_t *d3d8_sw_fb_read_begin("),
        function("static void d3d8_sw_fb_read_end("),
        function("static bool d3d8_get_current_software_framebuffer("))),
        encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("sw_lend_d3d8.exe" if os.name == "nt" or "mingw" in cc[0] else "sw_lend_d3d8")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("sw_lend_d3d8_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
