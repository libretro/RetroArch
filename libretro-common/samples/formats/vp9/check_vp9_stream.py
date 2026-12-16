#!/usr/bin/env python3
"""Exercise VP9 software playback through both container RGB output paths."""
from itertools import product
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="rvp9-stream-") as directory:
    root = Path(directory)
    for depth, sampling, container in product((8, 10, 12), ("420", "422", "444", "440", "rgb"), ("webm", "mp4")):
        # vpcC has no 4:4:0 chroma code; exercise that sampling in WebM.
        if sampling == "440" and container == "mp4":
            continue
        fmt = ("gbrp" if sampling == "rgb" else "yuv" + sampling + "p")
        fmt += "" if depth == 8 else str(depth) + "le"
        movie = root / (fmt + "." + container)
        reference = movie.with_suffix(".rgba")
        color = ["-colorspace", "rgb", "-color_range", "pc"] if sampling == "rgb" else [
            "-colorspace", "bt709", "-color_range", "tv"
        ]
        # swscale's 4:4:0 RGB path uses different chroma interpolation.
        source = "color=c=0x284fa0:size=64x64:rate=24" if sampling == "440" else "testsrc2=size=64x64:rate=24"
        subprocess.run([
            "ffmpeg", "-v", "error", "-f", "lavfi", "-i",
            source + ",format=" + fmt,
            "-frames:v", "4", "-c:v", "libvpx-vp9", "-threads", "1",
            "-profile:v", str((0 if depth == 8 else 2) + (sampling != "420")),
            "-lossless", "1", "-lag-in-frames", "0", *color, "-y", str(movie)
        ], check=True)
        subprocess.run([
            "ffmpeg", "-v", "error", "-i", str(movie),
            "-sws_flags", "neighbor+bitexact", "-pix_fmt", "rgba",
            "-f", "rawvideo", "-y", str(reference)
        ], check=True)
        subprocess.run([str(binary), str(movie), str(reference), str(int(container == "mp4"))], check=True)
        print("PASS: VP9 container RGB", fmt, container)
