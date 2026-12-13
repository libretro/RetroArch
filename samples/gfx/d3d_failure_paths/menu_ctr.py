#!/usr/bin/env python3
"""Check the shipping 3DS menu texture: its loan to RGUI and its upload."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/ctr_gfx.c").read_text(encoding="utf-8")

def function(source, signature):
    """The definition, not a prototype ahead of it"""
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]

def span(source, first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-ctr-menu-") as directory:
    temp = Path(directory)
    (temp / "menu_types.inc").write_text("\n".join((
        span(driver, "#define CTR_TOP_FRAMEBUFFER_WIDTH", "#define CTR_BOTTOM_FRAMEBUFFER_HEIGHT  240\n"),
        span(driver, "typedef struct\n{\n   s16 x0", "} ctr_vertex_t;"))),
        encoding="utf-8")
    (temp / "menu.inc").write_text("\n".join((
        function(driver, "static void ctr_menu_coords("),
        function(driver, "static void *ctr_get_menu_framebuffer("),
        function(driver, "static void ctr_set_texture_frame("))),
        encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("menu_ctr.exe" if os.name == "nt" or "mingw" in cc[0] else "menu_ctr")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("menu_ctr_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
