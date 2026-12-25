#!/bin/sh
# griffin as the MSVC 2022 project builds it, compiled without code
# generation by mingw-w64 with the project's own defines (Debug, x64 and
# Win32): a header that only collides inside the Windows unity build, as
# <initguid.h> makes GUIDs definitions there, breaks here first.
#
# The UWP projects are built with /sdl, which makes an error of a pointer
# that MSVC takes for unset where it is used (C4703), as one is that an
# "ok" set along with it guards. gcc follows those and says nothing; clang
# can be asked to be as strict, and offers " = NULL" where it is a pointer.
#
# Skipped without mingw-w64 or python3, that last check without clang.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
proj=$root/pkg/msvc/msvc-2022/RetroArch-msvc2022.vcxproj
fail=0

if ! command -v python3 > /dev/null 2>&1; then
   echo "skip  msvc griffin: no python3"
   exit 0
fi

for pair in "x64 x86_64-w64-mingw32-gcc" "Win32 i686-w64-mingw32-gcc"; do
   plat=${pair%% *}
   cc=${pair#* }
   if ! command -v "$cc" > /dev/null 2>&1; then
      echo "skip  msvc griffin Debug|$plat: no $cc"
      continue
   fi
   defs=$(python3 - "$proj" "Debug|$plat" <<'EOF'
import re, sys
s = open(sys.argv[1]).read()
want = "'$(Configuration)|$(Platform)'=='%s'" % sys.argv[2]
for cond, body in re.findall(r'<ItemDefinitionGroup Condition="([^"]*)">(.*?)</ItemDefinitionGroup>', s, re.S):
    if cond == want:
        d = re.search(r'<PreprocessorDefinitions>(.*?)</PreprocessorDefinitions>', body, re.S)
        if d:
            print(' '.join('-D' + x for x in d.group(1).split(';')
                           if x and not x.startswith('%')))
        break
EOF
)
   if [ -z "$defs" ]; then
      echo "FAIL  msvc griffin Debug|$plat: no defines in the project"
      fail=1
      continue
   fi
   if out=$(cd "$root" && $cc -w -fsyntax-only -I. -Ilibretro-common/include \
         -Ideps -Ideps/stb -Ideps/rcheevos/include \
         -Ideps/openxr/include -Igfx/include \
         -Igfx/include/d3d9 -isystem gfx/include/dxsdk $defs \
         griffin/griffin.c 2>&1); then
      echo "ok    msvc griffin Debug|$plat"
   else
      echo "FAIL  msvc griffin Debug|$plat"
      printf '%s\n' "$out" | grep -E 'error' | head -12 | sed 's/^/      /'
      fail=1
   fi
   [ "$plat" = x64 ] || continue
   if ! command -v clang > /dev/null 2>&1; then
      echo "skip  msvc unset pointers: no clang"
      continue
   fi
   # What only the UWP projects build, cloud sync above all
   uwp=$(grep -o 'HAVE_[A-Z0-9_]*' "$root/pkg/msvc/msvc-uwp/RetroArch-msvc2022-UWP.vcxproj" \
      | sort -u | grep -Ev 'HAVE_(MAIN|STATIC_|XAUDIO2|XINPUT2|DIRECTX|ANGLE|EGL|OPENGL|GLSL)' \
      | sed 's/^/-D/' | tr '\n' ' ')
   # An error would keep clang from looking
   out=$(cd "$root" && clang --target=x86_64-w64-mingw32 -Wno-everything \
         -Wconditional-uninitialized -Wsometimes-uninitialized -Wuninitialized \
         -fdiagnostics-parseable-fixits -ferror-limit=0 \
         -fsyntax-only -I. -Ilibretro-common/include \
         -Ideps -Ideps/stb -Ideps/rcheevos/include \
         -Ideps/openxr/include -Igfx/include \
         -Igfx/include/d3d9 -isystem gfx/include/dxsdk $defs $uwp \
         griffin/griffin.c 2>&1)
   if printf '%s\n' "$out" | grep -q 'error:'; then
      echo "FAIL  msvc unset pointers: clang did not get through"
      printf '%s\n' "$out" | grep 'error:' | head -12 | sed 's/^/      /'
      fail=1
   elif printf '%s\n' "$out" | grep -q '^fix-it:.*" = NULL"$'; then
      echo "FAIL  msvc unset pointers: set these to NULL where they are declared"
      printf '%s\n' "$out" | grep '^fix-it:.*" = NULL"$' \
         | sed 's/^fix-it:"\([^"]*\)":{\([0-9]*\):.*/      \1:\2/' | sort -u
      fail=1
   else
      echo "ok    msvc unset pointers"
   fi
done
exit $fail
