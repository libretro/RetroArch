#!/usr/bin/env python3
"""Run the shipping glcore screen windows against a scripted GL and
window context."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/gl3.c").read_text(encoding="utf-8")

def function(signature):
    start = driver.index(signature)
    while driver.index(";", start) < driver.index("{", start):
        start = driver.index(signature, start + 1)
    return driver[start:driver.index("\n}\n", start) + 3]

def span(first, last):
    start = driver.index(first)
    return driver[start:driver.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-gl3-windows-") as directory:
    temp = Path(directory)
    (temp / "windows_types.inc").write_text("\n".join((
        span("struct gl3_window\n{", "};"),
        span("struct gl3_views_draw\n{", "};"),
        span("#define GL3_WINDOW_EVENTS", "\n"))), encoding="utf-8")
    (temp / "windows.inc").write_text("\n".join(function(name) for name in (
        "static bool gl3_scrgb_wants_fp16(",
        "static bool gl3_views_blends_ready(",
        "static bool gl3_views_has_stack(",
        "static void gl3_window_retire(",
        "static void gl3_windows_retire_all(",
        "static bool gl3_window_ready(",
        "static void gl3_windows_take(",
        "static void gl3_window_attach(",
        "static void gl3_window_request(",
        "static bool gl3_window_make(",
        "static VIDEO_NOINLINE void gl3_windows_prepare(",
        "static void gl3_windows_pick(",
        "static unsigned gl3_window_ui_prepare(",
        "static void gl3_window_ui_overlay(",
        "static void gl3_window_ui_layers(",
        "static void gl3_window_ui_draw(",
        "static VIDEO_NOINLINE void gl3_windows_ui(",
        "static const float *gl3_views_turn_mvp(",
        "static void gl3_windows_draw(",
        "static void gl3_views_compose_fail(",
        "static bool gl3_views_prepare(",
        "static void gl3_views_render(")), encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("gl3_windows.exe" if os.name == "nt" or "mingw" in cc[0] else "gl3_windows")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement", "-Werror=implicit-function-declaration"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    base_flags = [f for f in flags if f != "-Wextra"]
    for name in ("video_windows", "video_views"):
        subprocess.run(cc + base_flags + ["-I" + str(root),
            "-I" + str(root / "libretro-common/include"),
            "-c", str(root / "gfx" / (name + ".c")),
            "-o", str(temp / (name + ".o"))], check=True)
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("gl3_windows_test.c")),
        str(temp / "video_windows.o"),
        str(temp / "video_views.o"),
        "-o", str(exe), "-lm"], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
