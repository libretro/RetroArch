#!/bin/sh
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here" && cd ../../.. && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "${tmp:?}"' EXIT
cd "$tmp"
export HOME="$tmp" XDG_CONFIG_HOME="$tmp" XDG_DATA_HOME="$tmp" XDG_CACHE_HOME="$tmp"
unset DISPLAY DBUS_SESSION_BUS_ADDRESS
export WAYLAND_DISPLAY=/nonexistent
cat > frontend.cfg <<EOF
video_driver = "null"
audio_driver = "null"
audio_enable = "false"
input_driver = "null"
input_joypad_driver = "null"
video_vsync = "false"
config_save_on_exit = "false"
EOF
printf 'first ROM' > first.bin
printf 'second ROM' > second.bin
"$root/retroarch" > help.log 2>&1
grep '^Usage:' help.log
rc=0
"$here/no_menu_unload_test" frontend.cfg "$here/harness_core_nohw.so" \
   first.bin second.bin > unload.log 2>&1 || rc=$?
if [ "$rc" -ne 0 ]; then
   cat unload.log
   echo "No-menu unload harness exited with status $rc" >&2
   exit "$rc"
fi
grep '^PASS: early no-menu unload completed once with failure$' unload.log \
   || { cat unload.log; exit 1; }
