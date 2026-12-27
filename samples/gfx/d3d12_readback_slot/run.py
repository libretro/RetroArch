#!/usr/bin/env python3
"""Exercise production screenshot/recording slot selection without a GPU."""
from pathlib import Path
import argparse, os, shlex, subprocess, tempfile
here = Path(__file__).resolve().parent
root = here.parents[2]
p = argparse.ArgumentParser()
p.add_argument("--source", type=Path, default=root / "gfx/drivers/d3d12.c")
a = p.parse_args()
s = a.source.read_text()
def function(name):
    start = s.index("static " + name)
    return s[start:s.index("\n}\n", start) + 3]
body = "\n".join(function(name + "(") for name in (
    "void d3d12_record_signal", "bool d3d12_record_there",
    "bool d3d12_read_viewport", "int d3d12_record_latest",
    "bool d3d12_record_read"))
with tempfile.TemporaryDirectory(prefix="d3d12-readback-slot-") as directory:
    tmp = Path(directory)
    (tmp / "selection.h").write_text(body)
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = tmp / ("slot.exe" if os.name == "nt" or "mingw" in cc[0] else "slot")
    flags = shlex.split(os.environ.get("CFLAGS", "-O1 -g"))
    subprocess.run(cc + flags + ["-std=c89", "-pedantic", "-Wall", "-Wextra", "-Werror", "-I" + str(root / "libretro-common/include"), "-I" + str(root / "gfx/common"), "-I" + str(tmp), str(here / "slot_test.c"), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
