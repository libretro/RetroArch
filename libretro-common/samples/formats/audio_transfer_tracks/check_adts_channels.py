"""Standard ADTS channel configurations, checked against FFmpeg's WAVE order."""
from array import array
from pathlib import Path
import subprocess
import sys
import tempfile


def run(*args):
    subprocess.run(args, check=True)


def samples(path):
    values = array("f")
    values.frombytes(path.read_bytes())
    if sys.byteorder != "little":
        values.byteswap()
    return values


def main():
    binary = str(Path(sys.argv[1]).resolve())
    # Configuration 7 uses raac's common 7.1 interpretation, as FFmpeg
    # does at normal compliance, rather than the strict wide layout.
    layouts = ["mono", "stereo", "3.0", "4.0", "5.0", "5.1", "7.1"]
    with tempfile.TemporaryDirectory(prefix="adts-channels-") as temporary:
        root = Path(temporary)
        for config, layout in enumerate(layouts, 1):
            channels = config if config < 7 else 8
            stream = root / f"{config}.aac"
            actual = root / f"{config}.actual.f32"
            oracle = root / f"{config}.oracle.f32"
            tones = "|".join(f"0.15*sin(2*PI*{40 + 20 * ch}*t)"
                             for ch in range(channels))
            run("ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                f"aevalsrc={tones}:s=48000:d=0.3:c={layout}", "-c:a", "aac",
                "-profile:a", "aac_low", "-aac_pns", "0", "-b:a",
                str(channels * 64000), "-f", "adts", str(stream))
            run(binary, str(stream), str(actual), str(channels), str(config))
            run("ffmpeg", "-v", "error", "-y", "-strict", "0", "-i", str(stream),
                "-c:a", "pcm_f32le", "-f", "f32le", str(oracle))
            left, right = samples(actual), samples(oracle)
            assert len(left) == len(right), (layout, len(left), len(right))
            for ch in range(channels):
                pairs = list(zip(left[ch::channels], right[ch::channels]))
                energy = sum(b * b for _, b in pairs)
                error = sum((a - b) ** 2 for a, b in pairs)
                assert energy > 1, (layout, ch, "silent oracle channel")
                assert error / energy < 0.0001, (layout, ch, error / energy)
            print(f"PASS ADTS {layout}: FFmpeg PCM and channel order", flush=True)


if __name__ == "__main__":
    main()
