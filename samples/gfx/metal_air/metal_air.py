#!/usr/bin/env python3
"""Run metal.m's preset load, with the binaries rslc makes of a pass and
with the source it falls back to, on a stand-in for Metal; the shader side
is the real slang_process(), the tasks the real task queue's."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
source = (ROOT / "gfx/drivers/metal.m").read_text(encoding="utf-8")



def function(head, after="METAL_FRAME_TEXTURE_BEGIN"):
    at = source.index("\n" + head, source.index(after)) + 1
    return source[at:source.index("\n}\n", at) + 3]


start = source.index("#if defined(HAVE_RSLC) && !TARGET_OS_SIMULATOR")
build = source[start:source.index("/* METAL_PRESET_LOAD_END */", start)]
view = source.split("/* METAL_FRAME_TEXTURE_BEGIN */", 1)[1].split("/* METAL_FRAME_TEXTURE_END */", 1)[0]
view += function("static void metal_main_view_free_shader(")
view += function("static BOOL metal_main_view_has_viewer_shader(")
view += function("static void metal_media_chain_free(", "typedef struct metal_views\n")
view += function("static unsigned metal_mip_levels(")
view += function("static void metal_main_view_clear_shader(")
# the GNU runtime's headers have no indexed subscripts
build += "#endif\n" + function("static bool metal_viewer_ready(")
build, n = re.subn(r"\b((?:vd|psd)\.(?:attributes|layouts|colorAttachments))\[(\d)\]", r"[\1 at:\2]", build)
assert n >= 6
start = source.index("      uint32_t frame_count;", source.index("} texture_t;"))
fields = source[start:source.index("      pass_semantics_t semantics;", start)]
text = (HERE / "pass_build_mock.m").read_text(encoding="utf-8")
text = text.replace("/* SHIPPING_FIELDS */", fields).replace("/* SHIPPING_BUILD_PASS */", build)
text = text.replace("/* SHIPPING_VIEW */", view)

sanitizer = os.environ.get("SANITIZER", "")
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
        + (["-fsanitize=" + sanitizer, "-fno-omit-frame-pointer"] if sanitizer else [])
        + ["-std=gnu99", "-fblocks", "-Wall", "-Werror", "-Wno-unused-function", "-DHAVE_SLANG", "-DHAVE_RSLC", "-DHAVE_METAL", "-DHAVE_THREADS",
           "-I" + tmp, "-I" + subprocess.check_output(["gcc", "-print-file-name=include"], text=True).strip(),
           "-I" + str(ROOT), "-I" + str(ROOT / "libretro-common/include"), str(unit)] + objs
        # BlocksRuntime first: GNUstep exports older block helpers
        + ["-o", str(exe), "-lpthread", "-lBlocksRuntime", "-L" + str(libobjc.parent)] + libs)
    env = dict(os.environ)
    if sanitizer:
        # the runtime's own classes and locks
        quiet = Path(tmp) / "quiet"
        quiet.write_text("\n".join(kind + ":" + lib for kind in (["leak"] if "address" in sanitizer else ["mutex", "deadlock", "race"])
                                   for lib in ("libobjc", "libgnustep-base")) + "\n", encoding="utf-8")
        env.update(LSAN_OPTIONS="suppressions=%s:print_suppressions=0" % quiet,
                   TSAN_OPTIONS="halt_on_error=1:suppressions=%s:print_suppressions=0" % quiet)
    subprocess.check_call(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], env=env, cwd=tmp)
