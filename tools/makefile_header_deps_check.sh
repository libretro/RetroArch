#!/bin/sh
# The console makefiles rebuild an object when a header it reads is newer.
# No toolchain: stand-in SDK rules, and a stand-in compiler that writes
# the dependency file only when asked to, as gcc does.
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
bad=0

cat > "$TMP/cc" <<'EOF'
#!/bin/sh
md= mf= out=
while [ $# -gt 0 ]; do
   case "$1" in
      -MMD) md=1 ;;
      -MF) mf=$2; shift ;;
      -o) out=$2; shift ;;
      -o*) out=${1#-o} ;;
   esac
   shift
done
case "$out" in *.o) ;; *) exit 0 ;; esac
echo "built $out" >> built.log
: > "$out"
[ -n "$md" ] || exit 0
echo "$out: deps_probe.h" > "${mf:-${out%.o}.d}"
EOF
chmod +x "$TMP/cc"

# The SDKs: libnx and libounce ask for the files, the others do not
sdk=$TMP/sdk
mkdir -p "$sdk/libnx" "$sdk/libounce" "$sdk/samples" "$sdk/lib"
for r in libnx/switch_rules libounce/switch2_rules; do
   printf '%%.o: %%.c\n\t$(CC) -MMD -MP -MF $(DEPSDIR)/$*.d $(CFLAGS) -c $< -o $@\n' \
      > "$sdk/$r"
done
for r in ppu_rules samples/Makefile.pref samples/Makefile.eeglobal_cpp \
      lib/build.mak; do
   printf '%%.o: %%.c\n\t$(CC) $(CFLAGS) -c $< -o $@\n' > "$sdk/$r"
done
printf '#!/bin/sh\necho "%s"\n' "$sdk" > "$TMP/psp-config"
chmod +x "$TMP/psp-config"

# check <makefile> <object> [make arguments]
check() {
   mk=$1; obj=$2; shift 2
   tree=$TMP/$mk.tree
   mkdir -p "$tree"
   for f in "$ROOT"/*; do
      case "$f" in
         *.o|*.d|*/griffin|*/obj-*) ;;
         *) ln -s "$f" "$tree/" ;;
      esac
   done
   # griffin.o goes beside its source: a directory of the check's own
   mkdir "$tree/griffin"
   ln -s "$ROOT"/griffin/*.c "$ROOT"/griffin/*.cpp "$tree/griffin/"
   touch -t 202001010000 "$tree/deps_probe.h"
   for step in new same header; do
      : > "$tree/built.log"
      [ $step = header ] && touch -t 203101010000 "$tree/deps_probe.h"
      if ! PATH="$TMP:$PATH" make -C "$tree" -f "$mk" CC="$TMP/cc" \
            CXX="$TMP/cc" EE_CC="$TMP/cc" EE_CXX="$TMP/cc" DEVKITPRO="$sdk" \
            DEVKITARM="$sdk" DEVKITPPC="$sdk" ORBISDEV="$sdk" PS2SDK="$sdk" \
            PSL1GHT="$sdk" "$@" "$obj" > "$TMP/log" 2>&1; then
         tail -5 "$TMP/log"; echo "FAIL $mk: make"; bad=1; return 0
      fi
      n=$(grep -c "^built $obj\$" "$tree/built.log" || true)
      case $step$n in
         new1|same0|header1) ;;
         new*) echo "FAIL $mk: $obj not built"; bad=1; return 0 ;;
         same*) echo "FAIL $mk: $obj rebuilt with nothing newer"; bad=1 ;;
         *) echo "FAIL $mk: $obj kept though a header it reads is newer"
            bad=1 ;;
      esac
   done
}

check Makefile.libnx      msg_hash.o
check Makefile.libounce   msg_hash.o SWITCH2_SHARED_ARCH=x
check Makefile.ctr        msg_hash.o
check Makefile.ngc        msg_hash.o
check Makefile.wii        msg_hash.o
check Makefile.ps2        msg_hash.o
check Makefile.orbis      msg_hash.o
check Makefile.dos        msg_hash.o
check Makefile.emscripten obj-emscripten/msg_hash.o
check Makefile.psp1       griffin/griffin.o
check Makefile.psl1ght    griffin/griffin.o
check Makefile.griffin    griffin/griffin.o platform=unix

[ $bad = 0 ] && echo "makefile_header_deps_check: ok"
exit $bad
