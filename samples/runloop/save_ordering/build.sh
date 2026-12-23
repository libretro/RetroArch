#!/bin/sh
# Builds the save item ordering harness.
#
# Like cloudsync_unload, this links the SHIPPING objects of a built
# RetroArch with only main() replaced, and task_cloud_sync_in_progress
# and time wrapped. The core it loads (save_core.so) is built here. With
# SANITIZER set (as for make), save.c, runloop.c and save_items.c, which
# hold the close, the save writers and the core's SETs, save_find.c,
# whose task looks for missing saves, task_queue.c,
# whose atomics hand tasks to their thread, and task_content.c and
# encoding_crc32.c, which lend and hash the content, are built here
# with it.
#
# Requires a completed NON-Qt build, from the repo root:
#
#   ./configure --disable-qt && make
#   samples/runloop/save_ordering/build.sh
#
# The compile and link lines are the project's own, taken from make -n.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
out=samples/runloop/save_ordering

cd "$root"

if [ ! -f obj-unix/release/retroarch.o ]; then
   echo "build RetroArch first: ./configure --disable-qt && make" >&2
   exit 1
fi

cc_line=$(mktemp)
ld_line=$(mktemp)
dry=$(mktemp)
trap 'rm -f "$cc_line" "$ld_line" "$dry"' EXIT

# As if retroarch.c had changed (-W): make prints the compile and link
# lines without touching or removing a file, so the built retroarch
# stays. Only this directory's own outputs are written.
changed="-W retroarch.c"
if [ -n "${SANITIZER:-}" ]; then
   changed="$changed -W save.c -W runloop.c -W save_items.c -W save_find.c"
   changed="$changed -W libretro-common/queues/task_queue.c"
   changed="$changed -W tasks/task_content.c"
   changed="$changed -W libretro-common/encodings/encoding_crc32.c"
fi
make -n $changed 2>/dev/null > "$dry" \
   || { echo "make -n failed (reconfigure?)" >&2; exit 1; }
grep -E '\-o obj-unix/release/retroarch\.o' "$dry" | head -1 > "$cc_line"
if [ ! -s "$cc_line" ]; then
   echo "could not determine the compile command for retroarch.o" >&2
   exit 1
fi

sed "s#-o obj-unix/release/retroarch\.o#-Dmain=rarch_harness_unused_main -o $out/retroarch_nomain.o#" \
   "$cc_line" | sh

sed -e "s#-o obj-unix/release/retroarch\.o#-o $out/harness_main.o#" \
    -e "s# retroarch\.c# $out/save_ordering_test.c#" \
   "$cc_line" | sh

save_o=obj-unix/release/save.o
runloop_o=obj-unix/release/runloop.o
save_items_o=obj-unix/release/save_items.o
save_find_o=obj-unix/release/save_find.o
task_queue_o=obj-unix/release/./libretro-common/queues/task_queue.o
task_content_o=obj-unix/release/tasks/task_content.o
crc32_o=obj-unix/release/./libretro-common/encodings/encoding_crc32.o
if [ -n "${SANITIZER:-}" ]; then
   for src in save runloop save_items save_find; do
      grep -E "\-o obj-unix/release/$src\.o" "$dry" | head -1 \
         | sed "s#-o obj-unix/release/$src\.o#-o $out/$src.o#" | sh
   done
   save_o=$out/save.o
   runloop_o=$out/runloop.o
   save_items_o=$out/save_items.o
   save_find_o=$out/save_find.o
   grep -E -- "-o $task_queue_o" "$dry" | head -1 \
      | sed "s#-o $task_queue_o#-o $out/task_queue.o#" | sh
   task_queue_o=$out/task_queue.o
   grep -E -- "-o $task_content_o" "$dry" | head -1 \
      | sed "s#-o $task_content_o#-o $out/task_content.o#" | sh
   task_content_o=$out/task_content.o
   grep -E -- "-o $crc32_o" "$dry" | head -1 \
      | sed "s#-o $crc32_o#-o $out/encoding_crc32.o#" | sh
   crc32_o=$out/encoding_crc32.o
fi

wraps="-Wl,--wrap=task_cloud_sync_in_progress"
wraps="$wraps -Wl,--wrap=time"
wraps="$wraps -Wl,--wrap=runloop_msg_queue_push"

grep -E ' -o retroarch ' "$dry" | tail -1 > "$ld_line"
if [ ! -s "$ld_line" ]; then
   echo "could not determine the link command" >&2
   exit 1
fi

sed -e "s#obj-unix/release/retroarch\.o#$out/retroarch_nomain.o $out/harness_main.o#" \
    -e "s# obj-unix/release/save\.o # $save_o #" \
    -e "s# obj-unix/release/runloop\.o # $runloop_o #" \
    -e "s# obj-unix/release/save_items\.o # $save_items_o #" \
    -e "s# obj-unix/release/save_find\.o # $save_find_o #" \
    -e "s# obj-unix/release/\./libretro-common/queues/task_queue\.o # $task_queue_o #" \
    -e "s# obj-unix/release/tasks/task_content\.o # $task_content_o #" \
    -e "s# obj-unix/release/\./libretro-common/encodings/encoding_crc32\.o # $crc32_o #" \
    -e "s#-o retroarch #-o $out/save_ordering_test $wraps #" \
   "$ld_line" | sh

core_cc=$(sed 's/ .*//' "$cc_line")
$core_cc -O1 -g -shared -fPIC -Ilibretro-common/include \
   -o $out/save_core.so $out/save_core.c

echo "built $out/save_ordering_test and $out/save_core.so"
