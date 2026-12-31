#!/bin/sh
# The ring as gfx/common/gl_common.c has it, run against a stand-in GL
set -eu
here=$(cd "$(dirname "$0")" && pwd)
top="$here/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
{
   echo 'typedef struct gl_vertex_ring gl_vertex_ring_t;'
   sed -n '/^#define GL_VERTEX_RING_PARTS/,/^void gl_vertex_ring_free/p' "$top/gfx/common/gl_common.c"
   sed -n '/^void gl_vertex_ring_free/,/^}$/p' "$top/gfx/common/gl_common.c" | tail -n +2
} > "$tmp/ring.inc"
${CC:-cc} -std=gnu89 -Wall -Wextra -Werror -Werror=declaration-after-statement \
   ${CFLAGS:-} -I"$tmp" -I"$top/libretro-common/include" -o "$tmp/test.exe" "$here/test.c"
${RUNNER:-} "$tmp/test.exe"
