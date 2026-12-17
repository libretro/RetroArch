#!/usr/bin/env python3
"""Exercise shipping thumbnail geometry with DVD pixel/display aspect ratios."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = (root / 'gfx/gfx_thumbnail.c').read_text(encoding='utf-8')
start = source.index('static void gfx_thumbnail_fit(')
public = source.index('void gfx_thumbnail_get_draw_dimensions(', start)
function = source[start:source.index('\n}\n', public) + 2]
program = r'''
#include <stdio.h>
#include <math.h>
#include "gfx/gfx_thumbnail.h"
#include "gfx/video_driver.h"
static video_driver_state_t mock_video;
static unsigned failures;
video_driver_state_t *video_state_get_ptr(void) { return &mock_video; }
FUNCTION
static void check_fit(gfx_thumbnail_t *thumb, unsigned bounds, float width, float height)
{
   float actual_w, actual_h;
   gfx_thumbnail_get_draw_dimensions(thumb, bounds,
         1.0f, &actual_w, &actual_h);
   if (fabs(actual_w-width) > 0.1 || fabs(actual_h-height) > 0.1)
   {
      printf("wanted %.2fx%.2f, got %.2fx%.2f\n", width,height,actual_w,actual_h);
      failures++;
   }
}
static void check(gfx_thumbnail_t *thumb, float width, float height)
{
   check_fit(thumb, VIDEO_SCALE_PACK(1280,720), width, height);
}
int main(void)
{
   gfx_thumbnail_t thumb;
   gfx_thumbnail_init_blank(&thumb);
   /* Portrait, square and landscape covers in the same list column. */
   thumb.dims = VIDEO_SCALE_PACK(600,900);
   check_fit(&thumb, VIDEO_SCALE_PACK(120,144), 96,144);
   thumb.dims = VIDEO_SCALE_PACK(600,600);
   check_fit(&thumb, VIDEO_SCALE_PACK(120,144), 120,120);
   thumb.dims = VIDEO_SCALE_PACK(800,600);
   check_fit(&thumb, VIDEO_SCALE_PACK(120,144), 120,90);
   thumb.dims = VIDEO_SCALE_PACK(720,576);
   check(&thumb, 900,720);
   retro_atomic_store_release_int(&thumb.display_aspect, (int)(65536.0*4/3));
   check(&thumb, 960,720);
   retro_atomic_store_release_int(&thumb.display_aspect, (int)(65536.0*16/9));
   check(&thumb, 1280,720);
   thumb.flags |= GFX_THUMB_FLAG_CORE_ASPECT;
   mock_video.av_info.geometry.aspect_ratio = 4.0f/3.0f;
   check(&thumb, 1280,720); /* DVD metadata wins over an unrelated game. */
   retro_atomic_store_release_int(&thumb.display_aspect, 0);
   check(&thumb, 960,720); /* Existing core-aspect thumbnails. */
   check(NULL, 0,0);
   printf("DVD display aspect: %u failures\n", failures);
   return failures ? 1 : 0;
}
'''.replace('FUNCTION', function)

with tempfile.TemporaryDirectory(prefix='dvd-aspect-') as folder:
    folder = Path(folder)
    cxx = os.environ.get('DVD_ASPECT_CXX') == '1'
    unit = folder / ('test.cpp' if cxx else 'test.c')
    unit.write_text(program, encoding='utf-8')
    target = folder / ('test.exe' if os.name == 'nt' else 'test')
    command = shlex.split(os.environ.get('CXX' if cxx else 'CC', 'c++' if cxx else 'cc'))
    command += ['-std=c++11' if cxx else '-std=c89', '-pedantic', '-Wall', '-Wextra',
                '-Werror', '-Wno-long-long', '-Wno-unused-parameter',
                '-I' + str(root), '-I' + str(root / 'libretro-common/include'),
                str(unit), '-o', str(target), '-lm']
    if os.environ.get('SANITIZER'):
        command += ['-fsanitize=' + os.environ['SANITIZER'], '-fno-omit-frame-pointer']
    subprocess.run(command, check=True)
    subprocess.run([str(target)], check=True)
