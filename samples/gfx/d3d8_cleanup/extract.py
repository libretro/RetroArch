#!/usr/bin/env python3
"""Exercise the shipping D3D8 resource cleanup."""
import pathlib
import re

here = pathlib.Path(__file__).resolve().parent
source = (here.parents[2] / 'gfx/drivers/d3d8.c').read_text()
masked = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                lambda m: ' ' * len(m[0]), source, flags=re.S)

def function(signature):
    start = source.index(signature)
    end = masked.index('{', start) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    return source[start:end]

(here / 'driver_code.inc').write_text('\n'.join((
    function('static void d3d8_sw_fb_unlock(d3d8_renderchain_t *chain)'),
    function('static void d3d8_deinitialize(d3d8_video_t *d3d)'))) + '\n')
