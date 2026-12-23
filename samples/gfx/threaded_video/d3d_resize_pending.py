#!/usr/bin/env python3
"""A window resize stays pending until a frame acts on it, however often the
driver is asked whether it is alive first (shipping D3D10, D3D11, D3D12)."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
STUB = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define VIDEO_SCALE_W(d) ((d) & 0xffff)
#define VIDEO_SCALE_H(d) ((d) >> 16)
#define @D@_ST_FLAG_RESIZE_CHAIN 1u
typedef struct { unsigned flags; struct { unsigned full_dims; } vp; } @d@_video_t;
static unsigned pending, output;
static void win32_check_window(void *data, bool *quit, bool *resize, unsigned *dims)
{
   (void)data;
   *quit = false;
   if (pending)
   {
      *resize = true;
      *dims   = pending;
      pending = 0;
   }
}
static void video_driver_set_output_dims(unsigned dims) { output = dims; }
'''
MAIN = r'''
int main(void)
{
   @d@_video_t d;
   d.flags = 0;
   d.vp.full_dims = (480u << 16) | 640;
   assert(@d@_gfx_alive(&d) && !d.flags && !output);
   pending = (1080u << 16) | 1920;
   assert(@d@_gfx_alive(&d) && d.flags && output == ((1080u << 16) | 1920));
   /* asked again, as threaded video does while the core is paused */
   assert(@d@_gfx_alive(&d) && (d.flags & @D@_ST_FLAG_RESIZE_CHAIN));
   return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='retroarch-d3d-resize-') as directory:
    temp = Path(directory)
    for driver in ('d3d10', 'd3d11', 'd3d12'):
        source = (root / ('gfx/drivers/' + driver + '.c')).read_text(encoding='utf-8')
        start = source.index('static bool ' + driver + '_gfx_alive(void* data)\n{')
        alive = source[start:source.index('\n}\n', start) + 3]
        name = lambda text: text.replace('@d@', driver).replace('@D@', driver.upper())
        (temp / 'test.c').write_text(name(STUB) + alive + name(MAIN), encoding='utf-8')
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=gnu89', '-Wall', '-Wextra',
            '-Werror'] + shlex.split(os.environ.get('CFLAGS', '')) + [str(temp / 'test.c'), '-o',
            str(temp / 'test')], check=True)
        subprocess.run([str(temp / 'test')], check=True)
        # and the frame that resizes the chain is what clears it
        if not re.search(driver + r'->flags\s*&=\s*~\(?' + driver.upper() + r'_ST_FLAG_RESIZE_CHAIN', source):
            raise SystemExit(driver + ': no frame clears the pending resize')
        print('PASS: ' + driver + ' keeps a resize until a frame acts on it')
