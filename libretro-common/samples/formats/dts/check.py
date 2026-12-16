#!/usr/bin/env python3
"""Independent DTS PCM comparisons; all fixtures generated locally by FFmpeg."""
import array
import math
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
if os.name == 'nt' and not binary.suffix:
    binary = binary.with_suffix('.exe')
ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')


def run(*args):
    subprocess.run([str(x) for x in args], check=True)


def floats(path):
    values = array.array('f')
    values.frombytes(path.read_bytes())
    return values


def repack(raw, packing):
    output = bytearray()
    at = 0
    while at < len(raw):
        size = (((int.from_bytes(raw[at:at + 8], 'big') >> 4) & 16383) + 2) & ~1
        frame = raw[at:at + size]
        if len(frame) != size:
            raise ValueError('truncated generated core')
        if packing == '16le':
            output.extend(b''.join(frame[i:i + 2][::-1] for i in range(0, size, 2)))
        else:
            bits = ''.join(f'{v:08b}' for v in frame)
            for i in range(0, len(bits), 14):
                word = int(bits[i:i + 14].ljust(14, '0'), 2)
                if i == 14:
                    word |= 0xc000  # the packing's sync-word spare bits
                output.extend(word.to_bytes(2, 'little' if packing == '14le' else 'big'))
        at += size
    return output



def sumdiff_fixture(raw, channels):
    output = bytearray(raw)
    at = 0
    while at < len(raw):
        size = (((int.from_bytes(raw[at:at + 8], 'big') >> 4) & 16383) + 2) & ~1
        # Encoded samples become M/S signals. Setting the front or surround
        # flag changes the reconstruction, without changing primary syntax.
        bit = 98 if channels == 2 else 99
        output[at + bit // 8] |= 1 << (7 - bit % 8)
        at += size
    return output


def lfe_fixture(lfe, subframes):
    """Zero primary bands, signed LFE samples, one/two audio subframes/frame."""
    output, source = bytearray(), []
    for frame in range(16):
        bits = []
        def put(value, count):
            bits.extend((value >> i) & 1 for i in reversed(range(count)))
        put(0x7ffe8001, 32); put(1, 1); put(31, 5); put(0, 1)
        put(8 * subframes - 1, 7); put(127, 14); put(0, 6); put(13, 4); put(15, 5)
        for count in (1, 1, 1, 1, 1, 3, 1, 1):
            put(0, count)
        put(lfe, 2); put(0, 1); put(0, 1); put(0, 4); put(0, 2)
        put(0, 3); put(0, 1); put(0, 1); put(0, 4)
        put(subframes - 1, 4); put(0, 3); put(0, 5); put(1, 5)
        put(0, 3); put(0, 2); put(6, 3); put(6, 3)
        put(1, 1)
        for index in range(2, 6):
            put(3, 2)
        for index in range(6, 11):
            put(7, 3)
        for part in range(subframes):
            put(0, 2); put(0, 3); put(0, 1); put(0, 1); put(0, 5); put(0, 5)
            for index in range(2 * lfe):
                value = round(40 * math.sin(len(source) * 0.3))
                source.append(value * 0.035 * 31623)  # scale-factor code 80
                put(value & 255, 8)
            put(80, 8); put(0xffff, 16)
        if len(bits) > 1024:
            raise ValueError('synthetic frame overflow')
        bits.extend([0] * (1024 - len(bits)))
        output.extend(sum(bits[i+j] << (7-j) for j in range(8)) for i in range(0, 1024, 8))
    return output, source


def check_lfe_whole_stream(root):
    # Full-stream convolution is independent of the decoder's segmented
    # history shifts. It catches short-frame and multi-subframe FIR breaks.
    table = (Path(__file__).resolve().parents[3] / 'formats/dts/libdca/tables_fir.h').read_text()
    for lfe in (1, 2):
        decimation = 128 if lfe == 1 else 64
        body = table.split(f'rdts_native_lfe_fir_{decimation}[]', 1)[1].split('{', 1)[1].split('}', 1)[0]
        coeff = [float(v) for v in re.findall(r'[-+]?\d+\.\d+(?:[Ee][-+]?\d+)?', body)]
        if len(coeff) != 512:
            raise ValueError('wrong LFE coefficient table')
        for subframes in (1, 2):
            data, source = lfe_fixture(lfe, subframes)
            stream, out = root / 'lfe.dts', root / 'lfe.pcm'
            stream.write_bytes(data)
            run(binary, stream, out, '--native-only')
            pcm = floats(out)
            if len(pcm) != len(source) * decimation * 2 or any(pcm[::2]):
                raise ValueError('synthetic mono/LFE layout or sample count')
            reference = [sum(source[k-j] * coeff[phase + decimation*j]
                             for j in range(512 // decimation) if k >= j) / 8388608
                         for k in range(len(source)) for phase in range(decimation)]
            if max(abs(x-y) for x, y in zip(pcm[1::2], reference)) > 0.00000001:
                raise ValueError(f'LFE/{lfe}/{subframes}: history breaks stream continuity')
            print(f'PASS: LFE {decimation}x, {subframes} audio subframe(s), continuous FIR', flush=True)


def joint_fixture():
    """All 129 joint gains, every Huffman selector, and both raw selectors."""
    header = (Path(__file__).resolve().parents[3] / 'formats/dts/libdca/tables_huffman.h').read_text()
    books = []
    for letter in 'abcde':
        body = header.split(f'rdts_native_scales_{letter}_129[]', 1)[1].split('{', 1)[1].split('};', 1)[0]
        book = {}
        for length, code, value in re.findall(r'\{\s*(\d+),\s*(\d+),\s*(-?\d+)\s*\}', body):
            if int(length):
                book[int(value)] = int(code), int(length)
        if len(book) != 129:
            raise ValueError('incomplete scale-factor Huffman table')
        books.append(book)
    codes = [(0, gain) for gain in range(-64, 65)]
    codes += [(sel, gain) for sel in range(1, 5) for gain in (-64, -1, 0, 1, 64)]
    codes += [(5, 0), (5, 63), (6, 0), (6, 64)]
    output = bytearray()
    for frame, (sel, gain) in enumerate(codes):
        bits = []
        def put(value, count):
            bits.extend((value >> i) & 1 for i in reversed(range(count)))
        put(0x7ffe8001, 32); put(1, 1); put(31, 5); put(0, 1)
        put(15, 7); put(127, 14); put(2, 6); put(13, 4); put(15, 5)
        for count in (1, 1, 1, 1, 1, 3, 1, 1, 2):
            put(0, count)
        put(1, 1); put(0, 1); put(0, 4); put(0, 2); put(0, 3)
        put(0, 1); put(0, 1); put(0, 4)
        put(0, 4); put(1, 3)  # one subframe, two primary channels
        put(1, 5); put(0, 5)  # source has three bands, target has two
        put(1, 5); put(1, 5)  # both switch to VQ at band two
        put(0, 3); put(1, 3)  # target copies source channel zero
        put(0, 2); put(0, 2); put(6, 3); put(6, 3); put(6, 3); put(6, 3)
        put(1, 1); put(1, 1)
        for index in range(2, 6):
            put(3, 2); put(3, 2)
        for index in range(6, 11):
            put(7, 3); put(7, 3)
        put(1, 2); put(0, 3)  # two subsubframes
        put(0, 5)  # prediction disabled in all five coded bands
        put(0, 5); put(0, 5); put(0, 5); put(0, 5)  # low-band BAPs zero
        put(80, 7)  # source high-band scale, no target scale transmitted
        put(sel, 3)
        if sel < 5:
            code, length = books[sel][gain]
            put(code, length)
        else:
            put(gain, sel + 1)
        put(frame % 1024, 10); put(0xffff, 16)
        if len(bits) > 1024:
            raise ValueError('joint fixture overflow')
        bits.extend([0] * (1024 - len(bits)))
        output.extend(sum(bits[i+j] << (7-j) for j in range(8)) for i in range(0, 1024, 8))
    return output


def check_joint(root):
    stream, out, ref = root / 'joint.dts', root / 'joint.pcm', root / 'joint-ref.pcm'
    stream.write_bytes(joint_fixture())
    run(binary, stream, out)
    # Keep the independent oracle's float synthesis path for quiet, low-gain
    # bands while still tolerating its integer subband rounding.
    run(ffmpeg, '-v', 'error', '-y', '-request_sample_fmt', 'fltp', '-f', 'dts',
        '-i', stream, '-f', 'f32le', ref)
    x, y = floats(out), floats(ref)
    if len(x) != len(y):
        raise ValueError('joint sample count')
    for channel in range(2):
        a, b = x[channel::2], y[channel::2]
        power = sum(v*v for v in b)
        error = sum((u-v)**2 for u, v in zip(a, b))
        if error and 10 * math.log10(power / error) < 90:
            raise ValueError(f'joint channel {channel}: scale reconstruction differs')
    print('PASS: joint-intensity, all gains and all Huffman/raw selectors', flush=True)

with tempfile.TemporaryDirectory(prefix='rdts-native-') as temporary:
    root = Path(temporary)
    for channels, layout, rate in [(1, 'mono', 48000), (2, 'stereo', 48000),
                                   (4, 'quad(side)', 48000), (6, '5.1(side)', 48000),
                                   (2, 'stereo', 44100), (2, 'stereo', 32000)]:
        stem = f'{channels}-{rate}'
        stream, ref, out = [root / (stem + ext) for ext in ('.dts', '-ref.pcm', '-ours.pcm')]
        tone = '|'.join(f'0.1*sin(2*PI*{50 if channels == 6 and c == 3 else 300 + 100*c}*t)'
                        for c in range(channels))
        run(ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i',
            f'aevalsrc={tone}:s={rate}:d=0.15:c={layout}', '-c:a', 'dca', '-strict', '-2',
            '-b:a', '768k', stream)
        run(binary, stream, out)
        run(ffmpeg, '-v', 'error', '-y', '-f', 'dts', '-i', stream, '-f', 'f32le', ref)
        ours, reference = floats(out), floats(ref)
        if len(ours) != len(reference):
            raise ValueError(f'{stem}: sample count differs')
        for channel in range(channels):
            x, y = ours[channel::channels], reference[channel::channels]
            power = sum(v*v for v in y)
            error = sum((a-b)**2 for a, b in zip(x, y))
            snr = 10 * math.log10(power / error) if error else math.inf
            gain = sum(a*b for a, b in zip(x, y)) / power
            if snr < 90 or abs(gain-1) > 0.0001:
                raise ValueError(f'{stem}/{channel}: SNR {snr:.2f} dB gain {gain}')
        print(f'PASS: {stem} independent PCM comparison', flush=True)
        if channels == 2 and rate == 48000:
            expected = out.read_bytes()
            for packing in ('16le', '14be', '14le'):
                packed, pcm = root / (packing + '.dts'), root / (packing + '.pcm')
                packed.write_bytes(repack(stream.read_bytes(), packing))
                run(binary, packed, pcm)
                if pcm.read_bytes() != expected:
                    raise ValueError(f'{packing}: packed input changes PCM')
                print(f'PASS: {packing} identical PCM', flush=True)

    for channels in (2, 4, 6):
        stream = root / f'{channels}-48000.dts'
        changed, pcm, ref = root / 'sumdiff.dts', root / 'sumdiff.pcm', root / 'sumdiff-ref.pcm'
        changed.write_bytes(sumdiff_fixture(stream.read_bytes(), channels))
        run(binary, changed, pcm)
        run(ffmpeg, '-v', 'error', '-y', '-f', 'dts', '-i', changed, '-f', 'f32le', ref)
        x, y = floats(pcm), floats(ref)
        power = sum(v*v for v in y)
        error = sum((a-b)**2 for a, b in zip(x, y))
        if len(x) != len(y) or (error and 10 * math.log10(power/error) < 90):
            raise ValueError(f'{channels}: sum/difference reconstruction')
        print(f'PASS: {channels}-channel sum/difference against FFmpeg', flush=True)
    check_lfe_whole_stream(root)
    check_joint(root)
