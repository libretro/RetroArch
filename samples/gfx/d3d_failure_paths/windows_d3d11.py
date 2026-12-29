#!/usr/bin/env python3
"""Run the shipping D3D11 screen windows against stand-ins for DXGI."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/d3d11.c").read_text(encoding="utf-8")

def function(signature):
    start = driver.index(signature)
    while driver.index(";", start) < driver.index("{", start):
        start = driver.index(signature, start + 1)
    return driver[start:driver.index("\n}\n", start) + 3]

def span(first, last):
    start = driver.index(first)
    return driver[start:driver.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-d3d11-windows-") as directory:
    temp = Path(directory)
    (temp / "windows_types.inc").write_text("\n".join((
        span("struct d3d11_window\n{", "};"),
        span("struct d3d11_views_src\n{", "};"),
        span("#define D3D11_WINDOW_EVENTS", "\n"))), encoding="utf-8")
    (temp / "windows.inc").write_text("\n".join(function(name) for name in (
        "static void d3d11_window_release(",
        "static void d3d11_window_retire(",
        "static void d3d11_windows_free(",
        "static DXGI_FORMAT d3d11_window_format(",
        "static bool d3d11_window_target(",
        "static bool d3d11_window_chain(",
        "static bool d3d11_window_fit(",
        "static void d3d11_windows_take(",
        "static void d3d11_window_attach(",
        "static void d3d11_window_request(",
        "static bool d3d11_window_make(",
        "static bool d3d11_window_draw(",
        "static VIDEO_NOINLINE void d3d11_windows_draw(")), encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("windows_d3d11.exe" if os.name == "nt" or "mingw" in cc[0] else "windows_d3d11")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement", "-Werror=implicit-function-declaration"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    base_flags = [f for f in flags if f != "-Wextra"]
    for name, extra in (("video_windows", []),
            ("video_views", ["-Dvideo_views_stack_members=real_video_views_stack_members"])):
        subprocess.run(cc + base_flags + extra + ["-I" + str(root),
            "-I" + str(root / "libretro-common/include"),
            "-c", str(root / "gfx" / (name + ".c")),
            "-o", str(temp / (name + ".o"))], check=True)
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("windows_d3d11_test.c")),
        str(temp / "video_windows.o"),
        str(temp / "video_views.o"),
        "-o", str(exe), "-lm"], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
