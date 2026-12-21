#!/bin/sh
# Version 2 of the camera and microphone interfaces, through a built
# RetroArch: capture_v2_core.c asks for them under two configurations and
# what it was given must be what the settings say.
#
#   allowed: camera_allow on and microphone_enable on, with the null
#            drivers: both interfaces are given, both say "no device"
#            (RETRO_CAPTURE_STATUS_NO_DEVICE, 4), the microphone without
#            its functions; version 1 of the microphone interface is
#            refused (null driver) as before.
#   denied:  camera_allow off and microphone_enable off: both say
#            "denied" (RETRO_CAPTURE_STATUS_DENIED, 3).
#
# Either way a version 1 microphone answer writes nothing past the
# version 1 struct, and the camera's frame information is refused outside
# a frame callback.
#
# Usage: RETROARCH=/path/to/retroarch sh run.sh  (default: ../../retroarch)
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
RA=${RETROARCH:-$ROOT/retroarch}
CC=${CC:-cc}

SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT

"$CC" -std=c89 -Wall -Werror -shared -fPIC -I"$ROOT/libretro-common/include" \
	-o "$SCRATCH/capture_v2_core.so" "$DIR/capture_v2_core.c"

if [ ! -x "$RA" ]; then
	echo "capture_v2: skipped, no RetroArch at $RA"
	exit 0
fi

fail=0
run() {
	name=$1; shift
	cfg="$SCRATCH/$name.cfg"
	{
		echo 'video_driver = "null"'
		echo 'audio_driver = "null"'
		echo 'input_driver = "null"'
		echo 'menu_driver = "null"'
		echo 'camera_driver = "null"'
		echo 'microphone_driver = "null"'
		echo 'config_save_on_exit = "false"'
		for kv in "$@"; do echo "$kv"; done
	} > "$cfg"
	CAPTURE_V2_OUT="$SCRATCH/$name.out" timeout 60 "$RA" --config "$cfg" \
		-L "$SCRATCH/capture_v2_core.so" > "$SCRATCH/$name.log" 2>&1 || true
	if ! diff -u "$SCRATCH/$name.expected" "$SCRATCH/$name.out"; then
		echo "capture_v2: $name is not as expected"; fail=1
	else
		echo "capture_v2: $name ok"
	fi
}

cat > "$SCRATCH/allowed.expected" <<'E'
camera_v2 ok=1 version=2 has_status=1
camera frame_info_outside_callback=0
mic_v1 ok=0 beyond_v1_untouched=1
mic_v2 ok=1 version=2 has_open=0 status=4
camera status_before_start=4
camera status_started=4
camera status_stopped=4
mic opened=0 status=4
E
run allowed 'camera_allow = "true"' 'microphone_enable = "true"'

cat > "$SCRATCH/denied.expected" <<'E'
camera_v2 ok=1 version=2 has_status=1
camera frame_info_outside_callback=0
mic_v1 ok=0 beyond_v1_untouched=1
mic_v2 ok=1 version=2 has_open=0 status=3
camera status_before_start=3
camera status_started=3
camera status_stopped=3
mic opened=0 status=3
E
run denied 'camera_allow = "false"' 'microphone_enable = "false"'

exit $fail
