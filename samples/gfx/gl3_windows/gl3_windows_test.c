/* The glcore driver's screen windows, its shipping code against a
 * scripted GL and window context: a window's views' chains are picked
 * with the main window's, so the frame's copies and chain setup cover
 * them and their passes run once, before any placement; each window's
 * placements are drawn with its window bound, after the main window's
 * and before the chains end the frame, then swapped, and the main
 * window's drawable, target and clear colour are back after; a view
 * whose chain the main window runs is drawn through it there only,
 * though straight from the frame anywhere; a window that can't be
 * bound puts its screens back in the main window; the layout drawn is
 * the slot it is published from. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <gfx/video_defines.h>
#include "gfx/video_windows.h"

typedef unsigned int GLuint;
typedef unsigned int GLenum;
typedef int GLint;
typedef float GLfloat;
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_SCISSOR_TEST 0x0C11
#define GL_BLEND 0x0BE2
#define VIDEO_NOINLINE
#define GL3_WINDOWS
#define HAVE_OVERLAY
#define GL3_FLAG_OVERLAY_ENABLE        (1 << 2)
#define GL3_FLAG_HW_RENDER_ENABLE      (1 << 0)
#define GL3_FLAG_HW_RENDER_BOTTOM_LEFT (1 << 1)

static int warnings;
#define RARCH_WARN(...) (warnings++)

typedef struct gl3_filter_chain { int id; } gl3_filter_chain_t;
struct gl3_filter_chain_texture
{
   GLuint image;
   unsigned dims;
   unsigned padded_dims;
   unsigned origin;
   GLenum format;
};
struct gl3_viewport { unsigned pos; unsigned dims; };
struct gl3_views_fbo { GLuint fbo; GLuint tex; };
struct gl3_buffer_locations { int unused; };

typedef struct
{
   const video_windows_frame_t *windows;
   video_views_map_t views;
   video_views_layout_t views_layout;
   bool shader_active;
} video_frame_info_t;

typedef struct
{
   const gfx_ctx_window_driver_t *windows;
} gfx_ctx_driver_t;

#include "windows_types.inc"

typedef struct gl3
{
   unsigned flags;
   const gfx_ctx_driver_t *ctx_driver;
   void *ctx_data;
   gl3_filter_chain_t *filter_chain;
   gl3_filter_chain_t *filter_chain_default;
   struct { float data[16]; } mvp, mvp_yflip, mvp_no_rot;
   struct { unsigned pos, dims; } vp;
   struct
   {
      GLuint stereo_anaglyph;
      GLuint stereo_interlaced;
      struct gl3_buffer_locations stereo_anaglyph_loc;
      struct gl3_buffer_locations stereo_interlaced_loc;
   } pipelines;
   struct
   {
      video_views_chains_t chains;
      GLuint tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned tex_dims[RETRO_VIDEO_VIEWS_MAX];
      GLenum tex_format[RETRO_VIDEO_VIEWS_MAX];
      struct gl3_views_fbo canvas;
      bool blend_tried;
   } views;
   struct
   {
      struct gl3_window    win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
   } windows;
} gl3_t;

/* What was done, one letter each, in order: offscreen passes of a
 * chain (o), a draw of placements into the main window (m) and into a
 * window (w), a chain's frame ended (e), a window bound (b), the main
 * one bound again (n), a window swapped (s), a window destroyed (d),
 * a blend quad (q) */
static char order[256];
static unsigned order_len;
static void mark(char c)
{
   if (order_len + 1 < sizeof(order))
      order[order_len++] = c;
}
static void order_reset(void)
{
   memset(order, 0, sizeof(order));
   order_len = 0;
}

/* The scripted GL */
static GLuint bound_fbo;
static float clear_alpha = -1.0f;
static unsigned clears;
static void glBindFramebuffer(GLenum t, GLuint fbo) { bound_fbo = fbo; }
static void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
   clear_alpha = a;
}
static float window_clear_alpha = -1.0f;
static void glClear(GLenum m);
static void glDisable(GLenum c) { }
static void glViewport(GLint x, GLint y, GLint w, GLint h) { }

/* The scripted window context */
#define CX_MAIN 1000
static struct
{
   unsigned bound;      /* the window bound, 0 for the main one */
   bool bind_ok;
   bool create_ok;
   unsigned kept, destroyed, presents;
   unsigned generation;
} cx;

static bool ctx_create(void *owner, const video_window_request_t *request,
      video_window_native_t *window)
{
   if (!cx.create_ok)
      return false;
   window->state      = &cx;
   window->generation = request->generation;
   window->dims       = VIDEO_SCALE_PACK(320, 240);
   window->configured = true;
   window->presentable = true;
   return true;
}
static void ctx_update(void *owner, video_window_native_t *window,
      const video_window_request_t *request) { }
static unsigned ctx_poll(void *owner, video_window_event_t *events,
      unsigned capacity)
{
   return 0;
}
static bool ctx_bind(void *owner, video_window_native_t *window)
{
   if (!window)
   {
      cx.bound = CX_MAIN;
      mark('n');
      return true;
   }
   if (!cx.bind_ok)
      return false;
   cx.bound = window->generation;
   mark('b');
   return true;
}
static bool ctx_present(void *owner, video_window_native_t *window)
{
   cx.presents++;
   mark('s');
   return true;
}
static void ctx_destroy(void *owner, video_window_native_t *window)
{
   cx.destroyed++;
   mark('d');
}
static void ctx_keep(void *owner, video_window_native_t *window)
{
   cx.kept++;
}
static bool ctx_take(void *owner, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   return false;
}
static const gfx_ctx_window_driver_t ctx_windows = {
   ctx_create, ctx_update, ctx_poll, ctx_bind, ctx_present, ctx_destroy,
   ctx_keep, ctx_take, NULL
};
static const gfx_ctx_driver_t ctx_driver = { &ctx_windows };

/* A window's back buffer cleared opaque: a compositor shows its alpha */
static void glClear(GLenum m)
{
   clears++;
   if (cx.bound != CX_MAIN)
      window_clear_alpha = clear_alpha;
}

/* The frontend's side */
static struct
{
   video_views_layout_t slot[RETRO_VIDEO_VIEWS_MAX];
   const video_views_layout_t *published[RETRO_VIDEO_VIEWS_MAX];
   unsigned publishes[RETRO_VIDEO_VIEWS_MAX];
   unsigned attached;
   unsigned retire, create, update;
   unsigned generation;
   bool offscreen;
} fe;

video_views_layout_t *video_driver_lend_window_layout(unsigned w)
{
   return &fe.slot[w];
}
void video_driver_publish_window_layout(unsigned w, unsigned generation,
      unsigned display, const video_views_layout_t *layout,
      const video_views_map_t *core, unsigned core_dims, unsigned dims)
{
   fe.published[w] = layout;
   fe.publishes[w]++;
}
void video_driver_window_layout_screens(const video_windows_frame_t *f,
      unsigned screens, unsigned dims, video_views_layout_t *out)
{
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
   out->offscreen   = fe.offscreen;
}
void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   fe.attached |= screens;
}
void video_driver_close_windows(const video_windows_frame_t *f,
      unsigned screens) { }
unsigned video_driver_window_generation(void)
{
   return ++fe.generation;
}
void video_driver_publish_window_bounds(unsigned w, unsigned s,
      unsigned e, unsigned p, unsigned d, bool m) { }
void video_driver_publish_window_focus(unsigned w, unsigned g, bool f) { }
void video_windows_held_saved(video_windows_held_t *h, unsigned w,
      unsigned p, unsigned d, bool m) { }
void video_windows_steps(video_windows_held_t *held,
      const video_windows_frame_t *f, unsigned *retire, unsigned *create)
{
   *retire      = fe.retire & held->live;
   *create      = fe.create & ~held->live;
   held->update = fe.update;
}

/* The views compositor and the chains */
static gl3_filter_chain_t chain_a = { 1 }, chain_b = { 2 };
static gl3_filter_chain_t *pick_main[RETRO_VIDEO_VIEWS_MAX];
static gl3_filter_chain_t *pick_window[RETRO_VIDEO_VIEWS_MAX];
static gl3_filter_chain_t *drawn_window[RETRO_VIDEO_VIEWS_MAX];
static unsigned passes[3], ends[3];
static unsigned window_target;
static const video_views_layout_t *window_layout;
static bool canvas_ok = true;
static video_frame_info_t info;

static bool gl3_views_allowed(const gl3_t *gl) { return true; }
static void gl3_views_init_blend(gl3_t *gl)
{
   gl->views.blend_tried            = true;
   gl->pipelines.stereo_anaglyph   = 7;
   gl->pipelines.stereo_interlaced = 8;
}
static bool gl3_vv_pick_chains(gl3_t *gl, video_views_chains_t *set,
      const video_views_map_t *map, const video_views_layout_t *layout,
      bool stock, bool all_areas, unsigned dims,
      gl3_filter_chain_t **chains, video_views_rect_t *rects)
{
   unsigned i;
   gl3_filter_chain_t *const *from = (layout == &info.views_layout)
      ? pick_main : pick_window;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      chains[i]     = from[i];
      rects[i].pos  = 0;
      rects[i].dims = dims;
   }
   return true;
}
static bool gl3_vv_target_ensure(gl3_t *gl, video_views_target_t *t,
      struct gl3_views_fbo *target, unsigned dims)
{
   if (!canvas_ok)
      return false;
   t->made     = true;
   t->dims     = dims;
   target->fbo = 55;
   target->tex = 56;
   return true;
}
static void gl3_vv_target_drop(gl3_t *gl, video_views_target_t *t,
      struct gl3_views_fbo *target)
{
   t->made     = false;
   t->dims     = 0;
   target->fbo = 0;
}
static void gl3_vv_draw_placements(gl3_t *gl, const struct gl3_views_draw *d,
      const video_views_layout_t *layout, gl3_filter_chain_t *const *chains,
      bool all_areas, unsigned dims, bool direct, bool rows_up)
{
   /* Into the main window unless a window is bound */
   if (cx.bound == CX_MAIN)
   {
      mark('m');
      return;
   }
   mark('w');
   window_target = d->target;
   window_layout = layout;
   memcpy(drawn_window, chains, sizeof(drawn_window));
}
static void gl3_views_quad(gl3_t *gl, GLuint prog,
      const struct gl3_buffer_locations *loc, GLuint tex)
{
   mark('q');
}
static void gl3_filter_chain_set_input_texture(gl3_filter_chain_t *c,
      const struct gl3_filter_chain_texture *t) { }
static void gl3_filter_chain_build_offscreen_passes(gl3_filter_chain_t *c,
      const struct gl3_viewport *vp)
{
   passes[c->id]++;
   mark('o');
}
static void gl3_filter_chain_end_frame(gl3_filter_chain_t *c)
{
   ends[c->id]++;
   mark('e');
}
static GLuint gl3_frame_target_fbo(gl3_t *gl, unsigned dims) { return 0; }
/* The overlay: across the bound window's back buffer */
static unsigned overlay_w, overlay_h, overlay_fbo = 99, overlays_drawn;
static void gl3_render_overlay(gl3_t *gl, unsigned width, unsigned height)
{
   overlays_drawn++;
   overlay_w   = width;
   overlay_h   = height;
   overlay_fbo = bound_fbo;
   mark('O');
}
static void gl3_views_vp(const video_views_rect_t *r, unsigned h,
      struct gl3_viewport *vp)
{
   vp->pos  = r->pos;
   vp->dims = r->dims;
}
static GLint gl3_views_src_y(const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up)
{
   return (GLint)v->y;
}

#include "windows.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
   fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static gl3_t gl;
static video_windows_frame_t frame;

static void reset(void)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (gl.windows.held.live & (1u << w))
         gl3_window_retire(&gl, w, false);
   memset(&gl, 0, sizeof(gl));
   memset(&cx, 0, sizeof(cx));
   memset(&fe, 0, sizeof(fe));
   memset(&frame, 0, sizeof(frame));
   memset(&info, 0, sizeof(info));
   memset(pick_main, 0, sizeof(pick_main));
   memset(pick_window, 0, sizeof(pick_window));
   memset(passes, 0, sizeof(passes));
   memset(ends, 0, sizeof(ends));
   canvas_ok             = true;
   warnings              = 0;
   gl.ctx_driver         = &ctx_driver;
   cx.bound              = CX_MAIN;
   cx.bind_ok            = true;
   cx.create_ok          = true;
   frame.window_screens[1] = 1u << 1;
   info.windows          = &frame;
   info.views.num_views  = 2;
   info.shader_active    = true;
   gl.filter_chain       = &chain_a;
   order_reset();
}

/* A frame as gl3_frame() runs it: the windows prepared, the views
 * picked, then rendered */
static void run_frame(bool direct)
{
   bool stock;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   struct gl3_filter_chain_texture src;
   memset(&src, 0, sizeof(src));
   fe.create = 1u << 1;
   gl3_windows_prepare(&gl, &info);
   if (!gl3_views_prepare(&gl, &info, true, VIDEO_SCALE_PACK(640, 480),
            chains, rects, &stock))
      return;
   gl3_views_render(&gl, &info, chains, rects, false,
         VIDEO_SCALE_PACK(640, 480), &src, false, direct, false);
}

int main(void)
{
   reset();

   /* None left up to take: nothing live */
   gl3_windows_take(&gl);
   CHECK(!gl.windows.held.live && !fe.publishes[1]);

   /* View 0 in the main window, view 1 in window 1: view 1's chain is
    * picked with the main window's, both run their passes before any
    * placement, the window is drawn bound and swapped between the main
    * window's placements and the end of the chains' frame, and the
    * main window is bound again after */
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   clear_alpha    = -1.0f;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1));
   CHECK(!strcmp(order, "oombwsnee"));
   CHECK(passes[1] == 1 && passes[2] == 1 && ends[1] == 1 && ends[2] == 1);
   CHECK(drawn_window[1] == &chain_b && !drawn_window[0]);
   CHECK(window_target == 0 && window_clear_alpha == 1.0f);
   /* The main window's target and clear colour back */
   CHECK(bound_fbo == 0 && clear_alpha == 0.0f && cx.bound == CX_MAIN);
   /* The layout drawn is the lent slot, published as it is */
   CHECK(window_layout == &fe.slot[1] && fe.published[1] == &fe.slot[1]);
   CHECK(!fe.attached && !warnings);

   /* A view the main window shows too: through its chain there only,
    * its passes running once; straight from the frame in both */
   order_reset();
   pick_window[0] = &chain_a;
   run_frame(false);
   CHECK(passes[1] == 2 && ends[1] == 2);
   CHECK(!drawn_window[0] && drawn_window[1] == &chain_b);
   order_reset();
   run_frame(true);
   CHECK(drawn_window[0] == &chain_a && drawn_window[1] == &chain_b);
   CHECK(!strcmp(order, "mbwsn"));
   pick_window[0] = NULL;

   /* Anaglyph: both eyes into the window's canvas, blended onto its
    * back buffer */
   fe.offscreen = true;
   order_reset();
   run_frame(false);
   CHECK(window_target == 55 && strstr(order, "bwqsn"));
   fe.offscreen = false;
   run_frame(false);
   CHECK(window_target == 0 && !gl.windows.win[1].canvas_target.made);

   /* Not presentable: not picked, not drawn, its chain's passes not run */
   gl.windows.win[1].native.presentable = false;
   memset(passes, 0, sizeof(passes));
   order_reset();
   run_frame(false);
   CHECK(!passes[2] && !strcmp(order, "ome"));
   gl.windows.win[1].native.presentable = true;

   /* A kept window keeps its last image */
   frame.window_keep = 1u << 1;
   order_reset();
   run_frame(false);
   CHECK(!strcmp(order, "ome"));
   frame.window_keep = 0;

   /* A window that can't be bound: the main drawable back first, then
    * its screens back in the main window */
   cx.bind_ok = false;
   order_reset();
   run_frame(false);
   CHECK(fe.attached == (1u << 1) && !gl.windows.held.live && warnings);
   CHECK(!strncmp(order, "oomnd", 5));
   CHECK(fe.published[1] == NULL);

   /* Made only where the context can */
   reset();
   cx.create_ok = false;
   pick_main[0] = &chain_a;
   run_frame(false);
   CHECK(!gl.windows.held.live && fe.attached == (1u << 1) && warnings);

   /* The overlay routed to it: across its whole back buffer, after its
    * screens and their blend, before its swap */
   reset();
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   gl.flags      |= GL3_FLAG_OVERLAY_ENABLE;
   run_frame(false);
   CHECK(!strcmp(order, "oombwOsnee"));
   CHECK(overlays_drawn == 1 && overlay_w == 320 && overlay_h == 240
         && overlay_fbo == 0);
   fe.offscreen = true;
   order_reset();
   run_frame(false);
   CHECK(strstr(order, "bwqOsn") != NULL && overlay_fbo == 0);
   fe.offscreen = false;
   /* Routed elsewhere, or with the overlay off: not here */
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 2;
   run_frame(false);
   CHECK(overlays_drawn == 2);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   gl.flags &= ~GL3_FLAG_OVERLAY_ENABLE;
   run_frame(false);
   CHECK(overlays_drawn == 2);

   /* At teardown: kept as last drawn */
   reset();
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   run_frame(false);
   gl3_windows_retire_all(&gl);
   CHECK(cx.kept == 1 && !cx.destroyed && !gl.windows.held.live);

   if (failures)
   {
      fprintf(stderr, "gl3_windows: %d failed\n", failures);
      return 1;
   }
   printf("gl3_windows: ok\n");
   return 0;
}
