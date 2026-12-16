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


def header_crc(data):
    # Polynomial division, independent of the decoder's byte/bit recurrence.
    value = (int.from_bytes(data, "big") << 16) ^ (0xffff << (8 * len(data)))
    while value.bit_length() > 16:
        value ^= 0x18005 << (value.bit_length() - 17)
    return value


def fix_header_crc(frame, at=0):
    count = (frame[at + 6] & 3) + 1
    if not frame[at + 1] & 1 and count > 1:
        end = at + 7 + 2 * count
        frame[end - 2:end] = header_crc(frame[at:end - 2]).to_bytes(2, "big")


def with_payload_crc(binary, root, data):
    path = root / 'crc-repack.aac'
    path.write_bytes(data)
    run(binary, '--fix-crc', str(path), str(path))
    return path.read_bytes()


def pce_prefix(config, reverse=False):
    front = [(0, 0)] if config == 1 else [(1, 0)] if config == 2 else [(0, 0), (1, 0)]
    side = [(1, 1)] if config == 7 else []
    back = [(0, 1)] if config == 4 else [(1, 1)] if config in (5, 6) else [(1, 2)] if config == 7 else []
    lfe = [0] if config in (6, 7) else []
    if reverse:
        front.reverse()
    bits = ""

    def put(value, width):
        nonlocal bits
        bits += f"{value:0{width}b}"

    for value, width in ((5, 3), (0, 4), (1, 2), (3, 4), (len(front), 4),
                         (len(side), 4), (len(back), 4), (len(lfe), 2),
                         (0, 3), (0, 4), (0, 3)):
        put(value, width)
    for pair, tag in front + side + back:
        put(pair, 1)
        put(tag, 4)
    for tag in lfe:
        put(tag, 4)
    bits += "0" * (-len(bits) % 8)
    put(0, 8)  # comment_field_bytes
    return int(bits, 2).to_bytes(len(bits) // 8, "big")


def repack(data, blocks, protected, prefix=b"", channel_config=None):
    frames = []
    while data:
        length = ((data[3] & 3) << 11) | (data[4] << 3) | (data[5] >> 5)
        assert data[1] & 1 and data[6] & 3 == 0 and 7 < length <= len(data)
        frames.append((data[:7], data[7:length]))
        data = data[length:]
    frames[0] = (frames[0][0], prefix + frames[0][1])
    result = bytearray()
    for first in range(0, len(frames), blocks):
        group = frames[first:first + blocks]
        count = len(group)
        header = bytearray(group[0][0])
        if channel_config is not None:
            header[2] = (header[2] & 0xfe) | (channel_config >> 2)
            header[3] = (header[3] & 0x3f) | ((channel_config & 3) << 6)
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
            # The test driver fills these syntax-selective payload CRC
            # placeholders after constructing the complete transport.
            header.extend(positions + b"\0\0")
        length = len(header) + len(payload)
        assert length < 8192
        header[3] = (header[3] & 0xfc) | (length >> 11)
        header[4] = (length >> 3) & 255
        header[5] = (header[5] & 31) | ((length & 7) << 5)
        header[6] = (header[6] & 0xfc) | (count - 1)
        fix_header_crc(header)
        result.extend(header + payload)
    return result


def main():
    assert header_crc(b"123456789") == 0xaee7  # CRC-16/CMS check value
    binary = str(Path(sys.argv[1]).resolve())
    # Configuration 7 uses raac's common 7.1 interpretation, as FFmpeg
    # does at normal compliance, rather than the strict wide layout.
    layouts = ["mono", "stereo", "3.0", "4.0", "5.0", "5.1", "7.1"]
    with tempfile.TemporaryDirectory(prefix="adts-channels-") as temporary:
        root = Path(temporary)
        cases = [(config, layout, config if config < 7 else 8, False)
                 for config, layout in enumerate(layouts, 1)]
        cases += [(0, layout, config if config < 7 else 8, True)
                  for config, layout in enumerate(layouts, 1)]
        for config, layout, channels, pce in cases:
            stream = root / f"{config}.aac"
            actual = root / f"{config}.actual.f32"
            oracle = root / f"{config}.oracle.f32"
            tones = "|".join(f"0.15*sin(2*PI*{40 + 20 * ch}*t)"
                             for ch in range(channels))
            run("ffmpeg", "-v", "error", "-y", "-f", "lavfi", "-i",
                f"aevalsrc={tones}:s=48000:d=0.3:c={layout}", "-c:a", "aac",
                "-profile:a", "aac_low", "-aac_pns", "0", "-aac_pce", "0", "-b:a",
                str(channels * 64000), "-f", "adts", str(stream))
            original_standard = stream.read_bytes()
            oracle_input = root / "oracle-input.aac"
            oracle_input.write_bytes(original_standard)
            standard_config = channels if channels < 8 else 7
            assert (((original_standard[2] & 1) << 2) | (original_standard[3] >> 6)) == standard_config
            if pce:
                stream.write_bytes(repack(original_standard, 1, False,
                                          pce_prefix(standard_config), 0))
            run(binary, str(stream), str(actual), str(channels), str(config))
            # PCE injection changes no audio bits. Use the original's known
            # WAVE layout: FFmpeg leaves some valid PCE layouts unnamed.
            run("ffmpeg", "-v", "error", "-y", "-strict", "0", "-i", str(oracle_input),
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
                    if protected:
                        run(binary, '--fix-crc', str(merged), str(merged))
                    run(binary, str(stream), str(actual), str(channels), str(config), str(merged))
                    assert samples(actual) == left
                    print(f"PASS ADTS {layout}: {blocks} blocks, CRC framing {protected}", flush=True)
            protected = bytearray(with_payload_crc(binary, root, repack(stream.read_bytes(), 4, True)))
            unprotected = bytearray(repack(stream.read_bytes(), 4, False))
            zero_position, large_position = protected[:], protected[:]
            zero_position[7:9] = b"\0\0"
            large_position[7:9] = b"\xff\xff"
            fix_header_crc(zero_position)
            fix_header_crc(large_position)
            wrong_count = unprotected[:]
            wrong_count[6] &= 0xfc
            length = ((protected[3] & 3) << 11) | (protected[4] << 3) | (protected[5] >> 5)
            for index, bad in enumerate((zero_position, large_position, wrong_count,
                                         protected[:length - 1])):
                path = root / f"{config}-bad-{index}.aac"
                path.write_bytes(bad)
                run(binary, "--reject", str(path))
            print(f"PASS ADTS {layout}: malformed positions, count and truncation", flush=True)
            first_crc, second_crc = protected[:], protected[:]
            first_crc[7 + 2 * ((first_crc[6] & 3) + 1) - 1] ^= 1
            next_frame = ((second_crc[3] & 3) << 11) | (second_crc[4] << 3) | (second_crc[5] >> 5)
            assert second_crc[next_frame + 6] & 3, "fixture needs a second multi-block frame"
            second_crc[next_frame + 7 + 2 * ((second_crc[next_frame + 6] & 3) + 1) - 1] ^= 1
            for index, bad in enumerate((first_crc, second_crc)):
                path = root / f"bad-header-crc-{index}.aac"
                path.write_bytes(bad)
                run(binary, "--reject", str(path))
            clean = stream.read_bytes()
            offsets = []
            cursor = 0
            while cursor < len(clean):
                offsets.append(cursor)
                cursor += ((clean[cursor + 3] & 3) << 11) | (clean[cursor + 4] << 3) | (clean[cursor + 5] >> 5)
            # A matching-looking header inside junk must not be accepted
            # unless another header follows at its declared frame end.
            junk = bytearray(b"junk" * 1024)
            junk[1536:1543] = clean[:7]
            dirty = root / "resync.aac"
            for split in (5, len(offsets) - 1):
                at = offsets[split]
                dirty.write_bytes(clean[:at] + junk + clean[at:])
                run(binary, "--resync", str(stream), str(dirty), str(split))
            compound = with_payload_crc(binary, root, repack(clean, 4, True))
            at = 0
            for _ in range(2):
                at += ((compound[at + 3] & 3) << 11) | (compound[at + 4] << 3) | (compound[at + 5] >> 5)
            dirty.write_bytes(compound[:at] + junk + compound[at:])
            run(binary, "--resync", str(stream), str(dirty), "8")
            for broken in (0, 1):
                fake = bytearray(compound[:at])
                start = 0 if not broken else ((fake[3] & 3) << 11) | (fake[4] << 3) | (fake[5] >> 5)
                fake[start + 7 + 2 * ((fake[start + 6] & 3) + 1) - 1] ^= 1
                dirty.write_bytes(compound[:at] + junk + fake + b"junk" * 128 + compound[at:])
                run(binary, "--resync", str(stream), str(dirty), "8")
            second = ((clean[3] & 3) << 11) | (clean[4] << 3) | (clean[5] >> 5)
            corrupt, changed = bytearray(clean), bytearray(clean)
            corrupt[second + 7] |= 0xe0  # END instead of coded audio
            changed[second + 2] &= 0x3f  # AAC Main header over LC payload
            for name, bad in (("coded-error", corrupt), ("changed-config", changed)):
                path = root / f"{name}.aac"
                path.write_bytes(bad)
                run(binary, "--reject", str(path))
            if pce:
                original = stream.read_bytes()
                assert original[7] >> 5 == 5, "fixture must lead with its PCE"
                # Empty DSE plus eight empty FIL elements: a byte-aligned
                # prefix preserves the existing PCE's alignment padding.
                prefix = b"\x80\0" + int("1100000" * 8, 2).to_bytes(7, "big")
                metadata = root / "metadata.aac"
                metadata.write_bytes(repack(original, 4, True, prefix))
                run(binary, '--fix-crc', str(metadata), str(metadata))
                run(binary, str(stream), str(actual), str(channels), "0", str(metadata))
                reordered = root / "reordered-pce.aac"
                reordered.write_bytes(repack(original_standard, 4, True,
                                             pce_prefix(standard_config, True), 0))
                run(binary, '--fix-crc', str(reordered), str(reordered))
                run(binary, str(stream), str(actual), str(channels), "0", str(reordered))
                mismatch_profile, mismatch_rate = bytearray(original), bytearray(original)
                mismatch_profile[7] &= 0xfe
                mismatch_profile[8] &= 0x7f
                mismatch_rate[8] &= 0x87
                for index, bad in enumerate((mismatch_profile, mismatch_rate, original[:8])):
                    path = root / f"pce-bad-{index}.aac"
                    path.write_bytes(bad)
                    run(binary, "--reject", str(path))
                print(f"PASS ADTS {layout}: PCE, metadata prefix and invalid configuration", flush=True)


if __name__ == "__main__":
    main()
