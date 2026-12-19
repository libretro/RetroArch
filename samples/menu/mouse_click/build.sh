#!/bin/sh
# Builds the menu mouse harness.
#
# Like samples/menu/nav_repeat_stall, this links the SHIPPING objects
# of a built RetroArch with only main() replaced, because what it
# checks spans the frame loop's input collection, the menu's pointer
# handling and the menu driver's own hit-testing - no isolated TU sees
# all three.
#
# Requires a completed NON-Qt build: with Qt enabled main() lives in
# ui_qt.o, which drags the whole Qt UI in with it.  From the repo
# root:
#
#   ./configure --disable-qt && make
#   samples/menu/mouse_click/build.sh
#
# retroarch.c is recompiled here with main renamed, so the harness can
# supply its own without having to exclude the object that holds most
# of the frontend.  Both the compile and the link reuse the project's
# own command lines, taken from make -n, so the harness cannot drift
# away from how the program is really built.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)

cd "$root"

if [ ! -f obj-unix/release/retroarch.o ]; then
   echo "build RetroArch first: ./configure --disable-qt && make" >&2
   exit 1
fi

cc_line=$(mktemp)
ld_line=$(mktemp)
trap 'rm -f "$cc_line" "$ld_line"' EXIT

# Keep automated path tests off the desktop clipboard.
wrap=""
if [ "$(uname -s)" = Linux ]; then
   wrap="-Wl,--wrap=frontend_clipboard_take_text,--wrap=frontend_clipboard_get_file,--wrap=frontend_clipboard_get_files,--wrap=frontend_clipboard_read_text"
fi

# The project's own compile line for retroarch.o ...
touch retroarch.c
make -n 2>/dev/null | grep -E '\-o obj-unix/release/retroarch\.o' | head -1 > "$cc_line"
if [ ! -s "$cc_line" ]; then
   echo "could not determine the compile command for retroarch.o" >&2
   exit 1
fi

# ... reused twice: once for retroarch.c with main renamed out of the
# way, once for the harness itself, so both are built exactly the way
# the frontend is.
sed 's#-o obj-unix/release/retroarch\.o#-Dmain=rarch_harness_unused_main -o samples/menu/mouse_click/retroarch_nomain.o#' \
   "$cc_line" | sh

sed -e 's#-o obj-unix/release/retroarch\.o#-o samples/menu/mouse_click/harness_main.o#' \
    -e 's# retroarch\.c# samples/menu/mouse_click/menu_mouse_click_test.c#' \
   "$cc_line" | sh

# The project's own link line, with retroarch.o swapped for the pair
# above.  Removing the binary first is what makes make -n emit it.
rm -f retroarch
make -n 2>/dev/null | grep -E ' -o retroarch ' | tail -1 > "$ld_line"
if [ ! -s "$ld_line" ]; then
   echo "could not determine the link command" >&2
   exit 1
fi

sed -e 's#obj-unix/release/retroarch\.o#samples/menu/mouse_click/retroarch_nomain.o samples/menu/mouse_click/harness_main.o#' \
    -e "s#-o retroarch #$wrap -o samples/menu/mouse_click/menu_mouse_click_test #" \
   "$ld_line" | sh

echo "built samples/menu/mouse_click/menu_mouse_click_test"
