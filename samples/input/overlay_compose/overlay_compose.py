#!/usr/bin/env python3
"""Shipping two-frame overlay composition, over the real APNG decoder.

Cuts input_overlay_loaded_move_images() out of input/input_driver.c
into overlay_compose_test.c, builds it with libretro-common's rpng and
runs it over three APNGs made here: two frames that each replace the
canvas, two frames the second of which blends over the first, and
three frames. CC, CFLAGS and RUNNER come from the environment.
"""
from pathlib import Path
import os
import shlex
import struct
import subprocess
import sys
import tempfile
import zlib

root = Path(__file__).resolve().parents[3]
here = Path(__file__).resolve().parent

source = (root / "input/input_driver.c").read_text(encoding="utf-8")
start = source.index("static void input_overlay_loaded_move_images(")
function = source[start:source.index("\n}\n", start) + 3]
fixture = (here / "overlay_compose_test.c").read_text(encoding="utf-8")
fixture = fixture.replace("SHIPPING_FUNCTION", function)

W = H = 4


def apng(path, colours, blend):
    def chunk(tag, data):
        c = tag + data
        return struct.pack(">I", len(data)) + c + struct.pack(">I", zlib.crc32(c) & 0xffffffff)

    def pixels(rgb):
        return zlib.compress((b"\x00" + bytes(rgb + (255,)) * W) * H)

    def fctl(seq, blend_op):
        return struct.pack(">IIIIIHHBB", seq, W, H, 0, 0, 1, 10, 0, blend_op)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0))
    png += chunk(b"acTL", struct.pack(">II", len(colours), 0))
    seq = 0
    png += chunk(b"fcTL", fctl(seq, 0))
    seq += 1
    png += chunk(b"IDAT", pixels(colours[0]))
    for rgb in colours[1:]:
        png += chunk(b"fcTL", fctl(seq, blend))
        seq += 1
        png += chunk(b"fdAT", struct.pack(">I", seq) + pixels(rgb))
        seq += 1
    png += chunk(b"IEND", b"")
    path.write_bytes(png)


sources = [
    "libretro-common/formats/png/rpng.c",
    "libretro-common/formats/png/rpng_apng.c",
    "libretro-common/formats/image/image_cms.c",
    "libretro-common/encodings/encoding_crc32.c",
    "libretro-common/encodings/encoding_deflate.c",
    "libretro-common/encodings/encoding_utf.c",
    "libretro-common/streams/trans_stream.c",
    "libretro-common/streams/trans_stream_deflate.c",
    "libretro-common/streams/trans_stream_pipe.c",
    "libretro-common/streams/file_stream.c",
    "libretro-common/vfs/vfs_implementation.c",
    "libretro-common/file/file_path.c",
    "libretro-common/file/file_path_io.c",
    "libretro-common/lists/string_list.c",
    "libretro-common/compat/compat_strl.c",
    "libretro-common/compat/fopen_utf8.c",
    "libretro-common/string/stdstring.c",
    "libretro-common/string/rstrtod.c",
    "libretro-common/time/rtime.c",
    "libretro-common/features/features_cpu.c",
    "libretro-common/memmap/memmap.c",
]

with tempfile.TemporaryDirectory(prefix="retroarch-overlay-compose-") as d:
    temp = Path(d)
    src = temp / "test.c"
    src.write_text(fixture, encoding="utf-8")
    red, green, blue = (255, 0, 0), (0, 255, 0), (0, 0, 255)
    apng(temp / "replace.png", [red, green], 0)
    apng(temp / "blend.png", [red, green], 1)
    apng(temp / "loop.png", [red, green, blue], 0)
    cc = shlex.split(os.environ.get("CC", "cc"))
    exe = temp / ("test.exe" if os.name == "nt" or "mingw" in cc[0] else "test")
    flags = ["-std=gnu99", "-O1", "-g1", "-Wall", "-DHAVE_RPNG", "-ffunction-sections",
             "-I" + str(root), "-I" + str(root / "libretro-common/include")]
    flags += shlex.split(os.environ.get("CFLAGS", ""))
    link = ["-Wl,--gc-sections", "-lm"]
    subprocess.run(cc + flags + [str(src)] + [str(root / s) for s in sources]
                   + link + ["-o", str(exe)], check=True)
    sys.exit(subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)]
                            + [str(temp / n) for n in ("replace.png", "blend.png", "loop.png")]).returncode)
