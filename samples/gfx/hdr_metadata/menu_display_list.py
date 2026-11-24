#!/usr/bin/env python3
"""Takes of the display list under menu/cbs/. Under threaded video the
menu draws its rows, and runs their label, sublabel, value and title
callbacks, on the video thread, while video_driver_borrow_window_displays()
and video_driver_take_window_displays() are the app thread's: a row keeps
what it needs from the list when the list is built."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[3]
TAKE = re.compile(r"\bvideo_driver_(?:borrow|take)_window_displays\s*\(")
# Strings are matched so a comment marker inside one is not taken
TOKENS = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\''
                    r"|/\*.*?\*/|//[^\n]*", re.S)


def strip_comments(text):
    return TOKENS.sub(lambda m: m.group(0) if m.group(0)[0] in "\"'"
                      else "\n" * m.group(0).count("\n"), text)


found = []
for path in sorted((root / "menu" / "cbs").rglob("*")):
    if path.suffix not in (".c", ".h"):
        continue
    text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
    name = path.relative_to(root).as_posix()
    for number, line in enumerate(text.splitlines(), 1):
        if TAKE.search(line):
            found.append("%s:%d: %s" % (name, number, line.strip()))

if found:
    print("FAIL: the display list taken under menu/cbs/:")
    print("\n".join(found))
    sys.exit(1)
print("PASS: no menu callback takes the display list")
