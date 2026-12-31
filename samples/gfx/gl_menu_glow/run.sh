#!/bin/sh
# The menu's glow and backdrop blur as gfx/common/gl_common.c has them, on
# Mesa's surfaceless OpenGL
set -eu
here=$(cd "$(dirname "$0")" && pwd)
top="$here/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^#ifdef HAVE_GL_MENU_BLOOM$/,/^#ifdef HAVE_GL_FRAME_MEM$/p' \
   "$top/gfx/common/gl_common.c" | sed '$d' > "$tmp/glow.inc"
${CC:-cc} -std=gnu89 -Wall -Wextra -Wno-address -Werror -Werror=declaration-after-statement \
   ${CFLAGS:-} -I"$tmp" -I"$top/gfx/common" -I"$top/gfx" -I"$top" \
   -I"$top/libretro-common/include" -o "$tmp/test" "$here/test.c" -lEGL -lGL -lm
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 "$tmp/test"
