#!/bin/sh
# Builds the Save Backups menu harness.
#
# Links the SHIPPING objects of a built RetroArch with only main()
# replaced, and builds samples/runloop/save_e2e's core beside it.
# Requires a completed NON-Qt build (with Qt enabled main() lives in
# ui_qt.o and drags the Qt UI in).
#
#   ./configure --disable-qt
#   make
#   samples/menu/save_backups/build.sh
#   samples/menu/save_backups/save_backups_menu_test <empty run dir>
#
# MAKE_ARGS selects the tree build to link (for a sanitizer build, the
# same make arguments that produced it). The compile and the link reuse
# the project's own command lines, taken from make -n.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=samples/menu/save_backups
MAKE_ARGS=${MAKE_ARGS:-}

# Functions the test intercepts, one per line
wraps=""
wraps="$wraps -Wl,--wrap=task_cloud_sync_held"
wraps="$wraps -Wl,--wrap=runloop_msg_queue_push"
wraps="$wraps -Wl,--wrap=runloop_save_load_release"
wraps="$wraps -Wl,--wrap=task_push_load_content_with_new_core_from_menu"
wraps="$wraps -Wl,--wrap=save_find_use_select"

cd "$root"

cc_line=$(mktemp)
ld_line=$(mktemp)
trap 'rm -f "$cc_line" "$ld_line"' EXIT

touch retroarch.c
make -n $MAKE_ARGS 2>/dev/null | grep -E '\-o obj-unix/[^/ ]+/retroarch\.o' | head -1 > "$cc_line"
if [ ! -s "$cc_line" ]; then
   echo "could not determine the compile command for retroarch.o" >&2
   make -n $MAKE_ARGS 2>&1 | grep -iE 'config\.mk|error' | head -3 >&2
   echo "(a configured, built Makefile tree is needed: ./configure --disable-qt && make $MAKE_ARGS)" >&2
   exit 1
fi
objdir=$(grep -oE 'obj-unix/[^/ ]+/retroarch\.o' "$cc_line" | head -1 | sed 's#/retroarch\.o##')
if [ ! -f "$objdir/gfx/video_driver.o" ]; then
   echo "build RetroArch first: ./configure --disable-qt && make $MAKE_ARGS" >&2
   exit 1
fi

sed "s#-o $objdir/retroarch\.o#-Dmain=rarch_harness_unused_main -o $out/retroarch_nomain.o#" \
   "$cc_line" | sh

sed -e "s#-o $objdir/retroarch\.o#-o $out/harness_main.o#" \
    -e "s# retroarch\.c# $out/save_backups_menu_test.c#" \
   "$cc_line" | sh

rm -f retroarch retroarch_debug
make -n $MAKE_ARGS 2>/dev/null | grep -E ' -o retroarch(_debug)? ' | tail -1 > "$ld_line"
if [ ! -s "$ld_line" ]; then
   echo "could not determine the link command" >&2
   exit 1
fi

sed -e "s#$objdir/retroarch\.o#$out/retroarch_nomain.o $out/harness_main.o#" \
    -e "s#-o retroarch #-o $out/save_backups_menu_test $wraps #" \
    -e "s#-o retroarch_debug #-o $out/save_backups_menu_test $wraps #" \
   "$ld_line" | sh

# The core: a plain shared library, no sanitizer, built with the
# compiler the tree's compile line names. The test installs a copy.
# rtime.c: retro_sleep() is out of line on Windows and macOS.
core_cc=$(awk '{print $1}' "$cc_line")
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include \
   -o $out/save_e2e_core.so samples/runloop/save_e2e/save_e2e_core.c \
   libretro-common/time/rtime.c

# a Windows link names the binary .exe
exe=$out/save_backups_menu_test
[ -f $exe ] || exe=$exe.exe
for f in $out/retroarch_nomain.o $out/harness_main.o $exe $out/save_e2e_core.so; do
   if [ ! -f "$f" ]; then
      echo "build.sh: $f was not produced" >&2
      exit 1
   fi
done

echo "built $out/save_backups_menu_test and $out/save_e2e_core.so"
