#!/bin/sh
# The frame textures' spare as gfx/drivers/vulkan.c has it, run against a
# stand-in GPU
set -eu
here=$(cd "$(dirname "$0")" && pwd)
top="$here/../../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
sed -n '/^static void vulkan_frame_spare_swap(/,/^static void vulkan_frame_spare_settle(/p' \
   "$top/gfx/drivers/vulkan.c" | sed '$d' > "$tmp/spare.inc"
sed -n '/^static void vulkan_frame_spare_settle(/,/^}/p' \
   "$top/gfx/drivers/vulkan.c" >> "$tmp/spare.inc"
${CC:-cc} -std=gnu89 -Wall -Wextra -Werror -Werror=declaration-after-statement \
   ${CFLAGS:-} -I"$tmp" -I"$top/libretro-common/include" -o "$tmp/test.exe" "$here/test.c"
${RUNNER:-} "$tmp/test.exe"
