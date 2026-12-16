"""LATM configuration CRCs against published vectors and independent division."""
from pathlib import Path
import subprocess
import sys
import tempfile
from check_loas import fields, mux, latm_crc, packets, asc_pce
from check_adts_crc import strip_crc
from sbr_crc_fixtures import STREAMS, unpack


def flip(data, bit):
    out = bytearray(data)
    out[bit // 8] ^= 1 << (7 - bit % 8)
    return out


def replace_bits(data, start, width, value):
    out = bytearray(data)
    for i in range(width):
        bit = start + i
        out[bit // 8] &= ~(1 << (7 - bit % 8))
        out[bit // 8] |= ((value >> (width - i - 1)) & 1) << (7 - bit % 8)
    return out


def config_bits(config, fullness):
    return fields((0, 1), (1, 1), (0, 6), (0, 4), (0, 3), (2, 5), (3, 4),
                  (config, 4), (0, 3), (0, 3), (fullness, 8), (0, 1))


def main():
    # Published StreamMuxConfig examples, with no copied audio:
    # https://wangf1978.github.io/DumpTS/doc/AUDIO_README.html
    assert latm_crc(config_bits(2, 0x60)) == 0x6d
    assert latm_crc(config_bits(6, 0x95)) == 0x36
    binary = Path(sys.argv[1]).resolve()
    if not binary.is_file() and binary.with_suffix('.exe').is_file():
        binary = binary.with_suffix('.exe')

    def run(*args):
        subprocess.run([str(binary)] + [str(x) for x in args], check=True)

    with tempfile.TemporaryDirectory(prefix='latm-crc-') as tmp:
        tmp = Path(tmp)
        raw, loas, bad, actual = [tmp / name for name in ('raw.aac', 'test.loas', 'bad.loas', 'out.f32')]
        for config, layout, channels in ((1, 'mono', 1), (2, 'stereo', 2), (3, '3.0', 3),
                                          (4, '4.0', 4), (5, '5.0', 5), (6, '5.1', 6), (7, '7.1', 8)):
            subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i',
                            'sine=frequency=997:sample_rate=48000:duration=0.25',
                            '-ac', str(channels), '-channel_layout', layout,
                            '-c:a', 'aac', '-aac_pns', '0', '-b:a', '128k', '-f', 'adts', str(raw)], check=True)
            units = packets(raw.read_bytes())
            asc = fields((2, 5), (3, 4), (config, 4), (0, 3))
            for version, group, pad, other in ((0, 1, 0, 0), (0, 3, 0, 17), (1, 2, 5, 17)):
                regions = []
                data = mux(units, asc, group=group, version=version, pad=pad, other=other,
                           crc=True, fullness=0x60 if config == 2 else 0x95, crc_regions=regions)
                loas.write_bytes(data)
                run(raw, actual, channels, config, loas)
                for start, end, word in (regions[0], regions[-1]):
                    for bit in range(word, word + 8):
                        bad.write_bytes(flip(data, bit))
                        run('--reject', bad)
                start, end, word = regions[0]
                # A non-inverted remainder or a checksum including the
                # crcCheckPresent flag uses the wrong CRC convention.
                bits = ''.join(f'{v:08b}' for v in data)
                expected = int(bits[word:word + 8], 2)
                for value in (expected ^ 255, latm_crc(bits[start:end] + '1')):
                    if value == expected:
                        continue
                    bad.write_bytes(replace_bits(data, word, 8, value))
                    run('--reject', bad)
                if not other:
                    # Buffer fullness affects no decoded audio but is protected.
                    bad.write_bytes(flip(data, end - 2))
                    run('--reject', bad)
                for stop in (word // 8, (word + 7) // 8):
                    truncated = bytearray(data[:stop])
                    length = len(truncated) - 3
                    truncated[1] = 0xe0 | (length >> 8)
                    truncated[2] = length & 255
                    bad.write_bytes(truncated)
                    run('--reject', bad)
            # Repeated configurations may carry new CRCs and fullness values
            # while retaining the same AAC synthesis history.
            loas.write_bytes(mux(units[:5], asc, crc=True, fullness=0x60)
                             + mux(units[5:], asc, crc=True, fullness=0x95))
            run(raw, actual, channels, config, loas)
            for first_crc in (False, True):
                loas.write_bytes(mux(units[:5], asc, crc=first_crc)
                                 + mux(units[5:], asc, crc=not first_crc))
                run(raw, actual, channels, config, loas)
            asc_zero = fields((2, 5), (3, 4), (0, 4), (0, 3)) + asc_pce(config)
            for version in (0, 1):
                loas.write_bytes(mux(units, asc_zero, version=version, crc=True))
                run(raw, actual, channels, config, loas)
            if config == 2:
                for pad in range(8):
                    loas.write_bytes(mux(units, asc, version=1, pad=pad, crc=True))
                    run(raw, actual, channels, config, loas)
                for version in (0, 1):
                    good = mux(units, asc, version=version, crc=True)
                    regions = []
                    changed = mux(units, asc, version=version, group=3, other=17,
                                  crc=True, crc_regions=regions)
                    loas.write_bytes(good)
                    bad.write_bytes(flip(changed, regions[0][2]))
                    run('--loas-crc-state', loas, bad)
            print('PASS: LATM CRC versions, corruption, reuse and PCE ' + layout, flush=True)
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i',
                        'sine=frequency=997:sample_rate=48000:duration=3', '-ac', '1',
                        '-c:a', 'aac', '-aac_pns', '0', '-b:a', '32k', '-f', 'adts', str(raw)], check=True)
        loas.write_bytes(mux(packets(raw.read_bytes()), fields((2, 5), (3, 4), (1, 4), (0, 3)), group=64, crc=True))
        run(raw, actual, 1, 1, loas)
        print('PASS: LATM CRC with 64 subframes', flush=True)
        for name, (channels, config, encoded) in STREAMS.items():
            reference = strip_crc(unpack(encoded))
            raw.write_bytes(reference)
            asc = fields((((reference[2] >> 6) + 1), 5), ((reference[2] >> 2) & 15, 4), (config, 4), (0, 3))
            loas.write_bytes(mux(packets(reference), asc, group=2, version=1, pad=3, other=17, crc=True))
            run(raw, actual, channels, config, loas)
            print('PASS: independent LATM/SBR checksums ' + name, flush=True)


if __name__ == '__main__':
    main()
