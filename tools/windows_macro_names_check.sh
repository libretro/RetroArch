#!/bin/sh
# Names the Windows SDK takes as macros, used as identifiers.
#
# rpcndr.h defines small (char) and hyper; objbase.h interface (struct);
# windef.h far and near.  A struct field, variable or parameter of one
# of those names compiles everywhere until a translation unit that also
# pulls in those headers - griffin.c on MSVC - meets it, and then the
# whole unity build fails (gfx_media.c's 'small', December 2026).
#
# Each file is compiled twice, syntax only: as it is, and with every
# such name defined as two words, which no identifier can be.  A file
# that compiles the first way and not the second uses one of the names.
# A file that does not compile here at all (platform headers missing)
# is skipped, not reported.
#
#   tools/windows_macro_names_check.sh            # the tree
#   tools/windows_macro_names_check.sh file.c ... # those files
#
# CC picks the compiler (default cc); JOBS how many at once (default
# the CPUs).  Exit status: 0 clean, 1 findings.
set -eu
cd "$(dirname "$0")/.."

CC=${CC:-cc}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}
NAMES="small hyper far near interface"

if [ $# -eq 0 ]; then
   set -- $(find gfx menu ui tasks input audio cheevos network record \
         libretro-common -name samples -prune -o -name '*.c' -print \
         2>/dev/null; ls ./*.c)
fi

out=$(mktemp)
trap 'rm -f "$out"' EXIT

# One file: the as-is compile, then the one with the names taken
check_one() {
   f=$1
   base="-fsyntax-only -w -std=gnu99 -DRARCH_INTERNAL -DHAVE_THREADS \
-DHAVE_MENU -DHAVE_RGUI -DHAVE_XMB -DHAVE_OZONE -DHAVE_MATERIALUI \
-DHAVE_AUDIOMIXER -DHAVE_RWEBM -DHAVE_RMP4 -DHAVE_RVP9 -DHAVE_GFX_WIDGETS \
-DHAVE_RPNG -DHAVE_RJPEG -DHAVE_RWEBP -DHAVE_OVERLAY -DHAVE_NETWORKING \
-DHAVE_CHEEVOS -I. -Ilibretro-common/include -Ideps -Igfx/include \
-Ideps/rcheevos/include"
   $CC $base "$f" >/dev/null 2>&1 || return 0
   set --
   for n in $NAMES; do
      set -- "$@" "-D$n=WINDOWS_MACRO_$n WINDOWS_MACRO_$n"
   done
   $CC $base "$@" "$f" >/dev/null 2>&1 || echo "$f"
}

if [ "${WMN_ONE:-}" ]; then
   check_one "$WMN_ONE"
   exit 0
fi

for f in "$@"; do echo "$f"; done \
   | xargs -P "$JOBS" -I{} env WMN_ONE={} sh "$0" >"$out"

if [ -s "$out" ]; then
   sort "$out" | sed 's/^/uses a name Windows defines as a macro ('"$NAMES"'): /'
   echo "windows_macro_names_check: $(wc -l <"$out" | tr -d ' ') file(s)"
   exit 1
fi
echo "windows_macro_names_check: clean"
