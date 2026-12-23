#!/bin/sh
# griffin as the MSVC 2022 project builds it, compiled without code
# generation by mingw-w64 with the project's own defines (Debug, x64 and
# Win32): a header that only collides inside the Windows unity build, as
# <initguid.h> makes GUIDs definitions there, breaks here first.
# Skipped without mingw-w64 or python3.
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
done
exit $fail
