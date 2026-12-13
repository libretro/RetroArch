"""Generate tagged music for the file-browser artwork acceptance tests."""
import argparse
import base64
from pathlib import Path
import struct
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("wave", type=Path)
    parser.add_argument("cover", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)

    def ffmpeg(*options):
        subprocess.run(["ffmpeg", "-v", "error", "-y", *map(str, options)], check=True)

    jpeg = args.output / "music-cover.jpg"
    ffmpeg("-i", args.cover, "-frames:v", "1", "-threads", "1", jpeg)
    for name, codec, cover, extra in (
        ("music-art.mp3", "libmp3lame", jpeg, ("-id3v2_version", "3")),
        ("music-aac.m4a", "aac", args.cover, ()),
        ("music-alac.m4a", "alac", jpeg, ()),
    ):
        ffmpeg("-i", args.wave, "-i", cover, "-map", "0:a", "-map", "1:v",
               "-c:a", codec, "-c:v", "copy", "-disposition:v", "attached_pic",
               *extra, args.output / name)
    image = args.cover.read_bytes()
    mime = b"image/png"
    picture = (struct.pack(">II", 3, len(mime)) + mime + struct.pack(">I", 0)
               + struct.pack(">IIIII", 64, 64, 24, 0, len(image)) + image)
    comment = "METADATA_BLOCK_PICTURE=" + base64.b64encode(picture).decode("ascii")
    for name, codec in (("music-art.ogg", "libvorbis"), ("music-art.opus", "libopus")):
        ffmpeg("-i", args.wave, "-c:a", codec, "-metadata", comment, args.output / name)


if __name__ == "__main__":
    main()
