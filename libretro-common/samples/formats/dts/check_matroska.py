#!/usr/bin/env python3
"""Independent PCM and ownership regressions for audio-only Matroska DTS."""
import array
import math
import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parents[4] / 'samples/gfx/gfx_thumbnail_preview'))
from webm_audio_padding import elements, element


def transform(data, mode):
    result = bytearray()
    for ident, body in elements(data):
        if ident == 0x18538067:
            segment = bytearray()
            for kind, payload in elements(body):
                if kind in (0x114D9B74, 0x1C53BB6B, 0xBF):
                    continue
                if kind == 0x1654AE6B and mode == 'delay':
                    tracks = bytearray()
                    for child, entry in elements(payload):
                        if child == 0xBF:
                            continue
                        if child == 0xAE:
                            entry = b''.join(element(k, v) for k, v in elements(entry) if k != 0xBF)
                            entry += element(0x56AA, (96000000).to_bytes(4, 'big'))
                        tracks += element(child, entry)
                    payload = tracks
                if kind == 0x1F43B675:
                    children = list(elements(payload))
                    cluster = bytearray()
                    i = 0
                    while i < len(children):
                        k, v = children[i]
                        if k == 0xBF:
                            i += 1
                            continue
                        if k == 0xA3 and mode == 'lace' and i + 1 < len(children) and children[i+1][0] == 0xA3:
                            other = children[i+1][1]
                            if len(v) == len(other):
                                v = v[:3] + bytes([(v[3] & ~6) | 4, 1]) + v[4:] + other[4:]
                                i += 1
                        if k == 0xA3 and mode == 'padding' and i == len(children) - 1:
                            v = element(0xA1, v) + element(0x75A2, (5000000).to_bytes(8, 'big', signed=True))
                            k = 0xA0
                        cluster += element(k, v)
                        i += 1
                    payload = cluster
                segment += element(kind, payload)
            body = segment
        result += element(ident, body)
    return result

binary = Path(sys.argv[1]).resolve()
runner = shlex.split(os.environ.get('RUNNER', ''))
ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')


def run_case(path, out, track=None):
    args = [str(path), str(out)]
    if runner == ['wine']:
        args = [subprocess.check_output(['winepath', '-w', p], text=True).strip() for p in args]
    subprocess.run([*runner, str(binary), *args, *([] if track is None else [str(track)])], check=True)


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    for channels, layout in ((1, 'mono'), (2, 'stereo'), (6, '5.1(side)')):
        path, out = root / 'tone.mka', root / 'out.pcm'
        tone = '|'.join(f'0.1*sin(2*PI*{300+100*c}*t)' for c in range(channels))
        subprocess.run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i',
            f'aevalsrc={tone}:s=48000:d=0.25:c={layout}', '-c:a', 'dca', '-strict', '-2',
            '-b:a', '768k', str(path)], check=True)
        run_case(path, out)
        ref = array.array('f')
        ref.frombytes(subprocess.check_output([ffmpeg, '-v', 'error', '-i', str(path), '-f', 'f32le', 'pipe:1']))
        actual = array.array('f'); actual.frombytes(out.read_bytes())
        if len(actual) != len(ref):
            raise ValueError(f'PCM length mismatch: {len(actual)} != {len(ref)}')
        power = sum(v*v for v in ref)
        error = sum((a-b)**2 for a, b in zip(actual, ref))
        if error and 10*math.log10(power/error) < 90:
            raise ValueError('independent PCM differs')
        print(f'PASS: Matroska DTS {channels} channels, independent PCM', flush=True)
        if channels == 2:
            original = path.read_bytes()
            for mode in ('lace', 'delay', 'padding'):
                path.write_bytes(transform(original, mode))
                run_case(path, out)
                altered = array.array('f'); altered.frombytes(out.read_bytes())
                reference = actual[4608*channels:] if mode == 'delay' else actual[:-240*channels] if mode == 'padding' else actual
                if altered != reference:
                    raise ValueError(f'{mode}: trimmed/laced PCM differs')
                print(f'PASS: DTS Matroska {mode}, exact source slice', flush=True)
    subprocess.run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i',
        'sine=frequency=300:sample_rate=48000:duration=0.25', '-f', 'lavfi', '-i',
        'sine=frequency=997:sample_rate=48000:duration=0.25', '-map', '0:a', '-map', '1:a',
        '-c:a', 'dca', '-strict', '-2', '-b:a', '768k', '-ac', '2', str(path)], check=True)
    run_case(path, out, 1)
    selected = array.array('f'); selected.frombytes(out.read_bytes())
    ref = array.array('f'); ref.frombytes(subprocess.check_output([ffmpeg, '-v', 'error',
        '-i', str(path), '-map', '0:a:1', '-f', 'f32le', 'pipe:1']))
    if len(ref) != len(selected) or max(abs(a-b) for a,b in zip(selected, ref)) > 0.00001:
        raise ValueError('explicit DTS track selection differs')
    print('PASS: Matroska DTS explicit second track', flush=True)
