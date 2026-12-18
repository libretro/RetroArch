#!/bin/sh
# Builds the staged content load harness.
#
# Links the SHIPPING objects of a built RetroArch with only main()
# replaced - nothing is stubbed. Requires a completed NON-Qt build
# (with Qt enabled main() lives in ui_qt.o and drags the Qt UI in).
#
# The harness is meant to run under a sanitizer, so the build it links
# is selected with the same make arguments used to produce it, passed
# through MAKE_ARGS:
#
#   ./configure --disable-qt
#   make -j8 SANITIZER=address,undefined DEBUG=1
#   MAKE_ARGS="SANITIZER=address,undefined DEBUG=1" \
#      samples/tasks/content_load/build.sh
#   samples/tasks/content_load/content_load_test
#
# With MAKE_ARGS empty it links the plain release build. Both the
# compile and the link reuse the project's own command lines, taken
# from make -n, so the harness cannot drift from how the program is
# really built.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here" && cd ../../.. && pwd)
out=samples/tasks/content_load
MAKE_ARGS=${MAKE_ARGS:-}
main_source=content_load_test
if [ "${1:-}" = no-menu ]; then
   main_source=no_menu_unload_test
fi

cd "$root"

cc_line=$(mktemp)
ld_line=$(mktemp)
trap 'rm -f "$cc_line" "$ld_line"' EXIT

# The project's own compile line for retroarch.o, which also tells us
# which object directory this configuration builds into.
make -n -W retroarch.c $MAKE_ARGS 2>/dev/null | grep -E '\-o obj-unix/[^/ ]+/retroarch\.o' | head -1 > "$cc_line"
if [ ! -s "$cc_line" ]; then
   echo "could not determine the compile command for retroarch.o" >&2
   exit 1
fi
objdir=$(grep -oE 'obj-unix/[^/ ]+/retroarch\.o' "$cc_line" | head -1 | sed 's#/retroarch\.o##')
if [ ! -f "$objdir/video_driver.o" ] && [ ! -f "$objdir/gfx/video_driver.o" ]; then
   echo "build RetroArch first: ./configure --disable-qt && make $MAKE_ARGS" >&2
   exit 1
fi

sed "s#-o $objdir/retroarch\.o#-Dmain=rarch_harness_unused_main -o $out/retroarch_nomain.o#" \
   "$cc_line" | sh

sed -e "s#-o $objdir/retroarch\.o#-o $out/harness_main.o#" \
    -e "s# retroarch\.c# $out/$main_source.c#" \
   "$cc_line" | sh

make -n -W retroarch.c $MAKE_ARGS 2>/dev/null | grep -E ' -o retroarch(_debug)? ' | tail -1 > "$ld_line"
if [ ! -s "$ld_line" ]; then
   echo "could not determine the link command" >&2
   exit 1
fi

sed -e "s#$objdir/retroarch\.o#$out/retroarch_nomain.o $out/harness_main.o#" \
    -e "s#-o retroarch\(_debug\)\? #-o $out/$main_source #" \
   "$ld_line" | sh

# The harness core: a plain shared library, no sanitizer, so that what
# the sanitizer reports is the frontend. Built with the compiler the
# tree's own compile line names. The primary core also goes through
# the core-info directory scan, which filters by platform extension.
core_cc=$(awk '{print $1}' "$cc_line")
core_ext=so
case "$($core_cc -dumpmachine)" in *mingw*) core_ext=dll ;; esac
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include -DHARNESS_CORE_NO_HW \
   -o $out/harness_core_nohw.so $out/harness_core.c
if [ "$main_source" = no_menu_unload_test ]; then
   exit 0
fi
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include -o $out/harness_core.$core_ext $out/harness_core.c
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include -DHARNESS_CORE_NO_INIT \
   -o $out/harness_core_noinit.so $out/harness_core.c
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include -DHARNESS_CORE_NO_HW \
   -DHARNESS_CORE_BLOCK_EXTRACT -o $out/harness_core_bx.so $out/harness_core.c

echo "built $out/content_load_test and $out/harness_core.$core_ext"
