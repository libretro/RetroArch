"""Exercise late AAC seeks against linear PCM without a timing threshold."""
from pathlib import Path
import os
import shlex
import subprocess
import sys
import tempfile

# The indexed bound assumes a cue at least every 2 s whose cluster
# starts near it: the seek walks from the cue's cluster to the target,
# and the muxer cues the video's keyframes. They are forced to that,
# and the muxer made to interleave strictly: newer ffmpeg otherwise
# writes the audio ahead of a 1 fps video still in the encoder's
# lookahead, and each keyframe lands seconds into an older cluster.
SPACING = ["-force_key_frames", "expr:gte(t,n_forced*2)",
           "-x264-params", "keyint=2:min-keyint=1:scenecut=0",
           "-max_interleave_delta", "0"]


def vint(data, at, mask):
    first = data[at]
    length = 1
    while length <= 8 and not first & (0x80 >> (length - 1)):
        length += 1
    value = first & (0xFF >> length) if mask else first
    for byte in data[at + 1:at + length]:
        value = value << 8 | byte
    return value, at + length


def children(data, at, end):
    """(id, header, body start, body end) of each element in [at, end)."""
    while at < end:
        ident, size_at = vint(data, at, False)
        size, body = vint(data, size_at, True)
        yield ident, at, body, body + size
        at = body + size


def uint(data, at, end):
    return int.from_bytes(data[at:end], "big")


def cue_layout(data):
    """(CueTime, timestamp of the cluster it points at) per CuePoint,
    in the file's ticks (ms by default)."""
    clusters, cues = {}, []
    for ident, _, body, end in children(data, 0, len(data)):
        if ident != 0x18538067:            # Segment
            continue
        for child, header, at, stop in children(data, body, end):
            if child == 0x1F43B675:        # Cluster: its Timestamp
                for inner, _, a, b in children(data, at, stop):
                    if inner == 0xE7:
                        clusters[header - body] = uint(data, a, b)
                        break
            elif child == 0x1C53BB6B:      # Cues
                for point, _, a, b in children(data, at, stop):
                    time = position = None
                    for inner, _, c, d in children(data, a, b):
                        if inner == 0xB3:
                            time = uint(data, c, d)
                        elif inner == 0xB7 and position is None:
                            for leaf, _, e, f in children(data, c, d):
                                if leaf == 0xF1:
                                    position = uint(data, e, f)
                    if point == 0xBB and time is not None:
                        cues.append((time, position))
        break
    return [(time, clusters.get(position)) for time, position in cues]

with tempfile.TemporaryDirectory(prefix="indexed-aac-") as temporary:
    movie = Path(temporary) / "indexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-itsoffset", "4", "-f", "lavfi", "-i", "testsrc2=size=16x16:rate=1",
                    "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=120",
                    "-t", "120", "-c:v", "libx264", "-g", "2", "-bf", "0"] + SPACING
                   + ["-threads", "1", "-c:a", "aac", "-b:a", "32k", str(movie)], check=True)
    layout = cue_layout(movie.read_bytes())
    times = [time for time, _ in layout]
    gaps = [b - a for a, b in zip(times, times[1:])]
    if len(times) < 40 or max(gaps) > 2500:
        sys.exit("ffmpeg wrote %d cues, up to %d ms apart; the indexed bound "
                 "needs one at least every 2.5 s" % (len(times), max(gaps or [0])))
    lags = [time - start for time, start in layout if start is not None]
    print("cues %d, gaps <= %d ms, cluster lag <= %d ms" % (len(times), max(gaps), max(lags or [0])))
    if len(lags) != len(layout) or max(lags) > 1500:
        sys.exit("ffmpeg pointed cues at clusters up to %s ms before them; the "
                 "indexed bound needs each within 1.5 s"
                 % (max(lags) if len(lags) == len(layout) else "unknown"))
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(movie)], check=True)
    unindexed = Path(temporary) / "unindexed.mkv"
    subprocess.run([os.environ.get("FFMPEG", "ffmpeg"), "-v", "error", "-y",
                    "-i", str(movie), "-map", "0", "-c", "copy", "-live", "1",
                    str(unindexed)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", ""))
                   + [str(Path(sys.argv[1]).resolve()), str(unindexed), "--unindexed"], check=True)
