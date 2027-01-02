#!/usr/bin/env python3
"""Run the font atlas uploads of the GX2, GXM, RSX, D3D10 and D3D11 drivers,
extracted from the shipping sources, against textures in memory that
are exactly their size, and against a D3D11 device whose texture
creation can be made to fail; the GX2 frame texture's upload and
software framebuffer lend; and the RSX flip wait and lend."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]


def function(source, name):
    """The definition of @name: the first mention whose line, or the one
    before, starts 'static' and that opens a body before any ';'."""
    at = 0
    while True:
        at = source.index(name, at) + 1
        line = source.rindex('\n', 0, at) + 1
        prev = source.rindex('\n', 0, line - 1) + 1
        start = line if source.startswith('static', line) else prev
        if not source.startswith('static', start):
            continue
        opening = source.index('{', at)
        if source.find(';', at, opening) >= 0:
            continue
        depth, end = 1, opening + 1
        while depth:
            depth += (source[end] == '{') - (source[end] == '}')
            end += 1
        return source[start:end] + '\n'


parts = {
    'ps2.inc': ('gfx/drivers/ps2_gfx.c', ('ps2_font_storage(', 'ps2_font_bind(')),
    'atlas.inc': ('gfx/font_driver.c', ('font_atlas_release(', 'font_atlas_place(')),
    'swizzle.inc': ('gfx/drivers/ctr_gu.h', ('ctrgu_swizzle_coords(',)),
    'ctr.inc': ('gfx/drivers/ctr_gfx.c',
                ('ctr_font_upload(', 'ctr_font_make_texture(',
                 'ctr_font_prepare_texture(')),
    'gx2.inc':   ('gfx/drivers/gx2_gfx.c',
                  ('gx2_font_invalidate_sprites(', 'gx2_font_upload_dirty(',
                   'gx2_font_make_texture(', 'gx2_font_prepare_texture(')),
    'gxm.inc':   ('gfx/drivers/gxm_gfx.c', ('gxm_font_upload_dirty(',
                   'gxm_font_make_texture(', 'gxm_font_prepare_texture(')),
    'rsx.inc':   ('gfx/drivers/rsx_gfx.c', ('rsx_font_copy_dirty(',)),
    'd3d11.inc': ('gfx/drivers/d3d11.c', ('d3d11_font_make_texture(',)),
    'd3d11_rects.inc': ('gfx/drivers/d3d11.c',
                        ('d3d11_font_update_atlas_rects(',)),
    'd3d10_rects.inc': ('gfx/drivers/d3d10.c',
                        ('d3d10_font_update_atlas_rects(',)),
    'gx2_frame.inc': ('gfx/drivers/gx2_gfx.c',
                      ('gx2_frame_upload(',
                       'gx2_get_current_software_framebuffer(')),
    'rsx_frame.inc': ('gfx/drivers/rsx_gfx.c',
                      ('rsx_flip_handler(', 'rsx_wait_flip(',
                       'rsx_get_current_software_framebuffer(')),
}

# What each test links beyond itself
lc = root / 'libretro-common'
extra = {
    'd3d11_layout': [lc / 'encodings/encoding_utf.c',
                     lc / 'compat/compat_strl.c'],
    'rsx_frame': [lc / 'rthreads/rthreads.c',
                  lc / 'rthreads/retro_eventcount.c',
                  lc / 'features/features_cpu.c',
                  lc / 'time/rtime.c'],
}

with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    for inc, (path, names) in parts.items():
        source = (root / path).read_text(encoding='utf-8')
        if inc == 'atlas.inc':
            source = source.replace('bool font_atlas_place(', 'static bool font_atlas_place(')
        (tmp / inc).write_text(''.join(function(source, n) for n in names))
    driver = (root / 'gfx/drivers/d3d11.c').read_text(encoding='utf-8')
    start = driver.index('   {\n      d3d11_sprite_t *v_line = v;')
    end = driver.index('#undef D3D11_FONT_SPRITE', start)
    layout = driver[start:end + len('#undef D3D11_FONT_SPRITE')] + '\n   }\n'
    layout = layout.replace('../font_layout.h', 'gfx/font_layout.h')
    (tmp / 'd3d11_layout.inc').write_text(layout, encoding='utf-8')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    flags = shlex.split(os.environ.get('CFLAGS',
        '-O1 -g -std=c89 -Wall -Wextra -Werror=declaration-after-statement'))
    for test in ('test', 'gx2_frame', 'rsx_frame', 'd3d11_layout'):
        exe = tmp / (test + '.exe' if os.name == 'nt' or 'mingw' in cc[0]
                     else test)
        libs = ['-lpthread'] if test == 'rsx_frame' and 'mingw' not in cc[0] else []
        if test == 'd3d11_layout' and 'mingw' not in cc[0]:
            libs += ['-lm']
        subprocess.run(cc + flags + ['-I' + str(tmp), '-I' + str(root),
                       '-I' + str(root / 'libretro-common/include'),
                       str(Path(__file__).with_name(test + '.c'))]
                       + [str(f) for f in extra.get(test, [])]
                       + ['-o', str(exe)] + libs,
                       check=True)
        subprocess.run(shlex.split(os.environ.get('RUNNER', '')) + [str(exe)],
                       check=True)
