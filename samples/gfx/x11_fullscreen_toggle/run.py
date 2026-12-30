#!/usr/bin/env python3
"""A fullscreen toggle by the window manager, in place: the shipping
functions, cut from x11_common.c and built against a stand-in Xlib, and
that every X context and driver
takes and offers it."""
from pathlib import Path
import os, shlex, subprocess, tempfile

here = Path(__file__).resolve().parent
root = here.parents[2]


def block(text, name):
    start = text.index(name)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


common = (root / 'gfx/common/x11_common.c').read_text()
for name in ('x_ctx', 'xegl_ctx', 'x_vk_ctx'):
    text = (root / ('gfx/drivers_context/%s.c' % name)).read_text()
    ask, make = text.index('x11_fullscreen_change('), text.index('g_x11_win = XCreateWindow(')
    assert text.index('g_x11_win && x11_fullscreen_in_place()') < ask < make, \
        name + ': a toggle makes a window'
    assert make < text.index('x11_fullscreen_window_made('), \
        name + ': never asks whether a toggle can be in place'
    assert 'BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE)' in text, \
        name + ': the frontend is not told'
for name in ('xvideo', 'xshm_gfx'):
    text = (root / ('gfx/drivers/%s.c' % name)).read_text()
    for part in ('x11_fullscreen_change(', 'x11_fullscreen_window_made(',
                 'BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE)'):
        assert part in text, name + ': no ' + part
assert 'store_release_int(&g_x11_fs_in_place, 0)' in \
    block(common, 'void x11_window_destroy('), 'kept for the next window'

with tempfile.TemporaryDirectory(prefix='x11-fullscreen-') as tmp:
    tmp = Path(tmp)
    (tmp / 'shipping.inc').write_text('\n'.join(
        block(common, name) for name in (
            'static void x11_set_net_wm_state(',
            'void x11_fullscreen_window_made(',
            'bool x11_fullscreen_in_place(',
            'bool x11_fullscreen_change(')) + '\n')
    exe = tmp / ('test.exe' if os.environ.get('RUNNER') or os.name == 'nt'
                 else 'test')
    cmd = shlex.split(os.environ.get('CC', 'cc')) \
        + shlex.split(os.environ.get('CFLAGS', '')) \
        + ['-std=c89', '-Wall', '-Wextra', '-Werror',
           '-Werror=declaration-after-statement',
           '-I' + str(root / 'libretro-common/include'), '-I' + str(tmp),
           str(here / 'test.c'), '-o', str(exe)]
    subprocess.run(cmd, stdin=subprocess.DEVNULL, check=True)
    subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                   stdin=subprocess.DEVNULL, check=True)
