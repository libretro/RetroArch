#!/usr/bin/env python3
"""Run the shipping Win32 screen windows' display-change step against
stand-ins for the windows it walks."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / "gfx/common/win32_common.c").read_text(encoding="utf-8",
    errors="surrogateescape")

def function(signature):
    start = source.index(signature)
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    return source[start:source.index("\n}\n", start) + 3]

with tempfile.TemporaryDirectory(prefix="retroarch-win32-display-") as directory:
    temp = Path(directory)
    (temp / "unsettled.inc").write_text(
        function("static void win32_video_windows_unsettled(void)"),
        encoding="utf-8")
    (temp / "under.inc").write_text(
        function("unsigned win32_video_window_under(POINT screen,"),
        encoding="utf-8")
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("display_change.exe" if os.name == "nt" or "mingw" in cc[0] else "display_change")
    flags = ["-std=gnu89", "-O1", "-Wall", "-Wextra", "-Wno-unused-parameter",
        "-Werror=declaration-after-statement", "-Werror=implicit-function-declaration"]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    subprocess.run(cc + flags + ["-I" + str(temp),
        "-I" + str(root / "libretro-common/include"),
        str(Path(__file__).with_name("display_change_test.c")), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
