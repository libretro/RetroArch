#!/bin/sh
# Developer-only fixtures; ffmpeg is not a player dependency.
set -eu
player=$1
scratch=$(mktemp -d)
trap 'rm -f "$scratch/av.vob" "$scratch/silent.vob" "$scratch/tail.vob" "$scratch/96k.vob"; rmdir "$scratch"' EXIT
play()
{
   fixture=$1
   shift
   if [ "${DVD_TEST_WINE:-0}" = 1 ]; then
      timeout 120 wine "$player" "$(winepath -w "$fixture")" "$@"
   else
      "$player" "$fixture" "$@"
   fi
}
ffmpeg -hide_banner -loglevel error -f lavfi -i color=size=720x576:rate=25 \
   -f lavfi -i sine=sample_rate=48000 -t 1 -c:v mpeg2video -b:v 2000k \
   -c:a ac3 -ac 2 -ar 48000 -f dvd -y "$scratch/av.vob"
play "$scratch/av.vob" --frames 25
ffmpeg -hide_banner -loglevel error -f lavfi -i color=size=720x576:rate=25 \
   -t 2 -c:v mpeg2video -b:v 2000k -an -f dvd -y "$scratch/silent.vob"
play "$scratch/silent.vob" --video-only 50
ffmpeg -hide_banner -loglevel error -f lavfi -i color=size=720x576:rate=25 \
   -f lavfi -i sine=sample_rate=48000:duration=0.4 -t 2 -c:v mpeg2video -b:v 2000k \
   -c:a ac3 -ac 2 -ar 48000 -f dvd -y "$scratch/tail.vob"
play "$scratch/tail.vob" --short-audio 50
ffmpeg -hide_banner -loglevel error -f lavfi -i color=size=720x576:rate=25 \
   -f lavfi -i sine=sample_rate=96000 -t 1 -c:v mpeg2video -b:v 2000k \
   -c:a pcm_dvd -ac 2 -ar 96000 -f dvd -y "$scratch/96k.vob"
play "$scratch/96k.vob" --96k 25
