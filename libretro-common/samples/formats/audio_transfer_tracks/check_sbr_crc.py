"""SBR CRC-10 verification across raw, protected ADTS and unaligned LOAS."""
from pathlib import Path
import subprocess
import sys
import tempfile
from sbr_crc_fixtures import STREAMS, unpack
from check_adts_crc import frames, strip_crc
from check_loas import fields, mux, packets


def polynomial_crc(bits):
    value = int(bits or '0', 2) << 10
    while value.bit_length() > 10:
        value ^= 0x633 << (value.bit_length() - 11)
    return value


def sbr_payload(unit):
    # Locate SBR followed by optional padding FILs and END independently
    # of the AAC decoder, and verify by polynomial
    # division; production code does not scan for this pattern.
    bits = ''.join(f'{v:08b}' for v in unit)
    candidates = []
    for start in range(len(bits) - 25):
        if bits[start:start + 3] != '110':
            continue
        count = int(bits[start + 3:start + 7], 2)
        payload = start + 7
        if count == 15:
            count += int(bits[payload:payload + 8], 2) - 1
            payload += 8
        end = payload + count * 8
        if count < 2 or end + 3 > len(bits):
            continue
        if bits[payload:payload + 4] != '1110':
            continue
        tail = end
        while bits[tail:tail + 3] == '110' and tail + 7 <= len(bits):
            length = int(bits[tail + 3:tail + 7], 2)
            tail += 7
            if length == 15:
                if tail + 8 > len(bits):
                    break
                length += int(bits[tail:tail + 8], 2) - 1
                tail += 8
            tail += length * 8
        if bits[tail:tail + 3] != '111' or len(bits) - tail > 10 or '1' in bits[tail + 3:]:
            continue
        expected = int(bits[payload + 4:payload + 14], 2)
        if polynomial_crc(bits[payload + 14:end]) == expected:
            candidates.append((payload, end))
    assert len(candidates) == 1, 'Expected one independently verified CRC-10 SBR payload'
    return candidates[0]


def flip(data, bit):
    result = bytearray(data)
    result[bit // 8] ^= 1 << (7 - bit % 8)
    return result


def main():
    binary = Path(sys.argv[1]).resolve()
    if not binary.is_file() and binary.with_suffix('.exe').is_file():
        binary = binary.with_suffix('.exe')

    def run(*args):
        subprocess.run([str(binary)] + [str(x) for x in args], check=True)

    with tempfile.TemporaryDirectory(prefix='sbr-crc-') as tmp:
        tmp = Path(tmp)
        for name, (channels, config, encoded) in STREAMS.items():
            gold = unpack(encoded)
            reference = strip_crc(gold)
            protected = tmp / 'protected.aac'
            raw = tmp / 'raw.aac'
            bad = tmp / 'bad.aac'
            loas = tmp / 'test.loas'
            actual = tmp / 'pcm.f32'
            raw.write_bytes(reference)
            protected.write_bytes(gold)
            units = packets(reference)
            positions = [sbr_payload(unit) for unit in units]
            run(raw, actual, channels, config, protected)
            flat = []
            for _, _, base, group, words in frames(gold):
                flat.extend(zip([base] + [word + 2 for word in words[:-1]], group))
            # ADTS's syntax CRC excludes FIL: unchanged transport CRCs
            # cannot catch these SBR checksum/data/alignment corruptions.
            for index in (0, 1, len(units) - 1):
                payload, end = positions[index]
                base, _ = flat[index]
                for bit in list(range(payload + 4, payload + 14)) + [payload + 14, end - 1]:
                    bad.write_bytes(flip(gold, base * 8 + bit))
                    run('--reject', bad)
            bad.write_bytes(flip(reference, 7 * 8 + positions[0][0] + 4))
            run('--reject', bad)
            first = gold[:7]
            asc = fields((((first[2] >> 6) + 1), 5), ((first[2] >> 2) & 15, 4), (config, 4), (0, 3))
            for pad in range(8):
                loas.write_bytes(mux(units, asc, group=2, version=1, pad=pad))
                run(raw, actual, channels, config, loas)
                changed = list(units)
                changed[0] = flip(changed[0], positions[0][0] + 4)
                loas.write_bytes(mux(changed, asc, group=2, version=1, pad=pad))
                run('--reject', loas)
            print('PASS: independent SBR CRC, protected/raw ADTS and unaligned LOAS ' + name, flush=True)


if __name__ == '__main__':
    main()
