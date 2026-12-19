#!/bin/sh
# Run after a non-Qt build. Include the driver in the test translation
# unit so we can exercise pointer dispatch without exporting private APIs.
set -eu
cd "$(dirname "$0")/../../.."
dir=samples/menu/materialui_settings
tmp=$(mktemp -d "$dir/build.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
test -f obj-unix/release/menu/drivers/materialui.o || {
   echo "Build RetroArch with MaterialUI first" >&2
   exit 1
}
make -n -W retroarch.c > "$tmp/commands"
grep ' -o obj-unix/release/retroarch\.o retroarch\.c' "$tmp/commands" > "$tmp/cc"
grep ' -o retroarch ' "$tmp/commands" > "$tmp/ld"
sed "s#-o obj-unix/release/retroarch\.o #-Dmain=rarch_harness_unused_main -o $tmp/main.o #" "$tmp/cc" | sh
sed "s#-o obj-unix/release/retroarch\.o retroarch\.c#-o $tmp/test.o $dir/materialui_settings_test.c#" "$tmp/cc" | sh
sed -e "s#obj-unix/release/retroarch\.o#$tmp/main.o $tmp/test.o#" \
    -e 's#obj-unix/release/menu/drivers/materialui\.o##' \
    -e "s# -o retroarch # -o $tmp/test #" "$tmp/ld" | sh
"$tmp/test"
