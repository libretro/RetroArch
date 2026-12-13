"""Exercise late AAC seeks against linear PCM without a timing threshold."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory(prefix="indexed-aac-") as temporary:
    movie = Path(temporary) / "indexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-itsoffset", "4", "-f", "lavfi", "-i", "testsrc2=size=16x16:rate=1",
                    "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=120",
                    "-t", "120", "-c:v", "libx264", "-g", "2", "-bf", "0",
                    "-threads", "1", "-c:a", "aac", "-b:a", "32k", str(movie)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(movie)], check=True)
    unindexed = Path(temporary) / "unindexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-i", str(movie), "-map", "0", "-c", "copy", "-live", "1",
                    str(unindexed)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(unindexed), "--unindexed"], check=True)
