#!/usr/bin/env python3
"""RetroArch itself with a preset, its passes given to Metal as rslc's
binaries and as source (RETROARCH_METAL_AIR=0), threaded video off and on:
the binaries must be taken and the two pictures be one.

--driver vulkan runs the same presets where there is no Metal; the variable
means nothing there, and only the run and the pictures are checked."""
import argparse
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(ROOT / "samples/runloop/session_hw"))
from session_hw_test import read_png  # noqa: E402

HEAD = """#version 450
layout(set = 0, binding = 0, std140) uniform UBO
{
   mat4 MVP;
   vec4 OutputSize;
   vec4 OriginalSize;
   vec4 SourceSize;
} global;
layout(push_constant) uniform Push
{
   float WARP;
   float GAIN;
} params;
#pragma parameter WARP "Warp" 0.12 0.0 1.0 0.01
#pragma parameter GAIN "Gain" 1.1 0.0 2.0 0.1
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;
void main()
{
   gl_Position = global.MVP * Position;
   vTexCoord   = TexCoord;
}
#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;
"""

# a filter with a loop, an array and texel reads
BLUR = HEAD + """
const float weights[5] = float[](0.06, 0.24, 0.4, 0.24, 0.06);
void main()
{
   vec3 sum = vec3(0.0);
   ivec2 at = ivec2(vTexCoord * global.SourceSize.xy);
   ivec2 last = textureSize(Source, 0) - 1;
   for (int i = -2; i <= 2; i++)
      sum += weights[i + 2] * texelFetch(Source,
            clamp(at + ivec2(i, 0), ivec2(0), last), 0).rgb;
   FragColor = vec4(sum, 1.0);
}
"""

# the first frame and the pass before, a branch, a mask
CURVE = HEAD + """
layout(set = 0, binding = 3) uniform sampler2D Original;
vec2 warp(vec2 p)
{
   p = p * 2.0 - 1.0;
   p *= 1.0 + params.WARP * p.yx * p.yx;
   return p * 0.5 + 0.5;
}
void main()
{
   vec2 uv = warp(vTexCoord);
   vec3 c;
   if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
   {
      FragColor = vec4(0.0, 0.0, 0.25, 1.0);
      return;
   }
   c  = pow(texture(Source, uv).rgb, vec3(2.2));
   c *= 0.75 + 0.25 * cos(6.2831853 * uv.y * global.OriginalSize.y);
   c  = mix(c, texture(Original, uv).rgb, 0.2) * params.GAIN;
   FragColor = vec4(pow(c, vec3(1.0 / 2.2)), 1.0);
}
"""

# frexp() has no form in the binary: the pass is source in either run
SOURCE_ONLY = HEAD + """
void main()
{
   int e;
   vec4 c = texture(Source, vTexCoord);
   FragColor = vec4(c.rgb * (0.5 + 0.5 * frexp(vTexCoord.x + 0.01, e)), 1.0);
}
"""

PRESETS = {
    # name: (the passes, how many of them are binaries)
    "binaries": (("blur", "curve"), 2),
    "mixed": (("blur", "source_only", "curve"), 2),
}

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--retroarch", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--driver", default="metal")
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)

core = out / "still_core.so"
subprocess.check_call(["cc", "-O2", "-fPIC", "-I" + str(ROOT / "libretro-common/include"), str(HERE / "still_core.c"),
                       "-o", str(core), "-dynamiclib" if sys.platform == "darwin" else "-shared"])
for name, text in (("blur", BLUR), ("curve", CURVE), ("source_only", SOURCE_ONLY)):
    (out / (name + ".slang")).write_text(text, encoding="utf-8")
for name, (passes, _) in PRESETS.items():
    lines = ["shaders = %d" % len(passes)]
    for i, p in enumerate(passes):
        lines += ["shader%d = %s.slang" % (i, p), "filter_linear%d = %s" % (i, "true" if i else "false")]
        if i + 1 < len(passes):
            lines += ["scale_type%d = source" % i, "scale%d = 2.0" % i]
    (out / (name + ".slangp")).write_text("\n".join(lines) + "\n", encoding="utf-8")


def picture(preset, threaded, binary):
    base = out / ("%s%s-%s" % (preset, "-threaded" if threaded else "", "binary" if binary else "source"))
    base.mkdir(exist_ok=True)
    shot = base / "shot.png"
    if shot.exists():
        shot.unlink()
    # 512x448: a window the screen is too low for is cut to what fits, a
    # few lines more or less from one run to the next
    keys = dict(video_driver=args.driver, video_scale=2, video_threaded=threaded, video_vsync=False, video_fullscreen=False,
                video_font_enable=False, menu_enable_widgets=False, video_smooth=False, video_gpu_screenshot=True,
                video_shader_enable=True, video_shader_deferred_loading=False, video_hdr_mode=0, input_driver="null", input_joypad_driver="null", audio_driver="null",
                menu_driver="null", config_save_on_exit=False, pause_nonactive=False,
                savefile_directory=base, savestate_directory=base, system_directory=base, screenshot_directory=base)
    config = base / "retroarch.cfg"
    config.write_text("".join('%s = "%s"\n' % (k, str(v).lower() if isinstance(v, bool) else v)
                              for k, v in keys.items()), encoding="utf-8")
    env = {k: v for k, v in os.environ.items() if k != "RETROARCH_METAL_AIR"}
    if not binary:
        env["RETROARCH_METAL_AIR"] = "0"
    done = subprocess.run([str(args.retroarch.resolve()), "--config", str(config), "--verbose", "-L", str(core),
                           "--set-shader", str(out / (preset + ".slangp")), "--max-frames", "120", "--max-frames-ss",
                           "--max-frames-ss-path", str(shot)],
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, timeout=120)
    log = done.stdout.decode("utf-8", "replace")
    (base / "log.txt").write_text(log, encoding="utf-8")
    bad = []
    made = log.count("[Slang] Made Metal's binary of the pass.")
    want = PRESETS[preset][1] if binary and args.driver == "metal" else 0
    if done.returncode:
        bad.append("exit status %d" % done.returncode)
    # a rebuilt chain makes its passes again
    if made < want or (made and made % max(want, 1)) or (made and not want):
        bad.append("%d passes made as binaries, not %d" % (made, want))
    for word in ("binary was refused", "makes no pipeline"):
        if word in log:
            bad.append("Metal turned a binary down")
            break
    if not shot.exists():
        bad.append("no screenshot")
    if bad:
        print("\n".join(log.splitlines()[-60:]))
    return (None if bad else read_png(str(shot))), bad


failed = False
for preset in PRESETS:
    for threaded in (False, True):
        name = preset + (", threaded video" if threaded else "")
        # the window's size is the system's to settle, and not what is
        # tested: two pictures that differ in it are taken again
        for _ in range(3):
            source, bad = picture(preset, threaded, False)
            binary, more = picture(preset, threaded, True)
            bad += more
            if bad or source[:2] == binary[:2]:
                break
        if not bad:
            w, h, a = source
            w2, h2, b = binary
            if (w, h) != (w2, h2):
                bad.append("%dx%d as source, %dx%d as binaries" % (w, h, w2, h2))
            else:
                seen, worst, off = set(), 0, 0
                for y in range(h):
                    for x in range(w):
                        p, q = a(x, y), b(x, y)
                        seen.add(p)
                        d = max(abs((p >> s & 255) - (q >> s & 255)) for s in (0, 8, 16))
                        worst = max(worst, d)
                        off += d > 2
                if len(seen) < 1000:
                    bad.append("a picture of only %d colours" % len(seen))
                # the edge of the curve may round to its other side
                if off * 1000 > w * h:
                    bad.append("%d of %d pixels differ, by up to %d" % (off, w * h, worst))
                print("%s: %dx%d, %d pixels more than 2 apart, the furthest %d" % (name, w, h, off, worst))
        print("[%s] %s%s" % ("FAIL" if bad else "pass", name, ": " + "; ".join(bad) if bad else ""))
        failed = failed or bool(bad)
sys.exit(1 if failed else 0)
