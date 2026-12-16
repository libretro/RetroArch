"""Independent protected ADTS gold streams, corruption and selective coverage."""
from pathlib import Path
import subprocess
import sys
import tempfile
from adts_crc_fixtures import STREAMS, unpack
from check_adts_channels import header_crc


def frames(data):
    at = 0
    while at < len(data):
        length = ((data[at + 3] & 3) << 11) | (data[at + 4] << 3) | (data[at + 5] >> 5)
        n = (data[at + 6] & 3) + 1
        assert not data[at + 1] & 1 and length <= len(data) - at
        base = at + 7 + 2 * n
        ends = [base + int.from_bytes(data[at + 7 + 2 * i:at + 9 + 2 * i], 'big')
                for i in range(n - 1)] + [at + length]
        units, words = [], []
        previous = base
        for end in ends:
            units.append(data[previous:end - (2 if n > 1 else 0)])
            words.append(end - 2 if n > 1 else at + 7)
            previous = end
        yield at, data[at:at + 7], base, units, words
        at += length
    assert at == len(data)


def length_in_header(header, length):
    header[3] = (header[3] & 0xfc) | (length >> 11)
    header[4] = (length >> 3) & 255
    header[5] = (header[5] & 31) | ((length & 7) << 5)


def strip_crc(data):
    output = bytearray()
    for _, original, _, units, _ in frames(data):
        for unit in units:
            h = bytearray(original)
            h[1] |= 1
            h[6] &= 0xfc
            length_in_header(h, 7 + len(unit))
            output.extend(h + unit)
    return output


def insert_unprotected_fill(data):
    # FIL elements are excluded from ADTS's syntax CRC. Insert one empty
    # FIL immediately before END, preserve each raw-block CRC, and update
    # only the independent multi-block header CRC/position table.
    output = bytearray()
    for _, original, _, units, words in frames(data):
        assert len(units) > 1
        payload = bytearray()
        positions = bytearray()
        for index, (unit, word) in enumerate(zip(units, words)):
            if index:
                positions.extend(len(payload).to_bytes(2, 'big'))
            bits = ''.join(f'{v:08b}' for v in unit).rstrip('0')
            assert bits.endswith('111')
            bits = bits[:-3] + '1100000' + '111'
            bits += '0' * (-len(bits) % 8)
            payload.extend(int(bits, 2).to_bytes(len(bits) // 8, 'big'))
            payload.extend(data[word:word + 2])
        h = bytearray(original) + positions + b'\0\0'
        length_in_header(h, len(h) + len(payload))
        h[-2:] = header_crc(h[:-2]).to_bytes(2, 'big')
        output.extend(h + payload)
    return output


def main():
    binary = Path(sys.argv[1]).resolve()
    if not binary.is_file() and binary.with_suffix('.exe').is_file():
        binary = binary.with_suffix('.exe')

    def run(*args):
        subprocess.run([str(binary)] + [str(x) for x in args], check=True)

    with tempfile.TemporaryDirectory(prefix='adts-crc-') as tmp:
        tmp = Path(tmp)
        for name, (channels, config, encoded) in STREAMS.items():
            protected = tmp / 'protected.aac'
            reference = tmp / 'reference.aac'
            fixed = tmp / 'fixed.aac'
            actual = tmp / 'out.f32'
            bad = tmp / 'bad.aac'
            data = unpack(encoded)
            protected.write_bytes(data)
            reference.write_bytes(strip_crc(data))
            run(reference, actual, channels, config, protected)
            run('--fix-crc', protected, fixed)
            assert fixed.read_bytes() == data, name + ': differs from independent FDK CRCs'
            first, second = list(frames(data))[:2]
            for word in first[4] + [second[4][-1]]:
                corrupt = bytearray(data)
                corrupt[word] ^= 1
                bad.write_bytes(corrupt)
                run('--reject', bad)
            corrupt = bytearray(data)
            corrupt[first[2]] ^= 2  # last instance-tag bit, covered by CRC
            bad.write_bytes(corrupt)
            run('--reject', bad)
            if name.startswith('dse-'):
                bits = ''.join(f'{v:08b}' for v in data)
                ancillary = ''.join(f'{v:08b}' for v in range(32))
                start = bits.find(ancillary)
                assert start >= 0, 'Independent DSE fixture needs all 32 ancillary bytes'
                bit = start + len(ancillary) - 1
                corrupt = bytearray(data)
                corrupt[bit // 8] ^= 1 << (7 - bit % 8)
                bad.write_bytes(corrupt)
                run('--reject', bad)
            if name == 'stereo-tone-4':
                protected.write_bytes(insert_unprotected_fill(data))
                run(reference, actual, channels, config, protected)
            print('PASS: independent ADTS syntax CRC ' + name, flush=True)


if __name__ == '__main__':
    main()
