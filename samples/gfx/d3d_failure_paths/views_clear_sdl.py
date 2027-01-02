#!/usr/bin/env python3
"""Check the shipping SDL 1.2 driver clears a views target, and scales a
frame drawn again, only when needed."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
driver = (root / "gfx/drivers/sdl_gfx.c").read_text(encoding="utf-8")

def function(signature):
    start = driver.index(signature)
    while driver.index(";", start) < driver.index("{", start):
        start = driver.index(signature, start + 1)
    return driver[start:driver.index("\n}\n", start) + 3]

def span(first, last):
    start = driver.index(first)
    return driver[start:driver.index(last, start) + len(last)]

with tempfile.TemporaryDirectory(prefix="retroarch-sdl-views-clear-") as directory:
    temp = Path(directory)
    (temp / "views_clear_types.inc").write_text("\n".join((
        span("#define SDL_VIEWS_CLEAN", "\n"),
        span("struct sdl_views_draw\n{", "};"))), encoding="utf-8")
    (temp / "views_clear.inc").write_text("\n".join((
        function("static void sdl_views_clean_drop("),
        function("static void sdl_views_render("))), encoding="utf-8")
    held = (root / "gfx/video_frame_held.h").read_text(encoding="utf-8")
    views_held = (root / "gfx/video_views_held.h").read_text(encoding="utf-8")
    (temp / "frame_held.inc").write_text("".join(
        text[text.index(first):text.index("#endif", text.index("static INLINE void"))]
        for text, first in ((held, "typedef struct video_frame_held"),
            (views_held, "typedef struct video_views_held"))),
        encoding="utf-8")
    (temp / "frame.inc").write_text(function("static bool sdl_gfx_frame("), encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("views_clear_sdl.exe" if os.name == "nt" or "mingw" in cc[0] else "views_clear_sdl")
    flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-type-limits",
        "-Werror=declaration-after-statement"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("views_clear_sdl_test.c")),
        str(root / "gfx/video_views.c"), "-o", str(exe), "-lm"], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
