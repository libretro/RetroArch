#!/usr/bin/env python3
"""Byte-exact HEVC tile and dependent-segment tests. Only FFmpeg is needed; no test encoder."""
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'vp9'))
from h26x_fixture import executable
from tile_fixtures import STREAMS, WPP_SHA256, unpack


def filtering_across_tiles(stream):
    trace = subprocess.run(['ffmpeg', '-v', 'trace', '-i', str(stream),
                            '-c', 'copy', '-bsf:v', 'trace_headers', '-f',
                            'null', '-'], check=True, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE).stderr
    match = re.search(rb'(\d+)\s+loop_filter_across_tiles_enabled_flag\s+0 = 0', trace)
    if not match:
        raise ValueError('Missing tile filter flag in fixture')
    bit = int(match[1])
    output = bytearray()
    for nal in re.split(b'\x00\x00\x00?\x01', stream.read_bytes())[1:]:
        if nal[0] >> 1 & 63 == 34:
            rbsp = bytearray()
            zeros = 0
            for value in nal:
                if zeros == 2 and value == 3:
                    zeros = 0
                    continue
                rbsp.append(value)
                zeros = zeros + 1 if value == 0 else 0
            rbsp[bit // 8] |= 1 << (7 - bit % 8)
            escaped = bytearray()
            zeros = 0
            for value in rbsp:
                if zeros == 2 and value <= 3:
                    escaped.append(3)
                    zeros = 0
                escaped.append(value)
                zeros = zeros + 1 if value == 0 else 0
            nal = escaped
        output.extend(b'\x00\x00\x00\x01')
        output.extend(nal)
    return output


def main():
    tests = [executable(p) for p in sys.argv[1:]]
    if not tests:
        raise ValueError('Supply threaded and threadless test executables')
    runner = shlex.split(os.environ.get('RUNNER', ''))
    with tempfile.TemporaryDirectory(prefix='rh265-tiles-') as tmp:
        tmp = Path(tmp)
        cases = dict(STREAMS)
        uniform = tmp / 'source.hevc'
        uniform.write_bytes(unpack(STREAMS['uniform']))
        for name, encoded in list(cases.items()) + [('filter-across', None)]:
            stream = tmp / (name + '.hevc')
            mp4 = tmp / (name + '.mp4')
            reference = tmp / (name + '.yuv')
            output = tmp / 'decoded.yuv'
            stream.write_bytes(unpack(encoded) if encoded else filtering_across_tiles(uniform))
            subprocess.run(['ffmpeg', '-v', 'error', '-y', '-r', '24', '-i',
                            str(stream), '-c', 'copy', str(mp4)], check=True)
            if name != 'wpp':
                subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(stream),
                                '-fps_mode', 'passthrough', '-f', 'rawvideo',
                                '-pix_fmt', 'yuv420p10le' if name == 'tenbit'
                                else 'yuv420p', str(reference)], check=True)
                expected = reference.read_bytes()
                width, height = (192, 128) if name.startswith('dependent-') else (770, 258)
                if len(expected) != 3 * width * height * 3 // 2 * (2 if name == 'tenbit' else 1):
                    raise ValueError('Independent decoder did not output three pictures')
            for test in tests:
                for contexts in (1, 4):
                    subprocess.run(runner + [test, str(mp4), str(output),
                                            str(contexts)], check=True)
                    actual = output.read_bytes()
                    if name == 'wpp':
                        if hashlib.sha256(actual).hexdigest() != WPP_SHA256:
                            raise ValueError('Tiles+WPP differs from encoder reconstruction')
                    elif actual != expected:
                        raise ValueError(name + ' differs from FFmpeg')
                    print(f'PASS: {name}, {Path(test).name}, {contexts} contexts', flush=True)


if __name__ == '__main__':
    main()
