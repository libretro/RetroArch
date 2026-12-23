#!/usr/bin/env python3
"""A driver rebuilt after one that failed a frame is given frames again."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[3]
source = Path(os.environ.get('VIDEO_DRIVER_SOURCE', root / 'gfx/video_driver.c')).read_text()
start = source.index('static bool video_hw_device_lost;')
code = source[start:source.index('\n}\n', source.index('void video_driver_reinit(int flags)')) + 3]
program = r"""
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include "configuration.h"
#include "driver.h"
#include "gfx/video_driver.h"
static settings_t settings;
static video_driver_state_t video_driver_st;
static struct retro_hw_render_callback hw;
static unsigned built, active, cached;
settings_t *config_get_ptr(void) { return &settings; }
#undef VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL
#define VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(st) (&hw)
void video_driver_modify_disp_flags(uint32_t set, uint32_t clear)
{
   uint32_t now = (uint32_t)retro_atomic_load_relaxed_int(&video_driver_st.flags);
   retro_atomic_store_release_int(&video_driver_st.flags, (int)((now | set) & ~clear));
}
void video_driver_cache_context_ack_clear(void) { }
static void video_driver_reinit_context(settings_t *s, int flags)
{
   built++;
   active = video_driver_st.main_flags & VIDEO_FLAG_ACTIVE;
   cached = (uint32_t)retro_atomic_load_relaxed_int(&video_driver_st.flags)
      & VIDEO_FLAG_CACHE_CONTEXT;
}
""" + code + r"""
static unsigned failures;
static void check(bool ok, const char *what)
{
   printf("%s: %s\n", ok ? "ok" : "FAIL", what);
   if (!ok)
      failures++;
}
int main(void)
{
   hw.cache_context = true;

   /* a frame failed, for the device was lost */
   video_driver_st.main_flags = 0;
   video_driver_hw_device_lost_note();
   video_driver_reinit(DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK);
   check(built == 1 && active, "the new driver is active as it is built");
   check(video_driver_st.main_flags & VIDEO_FLAG_ACTIVE, "and is given frames");
   check(!cached, "a lost device is not kept");

   video_driver_reinit(DRIVER_VIDEO_MASK);
   check(built == 2 && cached, "one that was not lost is");

   /* no new video driver: the one that failed is still the one there */
   video_driver_st.main_flags = 0;
   video_driver_reinit(DRIVER_AUDIO_MASK);
   check(!(video_driver_st.main_flags & VIDEO_FLAG_ACTIVE),
         "a rebuild without the video driver leaves a failed one off");
   return failures != 0;
}
"""
with tempfile.TemporaryDirectory(prefix='video-reinit-') as temporary:
    test_c = Path(temporary) / 'test.c'
    test_c.write_text(program)
    executable = str(Path(temporary) / 'test.exe')
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu89', '-Wall',
                    '-Wno-unused-parameter', '-I', str(root),
                    '-I', str(root / 'libretro-common/include'), str(test_c),
                    '-o', executable], check=True)
    raise SystemExit(subprocess.run([*shlex.split(os.environ.get('RUNNER', '')),
                                     executable]).returncode)
