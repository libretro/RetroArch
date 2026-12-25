#!/usr/bin/env python3
"""Runs egl_common.c's kept contexts against an EGL of counters.

A core that has its context kept (cache_context) is not told of a video
restart, so its contexts have to come back for a video that asks for the
same kind, acknowledged once they are current. Contexts the GPU lost
meanwhile are made again and not acknowledged, so that the core is reset;
those of another kind are freed; and a display whose native one goes with
the video is terminated as it was, core or no core.

  CC=gcc python3 samples/gfx/threaded_video/egl_context_keep.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..')
SRC = open(os.path.join(ROOT, 'gfx/common/egl_common.c'), encoding='utf-8').read()


def between(start, end):
    i = SRC.index(start)
    return SRC[i:SRC.index(end, i) + len(end)]


KEEP = between('/* The contexts of a video that went while', '\nbool egl_destroy(')
KEEP = KEEP[:KEEP.rindex('bool egl_destroy(')]
CODE = '\n'.join((
    KEEP,
    between('bool egl_destroy(egl_ctx_data_t *egl)', '\n}\n'),
    between('static void egl_keep_context_attribs(', '\n}\n'),
    between('static bool egl_new_contexts(', '\n}\n'),
    between('bool egl_create_context(egl_ctx_data_t *egl', '\n}\n'),
    between('bool egl_create_surface(egl_ctx_data_t *egl', '\n}\n')))

TEST = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define EGL_NONE 0x3038
#define EGL_CONFIG_ID 0x3028
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)
#define EGL_NO_DISPLAY ((EGLDisplay)0)
#define VIDEO_FLAG_CACHE_CONTEXT 1
#define RARCH_LOG  quiet
#define RARCH_WARN quiet
static void quiet(const char *fmt, ...) { (void)fmt; }
#define retro_atomic_load_relaxed_int(p) (*(p))
typedef int EGLint;
typedef struct { int alive, display; bool lost; } context_t;
typedef context_t *EGLContext;
typedef int *EGLSurface;
typedef int *EGLDisplay;
typedef int EGLConfig;
typedef void *NativeWindowType;
typedef struct { int flags; } video_driver_state_t;
typedef struct
{
   EGLContext ctx, hw_ctx;
   EGLSurface surf, hw_surf;
   EGLDisplay dpy;
   EGLConfig config;
   EGLint ctx_attribs[32];
   bool ctx_attribs_ok, keeps_display, use_hw_ctx, ctx_kept;
} egl_ctx_data_t;

static video_driver_state_t video_st;
static video_driver_state_t *video_state_get_ptr(void) { return &video_st; }
static context_t contexts[16];
static int made, acks, displays[2], surfaces, a_surface;
static bool g_egl_inited;
static int index_of(EGLDisplay d) { return d == &displays[1]; }
static EGLContext _egl_create_context(EGLDisplay d, EGLConfig c, EGLContext s, const EGLint *a)
{
   (void)c; (void)s; (void)a;
   contexts[made].alive   = 1;
   contexts[made].display = index_of(d);
   return &contexts[made++];
}
static void _egl_destroy_context(EGLDisplay d, EGLContext c)
{
   if (index_of(d) != c->display || !displays[index_of(d)])
      c->alive = -100;
   c->alive--;
}
static bool _egl_make_current(EGLDisplay d, EGLSurface a, EGLSurface b, EGLContext c)
{ (void)d; (void)a; (void)b; return !c || !c->lost; }
static void _egl_destroy_surface(EGLDisplay d, EGLSurface s) { (void)d; (void)s; surfaces--; }
static EGLSurface _egl_create_window_surface(EGLDisplay d, EGLConfig c, NativeWindowType w, const EGLint *a)
{ (void)d; (void)c; (void)w; (void)a; surfaces++; return &a_surface; }
static EGLContext _egl_get_current_context(void) { return NULL; }
static bool _egl_get_config_attrib(EGLDisplay d, EGLConfig c, EGLint a, EGLint *v)
{ (void)d; (void)a; *v = c; return true; }
static bool egl_destroy_surface(egl_ctx_data_t *e) { (void)e; return true; }
static void egl_window_attribs(egl_ctx_data_t *e, EGLint *a) { (void)e; a[0] = EGL_NONE; }
static void egl_destroy_gl_dll(void) { }
static void frontend_driver_destroy_signal_handler_state(void) { }
static void video_driver_cache_context_ack_set(void) { acks++; }
static void egl_terminate(EGLDisplay d)
{
   int i;
   displays[index_of(d)] = 0;
   for (i = 0; i < made; i++)
      if (contexts[i].display == index_of(d) && contexts[i].alive == 1)
         contexts[i].alive = 0;
}
CODE

enum change { SAME, LOST, ATTRIB, FEWER, CONFIG, PAIR, DISPLAY, NOT_ASKED, GOES, RELEASED };
static int failures;
static void one(const char *what, enum change change, bool hw, bool taken)
{
   static const EGLint es3[] = { 0x3098, 3, EGL_NONE };
   static const EGLint es2[] = { 0x3098, 2, EGL_NONE };
   egl_ctx_data_t a, b;
   EGLContext ctx, hw_ctx;
   int i, alive = 0, broken = 0;
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   memset(contexts, 0, sizeof(contexts));
   made = acks = surfaces = 0;
   displays[0] = displays[1] = 1;
   video_st.flags = change == NOT_ASKED ? 0 : VIDEO_FLAG_CACHE_CONTEXT;

   a.dpy = b.dpy = &displays[0];
   a.config = b.config = 7;
   a.use_hw_ctx = b.use_hw_ctx = hw;
   a.keeps_display = b.keeps_display = change != GOES;
   egl_create_context(&a, es3);
   egl_create_surface(&a, NULL);
   ctx    = a.ctx;
   hw_ctx = a.hw_ctx;
   egl_destroy(&a);
   if (change == RELEASED)
   {
      /* The window they were kept with is closed */
      egl_release_kept();
      egl_release_kept();
      if (displays[0] || ctx->alive || (hw && hw_ctx->alive))
      {
         printf("FAIL %s: still there\n", what);
         failures++;
      }
   }
   if (change == GOES || change == NOT_ASKED || change == RELEASED)
      displays[0]++; /* opened again */
   switch (change)
   {
      case LOST:    ctx->lost    = true; break;
      case CONFIG:  b.config     = 8; break;
      case PAIR:    b.use_hw_ctx = !hw; break;
      case DISPLAY: b.dpy        = &displays[1]; break;
      default: break;
   }
   egl_create_context(&b, change == ATTRIB ? es2 : change == FEWER ? NULL : es3);
   if (!egl_create_surface(&b, NULL))
      broken = 1;
   for (i = 0; i < made; i++)
   {
      alive  += contexts[i].alive == 1;
      broken += contexts[i].alive < 0;
   }
   if (     (b.ctx == ctx && b.hw_ctx == hw_ctx) != taken
         || acks != taken || broken || surfaces != 1
         || alive != 1 + b.use_hw_ctx || b.ctx->alive != 1
         || (b.use_hw_ctx && (!b.hw_ctx || b.hw_ctx->alive != 1)))
   {
      printf("FAIL %s%s: acknowledged %d, alive %d, broken %d\n", what,
            hw ? " with a core's own" : "", acks, alive, broken);
      failures++;
   }
   video_st.flags = 0;
   egl_destroy(&b);
   for (i = 0, alive = 0; i < made; i++)
      alive += contexts[i].alive != 0;
   if (alive || surfaces || displays[index_of(b.dpy)]
         || (change == DISPLAY && displays[0]))
   {
      printf("FAIL %s%s: %d contexts, %d surfaces left at the end\n", what,
            hw ? " with a core's own" : "", alive, surfaces);
      failures++;
   }
}

int main(void)
{
   int hw;
   for (hw = 0; hw < 2; hw++)
   {
      one("the same again",            SAME,      hw != 0, true);
      one("lost by the GPU",           LOST,      hw != 0, false);
      one("another version",           ATTRIB,    hw != 0, false);
      one("no attributes",             FEWER,     hw != 0, false);
      one("another config",            CONFIG,    hw != 0, false);
      one("another pair",              PAIR,      hw != 0, false);
      one("another display",           DISPLAY,   hw != 0, false);
      one("a core that did not ask",   NOT_ASKED, hw != 0, false);
      one("a display that goes",       GOES,      hw != 0, false);
      one("a window closed after all", RELEASED,  hw != 0, false);
   }
   if (!failures)
      printf("EGL contexts: kept for the same video, made again when lost, freed for another\n");
   return failures != 0;
}
'''.replace('CODE\n', CODE + '\n', 1)

with tempfile.TemporaryDirectory(prefix='egl-keep-') as tmp:
    c, exe = os.path.join(tmp, 't.c'), os.path.join(tmp, 't')
    with open(c, 'w', encoding='utf-8') as f:
        f.write(TEST)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-Wall', '-Wextra', '-Werror']
                   + shlex.split(os.environ.get('CFLAGS', '')) + [c, '-o', exe], check=True)
    sys.exit(subprocess.run([exe]).returncode)
