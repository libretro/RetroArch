#!/usr/bin/env python3
"""Runs x_ctx.c's kept GLX contexts against a GLX of counters.

A core that has its context kept (cache_context) is not told of a video
restart: the pair of contexts has to come back for a video that asks for
the same kind, once, and be freed for one that does not. It was neither:
both were left alive and forgotten, and the core loaded everything again.

  CC=gcc python3 samples/gfx/threaded_video/glx_context_keep.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..')
SRC = open(os.path.join(ROOT, 'gfx/drivers_context/x_ctx.c'), encoding='utf-8').read()


def between(start, end):
    i = SRC.index(start)
    return SRC[i:SRC.index(end, i)]


KEEP = between('/* The contexts of a video that went while',
               '#endif\n\nstatic void gfx_ctx_x_destroy_resources')
# The two calls that make use of them
DESTROY = between('static void gfx_ctx_x_destroy_resources', '\n}\n')
MODE = between('static bool gfx_ctx_x_set_video_mode', '\n}\n')
assert 'gfx_ctx_x_keep_contexts(x);' in DESTROY, 'destroy keeps no contexts'
assert -1 < MODE.find('gfx_ctx_x_take_contexts(x);') < MODE.index('if (!x->ctx)'), \
    'set_video_mode does not look for kept contexts first'

TEST = r'''
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define GLX_FBCONFIG_ID 1
typedef int Display;
typedef int *GLXContext;
typedef int GLXFBConfig;
enum gfx_ctx_api { GFX_CTX_OPENGL_API = 1, GFX_CTX_OPENGL_ES_API };
typedef struct
{
   bool use_hw_ctx, core_es, debug;
   GLXContext ctx, hw_ctx;
   GLXFBConfig fbc;
   int ctx_attribs[16];
   bool ctx_attribs_used;
} gfx_ctx_x_data_t;
static Display dpy;
static Display *g_x11_dpy = &dpy;
static enum gfx_ctx_api x_api = GFX_CTX_OPENGL_API;
static unsigned g_major, g_minor;
static int alive[2];
static void glXDestroyContext(Display *d, GLXContext c) { (void)d; (*c)--; }
static int glXGetFBConfigAttrib(Display *d, GLXFBConfig f, int a, int *v)
{ (void)d; (void)a; *v = f; return 0; }
KEEP

static int failures;
static void one(const char *what, int change, bool hw, bool taken)
{
   gfx_ctx_x_data_t x, y, z;
   memset(&x, 0, sizeof(x));
   memset(&y, 0, sizeof(y));
   memset(&z, 0, sizeof(z));
   alive[0] = alive[1] = 1;
   g_major = 3; g_minor = 2;
   x.core_es = x.use_hw_ctx = true;
   x.fbc = 7;
   x.ctx = &alive[0];
   if (hw)
      x.hw_ctx = &alive[1];
   x.use_hw_ctx = hw;
   x.ctx_attribs[1] = 3;
   x.ctx_attribs_used = true;
   gfx_ctx_x_keep_contexts(&x);

   y.core_es = true;
   y.use_hw_ctx = hw;
   y.fbc = 7;
   switch (change)
   {
      case 1: g_major = 4; break;
      case 2: y.fbc = 8; break;
      case 3: y.use_hw_ctx = !hw; break;
      case 4: y.debug = true; break;
      case 5: y.core_es = false; break;
   }
   gfx_ctx_x_take_contexts(&y);
   gfx_ctx_x_take_contexts(&z);
   if (     (y.ctx == x.ctx && y.hw_ctx == x.hw_ctx
            && y.ctx_attribs[1] == 3 && y.ctx_attribs_used) != taken
         || (!taken && (y.ctx || y.hw_ctx))
         || alive[0] != taken || (hw && alive[1] != taken)
         || z.ctx || z.hw_ctx)
   {
      printf("FAIL %s%s\n", what, hw ? " with a core's own" : "");
      failures++;
   }
}

int main(void)
{
   int hw;
   for (hw = 0; hw < 2; hw++)
   {
      one("the same again",        0, hw != 0, true);
      one("another version",       1, hw != 0, false);
      one("another framebuffer",   2, hw != 0, false);
      one("another pair",          3, hw != 0, false);
      one("a debug context",       4, hw != 0, false);
      one("another profile",       5, hw != 0, false);
   }
   if (!failures)
      printf("GLX contexts: kept once for the same video, freed for another\n");
   return failures != 0;
}
'''.replace('KEEP', KEEP)

with tempfile.TemporaryDirectory(prefix='glx-keep-') as tmp:
    c, exe = os.path.join(tmp, 't.c'), os.path.join(tmp, 't')
    with open(c, 'w', encoding='utf-8') as f:
        f.write(TEST)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-Wall', '-Wextra', '-Werror']
                   + shlex.split(os.environ.get('CFLAGS', '')) + [c, '-o', exe], check=True)
    sys.exit(subprocess.run([exe]).returncode)
