#!/bin/sh
# Fullscreen on a scaled Wayland output must size the surface in
# logical units: the first video size the context reports is the
# output's logical size, not its mode in pixels (which the driver then
# scaled a second time). Runs ./retroarch under Weston headless at a
# few scales and transforms and reads what the GL driver was handed.
set -eu

RA="${RA:-./retroarch}"
TMP="${RUNNER_TEMP:-/tmp}/wl-fs-scale"
rm -rf "$TMP"
mkdir -p "$TMP"
export XDG_RUNTIME_DIR="$TMP/xdg"
mkdir -p -m 0700 "$XDG_RUNTIME_DIR"
unset DISPLAY

cat > "$TMP/ra.cfg" <<'EOF'
video_driver = "gl"
video_context_driver = "wayland"
input_driver = "wayland"
audio_driver = "null"
video_fullscreen = "true"
video_windowed_fullscreen = "false"
video_fullscreen_x = "0"
video_fullscreen_y = "0"
video_threaded = "false"
log_verbosity = "true"
EOF

fail=0
# mode WxH, scale, transform, expected logical size
run_case ()
{
   w=$1 h=$2 scale=$3 transform=$4 want=$5
   sock="ra-fs-$scale-$transform"
   printf '[output]\nname=headless\nscale=%s\ntransform=%s\n' \
      "$scale" "$transform" > "$TMP/weston.ini"
   weston --backend=headless --renderer=pixman --width="$w" \
      --height="$h" --socket="$sock" --config="$TMP/weston.ini" \
      > "$TMP/weston-$sock.log" 2>&1 &
   wpid=$!
   i=0
   while [ ! -S "$XDG_RUNTIME_DIR/$sock" ] && [ $i -lt 60 ]; do
      sleep 0.5
      i=$((i + 1))
   done
   WAYLAND_DISPLAY="$sock" LIBGL_ALWAYS_SOFTWARE=1 \
      timeout 120 "$RA" --config="$TMP/ra.cfg" --max-frames=30 \
      --verbose > "$TMP/ra-$sock.log" 2>&1 || true
   kill $wpid 2>/dev/null || true
   wait $wpid 2>/dev/null || true
   got=$(sed -n 's/.*\[GL\] Detecting screen resolution: \([0-9]*x[0-9]*\).*/\1/p' \
      "$TMP/ra-$sock.log" | head -n 1)
   if [ "$got" = "$want" ]; then
      echo "ok   scale=$scale transform=$transform: $got"
   else
      echo "FAIL scale=$scale transform=$transform: got '$got', want $want"
      tail -n 40 "$TMP/ra-$sock.log"
      fail=1
   fi
}

# Weston headless takes --width/--height as the logical size
run_case 1440 3120 3 normal    1440x3120
run_case 1280 720  2 rotate-90 720x1280
run_case 1280 720  1 normal    1280x720

exit $fail
