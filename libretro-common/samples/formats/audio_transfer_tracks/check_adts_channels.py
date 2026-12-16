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


def repack(data, blocks, protected):
    frames = []
    while data:
        length = ((data[3] & 3) << 11) | (data[4] << 3) | (data[5] >> 5)
        assert data[1] & 1 and data[6] & 3 == 0 and 7 < length <= len(data)
        frames.append((data[:7], data[7:length]))
        data = data[length:]
    result = bytearray()
    for first in range(0, len(frames), blocks):
        group = frames[first:first + blocks]
        count = len(group)
        header = bytearray(group[0][0])
        payload = bytearray()
        positions = bytearray()
        for index, (_, packet) in enumerate(group):
            if index:
                positions.extend(len(payload).to_bytes(2, "big"))
            payload.extend(packet)
            if protected and count > 1:
                payload.extend(b"\0\0")
        if protected:
            header[1] &= 0xfe
            # CRC verification is outside the decoder's scope. These
            # fixtures test positions and CRC-word framing, using zero CRCs.
            header.extend(positions + b"\0\0")
        length = len(header) + len(payload)
        assert length < 8192
        header[3] = (header[3] & 0xfc) | (length >> 11)
        header[4] = (length >> 3) & 255
        header[5] = (header[5] & 31) | ((length & 7) << 5)
        header[6] = (header[6] & 0xfc) | (count - 1)
        result.extend(header + payload)
    return result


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
            for blocks in range(1, 5):
                for protected in (False, True):
                    merged = root / f"{config}-{blocks}-{int(protected)}.aac"
                    merged.write_bytes(repack(stream.read_bytes(), blocks, protected))
                    run(binary, str(stream), str(actual), str(channels), str(config), str(merged))
                    assert samples(actual) == left
                    print(f"PASS ADTS {layout}: {blocks} blocks, CRC framing {protected}", flush=True)
            protected = bytearray(repack(stream.read_bytes(), 4, True))
            unprotected = bytearray(repack(stream.read_bytes(), 4, False))
            zero_position, large_position = protected[:], protected[:]
            zero_position[7:9] = b"\0\0"
            large_position[7:9] = b"\xff\xff"
            wrong_count = unprotected[:]
            wrong_count[6] &= 0xfc
            length = ((protected[3] & 3) << 11) | (protected[4] << 3) | (protected[5] >> 5)
            for index, bad in enumerate((zero_position, large_position, wrong_count,
                                         protected[:length - 1])):
                path = root / f"{config}-bad-{index}.aac"
                path.write_bytes(bad)
                run(binary, "--reject", str(path))
            print(f"PASS ADTS {layout}: malformed positions, count and truncation", flush=True)


if __name__ == "__main__":
    main()
