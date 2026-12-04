#!/usr/bin/env python3
"""Run d3d12.c's render target sharing (d3d12_chain_plan_reads(),
d3d12_chain_borrow_target(), d3d12_pass_release_rt(), with
d3d12_chain_feedback()) against fake passes: which pass draws into which
target, and what is released."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / 'gfx/drivers/d3d12.c').read_text()


def between(text, start, end, after=0):
    a = text.index(start, after)
    b = text.index(end, a + len(start))
    return text[a:b + len(end)]


start = source.index('/* Whether pass @k of @c samples @rt through @sem')
end = '\n   return false;\n}\n'
share = source[start:source.index(end,
               source.index('static bool d3d12_chain_borrow_target(')) + len(end)]
release = between(source, 'static void d3d12_pass_release_rt(',
                  '\n   d3d12_release_texture(d3d12, &pass->rt);\n}\n')
# A lent preset's flags are read from the chain's lent state
feedback = between(source, 'static bool d3d12_chain_feedback(', '\n}\n')

with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    (tmp / 'share.inc').write_text(release + feedback + share)
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = shlex.split(os.environ.get('CFLAGS', '-O1 -g -std=c89 -Wall -Wextra'))
    exe = tmp / ('test.exe' if os.name == 'nt' or 'mingw' in cc[0] else 'test')
    subprocess.run(cc + flags + ['-I' + str(tmp),
                   str(Path(__file__).with_name('test.c')), '-o', str(exe)],
                   check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                   check=True)
