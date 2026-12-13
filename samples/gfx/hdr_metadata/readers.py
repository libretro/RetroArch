#!/usr/bin/env python3
"""Direct reads of Video > HDR's mode and brightness, outside
video_driver_hdr_resolve(), and writes of the mode. Drivers take the main
window's values from video_driver_hdr_main(), core-facing gates from the
main window's wanted values, so neither reads these settings itself."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[3]
READ = re.compile(r"\buints\.video_hdr_mode\b"
                  r"|\bfloats\.video_hdr_(?:paper_white|menu)_nits\b")
WRITE = re.compile(r"(?:\.|->)\s*video_hdr_mode\s*=(?!=)")
# Strings are matched so a comment marker inside one is not taken
TOKENS = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\''
                    r"|/\*.*?\*/|//[^\n]*", re.S)


def strip_comments(text):
    return TOKENS.sub(lambda m: m.group(0) if m.group(0)[0] in "\"'"
                      else "\n" * m.group(0).count("\n"), text)


def resolver_lines(text):
    """The lines of video_driver_hdr_resolve()'s definition."""
    match = re.search(r"^void video_driver_hdr_resolve\([^;{]*\{", text, re.M)
    if not match:
        return ()
    end, depth = match.end(), 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    first = text.count("\n", 0, match.start()) + 1
    return range(first, text.count("\n", 0, end) + 2)


files = [path for path in sorted((root / "gfx").rglob("*"))
         if path.suffix in (".c", ".m", ".cpp", ".h")]
files += [root / "runloop.c", root / "retroarch.c"]
found = []
for path in files:
    text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
    name = path.relative_to(root).as_posix()
    allowed = resolver_lines(text) if name == "gfx/video_driver.c" else ()
    for number, line in enumerate(text.splitlines(), 1):
        if number not in allowed and (READ.search(line) or WRITE.search(line)):
            found.append("%s:%d: %s" % (name, number, line.strip()))

if found:
    print("FAIL: Video > HDR's mode or brightness read or written directly:")
    print("\n".join(found))
    sys.exit(1)
print("PASS: Video > HDR's mode and brightness read only by "
      "video_driver_hdr_resolve()")
