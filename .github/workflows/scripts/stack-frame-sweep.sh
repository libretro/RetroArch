#!/bin/sh
# Every stack frame of a build, against the tree's limit.
#
# CODING-GUIDELINES puts a ceiling of four kilobytes on a function's
# stack frame, because the threads this code runs on do not all get a
# desktop's stack. A large local array is invisible in review and to
# every other lane: it compiles, it runs on a machine with eight
# megabytes of stack, and it is only a problem on the platform with the
# smallest one. (libretro-common's own limit is two kilobytes, which
# tools/stack_budget.py holds it to.)
#
# Reads the .su files GCC writes beside the objects, so it does not
# depend on the target's registers. Path buffers are measured at the
# size the consoles give them; build for it with
#
#   ./configure --disable-qt
#   make clean
#   CFLAGS="-O2 -DPATH_MAX_LENGTH=512 -DDIR_MAX_LENGTH=256 \
#      -DNAME_MAX_LENGTH=128" make HAVE_STACK_USAGE=1
#   .github/workflows/scripts/stack-frame-sweep.sh
#
# There is no list of exceptions: a frame over the limit moves its
# buffer to the heap or to a state object that is already allocated.
# A pass is about single frames, not about the call chains they are in,
# and not about drivers only a console toolchain compiles.
#
# --selftest plants a frame over the limit and expects to find it.
set -eu
cd "$(dirname "$0")/../../.."

limit=${LIMIT:-4096}
OBJDIR=${OBJDIR:-obj-unix/release}
# Files that must have been measured, or the build was not the one meant
KNOWN=${KNOWN:-"command.c audio/audio_driver.c gfx/drivers/vulkan.c
gfx/drivers/gl3.c menu/drivers/ozone.c libretro-common/cdrom/cdrom.c"}
list=$(mktemp)
tmp=""
trap 'rm -rf "$list" $tmp' EXIT

if [ "${1:-}" = --selftest ]; then
   tmp=$(mktemp -d)
   printf '%s\n' 'void use(char*);' \
      'void planted(void) { char b[5120]; use(b); }' \
      'void small(void) { char b[512]; use(b); }' > "$tmp/planted.c"
   (cd "$tmp" && ${CC:-gcc} -O2 -fstack-usage -c planted.c)
   if out=$(OBJDIR="$tmp" KNOWN=planted.c sh "$0" 2>&1); then
      echo "FAIL  a 5 KiB frame passed:"; echo "$out"; exit 1
   fi
   case $out in
      *"planted()"*) ;;
      *) echo "FAIL  the 5 KiB frame was not named:"; echo "$out"; exit 1;;
   esac
   case $out in
      *"small()"*) echo "FAIL  a small frame was named"; exit 1;;
   esac
   if OBJDIR="$tmp" KNOWN=absent.c LIMIT=8192 sh "$0" >/dev/null 2>&1; then
      echo "FAIL  a build without a file it must hold passed"; exit 1
   fi
   echo "ok    a planted frame and a missing file both fail"
   exit 0
fi

# file:line:column:function <tab> bytes <tab> kind
find "$OBJDIR" -name '*.su' -exec cat {} + > "$list" 2>/dev/null || true
if [ ! -s "$list" ]; then
   echo "FAIL  no .su files in $OBJDIR: build with HAVE_STACK_USAGE=1"
   exit 1
fi
for f in $KNOWN; do
   if ! grep -q "^\(.*/\)\{0,1\}$f:" "$list"; then
      echo "FAIL  $f was not measured: is it still built here?"
      exit 1
   fi
done

echo "== stack frames over $limit bytes =="
awk -F '\t' -v lim="$limit" '
   {
      total++
      if ($2 + 0 <= lim)
         next
      split($1, at, ":")
      printf "FAIL  %s:%s: %s() takes %d bytes of stack\n", at[1], at[2], at[4], $2
      over++
   }
   END {
      if (over) {
         print ""
         printf "The limit is %d (CODING-GUIDELINES, Stack size). Move the buffer to the\n", lim
         print "heap or to a state object, or split the function. How to measure it on"
         print "your own machine is at the top of stack-frame-sweep.sh."
         exit 1
      }
      printf "ok    none of %d functions\n", total
   }' "$list"
