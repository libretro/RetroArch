#!/usr/bin/env bash
# A shader preset given at the start is loaded beside the frames: the
# core's first frame is drawn before the preset is ready, the preset
# goes on screen by itself, and the picture is then the one that a load
# inside the driver's start draws (video_shader_deferred_loading off).
# RetroArch also has to end cleanly while the preset is still loading.
# On glcore and gl the same is held for a core that draws with OpenGL,
# and glcore draws one picture with a preset in slang and in GLSL.
#
# Run with a retroarch built with the driver, and X11 but on macOS, in
# the repo's root:
#    run.sh [vulkan|glcore [context driver]|gl [context driver]|metal]
set -u
driver=${1:-vulkan}   # vulkan, glcore, gl or metal
preset=test.slangp
[ "$driver" = gl ] && preset=test.glslp
ctx=${2:-}           # its context driver, or the first that works
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
screen=
[ "$(uname)" = Darwin ] || screen=xvfb-run
for t in $screen python3; do
   command -v $t >/dev/null 2>&1 || { echo "no $t" >&2; exit 1; }
done
[ -x "$root/retroarch" ] || { echo "no retroarch in $root" >&2; exit 1; }
${CC:-cc} -shared -fPIC -O1 -Wall -I"$root/libretro-common/include" \
   -o "$work/shader_start_core.so" "$here/shader_start_core.c" \
   || { echo "the core did not build" >&2; exit 1; }

# eight passes, the last through a lookup texture that swaps channels
python3 - "$work" <<'PY'
import struct, sys, zlib
d = sys.argv[1]
def chunk(t, b):
    return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
rows = b''.join(b'\0' + bytes(v for x in range(256) for v in (255 - x, x, 128)) for y in range(16))
open(d + '/lut.png', 'wb').write(b'\x89PNG\r\n\x1a\n'
    + chunk(b'IHDR', struct.pack('>IIBBBBB', 256, 16, 8, 2, 0, 0, 0))
    + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))
src = '''#version 450
layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; } global;
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;
void main() { gl_Position = global.MVP * Position; vTexCoord = TexCoord; }
#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;
%s
void main() { vec3 c = texture(Source, vTexCoord).rgb; FragColor = vec4(%s, 1.0); }
'''
n = 8
preset = 'shaders = %d\n' % n
for i in range(n):
    last = i == n - 1
    open('%s/pass%d.slang' % (d, i), 'w').write(src % (
        'layout(set = 0, binding = 3) uniform sampler2D LUT;' if last else '',
        'texture(LUT, vec2(c.r, 0.5)).rgb' if last else 'c * %.2f + 0.01' % (0.99 - i * 0.01)))
    preset += 'shader%d = pass%d.slang\nfilter_linear%d = false\n' % (i, i, i)
open(d + '/test.slangp', 'w').write(preset + 'textures = "LUT"\nLUT = lut.png\n')
# and the same in GLSL
src = '''#if defined(VERTEX)
attribute vec4 VertexCoord;
attribute vec4 TexCoord;
varying vec2 vTexCoord;
uniform mat4 MVPMatrix;
void main() { gl_Position = MVPMatrix * VertexCoord; vTexCoord = TexCoord.xy; }
#elif defined(FRAGMENT)
#ifdef GL_ES
precision mediump float;
#endif
varying vec2 vTexCoord;
uniform sampler2D Texture;
%s
void main() { vec3 c = texture2D(Texture, vTexCoord).rgb; gl_FragColor = vec4(%s, 1.0); }
#endif
'''
for i in range(n):
    last = i == n - 1
    open('%s/pass%d.glsl' % (d, i), 'w').write(src % (
        'uniform sampler2D LUT;' if last else '',
        'texture2D(LUT, vec2(c.r, 0.5)).rgb' if last else 'c * %.2f + 0.01' % (0.99 - i * 0.01)))
    preset = preset.replace('pass%d.slang' % i, 'pass%d.glsl' % i)
open(d + '/test.glslp', 'w').write(preset + 'textures = "LUT"\nLUT = lut.png\n')
PY

# "$@" on a screen of its own, where there is a virtual one to have
on_screen() {
   if [ -n "$screen" ]; then
      timeout 120 xvfb-run -a -s "-screen 0 1280x960x24" "$@"
   else
      perl -e 'alarm 120; exec @ARGV' "$@"
   fi
}

play() {  # $1 name, $2 deferred, $3 threaded, $4 frames
   mkdir -p "$work/$1/cache"
   cat > "$work/$1.cfg" <<CFG
video_driver = "$driver"
video_context_driver = "$ctx"
video_threaded = "$3"
video_vsync = "false"
video_fullscreen = "false"
video_font_enable = "false"
video_gpu_screenshot = "true"
video_shader_enable = "true"
video_shader_deferred_loading = "$2"
audio_driver = "null"
input_driver = "null"
input_joypad_driver = "null"
menu_driver = "null"
pause_nonactive = "false"
config_save_on_exit = "false"
cache_directory = "$work/$1/cache"
CFG
   ( cd "$root" && on_screen ./retroarch --verbose -c "$work/$1.cfg" --set-shader "$work/$preset" \
        --max-frames="$4" --max-frames-ss --max-frames-ss-path="$work/$1.png" \
        -L "$work/shader_start_core.so" ) > "$work/$1.log" 2>&1
}

line() { grep -an -m1 "$2" "$work/$1.log" | cut -d: -f1; }

failures=0
say() {
   if [ "$2" = 0 ]; then echo "[pass] $1"; else
      echo "[FAIL] $1"; failures=$((failures + 1)); fi
}

cases() {  # $1: what the lines are headed with
play sync false false 60; rc=$?
[ $rc = 0 ] && [ -s "$work/sync.png" ] && [ -z "$(line sync 'Deferred load')" ]
say "$1loaded at the start: ended with $rc" $?
for threaded in false true; do
   name=later_$threaded
   play $name true $threaded 600; rc=$?
   first=$(line $name 'shader_start frame 0$')
   ready=$(line $name 'Deferred load complete')
   [ $rc = 0 ] && [ -n "$first" ] && [ -n "$ready" ] && [ "$first" -lt "$ready" ]
   say "$1threaded video $threaded: frame 0 at line ${first:-none}, the preset ready at line ${ready:-none}, ended with $rc" $?
   cmp -s "$work/sync.png" "$work/$name.png"
   say "$1threaded video $threaded: the picture of a load at the start" $?
   play end_$threaded true $threaded 1; rc=$?
   [ $rc = 0 ]
   say "$1threaded video $threaded: ended with $rc while loading" $?
done
}
kinds() {
   cases "$1"
   # glcore loads the older presets too
   if [ "$driver" = glcore ]; then
      cp "$work/sync.png" "$work/slang.png"
      preset=test.glslp
      cases "$1GLSL, "
      # the same passes, none of them filtered
      cmp -s "$work/slang.png" "$work/sync.png"
      say "$1GLSL: the picture that the slang preset draws" $?
      preset=test.slangp
   fi
}
kinds ""
# a core that draws in a GL context of its own
if [ "$driver" = glcore ] || [ "$driver" = gl ]; then
   export SHADER_START_HW="$driver"
   kinds "hardware core, "
fi
if [ $failures != 0 ]; then
   for l in "$work"/*.log; do echo "--- $l"; tail -40 "$l"; done
   exit 1
fi
echo "shader_start: $driver $ctx OK"
