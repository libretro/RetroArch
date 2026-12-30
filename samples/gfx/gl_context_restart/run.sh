#!/bin/sh
# Has a core that asks for its OpenGL contexts to be kept restart the
# video, and checks that they were: see gl_context_restart_core.c.
#
#   run.sh path/to/retroarch x|egl_x|sdl|sdl_egl|sdl3|sdl3_egl|wayland|kms...
#
# x, egl_x and SDL's, on GLX and on EGL, run under Xvfb and wayland under a headless Weston. kms
# boots a kernel with vkms in a VM (../drm_vkms_live/run_vm.sh) and runs
# RetroArch there on the card itself, where the card has to stay open and
# DRM master has to come back. Each is run on gl and on glcore, with
# threaded video and without; kms, which takes minutes where the VM is
# emulated, on half of those. All draw with Mesa's llvmpipe.
#
# With threaded video on EGL, a core that does not ask restarts it too:
# its context must be given up before it is destroyed, and where no
# share context can be made the core must still be handed one. SDL's
# run it too, without the latter.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
ra=$(realpath "$1")
shift
core=$here/gl_context_restart_libretro.so
drop=$here/gl_context_restart_drop_libretro.so
shim=$here/gl_context_restart_shim.so
work=$(mktemp -d)
comp=
trap '[ -z "$comp" ] || kill $comp 2>/dev/null; rm -rf "$work"' EXIT
failed=0

config() {
   cat <<EOF
video_driver = "$2"
video_context_driver = "$1"
video_threaded = "$3"
video_fullscreen = "$4"
video_vsync = "false"
input_driver = "null"
joypad_driver = "null"
audio_driver = "null"
audio_sync = "false"
menu_driver = "null"
load_dummy_on_core_shutdown = "false"
config_save_on_exit = "false"
pause_nonactive = "false"
EOF
}

# The core's own word, and the frontend's that it reused them each time
judge() {
   kept=$(grep -c 'Using cached GL context' "$2" || true)
   if grep -q '^PASS gl_context_restart' "$2" && [ "$kept" -eq 4 ]; then
      echo "PASS $1: $(sed -n 's/^PASS gl_context_restart: //p' "$2")"
   else
      echo "FAIL $1: kept $kept times of 4"
      grep -v '^\[DEBUG\]\|\] Mode [0-9]' "$2" | tail -n 40
      failed=1
   fi
}

judge_drop() {
   if grep -q '^PASS gl_context_restart' "$2" \
         && ! grep -q 'destroyed a context current elsewhere' "$2" \
         && ! grep -q 'could not be made current' "$2"; then
      echo "PASS $1: $(sed -n 's/^PASS gl_context_restart: //p' "$2")"
   else
      echo "FAIL $1"
      grep -v '^\[DEBUG\]\|\] Mode [0-9]' "$2" | tail -n 40
      failed=1
   fi
}

# A file, and all it links, at the same places in the VM
into_vm() {
   for f in "$1" $(ldd "$1" | sed -n 's/.*=> \(\/[^ ]*\).*/\1/p'); do
      mkdir -p "$work/vm$(dirname "$f")"
      [ -e "$work/vm$f" ] || cp -L "$f" "$work/vm$f"
   done
}

vm_files() {
   # /usr/lib and not /lib, which are one on the host only
   lib=$(realpath "$(dirname "$(ldd "$ra" \
      | sed -n 's/.*libEGL.so.1 => \(\/[^ ]*\).*/\1/p')")")
   mkdir -p "$work/vm/usr/share/glvnd/egl_vendor.d"
   cp /usr/share/glvnd/egl_vendor.d/*mesa* "$work/vm/usr/share/glvnd/egl_vendor.d/"
   # what glvnd, EGL and GBM open by name; not every Mesa has them all
   for f in "$lib"/libEGL_mesa.so.0 "$lib"/libGLX_mesa.so.0 \
         "$lib"/libOpenGL.so.0 "$lib"/libGL.so.1 "$lib"/libGLESv2.so.2 \
         "$lib"/gbm/dri_gbm.so "$lib"/dri/kms_swrast_dri.so \
         "$lib"/dri/swrast_dri.so; do
      [ ! -e "$f" ] || into_vm "$f"
   done
   into_vm "$core"
   cp "$core" "$work/vm/core.so"
}

export LIBGL_ALWAYS_SOFTWARE=1 HOME="$work"
for ctx in "$@"; do
   name=$ctx
   case $ctx in
      sdl)
         name=gl_sdl
         export SDL_VIDEODRIVER=x11 SDL_VIDEO_X11_FORCE_EGL=0
         ;;
      sdl_egl)
         name=gl_sdl
         export SDL_VIDEODRIVER=x11 SDL_VIDEO_X11_FORCE_EGL=1
         ;;
      sdl3)
         name=gl_sdl3
         export SDL_VIDEO_DRIVER=x11 SDL_VIDEO_FORCE_EGL=0
         ;;
      sdl3_egl)
         name=gl_sdl3
         export SDL_VIDEO_DRIVER=x11 SDL_VIDEO_FORCE_EGL=1
         ;;
      kms)
         vm_files
         ;;
      wayland)
         export XDG_RUNTIME_DIR="$work/run"
         mkdir -p -m 700 "$XDG_RUNTIME_DIR"
         weston --backend=headless --renderer=pixman --socket=restart \
            --no-config > "$work/weston" 2>&1 &
         comp=$!
         n=0
         while [ ! -S "$XDG_RUNTIME_DIR/restart" ]; do
            n=$((n + 1))
            [ $n -lt 50 ] || { cat "$work/weston"; exit 1; }
            sleep 0.2
         done
         ;;
   esac
   for driver in gl glcore; do
      for threaded in false true; do
         log=$work/log
         case $ctx-$driver-$threaded in
            kms-gl-false|kms-glcore-true) continue ;;
         esac
         case $ctx in
            kms)
               config kms $driver $threaded true > "$work/vm/restart.cfg"
               VM_FILES=$work/vm VM_MEMORY=3000 \
                  "$here/../drm_vkms_live/run_vm.sh" "$ra" -v \
                  -c /restart.cfg -L /core.so > "$log" 2>&1 || true
               ;;
            wayland)
               config wayland $driver $threaded false > "$work/restart.cfg"
               env -u DISPLAY WAYLAND_DISPLAY=restart timeout 120 "$ra" -v \
                  -c "$work/restart.cfg" -L "$core" > "$log" 2>&1 || true
               ;;
            *)
               config $name $driver $threaded false > "$work/restart.cfg"
               env -u WAYLAND_DISPLAY timeout 120 xvfb-run -a \
                  -s '-screen 0 640x480x24' "$ra" -v \
                  -c "$work/restart.cfg" -L "$core" > "$log" 2>&1 || true
               ;;
         esac
         judge "$ctx $driver, threaded video $threaded" "$log"
      done
   done
   log=$work/log
   case $ctx in
      kms)
         config kms gl true true > "$work/vm/restart.cfg"
         cp "$drop" "$work/vm/core.so"
         VM_FILES=$work/vm VM_MEMORY=3000 \
            "$here/../drm_vkms_live/run_vm.sh" "$ra" -v \
            -c /restart.cfg -L /core.so > "$log" 2>&1 || true
         judge_drop "kms gl, contexts dropped" "$log"
         ;;
      sdl|sdl_egl|sdl3|sdl3_egl)
         for driver in gl glcore; do
            config $name $driver true false > "$work/restart.cfg"
            env -u WAYLAND_DISPLAY timeout 120 xvfb-run -a \
               -s '-screen 0 640x480x24' "$ra" -v \
               -c "$work/restart.cfg" -L "$drop" > "$log" 2>&1 || true
            judge_drop "$ctx $driver, contexts dropped" "$log"
         done
         ;;
      egl_x|wayland)
         for driver in gl glcore; do
            for hide in none noshare; do
               config $ctx $driver true false > "$work/restart.cfg"
               if [ $ctx = wayland ]; then
                  env -u DISPLAY WAYLAND_DISPLAY=restart LD_PRELOAD="$shim" \
                     EGL_HW_CORE_SHIM=$hide timeout 120 "$ra" -v \
                     -c "$work/restart.cfg" -L "$drop" > "$log" 2>&1 || true
               else
                  env -u WAYLAND_DISPLAY timeout 120 xvfb-run -a \
                     -s '-screen 0 640x480x24' \
                     env LD_PRELOAD="$shim" EGL_HW_CORE_SHIM=$hide "$ra" -v \
                     -c "$work/restart.cfg" -L "$drop" > "$log" 2>&1 || true
               fi
               judge_drop "$ctx $driver, contexts dropped, hiding $hide" "$log"
            done
         done
         ;;
   esac
done
exit $failed
