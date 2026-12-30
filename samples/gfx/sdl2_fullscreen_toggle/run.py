#!/usr/bin/env python3
"""A borderless fullscreen toggle of an SDL2 window, in place: the shipping
functions, cut from sdl2_common.c and x11_common.c, on a real window with
Openbox and without a window manager, and that the SDL2 driver and context
take and offer it. Wants an X server: xvfb-run -a -s -noreset python3 run.py"""
from pathlib import Path
import os, shlex, subprocess, tempfile

here = Path(__file__).resolve().parent
root = here.parents[2]


def block(text, name):
    start = text.index(name)
    brace = text.index('{', start)
    while ';' in text[start:brace]:
        start = text.index(name, start + 1)
        brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


for name in ('drivers/sdl2_gfx.c', 'drivers_context/sdl2_gl_ctx.c'):
    text = (root / 'gfx' / name).read_text()
    for part in ('sdl2_window_change_fullscreen(',
                 'sdl2_fullscreen_window_made(',
                 'SDL_WINDOWEVENT_SIZE_CHANGED',
                 'BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE)'):
        assert part in text, name + ': no ' + part

x11 = (root / 'gfx/common/x11_common.c').read_text()
sdl2 = (root / 'gfx/common/sdl2_common.c').read_text()
with tempfile.TemporaryDirectory(prefix='sdl2-fullscreen-') as tmp:
    tmp = Path(tmp)
    (tmp / 'shipping.inc').write_text('\n'.join(
        [block(x11, name) for name in (
            'static void x11_set_net_wm_state(',
            'void x11_set_net_wm_fullscreen(',
            'void x11_unset_net_wm_fullscreen(',
            'static bool x11_check_atom_supported(',
            'bool x11_has_net_wm_fullscreen(')]
        + ['static retro_atomic_int_t sdl2_fs_in_place;']
        + [block(sdl2, name) for name in (
            'static bool sdl2_x11_window(',
            'static bool sdl2_x11_change_fullscreen(',
            'void sdl2_fullscreen_window_made(',
            'bool sdl2_fullscreen_in_place(',
            'bool sdl2_window_change_fullscreen(')]) + '\n')
    exe = tmp / 'test'
    flags = subprocess.run(['pkg-config', '--cflags', '--libs', 'sdl2'],
                           check=True, stdout=subprocess.PIPE,
                           universal_newlines=True).stdout
    subprocess.run(
        shlex.split(os.environ.get('CC', 'cc'))
        + shlex.split(os.environ.get('CFLAGS', ''))
        + ['-std=gnu89', '-Wall', '-Werror',
           '-Werror=declaration-after-statement',
           '-I' + str(root / 'libretro-common/include'), '-I' + str(tmp),
           str(here / 'test.c'), '-o', str(exe)]
        + shlex.split(flags) + ['-lX11'], check=True)
    env = dict(os.environ, SDL_VIDEODRIVER='x11',
               ASAN_OPTIONS='detect_leaks=0')
    env.pop('RETROARCH_FULLSCREEN_IN_PLACE', None)
    subprocess.run([str(exe), 'alone'], env=env, check=True, timeout=60)
    subprocess.run([str(exe), 'alone'], check=True, timeout=60,
                   env=dict(env, RETROARCH_FULLSCREEN_IN_PLACE='0'))
    wm = subprocess.Popen(['openbox'], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL)
    try:
        subprocess.run([str(exe), 'managed'], env=env, check=True, timeout=60)
    finally:
        wm.terminate()
        wm.wait()
