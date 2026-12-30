#!/usr/bin/env python3
"""A fullscreen toggle on Wayland keeps the surface it has: the shipping
set_video_mode() of the EGL and the Vulkan context, each cut from its
source and built against stand-ins."""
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


for source, define in (('wayland_ctx', 'TEST_EGL'), ('wayland_vk_ctx', 'TEST_VK')):
    text = (root / ('gfx/drivers_context/%s.c' % source)).read_text()
    assert 'BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE)' in \
        block(text, 'static uint32_t gfx_ctx_wl_get_flags('), \
        source + ': the frontend is not told'
    with tempfile.TemporaryDirectory(prefix='wayland-fullscreen-') as tmp:
        tmp = Path(tmp)
        (tmp / 'shipping.inc').write_text(
            block(text, 'static bool gfx_ctx_wl_set_video_mode(') + '\n')
        exe = tmp / 'test'
        cmd = shlex.split(os.environ.get('CC', 'cc')) \
            + shlex.split(os.environ.get('CFLAGS', '')) \
            + ['-std=c89', '-Wall', '-Wextra', '-Werror',
               '-Werror=declaration-after-statement', '-D' + define,
               '-I' + str(root / 'libretro-common/include'), '-I' + str(tmp),
               str(here / 'test.c'), '-o', str(exe)]
        subprocess.run(cmd, stdin=subprocess.DEVNULL, check=True)
        subprocess.run([str(exe)], stdin=subprocess.DEVNULL, check=True)
