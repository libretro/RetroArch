#!/usr/bin/env python3
"""Check the shipping 3DS texture uploads and state-thumbnail copy on a stand-in linear heap."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/ctr_gfx.c").read_text(encoding="utf-8")
gu = (root / "gfx/drivers/ctr_gu.h").read_text(encoding="utf-8")
views = (root / "gfx/video_views.h").read_text(encoding="utf-8")

def function(source, signature):
    """The definition, not a prototype ahead of it"""
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]

def span(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-ctr-upload-") as directory:
    temp = Path(directory)
    (temp / "upload_types.inc").write_text("\n".join((
        span(driver, "#define CTR_SET_SCALE_VECTOR(", "(vec)->v = -1.0f / (tex_height)\n"),
        span(driver, "typedef struct\n{\n   float v;", "} ctr_vertex_t;"),
        span(driver, "typedef struct ctr_texture\n", "} ctr_texture_t;"),
        span(driver, "struct ctr_overlay_data\n{", "};"),
        span(views, "typedef struct video_views_rect\n", "} video_views_rect_t;"),
        span(driver, "struct ctr_bottom_texture_data\n{", "};"))), encoding="utf-8")
    (temp / "upload.inc").write_text("\n".join((
        function(gu, "static INLINE int ctrgu_swizzle_coords("),
        span(driver, "/* Position of each pixel of an 8x8 tile", ", 63\n};\n"),
        function(driver, "static void ctr_swizzle_image("),
        function(driver, "static uintptr_t ctr_load_texture("),
        function(driver, "static enum video_texture_update ctr_update_texture("),
        function(driver, "static void ctr_unload_texture("),
        function(driver, "static void ctr_free_overlay("),
        function(driver, "static void ctr_overlay_tex_geom("),
        function(driver, "static void ctr_overlay_place_image("),
        function(driver, "static void ctr_overlay_vertex_geom("),
        function(driver, "static bool ctr_overlay_load("),
        function(driver, "static void ctr_state_thumbnail_copy("))), encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("upload_ctr.exe" if os.name == "nt" or "mingw" in cc[0] else "upload_ctr")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-pointer-to-int-cast",
        "-Werror=declaration-after-statement"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("upload_ctr_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
