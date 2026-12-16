#!/bin/sh
# The Android native build's translation units, griffin among them,
# compiled without code generation by the commands ndk-build takes from
# pkg/android/phoenix-common/jni/Android.mk, per ABI. A file that only
# breaks inside griffin on an Android target breaks here first.
# Skipped without an NDK (GitHub's runners carry one).
#
#   tools/android_ndk_check.sh [ABI...]   default: the four Android ships
set -u

NDK=${ANDROID_NDK_HOME:-${ANDROID_NDK_LATEST_HOME:-}}
if [ -z "$NDK" ]; then
   for sdk in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
         /usr/local/lib/android/sdk /opt/android/sdk; do
      [ -n "$sdk" ] && [ -d "$sdk/ndk" ] || continue
      NDK=$(ls -d "$sdk"/ndk/* 2>/dev/null | sort -V | tail -1)
      [ -z "$NDK" ] || break
   done
fi
if [ -z "$NDK" ] || [ ! -x "$NDK/ndk-build" ]; then
   echo "skip  android ndk: no NDK"
   exit 0
fi

root=$(cd "$(dirname "$0")/.." && pwd)
jni=$root/pkg/android/phoenix-common/jni
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
[ $# -gt 0 ] || set -- arm64-v8a armeabi-v7a x86 x86_64
fail=0

for abi in "$@"; do
   if ! (cd "$root/pkg/android/phoenix" && "$NDK/ndk-build" -n \
         NDK_PROJECT_PATH=null NDK_APPLICATION_MK="$jni/Application.mk" \
         APP_BUILD_SCRIPT="$jni/Android.mk" NDK_OUT="$tmp/obj" \
         NDK_LIBS_OUT="$tmp/lib" APP_ABI="$abi" NDK_ALL_ABIS="$abi" \
         NDK_DEBUG=1 APP_PLATFORM=android-21) > "$tmp/cmds" 2>&1; then
      echo "FAIL  android ndk $abi: ndk-build -n"
      sed 's/^/      /' "$tmp/cmds" | head -8
      fail=1
      continue
   fi
   # Each compile, as a script that checks it: no objects, no depfiles
   rm -f "$tmp"/tu.*
   n=0
   grep -E '/clang(\+\+)? .* -c( |$)' "$tmp/cmds" > "$tmp/compiles" || :
   while IFS= read -r cmd; do
      n=$((n + 1))
      obj=$(printf '%s\n' "$cmd" | sed -n 's/.* -o \([^ ]*\).*/\1/p')
      tu=$(basename "$obj" .o)
      cmd=$(printf '%s\n' "$cmd" | sed -e 's/ -MMD -MP -MF [^ ]*//' \
            -e 's/ -o [^ ]*//' -e 's/ -c / -fsyntax-only /' -e 's/ -c$/ -fsyntax-only/')
      {
         echo "cd '$root/pkg/android/phoenix' || exit 1"
         echo "if out=\$($cmd 2>&1); then echo 'ok    android ndk $abi: $tu';"
         echo "else echo 'FAIL  android ndk $abi: $tu';"
         echo "printf '%s\n' \"\$out\" | grep -E 'error|fatal' | head -8 | sed 's/^/      /'; exit 1; fi"
      } > "$tmp/tu.$n"
   done < "$tmp/compiles"
   if [ "$n" = 0 ]; then
      echo "FAIL  android ndk $abi: no compiles found"
      fail=1
      continue
   fi
   i=1
   while [ "$i" -le "$n" ]; do echo "$tmp/tu.$i"; i=$((i + 1)); done \
      | xargs -P "$jobs" -I{} sh -c 'sh "$1" > "$1.out" 2>&1' _ {}
   i=1
   while [ "$i" -le "$n" ]; do
      cat "$tmp/tu.$i.out"
      ! grep -q '^FAIL' "$tmp/tu.$i.out" || fail=1
      i=$((i + 1))
   done
done
exit $fail
