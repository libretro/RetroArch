#!/usr/bin/env python3
"""Check which redraws the D3D9 drivers draw from the slot that holds them."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]

def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]

for name, prefix in (("d3d9hlsl.c", "d3d9_hlsl"), ("d3d9cg.c", "d3d9_cg")):
    driver = (root / "gfx/drivers" / name).read_text(encoding="utf-8")
    chain = prefix + "_renderchain_t"
    start = driver.index("typedef struct " + prefix + "_renderchain\n")
    end = "} " + chain + ";"
    fit = function(driver, "static bool " + prefix + "_renderchain_fit_frame(")
    with tempfile.TemporaryDirectory(prefix="retroarch-d3d9-kept-") as directory:
        temp = Path(directory)
        (temp / "kept_frame_d3d9.inc").write_text("\n".join((
            driver[start:driver.index(end, start) + len(end)], fit,
            function(driver, "static const void *" + prefix + "_renderchain_keep_frame("),
            "#define chain_t " + chain,
            "#define fit_frame " + prefix + "_renderchain_fit_frame",
            "#define keep_frame " + prefix + "_renderchain_keep_frame")),
            encoding="utf-8")
        cc = shlex.split(os.environ.get("CC", "cc"))
        exe = temp / ("kept.exe" if os.name == "nt" or "mingw" in cc[0] else "kept")
        flags = ["-std=gnu89", "-O1", "-g1", "-Wall", "-Wextra",
            "-Wno-unused-parameter", "-Werror=declaration-after-statement"]
        flags += shlex.split(os.environ.get("CFLAGS", ""))
        subprocess.run(cc + flags + ["-I" + str(temp), "-I" + str(root),
            "-I" + str(root / "libretro-common/include"),
            str(Path(__file__).with_name("kept_frame_d3d9_test.c")), "-o", str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe), name], check=True)
