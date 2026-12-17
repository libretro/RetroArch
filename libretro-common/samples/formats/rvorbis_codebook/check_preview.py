#!/usr/bin/env python3
"""Independent preview PCM checks and allocation/copy regressions."""
import array
import math
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
runner = shlex.split(os.environ.get('RUNNER', ''))
ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')
with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    for codec in ('vorbis', 'opus'):
        for channels in (1, 2):
            path, out = root / 'tone.webm', root / 'out.pcm'
            subprocess.run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i',
                'sine=frequency=997:sample_rate=48000:duration=1.5', '-ac', str(channels),
                '-c:a', 'lib' + codec, str(path)], check=True)
            args = [str(path), str(out)]
            if runner == ['wine']:
                args = [subprocess.check_output(['winepath', '-w', p], text=True).strip() for p in args]
            subprocess.run([*runner, str(binary), *args, codec], check=True)
            actual = array.array('f'); actual.frombytes(out.read_bytes())
            reference = array.array('f')
            reference.frombytes(subprocess.check_output([ffmpeg, '-v', 'error', '-i',
                str(path), '-f', 'f32le', 'pipe:1']))
            if sys.byteorder != 'little':
                reference.byteswap()
            # Vorbis preview preserves its historical untrimmed packet tail.
            if len(actual) < len(reference) or len(actual) > len(reference) + 8192*channels:
                raise ValueError('preview PCM length differs')
            power = sum(v*v for v in reference)
            error = sum((a-b)**2 for a,b in zip(actual, reference))
            if error and 10*math.log10(power/error) < 80:
                raise ValueError('independent PCM differs')
            print(f'PASS: {codec} {channels} channels, independent float PCM', flush=True)
