#!/bin/sh
# Builds the frontend-overhead harness.
#
# Links the SHIPPING objects of a built RetroArch with only main()
# replaced, and runloop.c built again with Android's SAF check - nothing
# is stubbed. Requires a completed NON-Qt build
# (with Qt enabled main() lives in ui_qt.o and drags the Qt UI in).
#
# The harness is meant to run under a sanitizer, so the build it links
# is selected with the same make arguments used to produce it, passed
# through MAKE_ARGS:
#
#   ./configure --disable-qt
#   make -j8 SANITIZER=address,undefined DEBUG=1
#   MAKE_ARGS="SANITIZER=address,undefined DEBUG=1" \
#      samples/runloop/frontend_overhead/build.sh
#   samples/runloop/frontend_overhead/frontend_overhead_test [cycles]
#
# With MAKE_ARGS empty it links the plain release build. Both the
# compile and the link reuse the project's own command lines, taken
# from make -n, so the harness cannot drift from how the program is
# really built.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=samples/runloop/frontend_overhead
MAKE_ARGS=${MAKE_ARGS:-}

cd "$root"

cc_line=$(mktemp)
ld_line=$(mktemp)
trap 'rm -f "$cc_line" "$ld_line"' EXIT

# The project's own compile line for retroarch.o, which also tells us
# which object directory this configuration builds into.
touch retroarch.c
make -n $MAKE_ARGS 2>/dev/null | grep -E '\-o obj-unix/[^/ ]+/retroarch\.o' | head -1 > "$cc_line"
if [ ! -s "$cc_line" ]; then
   echo "could not determine the compile command for retroarch.o" >&2
   exit 1
fi
objdir=$(grep -oE 'obj-unix/[^/ ]+/retroarch\.o' "$cc_line" | head -1 | sed 's#/retroarch\.o##')
if [ ! -f "$objdir/video_driver.o" ] && [ ! -f "$objdir/gfx/video_driver.o" ]; then
   echo "build RetroArch first: ./configure --disable-qt && make $MAKE_ARGS" >&2
   exit 1
fi

# core_session.c's SAF refusal and what asks for it, which only an
# Android build compiles, and runloop.c with its part of the refusal
sed -n '/===== BEGIN session SAF refusal =====/,/===== END session SAF refusal =====/p' \
   core_session.c > $out/session_saf_fragment.c
sed -n '/^static JNIEnv \*android_saf_getenv(void)/,/^}/p' \
   frontend/drivers/platform_unix.c >> $out/session_saf_fragment.c

sed "s#-o $objdir/retroarch\.o#-Dmain=rarch_harness_unused_main -o $out/retroarch_nomain.o#" \
   "$cc_line" | sh

sed -e "s#-o $objdir/retroarch\.o#-DCORE_SESSION_SAF -o $out/harness_main.o#" \
    -e "s# retroarch\.c# $out/frontend_overhead_test.c#" \
   "$cc_line" | sh

sed -e "s#-o $objdir/retroarch\.o#-DCORE_SESSION_SAF -o $out/runloop_saf.o#" \
    -e "s# retroarch\.c# runloop.c#" \
   "$cc_line" | sh

rm -f retroarch retroarch_debug
make -n $MAKE_ARGS 2>/dev/null | grep -E ' -o retroarch(_debug)? ' | tail -1 > "$ld_line"
if [ ! -s "$ld_line" ]; then
   echo "could not determine the link command" >&2
   exit 1
fi

# --wrap: the hardcore and cheevos lanes control or observe the
# rcheevos hooks; with no achievements built in nothing calls them
# and the flags do nothing.
sed -e "s#$objdir/retroarch\.o#$out/retroarch_nomain.o $out/harness_main.o#" \
    -e "s#$objdir/runloop\.o#$out/runloop_saf.o#" \
    -e "s#-o retroarch\(_debug\)\? #-o $out/frontend_overhead_test -Wl,--wrap=rcheevos_hardcore_active -Wl,--wrap=rcheevos_load -Wl,--wrap=rcheevos_test -Wl,--wrap=rcheevos_idle #" \
   "$ld_line" | sh

# The harness core: a plain shared library, no sanitizer, so that what
# the sanitizer reports is the frontend. Built with the compiler the
# tree's own compile line names, so a cross build (mingw) gets a core
# the frontend can load; the .so name is only a name, every loader
# takes it.
core_cc=$(awk '{print $1}' "$cc_line")
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include -o $out/harness_core.so $out/harness_core.c

# The link runs' core, the link test core; its pictures are drawn in
# software, but it links its GPU parts all the same, and its own
# libretro-common objects for link_test_thread. Under TSan it is
# instrumented as well, or TSan cannot see the atomics its threads meet
# through.
link=samples/link/core
lrc=libretro-common
# no -lpthread for mingw, where features_cpu.c takes rtime.c's sleep
case $($core_cc -dumpmachine) in
   *mingw*) thread_extra=$lrc/time/rtime.c ;;
   *)       thread_extra=-lpthread ;;
esac
core_san=
case " $MAKE_ARGS " in
   *" SANITIZER=thread "*) core_san="-fsanitize=thread -fno-omit-frame-pointer" ;;
esac
$core_cc -O1 -g -shared -fPIC $core_san -Ilibretro-common/include -Igfx/include -DVK_NO_PROTOTYPES \
   -DHAVE_THREADS -o $out/link_test_core.so $link/link_test_core.c $link/link_test_gl.c \
   $link/link_test_vk.c $lrc/rthreads/rthreads.c $lrc/rthreads/retro_eventcount.c \
   $lrc/queues/retro_spsc.c $lrc/features/features_cpu.c $lrc/compat/compat_strl.c $thread_extra

echo "built $out/frontend_overhead_test, $out/harness_core.so and $out/link_test_core.so"
