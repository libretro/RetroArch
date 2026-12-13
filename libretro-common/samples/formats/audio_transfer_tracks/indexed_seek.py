"""Exercise late AAC seeks against linear PCM without a timing threshold."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

# The indexed bound assumes a cue at least every 2 s: the seek walks
# from the cue's cluster to the target, and the muxer cues the video's
# keyframes. They are forced to that, whatever the encoder's defaults.
SPACING = ["-force_key_frames", "expr:gte(t,n_forced*2)",
           "-x264-params", "keyint=2:min-keyint=1:scenecut=0"]


def vint(data, at, mask):
    first = data[at]
    length = 1
    while length <= 8 and not first & (0x80 >> (length - 1)):
        length += 1
    value = first & (0xFF >> length) if mask else first
    for byte in data[at + 1:at + length]:
        value = value << 8 | byte
    return value, at + length


def cue_times(data):
    """CueTime of every CuePoint, in the file's ticks (ms by default)."""
    at = 0
    times = []
    while at < len(data):
        ident, at = vint(data, at, False)
        size, at = vint(data, at, True)
        if ident == 0x18538067:            # Segment: walk into it
            continue
        if ident == 0x1C53BB6B:            # Cues
            end = at + size
            while at < end:
                point, at = vint(data, at, False)
                length, at = vint(data, at, True)
                inner, stop = at, at + length
                while point == 0xBB and inner < stop:
                    child, inner = vint(data, inner, False)
                    clen, inner = vint(data, inner, True)
                    if child == 0xB3:      # CueTime
                        times.append(int.from_bytes(data[inner:inner + clen], "big"))
                    inner += clen
                at = stop
            return times
        at += size
    return times

with tempfile.TemporaryDirectory(prefix="indexed-aac-") as temporary:
    movie = Path(temporary) / "indexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-itsoffset", "4", "-f", "lavfi", "-i", "testsrc2=size=16x16:rate=1",
                    "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=120",
                    "-t", "120", "-c:v", "libx264", "-g", "2", "-bf", "0"] + SPACING
                   + ["-threads", "1", "-c:a", "aac", "-b:a", "32k", str(movie)], check=True)
    times = cue_times(movie.read_bytes())
    gaps = [b - a for a, b in zip(times, times[1:])]
    if len(times) < 40 or max(gaps) > 2500:
        sys.exit("ffmpeg wrote %d cues, up to %d ms apart; the indexed bound "
                 "needs one at least every 2.5 s" % (len(times), max(gaps or [0])))
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(movie)], check=True)
    unindexed = Path(temporary) / "unindexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-i", str(movie), "-map", "0", "-c", "copy", "-live", "1",
                    str(unindexed)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(unindexed), "--unindexed"], check=True)
