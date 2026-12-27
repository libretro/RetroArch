#!/bin/bash
# The Vulkan driver's repeated frames at swap intervals above 1.
#
# Vulkan has no swap interval above 1, so the driver presents a frame
# that many times itself. A repeat is not a frame to a shader: its
# history and feedback stay where the core's frame left them, and
# OriginalHistory1 is the frame before for every refresh.
#
# A core that alternates white and black frames is run through a shader
# that shows the difference between a frame and the one before it: the
# window is white for as long as the two are the core's. It is
# photographed 40 times at each interval, and one dark photograph
# fails. At interval 1 nothing is repeated, which checks the rest of
# the setup. Where the Vulkan validation layers are installed, they
# have nothing to say.
#
# repeat_layer.c counts how the repeats are made. Behind a shader each
# is a copy of the frame's picture, kept once a frame. Without one the
# stock chain draws a repeat from the frame's texture: no picture is
# kept and none copied. And a frame that had no image to draw in - the
# layer minimises the window for a while - is not followed by copies of
# a picture kept before it.
#
# Those frames redraw the last one from the texture of the slot that
# took it. Run on a ThreadSanitizer build of the frontend, the next
# frame's upload into that texture does not race the redraw's read.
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

${CC:-cc} -std=gnu89 -shared -fPIC -O1 -Wall \
   -Werror=declaration-after-statement \
   -I"$here/../../../gfx/include" \
   -o "$work/librepeat_layer.so" "$here/repeat_layer.c" \
   || { echo "the layer did not build" >&2; exit 1; }
cat > "$work/repeat_layer.json" <<'JSON'
{
 "file_format_version": "1.1.2",
 "layer": {
  "name": "VK_LAYER_RA_repeat",
  "type": "GLOBAL",
  "library_path": "./librepeat_layer.so",
  "api_version": "1.3.0",
  "implementation_version": "1",
  "description": "Counts copies into and out of swapchain images"
 }
}
JSON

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
    if len(d) < 100:
        # xwd came back with nothing
        dark += 1
        continue
    h = struct.unpack('>25I', d[:100])
    width, height, bpp, stride = h[4], h[5], h[11] // 8, h[12]
    at = h[0] + h[19] * 12 + (height // 2) * stride + (width // 2) * bpp
    dark += max(d[at:at + 3]) < 128
print(dark)
PY
}

# the layer's last counts in $log: presents, kept, copied, stale
counts() {
   set -- $(grep -a 'repeat-layer: presents' "$log" | tail -1)
   presents=${4:-0}; kept=${6:-0}; copied=${8:-0}; stale=${10:-0}
}

# waits for the layer to have counted $1 presents; false when it never does
presented() {
   for i in $(seq 1 120); do
      counts
      [ "$presents" -ge "$1" ] && return 0
      kill -0 $app 2>/dev/null || return 1
      sleep 0.25
   done
   return 1
}

# start <name> <interval> <shader: 1 or 0> [layer settings]
start() {
   name=$1; interval=$2; shader=$3; shift 3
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
video_shader_deferred_loading = "false"
frontend_log_level = "0"
CFG
   log=$work/$name.log
   preset=
   [ "$shader" = 1 ] && preset="--set-shader $work/history.slangp"
   ( cd "$root" && exec env "$@" REPEAT_LAYER_INTERVAL=$interval \
        VK_ADD_LAYER_PATH="$work" \
        VK_INSTANCE_LAYERS="${layers:+$layers:}VK_LAYER_RA_repeat" \
        ./retroarch --verbose -c "$work/retroarch.cfg" $preset \
        -L "$work/history_core.so" ) > "$log" 2>&1 &
   app=$!
}

# stop: ends the run and reads what it left
stop() {
   kill $app 2>/dev/null; wait $app 2>/dev/null; app=
   counts
   errs=$(grep -ac 'VUID\|Validation Error' "$log")
   # ThreadSanitizer reports of a copy made by vulkan_frame itself
   raced=$(awk '/ vulkan_frame / && last ~ / memcpy / { n++ } { last = $0 }
                END { print n + 0 }' "$log")
}

fail() {
   echo "[FAIL] $1"
   sed 's/\x1b\[[0-9;]*m//g' "$log" | grep -a 'ERROR\|VUID' | tail -10
   failures=$((failures + 1))
}

failures=0
valid=$([ -n "$layers" ] && echo "no errors" || echo "not installed")
for interval in 1 2 3 4; do
   start $interval $interval 1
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
      for again in 1 2 3; do
         xwd -root -silent > "$work/shot.$i.xwd" 2>/dev/null
         [ -s "$work/shot.$i.xwd" ] && break
      done
   done
   stop
   n=$(dark "$work"/shot.*.xwd)
   # every repeat a copy of a frame kept once; none at interval 1
   made=1
   if [ "$interval" = 1 ]; then
      [ "$kept" = 0 ] && [ "$copied" = 0 ] || made=0
   else
      [ "$kept" -gt 0 ] && [ "$copied" -ge "$kept" ] && [ "$stale" = 0 ] || made=0
   fi
   if [ -n "$up" ] && [ "$n" = 0 ] && [ "$errs" = 0 ] && [ "$made" = 1 ]; then
      echo "[pass] interval $interval: the frame before is the core's in all 40 photographs," \
           "$kept kept and $copied copied; validation layers: $valid"
   else
      fail "interval $interval: picture up: ${up:-0}, dark in $n of 40 (want 0), kept $kept, copied $copied, stale $stale, validation errors $errs (want 0)"
   fi
done

# The stock chain: its repeats are drawn, with no picture kept or copied
start stock 2 0
presented 64 && shown=1 || shown=0
stop
if [ "$shown" = 1 ] && [ "$kept" = 0 ] && [ "$copied" = 0 ] && [ "$errs" = 0 ]; then
   echo "[pass] stock chain at interval 2: $presents presents, nothing kept or copied;" \
        "validation layers: $valid"
else
   fail "stock chain at interval 2: presented: $shown, kept $kept (want 0), copied $copied (want 0), validation errors $errs (want 0)"
fi

# A minimised window: frames with no image, then one that has an image
# to present but drew in none. Six times, the window back at a different
# point of a frame's presents each time.
start hidden 2 1 REPEAT_LAYER_HIDE_EVERY=32
back=0
for i in $(seq 1 240); do
   back=$(grep -ac 'repeat-layer: window shown' "$log")
   [ "$back" -ge 6 ] && break
   kill -0 $app 2>/dev/null || break
   sleep 0.25
done
stop
if [ "$back" -ge 6 ] && [ "$copied" -gt 0 ] && [ "$stale" = 0 ] && [ "$errs" = 0 ] \
      && [ "$raced" = 0 ]; then
   echo "[pass] minimised and back $back times at interval 2: $copied copied, each of its own frame;" \
        "validation layers: $valid"
else
   fail "minimised and back at interval 2: back $back times (want 6 or more), copied $copied, stale $stale (want 0), validation errors $errs (want 0), upload races $raced (want 0)"
fi

if [ "$failures" != 0 ]; then
   echo "FAIL vulkan_swap_interval: $failures"
   exit 1
fi
echo "PASS vulkan_swap_interval"
