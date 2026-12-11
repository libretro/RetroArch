#!/usr/bin/env python3
"""Build the CoreText rasterizer against the in-tree Apple stub headers,
with CoreGraphics and CoreText faked by test.c, and run its glyph
placement checks."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
cc = shlex.split(os.environ.get('CC', 'cc'))
flags = shlex.split(os.environ.get('CFLAGS',
    '-O1 -g -std=c89 -Wall -Wextra -Werror=declaration-after-statement'))

with tempfile.TemporaryDirectory() as directory:
    exe = Path(directory) / ('test.exe' if os.name == 'nt'
                             or 'mingw' in cc[0] else 'test')
    subprocess.run(cc + flags + ['-I' + str(root),
                   '-I' + str(root / 'tools/platform_stubs/apple'),
                   '-I' + str(root / 'libretro-common/include'),
                   str(Path(__file__).with_name('test.c')),
                   '-o', str(exe), '-lm'], check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                   check=True)
