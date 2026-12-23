#!/bin/sh
# The Switch makefiles rebuild an object when a header it reads is newer.
# No toolchain: stand-in rules, and make asked what is out of date.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
bad=0

for pair in libnx:switch_rules libounce:switch2_rules; do
   mk=Makefile.${pair%%:*}
   dkp=$TMP/$mk.dkp
   tree=$TMP/$mk.tree
   mkdir -p "$dkp/${pair%%:*}" "$tree"
   printf '%%.o: %%.c\n\t@echo CC $@\n%%.o: %%.cpp\n\t@echo CC $@\n%%.o: %%.S\n\t@echo CC $@\n' \
      > "$dkp/${pair%%:*}/${pair##*:}"
   for f in "$ROOT"/*; do
      case "$f" in *.o|*.d) ;; *) ln -s "$f" "$tree/" ;; esac
   done
   # A header, older than the object, then newer
   touch -t 202001010000 "$tree/deps_probe.h"
   echo 'msg_hash.o: deps_probe.h' > "$tree/msg_hash.d"
   touch -t 203001010000 "$tree/msg_hash.o"
   run() {
      make -C "$tree" -f "$mk" DEVKITPRO="$dkp" SWITCH2_SHARED_ARCH=x \
         -n msg_hash.o 2>&1
   }
   old=$(run) || { echo "$old"; echo "FAIL $mk: make"; bad=1; continue; }
   touch -t 203101010000 "$tree/deps_probe.h"
   new=$(run) || true
   case "$old" in *"CC msg_hash.o"*) echo "FAIL $mk: rebuilt with nothing newer"; bad=1 ;; esac
   case "$new" in *"CC msg_hash.o"*) ;; *)
      echo "FAIL $mk: msg_hash.o kept though a header it reads is newer"; bad=1 ;; esac
done

[ $bad = 0 ] && echo "makefile_header_deps_check: ok"
exit $bad
