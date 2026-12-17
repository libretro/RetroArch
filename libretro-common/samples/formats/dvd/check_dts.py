#!/usr/bin/env python3
"""Generate DVD DTS core fixtures; exercise all four core wire packings."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
if os.name == 'nt' and not binary.suffix:
    binary = binary.with_suffix('.exe')


def repack(raw, packing):
    out = bytearray()
    at = 0
    while at < len(raw):
        size = (((int.from_bytes(raw[at:at + 8], 'big') >> 4) & 16383) + 2) & ~1
        frame = raw[at:at + size]
        if len(frame) != size:
            raise ValueError('partial core frame')
        if packing == '16le':
            out.extend(b''.join(frame[i:i + 2][::-1] for i in range(0, size, 2)))
        else:
            bits = ''.join(f'{v:08b}' for v in frame)
            for i in range(0, len(bits), 14):
                word = int(bits[i:i + 14].ljust(14, '0'), 2)
                if i == 14:
                    word |= 0xc000
                out.extend(word.to_bytes(2, 'little' if packing == '14le' else 'big'))
        at += size
    return out


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for channels in (1, 2, 6):
        stream = root / 'tone.dts'
        subprocess.run([os.environ.get('FFMPEG', 'ffmpeg'), '-v', 'error', '-y',
                        '-f', 'lavfi', '-i', 'sine=frequency=997:sample_rate=48000:duration=0.07',
                        '-ac', str(channels), '-c:a', 'dca', '-strict', '-2',
                        '-b:a', '768k', str(stream)], check=True)
        raw = stream.read_bytes()
        for packing in ('16be', '16le', '14be', '14le'):
            stream.write_bytes(raw if packing == '16be' else repack(raw, packing))
            subprocess.run([str(binary), str(stream)], check=True)
            print(f'PASS: DVD DTS {channels} channels, {packing}', flush=True)
    if len(sys.argv) > 2:
        worker = Path(sys.argv[2]).resolve()
        movie = root / 'dts.vob'
        subprocess.run([os.environ.get('FFMPEG', 'ffmpeg'), '-v', 'error', '-y',
                        '-f', 'lavfi', '-i', 'color=size=720x576:rate=25',
                        '-f', 'lavfi', '-i', 'sine=sample_rate=48000', '-t', '1',
                        '-c:v', 'mpeg2video', '-b:v', '2000k', '-c:a', 'dca',
                        '-strict', '-2', '-b:a', '768k', '-ac', '6',
                        '-f', 'vob', str(movie)], check=True)
        subprocess.run([str(worker), str(movie), '--frames', '25'], check=True)
