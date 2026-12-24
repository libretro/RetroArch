#!/usr/bin/env bash
# Run from the repository root after generating the Wayland protocols.
set -eu
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
gcc -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
   -DHAVE_MENU -DHAVE_WAYLAND -DHAVE_RQR -DHAVE_THREADS -DHAVE_RPNG \
   -I. -Ideps -Ilibretro-common/include samples/menu/qr/weston.c \
   gfx/common/wayland/xdg-shell.c frontend/drivers/clipboard_desktop.c \
   libretro-common/formats/qr/rqr{,_scan}.c \
   libretro-common/encodings/encoding_{crc32,deflate}.c \
   libretro-common/rthreads/rthreads.c -pthread -lwayland-client -o "$tmp/client"

# Keep simulated input and all selection changes off the user's displays.
xvfb-run -a bash -s -- "$tmp" <<'PRIVATE'
set -eu
cd "$1"
unset WAYLAND_SOCKET
export XDG_RUNTIME_DIR="$PWD" WAYLAND_DISPLAY=qr-test RQR_PRIVATE_WESTON=1
weston --backend=x11-backend.so --renderer=pixman --shell=kiosk-shell.so \
   --width=800 --height=600 --no-config --socket=qr-test --idle-time=0 >weston.log 2>&1 &
compositor=$!
client=
cleanup() {
   if [ -n "$client" ]; then kill "$client" 2>/dev/null || true; fi
   kill "$compositor" 2>/dev/null || true
   wait || true
}
trap cleanup EXIT
for i in {1..100}; do
   window=$(xwininfo -root -tree | awk '/800x600/{print $1;exit}')
   if [ -n "$window" ] && [ -S qr-test ]; then break; fi
   sleep .05
done
if [ -z "$window" ] || [ ! -S qr-test ]; then cat weston.log; exit 1; fi
xdotool windowfocus "$window"
timeout 25 ./client >client.log 2>&1 &
client=$!
expect() {
   for i in {1..100}; do
      if grep -q "^$1" client.log; then return; fi
      if ! kill -0 "$client" 2>/dev/null; then break; fi
      sleep .04
   done
   cat client.log weston.log
   exit 1
}
expect ready
sleep .3
for i in 0 1; do
   xdotool mousemove --window "$window" 250 300 sleep .1 mousedown 1 sleep .1 \
      mousemove --window "$window" 275 300 sleep .1 \
      mousemove --window "$window" 620 300 sleep .1 mouseup 1
   expect "pass $i"
done
for i in 2 3; do
   xdotool mousemove --window "$window" 250 300 sleep .1 click 1
   expect "pass $i"
done
cat client.log
wait "$client"
client=
PRIVATE
