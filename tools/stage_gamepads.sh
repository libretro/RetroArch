#!/bin/sh
# Stage matching profiles for a configured desktop release build. Prefer
# the packager's checkout; clean CI jobs use a reproducible snapshot.
set -eu
dest=$1
source_dir=${GAMEPAD_SOURCE:-media/autoconfig}
if [ -z "${GAMEPAD_SOURCE:-}" ] && [ ! -d "$source_dir" ]; then
   revision=054056810fc306ab307498511d0c2971cadd7420
   work=$(mktemp -d)
   trap 'rm -rf "$work"' EXIT
   git init -q "$work"
   if ! git -C "$work" fetch -q --depth=1 https://github.com/libretro/retroarch-joypad-autoconfig.git "$revision"; then
      echo "Controller snapshot unavailable. Continuing with built-in mappings." >&2
      exit 0
   fi
   git -C "$work" checkout -q --detach "$revision"
   source_dir=$work
fi
make pack-gamepads GAMEPAD_SOURCE="$source_dir" GAMEPAD_DEST="$dest"
