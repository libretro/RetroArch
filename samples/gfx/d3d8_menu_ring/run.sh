#!/bin/sh
# The ring as gfx/drivers/d3d8.c has it, run against a stand-in buffer
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^#ifdef _XBOX$/,/^}$/p' "$here/../../../gfx/drivers/d3d8.c" |
   awk '/^#ifdef _XBOX$/ { n = ""; on = 1 } on { n = n $0 "\n" }
        /^}$/ && on { if (n ~ /d3d8_menu_vertices_lock/) printf "%s", n; on = 0 }' > "$tmp/ring.inc"
test -s "$tmp/ring.inc"
${CC:-cc} -std=c89 -Wall -Wextra -Werror ${CFLAGS:-} -I"$tmp" -o "$tmp/test.exe" "$here/test.c"
${RUNNER:-} "$tmp/test.exe"
