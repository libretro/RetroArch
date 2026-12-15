#!/bin/sh
# The Cocoa companion within the oldest AppKit it runs on.
#
# Its baseline is OS X 10.4, but RetroArch builds it against the 10.5
# SDK (MacOS-PPC-Cross) or a current one, where a 10.5+ method or
# constant compiles without a word and only fails on 10.4, at run time:
# an unrecognised selector throws. The 10.5 SDK leaves out what came in
# 10.5 when MAC_OS_X_VERSION_MAX_ALLOWED says 10.4, so the file is
# compiled that way, warnings as errors: anything newer must go through
# respondsToSelector: (or a check of NSAppKitVersionNumber) and a call
# the 10.4 headers know.
#
# Run from the repository root after the build, with the cross
# compiler it used (MacOS-PPC-Cross.yml); ARCH as for make.
set -e
FILE=ui/drivers/ui_cocoa_companion.m
OBJ=$(find obj-unix -name ui_cocoa_companion.o 2>/dev/null | head -n 1)
OBJ=${OBJ:-obj-unix/release/ui/drivers/ui_cocoa_companion.o}
# the build's own compile line for the file, as if it had changed
CMD=$(make ARCH="${ARCH:-ppc}" V=1 -n -W "$FILE" "$OBJ" 2>/dev/null \
   | grep -m1 "$FILE")
[ -n "$CMD" ] || { echo "cocoa_api_floor_check: no compile line for $FILE"; exit 1; }
CMD=$(echo "$CMD" | sed "s#-c .*$FILE.*#-fsyntax-only $FILE#")
eval "$CMD -DMAC_OS_X_VERSION_MAX_ALLOWED=1040 -Werror" \
   && echo "cocoa_api_floor_check: $FILE keeps to the 10.4 API"
