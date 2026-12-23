#!/bin/bash
# Shader history through the Vulkan driver's repeated frames.
#
# Vulkan has no swap interval above 1, so the driver presents a frame
# that many times itself. Each repeat used to be drawn anew, shaders
# and all, which moved their history and feedback on by a frame the
# core never made: OriginalHistory1 was the frame being shown for every
# refresh but the first.
#
# A core that alternates white and black frames is run through a shader
# that shows the difference between a frame and the one before it: the
# window is white for as long as the two are the core's. It is
# photographed 40 times at each interval, and one dark photograph
# fails. At interval 1 nothing is repeated, which checks the rest of
# the setup. Where the Vulkan validation layers are installed, they
# have nothing to say.
#
# Usage: run.sh [directory with retroarch]   (default: the repo root)
# Needs: xvfb-run, xwd, python3, a C compiler, a software Vulkan
# driver (Mesa's lavapipe).
set -u

here=$(cd "$(dirname "$0")" && pwd)
root=${1:-$(cd "$here/../../.." && pwd)}

for t in xvfb-run xwd python3; do
   command -v $t >/dev/null 2>&1 || { echo "no $t" >&2; exit 1; }
done
[ -x "$root/retroarch" ] || { echo "no retroarch in $root" >&2; exit 1; }

if [ -z "${IN_XVFB:-}" ]; then
   IN_XVFB=1 exec xvfb-run -a -s "-screen 0 640x480x24" "$0" "$root"
fi

work=$(mktemp -d)
app=
trap 'kill $app 2>/dev/null; rm -rf "$work"' EXIT

${CC:-cc} -shared -fPIC -O1 -Wall \
   -I"$here/../../../libretro-common/include" \
   -o "$work/history_core.so" "$here/history_core.c" \
   || { echo "the core did not build" >&2; exit 1; }

cat > "$work/history.slang" <<'SLANG'
#version 450
layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
} global;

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
layout(set = 0, binding = 2) uniform sampler2D Original;
layout(set = 0, binding = 3) uniform sampler2D OriginalHistory1;
void main()
{
   vec3 now  = texture(Original, vTexCoord).rgb;
   vec3 then = texture(OriginalHistory1, vTexCoord).rgb;
   FragColor = vec4(abs(now - then), 1.0);
}
SLANG
cat > "$work/history.slangp" <<'SLANGP'
shaders = 1
shader0 = history.slang
filter_linear0 = false
SLANGP

layers=
if ls /usr/share/vulkan/explicit_layer.d/*khronos_validation* >/dev/null 2>&1; then
   layers=VK_LAYER_KHRONOS_validation
fi

# how many of the photographs have a dark middle
dark() {
   python3 - "$@" <<'PY'
import struct, sys
dark = 0
for path in sys.argv[1:]:
    d = open(path, 'rb').read()
    h = struct.unpack('>25I', d[:100])
    width, height, bpp, stride = h[4], h[5], h[11] // 8, h[12]
    at = h[0] + h[19] * 12 + (height // 2) * stride + (width // 2) * bpp
    dark += max(d[at:at + 3]) < 128
print(dark)
PY
}

failures=0
for interval in 1 2 3 6; do
   cat > "$work/retroarch.cfg" <<CFG
video_driver = "vulkan"
video_context_driver = "vk_x"
video_fullscreen = "true"
video_windowed_fullscreen = "true"
video_vsync = "true"
video_threaded = "false"
video_refresh_rate = "$((60 * interval))"
video_swap_interval = "$interval"
video_autoswitch_refresh_rate = "3"
video_shader_enable = "true"
video_font_enable = "false"
menu_driver = "null"
menu_enable_widgets = "false"
input_driver = "x"
audio_driver = "null"
pause_nonactive = "false"
config_save_on_exit = "false"
frontend_log_level = "0"
CFG
   log=$work/$interval.log
   ( cd "$root" && VK_INSTANCE_LAYERS=$layers \
        exec ./retroarch --verbose -c "$work/retroarch.cfg" \
        --set-shader "$work/history.slangp" \
        -L "$work/history_core.so" ) > "$log" 2>&1 &
   app=$!
   # drawn for the first time once the core's picture is there
   up=
   for i in $(seq 1 120); do
      kill -0 $app 2>/dev/null || break
      xwd -root -silent > "$work/up.xwd" 2>/dev/null
      if [ "$(dark "$work/up.xwd")" = 0 ]; then up=1; break; fi
      sleep 0.25
   done
   sleep 1
   rm -f "$work"/shot.*.xwd
   for i in $(seq 1 40); do
      xwd -root -silent > "$work/shot.$i.xwd" 2>/dev/null
   done
   kill $app 2>/dev/null; wait $app 2>/dev/null; app=
   n=$(dark "$work"/shot.*.xwd)
   errs=$(grep -ac 'VUID\|Validation Error' "$log")
   if [ -n "$up" ] && [ "$n" = 0 ] && [ "$errs" = 0 ]; then
      echo "[pass] interval $interval: the frame before is the core's in all 40 photographs;" \
           "validation layers: $([ -n "$layers" ] && echo "no errors" || echo "not installed")"
   else
      echo "[FAIL] interval $interval: picture up: ${up:-0}, dark in $n of 40 (want 0)," \
           "validation errors $errs (want 0)"
      sed 's/\x1b\[[0-9;]*m//g' "$log" | grep -a 'ERROR\|VUID' | tail -10
      failures=$((failures + 1))
   fi
done

if [ "$failures" != 0 ]; then
   echo "FAIL vulkan_swap_interval: $failures"
   exit 1
fi
echo "PASS vulkan_swap_interval"
