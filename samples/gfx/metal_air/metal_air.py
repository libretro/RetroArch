#!/usr/bin/env python3
"""Run metal.m's pass builder, with the binaries rslc makes of a pass and
with the source it falls back to, on a stand-in for Metal; the shader side
is the real slang_process()."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
source = (ROOT / "gfx/drivers/metal.m").read_text(encoding="utf-8")

start = source.index("#if defined(HAVE_RSLC) && !TARGET_OS_SIMULATOR")
build = source[start:source.index("\n}\n", source.index("static BOOL metal_main_view_build_pass(", start)) + 3]
# the GNU runtime's headers have no indexed subscripts
build, n = re.subn(r"\b((?:vd|psd)\.(?:attributes|layouts|colorAttachments))\[(\d)\]", r"[\1 at:\2]", build)
assert n >= 6
start = source.index("      uint32_t frame_count;", source.index("} texture_t;"))
fields = source[start:source.index("      pass_semantics_t semantics;", start)]
text = (HERE / "pass_build_mock.m").read_text(encoding="utf-8")
text = text.replace("/* SHIPPING_FIELDS */", fields).replace("/* SHIPPING_BUILD_PASS */", build)

out = subprocess.check_output(["make", "-s", "objs"], cwd=HERE, text=True)
objs = [str(HERE / o) for o in out.split("OBJS:", 1)[1].split()]
flags = shlex.split(subprocess.check_output(["gnustep-config", "--objc-flags"], text=True))
libs = shlex.split(subprocess.check_output(["gnustep-config", "--base-libs"], text=True))
libobjc = Path(subprocess.check_output(["gcc", "-print-file-name=libobjc.so"], text=True).strip())
with tempfile.TemporaryDirectory() as tmp:
    unit = Path(tmp) / "pass_build.m"
    exe = Path(tmp) / "pass_build"
    unit.write_text(text, encoding="utf-8")
    (Path(tmp) / "objc").mkdir()
    (Path(tmp) / "AvailabilityMacros.h").write_text("/* GNUstep's */\n", encoding="utf-8")
    (Path(tmp) / "objc/blocks_runtime.h").write_text("#include <Block.h>\n", encoding="utf-8")
    subprocess.check_call(
        [os.environ.get("OBJC", "clang")] + flags + shlex.split(os.environ.get("OBJCFLAGS", ""))
        + ["-std=gnu99", "-fblocks", "-Wall", "-Werror", "-Wno-unused-function", "-DHAVE_SLANG", "-DHAVE_RSLC", "-DHAVE_METAL",
           "-I" + tmp, "-I" + subprocess.check_output(["gcc", "-print-file-name=include"], text=True).strip(),
           "-I" + str(ROOT), "-I" + str(ROOT / "libretro-common/include"), str(unit)] + objs
        # BlocksRuntime first: GNUstep exports older block helpers
        + ["-o", str(exe), "-lBlocksRuntime", "-L" + str(libobjc.parent)] + libs)
    subprocess.check_call([str(exe)])
