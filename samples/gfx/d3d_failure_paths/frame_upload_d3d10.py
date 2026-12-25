#!/usr/bin/env python3
"""How the D3D10 driver uploads a software frame, and what a preset's
passes then read: d3d10_frame_upload() and the texture part of
d3d10_chain_bind_pass(), compiled out of the driver."""
import os
import shlex
import subprocess
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
root = here.parents[2]
source = (root / 'gfx/drivers/d3d10.c').read_text()


def between(first, last):
    start = source.index(first)
    return source[start:source.index(last, start) + len(last)]


bind = source.index('static void d3d10_chain_bind_pass(')
loop = source.index('   for (texture_sem = pass->semantics.textures;', bind)

with tempfile.TemporaryDirectory(prefix='retroarch-d3d10-upload-') as tmp:
    tmp = Path(tmp)
    (tmp / 'upload.inc').write_text(
        between('static void d3d10_frame_upload(', '\n}\n'))
    (tmp / 'textures.inc').write_text(
        source[loop:source.index('\n   }\n', loop) + 6])
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = shlex.split(os.environ.get(
        'CFLAGS', '-O1 -g -std=c89 -Wall -Wextra'))
    exe = tmp / ('test.exe' if os.name == 'nt' or 'mingw' in cc[0] else 'test')
    subprocess.run(cc + flags + [
        '-I' + str(tmp), '-I' + str(root),
        '-I' + str(root / 'libretro-common/include'),
        str(here / 'frame_upload_d3d10_test.c'), '-o', str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                   check=True)
