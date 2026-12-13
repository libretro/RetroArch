#!/bin/sh
# Builds slock_test with mingw-w64 and runs it under Wine on each of the
# sleep tiers rthreads resolves at runtime (NtWaitForAlertByThreadId,
# keyed events, the per-thread event 9x falls back to), each with the
# spin before parking and without it, so every park really sleeps.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cd "$here"

CC=${CC:-x86_64-w64-mingw32-gcc}
WINE=${WINE:-$(command -v wine64 || command -v wine)}
export WINEDEBUG=${WINEDEBUG:--all}

# rthreads as the tree builds it, the test held to C89 and no warnings
"$CC" -std=c89 -pedantic -Wno-long-long -O2 -Wall \
   -Werror=implicit-function-declaration -DHAVE_THREADS -I../../../include \
   -c ../../../rthreads/rthreads.c -o rthreads.o
"$CC" -std=c89 -pedantic -Wno-long-long -O2 -Wall -Wextra -Werror \
   -DHAVE_THREADS -I../../../include \
   -o slock_test.exe slock_test.c rthreads.o

fails=0
for tier in alert keyed event; do
   for spin in default none; do
      printf '== tier %s, spin %s\n' "$tier" "$spin"
      if [ "$spin" = none ]; then
         out=$(RTHREADS_SCOND=$tier RTHREADS_SCOND_SPIN=none \
            timeout 120 "$WINE" ./slock_test.exe | tr -d '\r') || true
      else
         out=$(RTHREADS_SCOND=$tier \
            timeout 120 "$WINE" ./slock_test.exe | tr -d '\r') || true
      fi
      echo "$out"
      case "$out" in
         *"PASS: slock"*) ;;
         *) echo "FAIL (tier $tier, spin $spin)"; fails=$((fails + 1)) ;;
      esac
   done
done
rm -f slock_test.exe rthreads.o
[ $fails -eq 0 ]
