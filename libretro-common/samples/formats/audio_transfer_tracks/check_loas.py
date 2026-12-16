"""LOAS/LATM playback versus identical raw AAC access units in ADTS."""
from pathlib import Path
import subprocess
import sys
import tempfile
from check_adts_channels import pce_prefix, repack


def run(*args):
    subprocess.run(args, check=True)


def fields(*pairs):
    return ''.join(f'{value:0{width}b}' for value, width in pairs)


def octets(bits):
    bits += '0' * (-len(bits) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, 'big')


def latm_value(value):
    n = max(1, (value.bit_length() + 7) // 8)
    return fields((n - 1, 2), (value, n * 8))


def latm_crc(bits):
    # ISO/IEC 14496-3 1.8.4.5: polynomial division, independent of the
    # decoder's shift register. The transmitted remainder is inverted.
    value = int(bits, 2) << 8
    while value.bit_length() > 8:
        value ^= 0x107 << (value.bit_length() - 9)
    return value ^ 0xff


def packets(data):
    result = []
    at = 0
    while at < len(data):
        size = ((data[at + 3] & 3) << 11) | (data[at + 4] << 3) | (data[at + 5] >> 5)
        assert data[at] == 255 and data[at + 1] & 1 and size > 7
        result.append(data[at + 7:at + size])
        at += size
    assert at == len(data)
    return result


def asc_pce(config):
    bits = ''.join(f'{v:08b}' for v in pce_prefix(config))[3:]
    at = 10
    counts = []
    for width in (4, 4, 4, 2, 3, 4):
        counts.append(int(bits[at:at + width], 2))
        at += width
    for width in (4, 4, 3):
        present = int(bits[at]); at += 1
        if present:
            at += width
    front, side, back, lfe, assoc, cc = counts
    at += (front + side + back + cc) * 5 + (lfe + assoc) * 4
    pce = bits[:at]
    pce += '0' * (-(16 + len(pce)) % 8)
    return pce + '00000000'  # no comment


def mux(units, asc, group=1, version=0, pad=0, other=0, crc=False,
        fullness=255, crc_regions=None, **invalid):
    output = bytearray()
    count = None
    for index in range(0, len(units), group):
        batch = units[index:index + group]
        fresh = count != len(batch) or index % 20 == 0
        bits = fields((0 if fresh else 1, 1))
        if fresh:
            bits += fields((version, 1))
            if version:
                bits += fields((invalid.get('version_a', 0), 1)) + latm_value(0)
            bits += fields((invalid.get('same_time', 1), 1), (len(batch) - 1, 6),
                           (invalid.get('program', 0), 4), (invalid.get('layer', 0), 3))
            if version:
                bits += latm_value(len(asc) + pad)
            bits += asc + '0' * pad
            bits += fields((invalid.get('length_type', 0), 3), (fullness, 8), (bool(other), 1))
            if other:
                bits += latm_value(other) if version else fields((0, 1), (other, 8))
            if crc:
                start = len(output) * 8 + 25
                end = len(output) * 8 + 24 + len(bits)
                if crc_regions is not None:
                    crc_regions.append((start, end, end + 1))
                checksum = latm_crc(bits[1:])
                bits += '1' + fields((checksum, 8))
            else:
                bits += fields((invalid.get('crc_truncated', 0), 1))
        for unit in batch:
            length = len(unit)
            bits += '11111111' * (length // 255) + fields((length % 255, 8))
            bits += ''.join(f'{v:08b}' for v in unit)
        bits += '10' * (other // 2) + ('1' if other % 2 else '')
        body = octets(bits)
        assert 0 < len(body) < 8192
        output.extend(bytes((0x56, 0xe0 | (len(body) >> 8), len(body) & 255)) + body)
        count = len(batch)
    return output


def main():
    binary = Path(sys.argv[1]).resolve()
    if not binary.is_file() and binary.with_suffix('.exe').is_file():
        binary = binary.with_suffix('.exe')
    with tempfile.TemporaryDirectory(prefix='loas-playback-') as tmp:
        tmp = Path(tmp)
        for config, layout, channels in ((1, 'mono', 1), (2, 'stereo', 2), (3, '3.0', 3),
                                          (4, '4.0', 4), (5, '5.0', 5), (6, '5.1', 6),
                                          (7, '7.1', 8)):
            adts = tmp / 'source.aac'
            run('ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i',
                'sine=frequency=997:sample_rate=48000:duration=0.25', '-ac', str(channels),
                '-channel_layout', layout, '-c:a', 'aac', '-aac_pns', '0', '-b:a', '128k',
                '-f', 'adts', str(adts))
            units = packets(adts.read_bytes())
            asc = fields((2, 5), (3, 4), (config, 4), (0, 3))
            for version, group, pad, other in ((0, 1, 0, 0), (0, 2, 0, 17),
                                               (1, 3, 0, 0), (1, 2, 3, 17)):
                loas = tmp / 'test.loas'
                loas.write_bytes(mux(units, asc, group, version, pad, other))
                run(str(binary), str(adts), str(tmp / 'out.f32'), str(channels), str(config), str(loas))
            # Independently muxed stream, including periodic useSameStreamMux.
            ffmpeg_loas = tmp / 'ffmpeg.loas'
            run('ffmpeg', '-v', 'error', '-y', '-i', str(adts), '-c', 'copy', '-f', 'latm', str(ffmpeg_loas))
            run(str(binary), str(adts), str(tmp / 'out.f32'), str(channels), str(config), str(ffmpeg_loas))
            if config == 2:
                for invalid in ({'version_a': 1}, {'same_time': 0}, {'program': 1},
                                {'layer': 1}, {'length_type': 1}, {'crc_truncated': 1}):
                    bad = tmp / 'bad.loas'
                    bad.write_bytes(mux(units, asc, version=1, **invalid))
                    run(str(binary), '--reject', str(bad))
                valid = mux(units, asc)
                first_size = 3 + ((valid[1] & 31) << 8) + valid[2]
                for blob in (valid[:first_size - 1], valid[:-1], b'\x56\xe0\x00',
                             b'\x56\xe0\x01\x80', valid[:first_size] + b'junk',
                             valid[:first_size] + mux(units[1:], fields((2, 5), (3, 4), (1, 4), (0, 3))),
                             mux(units, asc + fields((0x2b7, 11), (5, 5), (1, 1), (13, 4)), version=1)):
                    bad = tmp / 'bad.loas'; bad.write_bytes(blob)
                    run(str(binary), '--reject', str(bad))
                # Cover every bit offset of an otherwise identical borrowed payload.
                for pad in range(8):
                    loas.write_bytes(mux(units, asc, version=1, pad=pad))
                    run(str(binary), str(adts), str(tmp / 'out.f32'), str(channels), str(config), str(loas))
                metadata = tmp / 'metadata.aac'
                metadata.write_bytes(repack(adts.read_bytes(), 1, False,
                                             b'\x81\x01\x00' + pce_prefix(config)))
                loas.write_bytes(mux(packets(metadata.read_bytes()), asc, version=1, pad=3))
                run(str(binary), str(metadata), str(tmp / 'out.f32'), str(channels), str(config), str(loas))
            # ASC PCE is aligned relative to the ASC, not the enclosing LOAS frame.
            asc_zero = fields((2, 5), (3, 4), (0, 4), (0, 3)) + asc_pce(config)
            loas.write_bytes(mux(units, asc_zero, version=1))
            run(str(binary), str(adts), str(tmp / 'out.f32'), str(channels), str(config), str(loas))
            loas.write_bytes(mux(units, asc_zero, version=0))
            run(str(binary), str(adts), str(tmp / 'out.f32'), str(channels), str(config), str(loas))
        # 64 subframes need a low bitrate to fit the 13-bit LOAS length.
        run('ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i',
            'sine=frequency=997:sample_rate=48000:duration=3', '-ac', '1',
            '-c:a', 'aac', '-aac_pns', '0', '-b:a', '32k', '-f', 'adts', str(adts))
        loas.write_bytes(mux(packets(adts.read_bytes()), fields((2, 5), (3, 4), (1, 4), (0, 3)), group=64))
        run(str(binary), str(adts), str(tmp / 'out.f32'), '1', '1', str(loas))
        print('PASS: LOAS framing, LATM versions, subframes, PCE, bit offsets and rejection')


if __name__ == '__main__':
    main()
