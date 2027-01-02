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
 * the slot it is published from; a window is titled with its screen's
 * name and asks for no inset over it. The UI layers sent to a window (the
 * menu, the notifications, the overlay) are drawn there: on its back
 * buffer where laid out at its size, else through an image; in a
 * window of no screens after the main window's UI; over the main
 * window when theirs can't draw, unless they wait for it. */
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
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_LINEAR 0x2601
#define GL_ONE 1
#define GL_TRUE 1
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_FUNC_ADD 0x8006
#define VIDEO_NOINLINE
#define GL3_WINDOWS
#define HAVE_OVERLAY
#define HAVE_MENU
#define GL3_FLAG_OVERLAY_ENABLE        (1 << 2)
#define GL3_FLAG_HW_RENDER_ENABLE      (1 << 0)
#define GL3_FLAG_HW_RENDER_BOTTOM_LEFT (1 << 1)
#define GL3_FLAG_MENU_TEXTURE_ENABLE   (1 << 3)
#define GL3_FLAG_OVERLAY_FULLSCREEN    (1 << 4)
#define GL3_FLAG_FRAME_DUPE_LOCK       (1 << 5)
#define GL3_FLAG_PBO_READBACK_ENABLE   (1 << 6)
#define MENU_ST_FLAG_ALIVE             (1 << 0)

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
   const char *stat_text;
   video_views_map_t views;
   video_views_layout_t views_layout;
   video_views_layout_settings_t views_settings;
   struct font_params osd_stat_params;
   size_t stat_text_len;
   unsigned dims;
   unsigned menu_st_flags;
   bool shader_active;
   bool statistics_show;
   bool widgets_visible;
   bool widgets_active;
   bool overlay_behind_menu;
   bool windows_suppressed;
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
   GLuint menu_texture;
   GLint ui_fbo;
   unsigned video_dims;
   unsigned out_vp_dims;
   unsigned rotation_raw;
   struct { float data[16]; } mvp_rotated, mvp_yflip, mvp_no_rot, mvp_no_rot_yflip, *mvp;
   struct video_viewport vp;
   struct gl3_viewport filter_chain_vp;
   struct { bool active; bool tex_fp16; unsigned content_hdr_mode; } scrgb;
   struct { bool source_fp16; } video_info;
   struct
   {
      GLuint stereo_anaglyph;
      GLuint stereo_interlaced;
      GLuint alpha_blend;
      GLuint stock_rect;
      GLuint views_compose;
      struct gl3_buffer_locations stereo_anaglyph_loc;
      struct gl3_buffer_locations stereo_interlaced_loc;
      struct gl3_buffer_locations alpha_blend_loc;
   } pipelines;
   struct
   {
      video_views_chains_t chains;
      GLuint tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned tex_dims[RETRO_VIDEO_VIEWS_MAX];
      GLenum tex_format[RETRO_VIDEO_VIEWS_MAX];
      struct gl3_views_fbo canvas;
      struct gl3_views_fbo stack_canvas;
      video_views_target_t stack_target;
      unsigned image_drawn;
      unsigned compose_output_dims;
      bool blend_tried;
      bool ui_pass;
      bool compose_failed;
   } views;
   struct
   {
      struct gl3_window    win[RETRO_VIDEO_VIEWS_MAX];
      const char          *ui_msg;
      video_windows_held_t held;
      struct gl3_views_fbo ui;
      video_views_target_t ui_target;
      unsigned             ui_layers;
      unsigned             ui_dims;
      unsigned             ui_window;
   } windows;
} gl3_t;

/* What was done, one letter each, in order: offscreen passes of a
 * chain (o), a draw of placements into the main window (m) and into a
 * window (w), a chain's frame ended (e), a window bound (b), the main
 * one bound again (n), a window swapped (s), a window destroyed (d),
 * a blend quad (q), the overlay (O), the menu (M), a message (F) */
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
static void glEnable(GLenum c) { }
static void glColorMask(unsigned r, unsigned g, unsigned b, unsigned a) { }
static void glBlendFunc(GLenum s, GLenum d) { }
static void glBlendEquation(GLenum m) { }
static void glBindTexture(GLenum t, GLuint tex) { }
static void glTexParameteri(GLenum t, GLenum p, GLint v) { }
static GLint viewport_w, viewport_h;
static void glViewport(GLint x, GLint y, GLint w, GLint h)
{
   viewport_w = w;
   viewport_h = h;
}

/* The scripted window context */
#define CX_MAIN 1000
static struct
{
   unsigned bound;      /* the window bound, 0 for the main one */
   bool bind_ok;
   bool create_ok;
   unsigned kept, destroyed, presents;
   unsigned generation;
   video_window_request_t request;
   video_window_event_t events[4];
   unsigned event_count;
} cx;

static bool ctx_create(void *owner, const video_window_request_t *request,
      video_window_native_t *window)
{
   cx.request = *request;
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
   unsigned n = cx.event_count;
   if (n > capacity)
      n = capacity;
   if (n)
   {
      memcpy(events, cx.events, n * sizeof(*events));
      cx.event_count = 0;
   }
   return n;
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
   unsigned closed;
   unsigned close_restore;
   unsigned close_edit[RETRO_VIDEO_VIEWS_MAX];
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
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
   out->offscreen   = fe.offscreen;
}
void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   fe.attached |= screens;
}
video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned w,
      unsigned screens, unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(w);
   video_driver_window_layout_screens(f, settings, screens, dims, out);
   return out;
}
video_views_layout_t *video_driver_window_layout_lent_caps(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned w,
      unsigned screens, unsigned dims, unsigned caps)
{
   (void)caps;
   return video_driver_window_layout_lent(f, settings, w, screens, dims);
}
video_views_layout_t *video_driver_window_layout_blank(unsigned w,
      unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(w);
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
   return out;
}
static void fe_post_close(unsigned restore, const unsigned *edit,
      unsigned screens)
{
   unsigned i;
   if (restore != fe.close_restore)
      return;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if ((screens & (1u << i)) && edit[i] == fe.close_edit[i])
         fe.closed |= 1u << i;
}
void video_driver_close_windows(const video_windows_frame_t *f,
      unsigned screens)
{
   unsigned i;
   unsigned edit[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      edit[i] = f->settings[i].edit;
   fe_post_close(f->restore, edit, screens);
}
void video_driver_close_held_windows(const video_windows_held_t *held,
      unsigned screens)
{
   fe_post_close(held->restore, held->closed_screen_edit, screens);
}
unsigned video_driver_window_generation(void)
{
   return ++fe.generation;
}
void video_driver_publish_window_bounds(unsigned w, unsigned s,
      unsigned e, unsigned p, unsigned d, bool m) { }
void video_driver_publish_window_focus(unsigned w, unsigned g, bool f) { }

/* The views compositor and the chains */
static gl3_filter_chain_t chain_a = { 1 }, chain_b = { 2 };
static gl3_filter_chain_t *pick_main[RETRO_VIDEO_VIEWS_MAX];
static gl3_filter_chain_t *pick_window[RETRO_VIDEO_VIEWS_MAX];
static gl3_filter_chain_t *drawn_window[RETRO_VIDEO_VIEWS_MAX];
static unsigned passes[3], ends[3];
static unsigned window_target;
static GLuint main_target;
static bool main_compose_ready;
static bool preset_hdr;
static unsigned flags_published;
static const video_views_layout_t *window_layout;
static bool canvas_ok = true;
static video_frame_info_t info;

static bool gl3_views_allowed(const gl3_t *gl) { return true; }
static bool gl3_views_preset_hdr(const gl3_t *gl) { return preset_hdr; }
static void gl3_publish_flags(gl3_t *gl) { flags_published++; }
static bool gl3_views_stock(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   return !video_info->shader_active
      || !gl->filter_chain
      || gl->filter_chain == gl->filter_chain_default;
}
/* No image screens here */
static void gl3_views_image_passes(gl3_t *gl, gl3_filter_chain_t *fc,
      const video_views_map_t *map, unsigned s,
      const struct gl3_viewport *vp) { }
static void gl3_views_init_blend(gl3_t *gl)
{
   gl->views.blend_tried            = true;
   gl->pipelines.stereo_anaglyph   = 7;
   gl->pipelines.stereo_interlaced = 8;
}
static bool gl3_vv_pick_chains(gl3_t *gl, video_views_chains_t *set,
      const video_views_map_t *map, const video_views_layout_t *layout,
      bool stock, bool all_areas, unsigned dims,
      gl3_filter_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   unsigned i;
   gl3_filter_chain_t *const *from = (layout == &info.views_layout)
      ? pick_main : pick_window;
   picks->stocked = 0;
   picks->nearest = 0;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      chains[i]     = from[i];
      rects[i].pos  = 0;
      rects[i].dims = dims;
      if (stock && chains[i])
         picks->stocked |= 1u << i;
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
      bool all_areas, unsigned dims, const video_views_picks_t *picks,
      unsigned direct, bool rows_up)
{
   /* Into the main window unless a window is bound */
   if (cx.bound == CX_MAIN)
   {
      main_target        = d->target;
      main_compose_ready = d->compose_ready;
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
/* The UI: what it was drawn into, at what size, and how blended */
static struct
{
   GLuint fbo;
   unsigned bound;
   unsigned dims;
   unsigned width;
   unsigned menus, msgs, menus_at_overlay;
   bool ui_pass;
} ui;
static void gl3_set_viewport(gl3_t *gl, unsigned dims, bool force_full,
      bool allow_rotate)
{
   gl->vp.full_dims = dims;
   gl->vp.dims      = dims;
   gl->out_vp_dims  = dims;
}
static bool menu_driver_frame_before_texture(bool alive, video_frame_info_t *video_info)
{
   ui.dims = video_info->dims;
   return true;
}
static void menu_driver_frame_after_texture(video_frame_info_t *info)
{
   /* A QR overlay must see the software menu already composited. */
   ui.menus_at_overlay = ui.menus;
}
static void gl3_draw_menu_texture(gl3_t *gl, unsigned width,
      unsigned height)
{
   ui.menus++;
   ui.fbo     = bound_fbo;
   ui.bound   = cx.bound;
   ui.width   = width;
   ui.ui_pass = gl->views.ui_pass;
   mark('M');
}
static void font_driver_render_msg(void *data, const char *msg,
      size_t len, const struct font_params *params, void *font)
{
   ui.msgs++;
   ui.fbo   = bound_fbo;
   ui.bound = cx.bound;
   mark('F');
}
/* The overlay: across the bound window's back buffer */
static unsigned overlay_w, overlay_h, overlay_fbo = 99, overlays_drawn;
static bool overlay_full;
static void gl3_render_overlay(gl3_t *gl, unsigned width, unsigned height)
{
   overlay_full = (gl->flags & GL3_FLAG_OVERLAY_FULLSCREEN) ? true : false;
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
/* The core's names, and the screen a title names as video_windows.c
 * picks it */
int video_driver_get_screen_names(video_views_names_t *out)
{
   memset(out, 0, sizeof(*out));
   strcpy(out->name[0], "Top");
   strcpy(out->name[1], "Bottom");
   return 1;
}
static size_t test_strlcpy(char *dst, const char *src, size_t size)
{
   size_t len = strlen(src);
   if (size)
   {
      size_t n = (len < size) ? len : size - 1;
      memcpy(dst, src, n);
      dst[n] = '\0';
   }
   return len;
}
#define strlcpy test_strlcpy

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
   gl.mvp = &gl.mvp_rotated;
   memset(&cx, 0, sizeof(cx));
   memset(&fe, 0, sizeof(fe));
   memset(&frame, 0, sizeof(frame));
   memset(&info, 0, sizeof(info));
   memset(pick_main, 0, sizeof(pick_main));
   memset(pick_window, 0, sizeof(pick_window));
   memset(passes, 0, sizeof(passes));
   memset(ends, 0, sizeof(ends));
   memset(&ui, 0, sizeof(ui));
   canvas_ok             = true;
   preset_hdr            = false;
   flags_published       = 0;
   main_target           = 0;
   main_compose_ready    = false;
   warnings              = 0;
   gl.ctx_driver         = &ctx_driver;
   cx.bound              = CX_MAIN;
   cx.bind_ok            = true;
   cx.create_ok          = true;
   frame.window_screens[1] = 1u << 1;
   frame.window_places[1] = frame.window_screens[1];
   info.windows          = &frame;
   info.dims             = VIDEO_SCALE_PACK(640, 480);
   gl.video_dims         = info.dims;
   info.views.num_views  = 2;
   info.shader_active    = true;
   gl.filter_chain       = &chain_a;
   order_reset();
}

/* What the main window leaves to another, this frame */
static unsigned away;
static const char *frame_msg;

/* A frame as gl3_frame() runs it: the windows prepared and their UI,
 * the views picked, then rendered; the main window's UI, then the
 * window UI no window of screens drew */
static void run_frame(bool direct)
{
   bool stock;
   bool in_main = false;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   struct gl3_filter_chain_texture src;
   memset(&src, 0, sizeof(src));
   if (!(gl.flags & GL3_FLAG_FRAME_DUPE_LOCK))
      gl3_windows_prepare(&gl, &info);
   away = gl3_window_ui_prepare(&gl, &info, frame_msg, &in_main);
   if (gl3_views_prepare(&gl, &info, true, VIDEO_SCALE_PACK(640, 480),
            chains, rects, &picks, &stock))
      gl3_views_render(&gl, &info, chains, &picks, rects, false,
            VIDEO_SCALE_PACK(640, 480), &src, false, direct ? ~0u : 0, false,
            NULL, NULL, 0);
   if (gl.windows.ui_window || in_main)
      gl3_windows_ui(&gl, &info, in_main);
}

/* Layer @l sent to window @w, laid out at @dims */
static void route(unsigned l, unsigned w, unsigned dims, bool wait)
{
   frame.ui[l].window = w;
   frame.ui[l].dims   = dims;
   frame.ui[l].wait   = wait;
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

   /* Swapped, screen 1's window shows screen 0: its title, a failure
    * and a close are still screen 1's */
   reset();
   frame.window_screens[1] = 1u << 0;
   cx.create_ok            = false;
   run_frame(false);
   CHECK(!strcmp(cx.request.name, "Bottom"));
   CHECK(fe.attached == (1u << 1));
   gl3_window_attach(&gl, &frame, 1, true);
   CHECK(fe.closed == (1u << 1));

   /* The overlay routed to it: across its whole back buffer, after its
    * screens and their blend, before its swap */
   reset();
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   route(VIDEO_WINDOW_UI_OVERLAY, 1, VIDEO_SCALE_PACK(320, 240), false);
   gl.flags      |= GL3_FLAG_OVERLAY_ENABLE;
   run_frame(false);
   CHECK(!strcmp(order, "oombwOsnee"));
   CHECK(overlays_drawn == 1 && overlay_w == 320 && overlay_h == 240
         && overlay_fbo == 0 && overlay_full);
   /* Left out of the main window, its own setting kept */
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY));
   CHECK(!(gl.flags & GL3_FLAG_OVERLAY_FULLSCREEN));
   fe.offscreen = true;
   order_reset();
   run_frame(false);
   CHECK(strstr(order, "bwqOsn") != NULL && overlay_fbo == 0);
   fe.offscreen = false;
   /* Routed to a window that isn't up, not waiting for it: over the
    * main window through the image; with the overlay off, nowhere */
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 2;
   run_frame(false);
   CHECK(overlays_drawn == 3 && overlay_fbo == 55 && overlay_w == 320);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 0;
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   gl.flags &= ~GL3_FLAG_OVERLAY_ENABLE;
   run_frame(false);
   CHECK(overlays_drawn == 3);

   /* The menu sent to the window of screens, laid out at its size: on
    * its back buffer, at its size, straight alpha, between its screens
    * and its swap; the main window's viewport and sizes as they were */
   reset();
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   gl.flags      |= GL3_FLAG_MENU_TEXTURE_ENABLE;
   gl.menu_texture = 9;
   gl.vp.dims     = VIDEO_SCALE_PACK(600, 450);
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(320, 240), false);
   run_frame(false);
   CHECK(!strcmp(order, "oombwMsnee"));
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   CHECK(ui.menus == 1 && ui.fbo == 0 && ui.bound != CX_MAIN);
   CHECK(ui.menus_at_overlay == 1);
   CHECK(ui.dims == VIDEO_SCALE_PACK(320, 240) && ui.width == 320);
   CHECK(!ui.ui_pass && !gl.windows.ui_target.made);
   CHECK(info.dims == VIDEO_SCALE_PACK(640, 480)
         && gl.video_dims == VIDEO_SCALE_PACK(640, 480)
         && gl.vp.dims == VIDEO_SCALE_PACK(600, 450)
         && viewport_w == 600);
   CHECK(!gl.windows.ui_window);

   /* Laid out at another size: into the image at that size, which is
    * then blended over its back buffer */
   order_reset();
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(640, 360), false);
   run_frame(false);
   CHECK(!strcmp(order, "oombwMqsnee"));
   CHECK(ui.fbo == 55 && ui.ui_pass && ui.width == 640);
   CHECK(gl.windows.ui_target.made && !gl.views.ui_pass);

   /* The menu closed: nothing to draw, still left out of the main one */
   order_reset();
   gl.flags &= ~GL3_FLAG_MENU_TEXTURE_ENABLE;
   run_frame(false);
   CHECK(!strcmp(order, "oombwsnee") && ui.menus == 2);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   gl.flags |= GL3_FLAG_MENU_TEXTURE_ENABLE;

   /* A window of the UI alone: after the main window's frame, cleared
    * opaque, the menu, swapped, its touches mapping off-screen */
   reset();
   pick_main[0]            = &chain_a;
   frame.window_screens[1] = 0;
   frame.window_places[1]  = 0;
   frame.window_ui[1]      = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   gl.flags               |= GL3_FLAG_MENU_TEXTURE_ENABLE;
   gl.menu_texture         = 9;
   fe.slot[1].num_areas    = 3;
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(320, 240), false);
   window_clear_alpha      = -1.0f;
   run_frame(false);
   CHECK(!strcmp(order, "omebMsn"));
   CHECK(window_clear_alpha == 1.0f && ui.fbo == 0 && ui.bound != CX_MAIN);
   CHECK(fe.published[1] == &fe.slot[1] && !fe.slot[1].num_areas
         && fe.slot[1].canvas_dims == VIDEO_SCALE_PACK(320, 240));
   CHECK(cx.bound == CX_MAIN && bound_fbo == 0 && clear_alpha == 0.0f);

   /* Notifications with it: the message there, not in the main one */
   order_reset();
   frame_msg = "hello";
   route(VIDEO_WINDOW_UI_NOTIFICATIONS, 1, VIDEO_SCALE_PACK(320, 240),
         false);
   run_frame(false);
   CHECK(!strcmp(order, "omebMFsn") && ui.bound != CX_MAIN);
   CHECK(away == (VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU)
            | VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS)));
   frame_msg = NULL;
   frame.ui[VIDEO_WINDOW_UI_NOTIFICATIONS].window = 0;

   /* The BFI light dupes draw it nowhere, nor in the main window */
   order_reset();
   gl.flags |= GL3_FLAG_FRAME_DUPE_LOCK;
   run_frame(false);
   CHECK(!strcmp(order, "ome") && ui.menus == 2);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   gl.flags &= ~GL3_FLAG_FRAME_DUPE_LOCK;

   /* Under scRGB it stays in the main window */
   gl.scrgb.active = true;
   order_reset();
   run_frame(false);
   CHECK(!away && !strcmp(order, "ome") && ui.menus == 2);
   gl.scrgb.active = false;

   /* Its window can't draw yet: over the main window's back buffer
    * through the image at once, unless it waits for the window */
   gl.windows.win[1].native.presentable = false;
   order_reset();
   run_frame(false);
   CHECK(!strcmp(order, "omeMq") && ui.fbo == 55 && ui.bound == CX_MAIN);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   CHECK(viewport_w == (GLint)VIDEO_SCALE_W(gl.vp.dims));
   order_reset();
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(320, 240), true);
   run_frame(false);
   CHECK(!strcmp(order, "ome") && ui.menus == 3);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   gl.windows.win[1].native.presentable = true;

   /* Laid out at the main window's size, over it: no image */
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(640, 480), false);
   gl.windows.win[1].native.presentable = false;
   order_reset();
   run_frame(false);
   CHECK(!strcmp(order, "omeM") && ui.fbo == 0 && ui.bound == CX_MAIN);
   gl.windows.win[1].native.presentable = true;

   /* A window of the UI alone that can't be bound: back in the main
    * window, its UI over it, unless it waits */
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(320, 240), false);
   cx.bind_ok = false;
   order_reset();
   run_frame(false);
   CHECK(!strcmp(order, "omendMq") && warnings);
   CHECK(ui.bound == CX_MAIN && ui.fbo == 55 && !gl.windows.held.live);
   CHECK(gl.windows.held.failed == (1u << 1));
   reset();
   pick_main[0]            = &chain_a;
   frame.window_screens[1] = 0;
   frame.window_places[1]  = 0;
   frame.window_ui[1]      = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   gl.flags               |= GL3_FLAG_MENU_TEXTURE_ENABLE;
   gl.menu_texture         = 9;
   route(VIDEO_WINDOW_UI_MENU, 1, VIDEO_SCALE_PACK(320, 240), true);
   run_frame(false);
   cx.bind_ok = false;
   order_reset();
   run_frame(false);
   CHECK(!strcmp(order, "omend") && ui.menus == 1);

   /* Nothing sent anywhere: the image let go */
   frame.ui[VIDEO_WINDOW_UI_MENU].window = 0;
   gl.windows.ui_target.made = true;
   run_frame(false);
   CHECK(!away && !gl.windows.ui_target.made);

   /* Titled with its screen's name; an inset over that screen goes with
    * the window, but neither names it nor is asked for */
   reset();
   frame.window_screens[1] = (1u << 0) | (1u << 1);
   frame.window_places[1]  = frame.window_screens[1];
   frame.core.over         = 1u << 0;
   run_frame(false);
   CHECK(!strcmp(cx.request.name, "Bottom"));
   CHECK(cx.request.screens == (1u << 1));

   /* At teardown: kept as last drawn */
   reset();
   pick_main[0]   = &chain_a;
   pick_window[1] = &chain_b;
   run_frame(false);
   gl3_windows_retire_all(&gl);
   CHECK(cx.kept == 1 && !cx.destroyed && !gl.windows.held.live);

   /* Stack blend readiness and scRGB FP16 target prediction */
   reset();
   gl.pipelines.stock_rect    = 11;
   gl.pipelines.views_compose = 12;
   CHECK(gl3_views_blends_ready(&gl));
   gl.pipelines.stock_rect = 0;
   CHECK(!gl3_views_blends_ready(&gl));
   gl.pipelines.stock_rect    = 11;
   gl.pipelines.views_compose = 0;
   CHECK(!gl3_views_blends_ready(&gl));
   gl.pipelines.views_compose  = 12;
   gl.video_info.source_fp16   = true;
   CHECK(!gl3_views_blends_ready(&gl));
   gl.video_info.source_fp16   = false;
   preset_hdr                  = true;
   CHECK(!gl3_views_blends_ready(&gl));
   preset_hdr                  = false;
   gl3_views_compose_fail(&gl, VIDEO_SCALE_PACK(640, 480));
   CHECK(gl.views.compose_failed && flags_published == 1
         && gl.views.compose_output_dims == VIDEO_SCALE_PACK(640, 480)
         && !gl3_views_blends_ready(&gl));
   gl3_views_compose_fail(&gl, VIDEO_SCALE_PACK(800, 600));
   CHECK(flags_published == 1
         && gl.views.compose_output_dims == VIDEO_SCALE_PACK(800, 600));

   /* Frame 1 under scRGB: tex_fp16 lags until gl3_frame_target_fbo runs,
    * so views_unorm follows gl3_scrgb_wants_fp16 and renders into stack_canvas */
   reset();
   pick_main[0]               = &chain_a;
   info.windows               = NULL;
   info.views.stack.count     = 1;
   info.views_layout.num_placements = 2;
   info.views_layout.placements[1].flags = VIDEO_VIEWS_PLACEMENT_LAYER;
   gl.pipelines.stock_rect    = 11;
   gl.pipelines.views_compose = 12;
   gl.scrgb.active            = true;
   gl.scrgb.tex_fp16          = false;
   gl.views.stack_target.made = true;
   gl.views.stack_canvas.fbo  = 77;
   gl.views.stack_canvas.tex  = 78;
   CHECK(gl3_scrgb_wants_fp16(&gl));
   run_frame(false);
   CHECK(main_compose_ready && main_target == 77 && !strcmp(order, "omeq"));

   /* Recording readback uses RGBA8 scRGB target: no stack_canvas blit */
   gl.flags |= GL3_FLAG_PBO_READBACK_ENABLE;
   CHECK(!gl3_scrgb_wants_fp16(&gl));
   order_reset();
   run_frame(false);
   CHECK(main_compose_ready && main_target == 0 && !strcmp(order, "ome"));
   gl.flags &= ~GL3_FLAG_PBO_READBACK_ENABLE;

   /* HDR preset or missing stock_rect suppresses stack compose on draw too */
   preset_hdr = true;
   order_reset();
   run_frame(false);
   CHECK(!main_compose_ready && main_target == 0 && !strcmp(order, "ome"));
   preset_hdr              = false;
   gl.pipelines.stock_rect = 0;
   order_reset();
   run_frame(false);
   CHECK(!main_compose_ready && main_target == 0 && !strcmp(order, "ome"));

   /* User close during f == NULL mapping-transition redraw */
   reset();
   pick_main[0]            = &chain_a;
   pick_window[1]          = &chain_b;
   frame.restore           = 5;
   frame.settings[1].edit  = 3;
   fe.close_restore        = 5;
   fe.close_edit[1]        = 3;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1));
   /* Stale native window generation during f == NULL is ignored */
   info.windows              = NULL;
   cx.events[0].screen       = 1;
   cx.events[0].generation   = gl.windows.win[1].native.generation + 1;
   cx.events[0].kind         = VIDEO_WINDOW_EVENT_CLOSE;
   cx.events[0].user         = true;
   cx.event_count            = 1;
   cx.presents               = 0;
   order_reset();
   run_frame(false);
   CHECK(!gl.windows.held.live && !fe.closed && !cx.presents);
   CHECK(!strcmp(order, "dome"));
   info.windows              = &frame;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1));
   /* Generation-valid user close during f == NULL latches and blocks reopen */
   info.windows              = NULL;
   info.windows_suppressed   = true;
   cx.events[0].screen       = 1;
   cx.events[0].generation   = gl.windows.win[1].native.generation;
   cx.events[0].kind         = VIDEO_WINDOW_EVENT_CLOSE;
   cx.events[0].user         = true;
   cx.event_count            = 1;
   cx.presents               = 0;
   order_reset();
   run_frame(false);
   CHECK(!gl.windows.held.live && !cx.presents && !strcmp(order, "dome"));
   CHECK(fe.closed == (1u << 1));
   /* Consecutive suppressed f == NULL pass preserves latched close */
   run_frame(false);
   info.windows_suppressed   = false;
   info.windows              = &frame;
   cx.presents               = 0;
   run_frame(false);
   CHECK(!gl.windows.held.live && !cx.presents);
   /* Applicable screen edit reopens */
   fe.closed                 = 0;
   fe.close_edit[1]          = 4;
   frame.settings[1].edit    = 4;
   cx.presents               = 0;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1) && cx.presents == 1);
   /* Single f == NULL close followed by edit while temporarily absent */
   info.windows              = NULL;
   info.windows_suppressed   = true;
   cx.events[0].screen       = 1;
   cx.events[0].generation   = gl.windows.win[1].native.generation;
   cx.events[0].kind         = VIDEO_WINDOW_EVENT_CLOSE;
   cx.events[0].user         = true;
   cx.event_count            = 1;
   run_frame(false);
   CHECK(!gl.windows.held.live && fe.closed == (1u << 1));
   info.windows_suppressed   = false;
   fe.closed                 = 0;
   fe.close_edit[1]          = 5;
   frame.settings[1].edit    = 5;
   frame.window_places[1]    = 0;
   frame.window_screens[1]   = 0;
   frame.window_ui[1]        = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   info.windows              = &frame;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1));
   frame.window_ui[1]        = 0;
   frame.window_places[1]    = 1u << 1;
   frame.window_screens[1]   = 1u << 1;
   cx.presents               = 0;
   run_frame(false);
   CHECK(gl.windows.held.live == (1u << 1) && cx.presents == 1);

   if (failures)
   {
      fprintf(stderr, "gl3_windows: %d failed\n", failures);
      return 1;
   }
   printf("gl3_windows: ok\n");
   return 0;
}
