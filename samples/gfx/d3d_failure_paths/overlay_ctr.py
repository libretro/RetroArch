#!/usr/bin/env python3
"""Check the shipping 3DS overlay placement, the bottom screen as placement
routes it, and its touch-screen touches."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/ctr_gfx.c").read_text(encoding="utf-8")
inp = (root / "input/drivers/ctr_input.c").read_text(encoding="utf-8")
views = (root / "gfx/video_views.h").read_text(encoding="utf-8")
video = (root / "gfx/video_driver.c").read_text(encoding="utf-8")
defines = (root / "input/input_defines.h").read_text(encoding="utf-8")
windows = (root / "gfx/video_windows.h").read_text(encoding="utf-8")

def function(source, signature):
    """The definition, not a prototype ahead of it"""
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]

def span(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-ctr-overlay-") as directory:
    temp = Path(directory)
    (temp / "overlay_types.inc").write_text("\n".join((
        span(defines, "#define RARCH_DEVICE_POINTER_SCREEN", "\n"),
        span(inp, "#define CTR_BOTTOM_WIDTH", "#define CTR_BOTTOM_HEIGHT 240\n"),
        span(driver, "#define CTR_SET_SCALE_VECTOR(", "(vec)->v = -1.0f / (tex_height)\n"),
        span(driver, "typedef struct\n{\n   float v;", "} ctr_scale_vector_t;"),
        span(driver, "typedef struct\n{\n   s16 x0", "} ctr_vertex_t;"),
        span(driver, "typedef struct ctr_texture\n", "} ctr_texture_t;"),
        span(driver, "struct ctr_overlay_data\n{", "};"),
        span(views, "typedef struct video_views_rect\n", "} video_views_rect_t;"),
        span(windows, "enum video_window_ui_layer\n", "};"),
        span(windows, "#define VIDEO_WINDOW_UI_BIT(", "\n"),
        span(windows, "#define VIDEO_WINDOWS_PRESENTATION", "\n"),
        span(windows, "typedef struct video_window_ui_target\n", "} video_window_ui_target_t;"),
        span(driver, "#define CTR_DISPLAY_TOP", "#define CTR_DISPLAY_BOTTOM 2\n"))),
        encoding="utf-8")
    (temp / "overlay.inc").write_text("\n".join((
        function(video, "void video_driver_set_overlay_on_touch_screen("),
        function(video, "bool video_driver_overlay_on_touch_screen("),
        function(driver, "static void ctr_overlay_tex_geom("),
        function(driver, "static void ctr_overlay_place_image("),
        function(driver, "static void ctr_overlay_vertex_geom("),
        function(driver, "static void ctr_bottom_setup("),
        function(driver, "static void ctr_overlay_place("),
        function(inp, "static int16_t ctr_input_state("))), encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("overlay_ctr.exe" if os.name == "nt" or "mingw" in cc[0] else "overlay_ctr")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement", "-DHAVE_OVERLAY", "-DHAVE_VIDEO_WINDOWS"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("overlay_ctr_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
