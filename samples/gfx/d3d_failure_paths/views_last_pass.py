#!/usr/bin/env python3
"""A view's last pass is bound by each of its draws alone, not once more
ahead of them; the main chain's is left bound for the frame's draw.
Compiles d3d10/11/12_chain_render() out of the drivers."""
import os
import shlex
import subprocess
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
root = here.parents[2]


def function(source, name):
    start = source.rindex('static ', 0, source.index(name + '(', source.index(
        "/* Draws @c's passes, each into its render target")))
    end = source.index('\n}', start) + 2
    return source[start:end]


with tempfile.TemporaryDirectory(prefix='retroarch-views-last-pass-') as tmp:
    tmp = Path(tmp)
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = shlex.split(os.environ.get(
        'CFLAGS', '-O1 -g -std=c89 -Wall -Wextra')) + ['-Wno-unused-parameter']
    for api in (10, 11, 12):
        source = (root / ('gfx/drivers/d3d%d.c' % api)).read_text()
        (tmp / 'render.inc').write_text(
            function(source, 'd3d%d_chain_render' % api))
        exe = tmp / ('test.exe' if os.name == 'nt' or 'mingw' in cc[0]
                     else 'test')
        subprocess.run(cc + flags + ['-DAPI=%d' % api, '-I' + str(tmp),
                                     str(here / 'views_last_pass_test.c'),
                                     '-o', str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                       check=True)
