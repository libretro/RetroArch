/* The gl2 driver's UI layers in another window, against a scripted GL
 * and window context. Laid out at the window's size, the menu is drawn
 * on that window's back buffer, with no offscreen image made and the
 * main window's viewport left as it was. Laid out at another size, or
 * with the window not drawn after all, the image carries it, and the
 * menu's frame still runs once.
 *
 * Also a software frame's views through a preset with a screen in its
 * own window: each view, the window's too, is written straight in, and
 * the window draws what was written, with no copy out of the frame,
 * and a view's texture takes its filter and wrap only when they move.
 *
 * And the overlay as a window's UI layer (Overlay on Touch Screen): it
 * leaves the main window and is drawn in the window, once, with the
 * window bound.
 *
 * A view through its screen's own instance takes the instance's depth,
 * and the main preset's places are its own again after it. A picture
 * is copied for a preset reading earlier ones only when new, its
 * copies follow the screen's Filter, and read where it lies it takes
 * its filter only when that moves. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/drivers/gl2.c"

extern unsigned stub_menu_frames;
extern unsigned stub_menu_bound;
extern unsigned stub_bound_window;
extern unsigned stub_attached;
extern unsigned stub_closed;
extern unsigned stub_close_restore;
extern unsigned stub_close_edit[RETRO_VIDEO_VIEWS_MAX];
extern unsigned stub_generation;
extern bool     stub_in_place_ok;
extern unsigned stub_in_place_begins;
extern unsigned stub_in_place_ends;
extern bool     stub_in_place_flipped;
extern unsigned stub_in_place_pos[8];
extern unsigned stub_in_place_dims[8];
extern unsigned stub_in_place_frame_h;
extern unsigned stub_in_place_tex_dims;
extern void    *stub_glsl_main_data;
extern void   (*stub_glsl_own_read)(void);
extern void    *stub_glsl_own_data;
extern float    stub_media_aspect;
extern void   (*stub_window_layout_caps_hook)(unsigned caps,
      video_views_layout_t *out);

/* The scripted GL: framebuffers counted, the rest accepted */
static unsigned fbos_made;
static unsigned fbo_fail_on;

static video_views_picks_t   picks;

/* The menu's current shader, as the main thread reads it, at each read
 * while an own instance is swapped in */
static unsigned own_reads, own_reads_main;

/* What a preset's views draw, in order: P a view's pass (or the
 * preset's first pass given back at the end), F a translucent blank
 * inset's fill */
static char     drawn_order[16];
static unsigned drawn_len;

static void fake_gen_framebuffers(GLsizei n, GLuint *ids)
{
   GLsizei i;
   for (i = 0; i < n; i++)
      ids[i] = 100 + ++fbos_made;
}
static void fake_delete_framebuffers(GLsizei n, const GLuint *ids)
{ (void)n; (void)ids; }
static void fake_bind_framebuffer(GLenum t, GLuint id) { (void)t; (void)id; }
static void fake_framebuffer_texture_2d(GLenum a, GLenum b, GLenum c,
      GLuint d, GLint e) { (void)a; (void)b; (void)c; (void)d; (void)e; }
static GLenum fake_check_framebuffer_status(GLenum t)
{
   (void)t;
   if (fbo_fail_on && fbos_made == fbo_fail_on)
      return GL_FRAMEBUFFER_UNSUPPORTED;
   return GL_FRAMEBUFFER_COMPLETE;
}
static void fake_use_program(GLuint p) { (void)p; }
static void fake_uniform_matrix_4fv(GLint l, GLsizei c, GLboolean t,
      const GLfloat *v) { (void)l; (void)c; (void)t; (void)v; }
static void fake_uniform_1i(GLint l, GLint v) { (void)l; (void)v; }
static void fake_uniform_1f(GLint l, GLfloat v) { (void)l; (void)v; }
static void fake_bind_buffer(GLenum t, GLuint id) { (void)t; (void)id; }
static unsigned buffer_uploads;
static void fake_buffer_data(GLenum t, GLsizeiptr s, const void *d,
      GLenum u) { (void)t; (void)s; (void)d; (void)u; buffer_uploads++; }
static void fake_vertex_attrib_array(GLuint i) { (void)i; }
static void fake_vertex_attrib_pointer(GLuint i, GLint s, GLenum t,
      GLboolean n, GLsizei st, const void *p)
{ (void)i; (void)s; (void)t; (void)n; (void)st; (void)p; }
static void fake_blend_equation(GLenum m) { (void)m; }
static void fake_blend_func_separate(GLenum a, GLenum b, GLenum c,
      GLenum d) { (void)a; (void)b; (void)c; (void)d; }
static void fake_active_texture(GLenum t) { (void)t; }
static void fake_uniform_4f(GLint l, GLfloat a, GLfloat b, GLfloat c,
      GLfloat d) { (void)l; (void)a; (void)b; (void)c; (void)d; }

/* The preset: no earlier frames read */
static void fake_shader_use(void *data, void *shader_data, unsigned index,
      bool set_active)
{ (void)data; (void)shader_data; (void)index; (void)set_active; }
static unsigned fake_prev_textures(void *data) { (void)data; return 0; }

#include "../gl2_pbo_readback/gl11_fakes.h"

#define WIN_DIMS   VIDEO_SCALE_PACK(320, 240)
#define OTHER_DIMS VIDEO_SCALE_PACK(400, 300)
#define MAIN_DIMS  VIDEO_SCALE_PACK(640, 480)

/* The scripted window context: what is bound, and what was presented */
static unsigned presents;
static unsigned creates;
static unsigned destroys;
static unsigned window_binds;
static video_window_event_t queued_events[GL2_WINDOW_EVENTS];
static unsigned queued_event_count;

static bool fake_create(void *owner, const video_window_request_t *request,
      video_window_native_t *window)
{
   (void)owner;
   creates++;
   window->state       = (void*)(uintptr_t)request->screen;
   window->generation  = request->generation;
   window->dims        = WIN_DIMS;
   window->configured  = true;
   window->presentable = true;
   return true;
}
static void fake_update(void *owner, video_window_native_t *window,
      const video_window_request_t *request)
{ (void)owner; (void)window; (void)request; }
static unsigned fake_poll(void *owner, video_window_event_t *events,
      unsigned capacity)
{
   unsigned n = queued_event_count;
   (void)owner;
   if (n > capacity)
      n = capacity;
   if (n)
   {
      memcpy(events, queued_events, n * sizeof(*events));
      queued_event_count -= n;
      if (queued_event_count)
         memmove(queued_events, queued_events + n,
               queued_event_count * sizeof(*events));
   }
   return n;
}
static bool fake_bind_gl(void *owner, video_window_native_t *window)
{
   (void)owner;
   if (window)
      window_binds++;
   stub_bound_window = window ? (unsigned)(uintptr_t)window->state : 0;
   return true;
}
static bool fake_present_gl(void *owner, video_window_native_t *window)
{
   (void)owner; (void)window;
   presents++;
   return true;
}
static void fake_destroy(void *owner, video_window_native_t *window)
{
   (void)owner; (void)window;
   destroys++;
}

static gfx_ctx_window_driver_t test_windows;
static gfx_ctx_driver_t        test_ctx;

static int fails;

#define CHECK(cond, what) do { \
   if (cond) printf("  [ok]   %s\n", what); \
   else { printf("  [FAIL] %s\n", what); fails++; } \
} while (0)

static gl2_t                 gl;
static video_frame_info_t    vi;
static video_windows_frame_t frame;

/* Window 1 up at WIN_DIMS, the menu open and laid out for it at @dims */
static void setup(unsigned dims, bool wait)
{
   struct gl2_window *win;
   gl2_vv_target_drop(&gl, &gl.windows.ui_target, &gl.windows.ui);
   memset(&gl, 0, sizeof(gl));
   memset(&vi, 0, sizeof(vi));
   memset(&frame, 0, sizeof(frame));
   gl.ctx_driver               = &test_ctx;
   gl.views.tried              = true;
   gl.flags                   |= GL2_FLAG_MENU_TEXTURE_ENABLE
      | GL2_FLAG_HAVE_FBO;
   gl.vp.pos                   = VIDEO_POS_PACK(7, 9);
   gl.vp.dims                  = VIDEO_SCALE_PACK(500, 400);
   gl.windows.held.live        = 1u << 1;
   win                         = &gl.windows.win[1];
   win->native.state           = (void*)(uintptr_t)1;
   win->native.configured      = true;
   win->native.presentable     = true;
   win->native.dims            = WIN_DIMS;
   frame.ui[VIDEO_WINDOW_UI_MENU].window = 1;
   frame.ui[VIDEO_WINDOW_UI_MENU].dims   = dims;
   frame.ui[VIDEO_WINDOW_UI_MENU].wait   = wait;
   frame.window_ui[1]          = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   vi.windows                  = &frame;
   vi.dims                     = MAIN_DIMS;
   vi.menu_st_flags            = MENU_ST_FLAG_ALIVE;
   fbos_made                   = 0;
   presents                    = 0;
   stub_menu_frames            = 0;
   stub_menu_bound             = 0;
   stub_bound_window           = 0;
}

/* The overlay's draws: how many, and with which window bound */
static unsigned overlay_draws, overlay_window;
static bool fake_overlay_coords(void *shader_data,
      const struct video_coords *coords)
{ (void)shader_data; (void)coords; return true; }
static bool fake_overlay_mvp(void *shader_data, const void *mat)
{
   (void)shader_data; (void)mat;
   overlay_draws++;
   overlay_window = stub_bound_window;
   return true;
}

static void test_overlay_layer(void)
{
   static shader_backend_t shader;
   static GLfloat coords[8];
   GLuint tex = 77;
   unsigned away, draw;
   bool in_main;

   printf("[gl2_window_ui] the overlay as a window's layer\n");
   setup(WIN_DIMS, false);
   memset(&frame.ui[VIDEO_WINDOW_UI_MENU], 0, sizeof(frame.ui[0]));
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].dims   = WIN_DIMS;
   frame.window_ui[1]       = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY);
   gl.flags                &= ~GL2_FLAG_MENU_TEXTURE_ENABLE;
   shader.use               = fake_shader_use;
   shader.set_coords        = fake_overlay_coords;
   shader.set_mvp           = fake_overlay_mvp;
   gl.shader                = &shader;
   gl.overlays              = 1;
   gl.overlay_tex           = &tex;
   gl.overlay_vertex_coord  = coords;
   gl.overlay_tex_coord     = coords;
   gl.overlay_color_coord   = coords;
   overlay_draws            = 0;

   /* hidden: nothing to draw away */
   away = gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY)
         && !gl.windows.ui_direct && !draw,
         "a hidden overlay is routed away with nothing drawn");

   gl.flags |= GL2_FLAG_OVERLAY_ENABLE;
   away = gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY),
         "the overlay leaves the main window");
   CHECK(gl.windows.ui_direct == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY)
         && !draw && !in_main, "it goes straight to the window");
   CHECK(gl2_window_draw(&gl, &vi, 1, true), "the window is drawn");
   CHECK(overlay_draws == 1 && overlay_window == 1,
         "the overlay drawn once, with the window bound");
   CHECK(!(gl.flags & GL2_FLAG_OVERLAY_FULLSCREEN),
         "the overlay's own full-screen flag as it was");
   CHECK(!stub_menu_frames, "no menu frame for it");
   gl.overlays     = 0;
   gl.overlay_tex  = NULL;
}

/* Two 16x16 views side by side, screen 1's in its own window */
static void test_views_written(void)
{
   static uint32_t sw[32 * 16];
   static shader_backend_t       shader;
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   void *main_chains[RETRO_VIDEO_VIEWS_MAX];
   void *win_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;

   printf("[gl2_window_ui] views written straight in, one in a window\n");
   setup(WIN_DIMS, false);
   shader.use               = fake_shader_use;
   shader.get_prev_textures = fake_prev_textures;
   gl.shader                = &shader;
   gl.renderchain_data      = &chain;
   gl.views.preset          = true;
   gl.base_size             = 4;
   vi.shader_active         = true;
   vi.views.num_views       = 2;
   for (i = 0; i < 2; i++)
   {
      vi.views.views[i].x      = i * 16;
      vi.views.views[i].width  = 16;
      vi.views.views[i].height = 16;
      vi.views.views[i].screen = i;
      layout.placements[i].view = i;
   }
   /* Each view placed, in areas of no size: nothing is drawn */
   layout.num_placements    = 2;
   frame.plan.separate_mask = 1u << 1;
   memset(main_chains, 0, sizeof(main_chains));
   memset(win_chains, 0, sizeof(win_chains));
   memset(rects, 0, sizeof(rects));
   /* The main preset's chain is the driver */
   main_chains[0] = &gl;
   win_chains[1]  = &gl;

   CHECK(gl2_views_write_wanted(&gl, &chain, &vi, false),
         "a screen in its own window keeps the views written straight in");
   gl.views.written = 0;
   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         main_chains, &picks, rects, false, false, true, sw, 32 * 4, false, 1);
   CHECK(gl.views.written == 3u,
         "the main window's draw writes the window's view too");
   gl2_views_render(&gl, &vi, &layout, WIN_DIMS, &gl.views.canvas,
         win_chains, &picks, rects, false, false, true, NULL, 0, false, 1);
   CHECK(!gl.views.copy_fbo && !fbos_made,
         "the window draws it as written, no copy out of the frame");
   CHECK(gl.tex_info.tex == gl.texture[gl.tex_index],
         "the frame's texture is the frame's again");

   /* Not written: the window copies it out of the frame */
   gl.views.written = 0;
   gl2_views_render(&gl, &vi, &layout, WIN_DIMS, &gl.views.canvas,
         win_chains, &picks, rects, false, false, true, NULL, 0, false, 1);
   CHECK(gl.views.copy_fbo && fbos_made == 1,
         "a view not written is copied out of the frame");

   /* A slot's filter and wrap go in when made or when they move only */
   gl.tex_min_filter = GL_LINEAR;
   gl.tex_mag_filter = GL_LINEAR;
   gl.wrap_mode      = GL_CLAMP_TO_EDGE;
   gl2_views_slot(&gl, 0, &vi.views.views[0], 1, false, true);
   gl11_tex_params = 0;
   gl2_views_slot(&gl, 0, &vi.views.views[0], 1, false, true);
   CHECK(!gl11_tex_params, "a slot's filter is not set again unchanged");
   gl.tex_min_filter = GL_NEAREST;
   gl.tex_mag_filter = GL_NEAREST;
   gl2_views_slot(&gl, 0, &vi.views.views[0], 1, false, true);
   CHECK(gl11_tex_params == 4, "it is set again once the preset's moves");
}

/* A hardware frame's two views through a GLSL preset whose first pass
 * reads them in place: each drawn from the frame itself, no copy */
static void test_views_in_place(void)
{
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   void *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;

   printf("[gl2_window_ui] a hardware frame's views read in place\n");
   setup(WIN_DIMS, false);
   gl.shader                 = &gl_glsl_backend;
   gl.renderchain_data       = &chain;
   gl.views.preset           = true;
   gl.base_size              = 4;
   gl.flags                 |= GL2_FLAG_HW_RENDER_FBO_INIT;
   gl.vertex_ptr             = vertexes;
   gl.tex_info.tex           = 77;
   gl.tex_info.input_size[0] = 32;
   gl.tex_info.input_size[1] = 32;
   gl.tex_info.tex_size[0]   = 64;
   gl.tex_info.tex_size[1]   = 64;
   vi.shader_active          = true;
   vi.views.num_views        = 2;
   for (i = 0; i < 2; i++)
   {
      vi.views.views[i].y      = i * 16;
      vi.views.views[i].width  = 32;
      vi.views.views[i].height = 16;
      vi.views.views[i].screen = i;
      layout.placements[i].view = i;
   }
   /* Each view placed, in areas of no size: nothing is drawn */
   layout.num_placements = 2;
   memset(chains, 0, sizeof(chains));
   memset(rects, 0, sizeof(rects));
   chains[0] = chains[1] = &gl;
   stub_in_place_ok     = true;
   stub_in_place_begins = stub_in_place_ends = 0;

   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, false, true, NULL, 0, false, 1);
   CHECK(stub_in_place_begins == 2 && stub_in_place_ends == 2,
         "each view's draw reads in place, and gives the pass back");
   CHECK(stub_in_place_pos[0] == VIDEO_POS_PACK(0, 0)
         && stub_in_place_pos[1] == VIDEO_POS_PACK(0, 16)
         && stub_in_place_dims[1] == VIDEO_SCALE_PACK(32, 16),
         "at each view's rectangle");
   CHECK(stub_in_place_flipped && stub_in_place_frame_h == 32
         && stub_in_place_tex_dims == VIDEO_SCALE_PACK(64, 64),
         "of the frame bottom up, in its texture");
   CHECK(!gl.views.copy_fbo && !fbos_made && !gl.views.copies,
         "no copy is made");
   CHECK(!gl.views.in_place_tex && gl.tex_info.tex == 77,
         "the frame's texture is the frame's again");

   /* Without it, the copies */
   stub_in_place_ok     = false;
   stub_in_place_begins = 0;
   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, false, true, NULL, 0, false, 1);
   CHECK(!stub_in_place_begins && gl.views.copy_fbo,
         "a pass that can't read in place has its views copied");
}

static void own_read_current(void)
{
   if (gl.shader_data != stub_glsl_own_data)
      return;
   own_reads++;
   if (gl2_get_current_shader(&gl) == stub_glsl_main_data)
      own_reads_main++;
}

/* View 0 through its screen's own instance, which reads an earlier
 * frame, view 1 through the main preset, over a hardware frame */
static void test_views_own(void)
{
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   static struct video_shader    main_data, own_data;
   static struct retro_hw_render_callback hwr;
   void *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   gl2_views_own_t *own;
   unsigned i;

   printf("[gl2_window_ui] a view through its screen's own instance\n");
   setup(WIN_DIMS, false);
   own                       = (gl2_views_own_t*)calloc(1, sizeof(*own));
   own->shader_data          = &own_data;
   own->renderchain          = &own->chain;
   own->refs                 = 1;
   own->serial               = 5;
   stub_glsl_own_data        = &own_data;
   stub_glsl_main_data       = &main_data;
   gl2_shader_init(&gl, gl.ctx_driver, &hwr);
   gl.renderchain_data       = &chain;
   gl.views.preset           = true;
   gl.base_size              = 4;
   gl.flags                 |= GL2_FLAG_HW_RENDER_FBO_INIT;
   gl.vertex_ptr             = vertexes;
   gl.tex_info.tex           = 77;
   gl.tex_info.input_size[0] = 32;
   gl.tex_info.input_size[1] = 32;
   gl.tex_info.tex_size[0]   = 64;
   gl.tex_info.tex_size[1]   = 64;
   vi.shader_active          = true;
   vi.views.num_views        = 2;
   for (i = 0; i < 2; i++)
   {
      vi.views.views[i].y      = i * 16;
      vi.views.views[i].width  = 32;
      vi.views.views[i].height = 16;
      vi.views.views[i].screen = i;
      layout.placements[i].view = i;
   }
   layout.num_placements = 2;
   memset(chains, 0, sizeof(chains));
   memset(rects, 0, sizeof(rects));
   chains[0]            = own;
   chains[1]            = &gl;
   stub_in_place_ok     = true;
   stub_in_place_begins = stub_in_place_ends = 0;
   stub_glsl_own_read   = own_read_current;
   own_reads            = own_reads_main = 0;

   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, false, true, NULL, 0, false, 1);
   CHECK(stub_in_place_begins == 1 && stub_in_place_ends == 1,
         "only the main preset's view reads in place");
   CHECK(own_reads && own_reads_main == own_reads,
         "the menu reads the main preset while the own instance draws");
   CHECK(gl.views.copies && gl.views.head[0] == 1
         && gl.views.tex[0][1],
         "the own view, reading an earlier frame, is copied, moved on");
   CHECK(gl.shader_data == &main_data && gl.renderchain_data == &chain
         && !gl.views.chain_serial,
         "the main preset's places are its own again");
   CHECK(own->shader_data == &own_data && own->renderchain == &own->chain
         && own->serial == 5,
         "and the instance's its own");
   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, false, true, NULL, 0, false, 2);
   CHECK(gl.views.head[0] == 0 && gl.views.tex[0][0] && gl.views.tex[0][1]
         && gl.views.prev_live[0],
         "two copies kept, as deep as its instance reads");
   CHECK(stub_in_place_begins == 2 && gl.tex_info.tex == 77,
         "the main view still reads in place, the frame's texture after");
   stub_glsl_own_read  = NULL;
   stub_glsl_own_data  = NULL;
   stub_glsl_main_data = NULL;
   free(own);
}

/* Screen 3's picture through its screen's own instance, which reads
 * an earlier picture, then through the main preset, which reads none */
static void test_views_image(void)
{
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   static int                    main_data, own_data;
   video_views_rect_t box;
   struct gl2_views_draw d;
   gl2_views_own_t *own;
   GLuint head;
   unsigned i       = RETRO_VIDEO_VIEWS_MAX + 3;
   unsigned vp_dims = VIDEO_SCALE_PACK(240, 160);

   printf("[gl2_window_ui] a picture through its screen's own instance\n");
   setup(WIN_DIMS, false);
   own                    = (gl2_views_own_t*)calloc(1, sizeof(*own));
   own->shader_data       = &own_data;
   own->renderchain       = &own->chain;
   own->wrap_mode         = GL_CLAMP_TO_EDGE;
   own->refs              = 1;
   stub_glsl_own_data     = &own_data;
   stub_media_aspect      = 0.0f;
   gl.shader              = &gl_glsl_backend;
   gl.shader_data         = &main_data;
   gl.renderchain_data    = &chain;
   gl.tex_min_filter      = GL_LINEAR;
   gl.tex_mag_filter      = GL_LINEAR;
   gl.wrap_mode           = GL_CLAMP_TO_EDGE;
   vi.views.image_tex[3]    = 900;
   vi.views.image_dims[3]   = VIDEO_SCALE_PACK(48, 32);
   vi.views.image_gen[3]    = 1;
   vi.views.image_aspect[3] = 2.0f;
   memset(&d, 0, sizeof(d));
   d.video_info           = &vi;
   box.pos                = 0;
   box.dims               = vp_dims;

   gl11_draws = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, own, vp_dims, true,
         MAIN_DIMS, &picks, false);
   head = gl.views.tex[i][gl.views.head[i]];
   CHECK(gl11_draws == 1 && head && gl.views.image_copied[3] == 1,
         "a new picture is copied");
   CHECK(stub_media_aspect == 2.0f, "its OriginalAspect is the screen's");
   gl11_draws      = 0;
   gl11_tex_params = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, own, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(!gl11_draws && gl.views.tex[i][gl.views.head[i]] == head,
         "the same picture is not copied again");
   CHECK(!gl11_tex_params, "nor its copy's filter set again unchanged");
   vi.views.nearest = 1u << 3;
   gl2_views_image_draw(&gl, &d, &layout, 3, own, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(!gl11_draws && gl11_texture_params[head][0] == GL_NEAREST
         && gl11_texture_params[head][1] == GL_NEAREST,
         "its Filter turned Sharp reaches the kept copy, still no copy");
   CHECK(gl.shader_data == &main_data && gl.tex_min_filter == GL_LINEAR,
         "the main preset's places are its own again");
   /* Run-ahead's other instance: a texture of its own, the same count */
   vi.views.image_tex[3] = 901;
   gl11_draws            = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, own, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(gl11_draws == 1,
         "another instance's picture at the same count is copied");

   /* Read where it lies: its filter set once, again after the stock
    * draw sets its own */
   vi.views.nearest      = 0;
   vi.views.image_tex[3] = 900;
   gl11_draws            = 0;
   gl11_tex_params       = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(!gl11_draws && gl11_tex_params == 4
         && gl11_texture_params[900][0] == GL_LINEAR,
         "the main preset reads the picture where it lies");
   gl11_tex_params = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(!gl11_tex_params, "its filter is not set again unchanged");
   d.images = 1u << 3;
   gl2_views_draw_image(&gl, &d, 3, &box, &box, true, NULL);
   d.images = 0;
   gl11_tex_params = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(gl11_tex_params == 4 && gl11_texture_params[900][0] == GL_LINEAR,
         "it is set again after the stock draw's");
   vi.views.image_tex[3] = 901;
   gl11_tex_params       = 0;
   gl2_views_image_draw(&gl, &d, &layout, 3, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(gl11_tex_params == 4 && gl11_texture_params[901][0] == GL_LINEAR,
         "and on another instance's picture at the same count");
   stub_glsl_own_data = NULL;
   free(own);
}

static void order_shader_use(void *data, void *shader_data, unsigned index,
      bool set_active)
{
   (void)data; (void)shader_data; (void)set_active;
   if (index == 1 && drawn_len < sizeof(drawn_order) - 1)
      drawn_order[drawn_len++] = 'P';
}
static void order_use_program(GLuint p)
{
   (void)p;
   if (drawn_len < sizeof(drawn_order) - 1)
      drawn_order[drawn_len++] = 'F';
}
static void fake_set_params(void *data, void *shader_data)
{ (void)data; (void)shader_data; }
static bool fake_set_coords(void *shader_data,
      const struct video_coords *coords)
{ (void)shader_data; (void)coords; return true; }
static bool fake_set_mvp(void *shader_data, const void *mat_data)
{ (void)shader_data; (void)mat_data; return true; }
static void fake_blend_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{ (void)r; (void)g; (void)b; (void)a; }
static GLfloat copy_uv[4];
static void fake_uniform_4fv(GLint loc, GLsizei count, const GLfloat *v)
{
   if (loc == 123 && count == 1)
      memcpy(copy_uv, v, sizeof(copy_uv));
}

static GLuint copy_prog_used;
static void record_use_program(GLuint p)
{
   if (p)
      copy_prog_used = p;
}

static unsigned fake_prev_textures_one(void *shader_data)
{ (void)shader_data; return 1; }

/* ARGB8888 image copies for PrevTexture presets must preserve alpha via
 * layer.prog rather than rect.prog (which forces alpha to 1.0). */
static void test_views_copy_argb_alpha(void)
{
   static shader_backend_t       shader;
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   struct gl2_views_draw d;
   unsigned vp_dims = VIDEO_SCALE_PACK(64, 64);

   printf("[gl2_window_ui] ARGB image history copy preserves alpha\n");
   setup(WIN_DIMS, false);
   shader.use               = order_shader_use;
   shader.get_prev_textures = fake_prev_textures_one;
   shader.set_params        = fake_set_params;
   shader.set_coords        = fake_set_coords;
   shader.set_mvp           = fake_set_mvp;
   gl.shader                = &shader;
   gl.renderchain_data      = &chain;
   gl.views.preset          = true;
   gl.views.rect.prog       = 11;
   gl.views.layer.prog      = 22;
   gl.views.rect.loc_clamp  = -1;
   gl.views.layer.loc_clamp = -1;
   gl.views.layer.loc_uv    = 123;
   gl.views.layer.loc_mvp   = -1;
   buffer_uploads           = 0;
   memset(&layout, 0, sizeof(layout));
   layout.num_areas         = 1;
   layout.areas[0].dims     = MAIN_DIMS;
   vi.views.image           = 1u << 2;
   vi.views.image_tex[2]    = 500;
   vi.views.image_dims[2]   = VIDEO_SCALE_PACK(16, 16);
   vi.views.image_gen[2]    = 1;
   vi.views.image_argb      = 1u << 2;
   memset(&d, 0, sizeof(d));
   d.video_info             = &vi;
   d.layout                 = &layout;
   d.target_height          = VIDEO_SCALE_H(MAIN_DIMS);
   __rglgen_glUseProgram    = record_use_program;

   copy_prog_used = 0;
   gl2_views_image_draw(&gl, &d, &layout, 2, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(copy_prog_used == 22,
         "ARGB8888 image history copy uses layer.prog to keep alpha");
   CHECK(!buffer_uploads && copy_uv[0] == 0 && copy_uv[1] == 0
         && copy_uv[2] == 1 && copy_uv[3] == 1,
         "full image copy sets the UV bounds without streaming vertices");

   vi.views.image_argb   = 0;
   vi.views.image_gen[2] = 2;
   copy_prog_used        = 0;
   gl2_views_image_draw(&gl, &d, &layout, 2, &gl, vp_dims, true,
         MAIN_DIMS, &picks, false);
   CHECK(copy_prog_used == 11,
         "opaque image history copy uses rect.prog");
   __rglgen_glUseProgram = fake_use_program;
}

static GLuint seen_prev_tex[8];
static GLuint seen_fb_tex[8];
static unsigned seen_params_count;

static void record_stack_params(void *data, void *shader_data)
{
   const video_shader_ctx_params_t *p = (const video_shader_ctx_params_t*)data;
   const struct video_tex_info *prev  = (const struct video_tex_info*)p->prev_info;
   const struct video_tex_info *fb    = (const struct video_tex_info*)p->feedback_info;
   (void)shader_data;
   if (seen_params_count < 8)
   {
      seen_prev_tex[seen_params_count] = prev ? prev[0].tex : 0;
      seen_fb_tex[seen_params_count]   = fb ? fb->tex : 0;
      seen_params_count++;
   }
}

static bool fake_mipmap_input(void *shader_data, unsigned index)
{ (void)shader_data; (void)index; return false; }

/* Stereo stack members with PrevTexture and PassFeedback must see the
 * same previous-frame textures in both eyes and advance once after the
 * last placement. */
static void test_views_stack_stereo_advance(void)
{
   static uint32_t sw[32 * 16];
   static shader_backend_t       shader;
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   void *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned img_slot = RETRO_VIDEO_VIEWS_MAX + 2;
   GLuint view_prev_before, view_fb_before;
   GLuint img_prev_before, img_fb_before;
   unsigned i;

   printf("[gl2_window_ui] stereo stack advances prev and feedback after last placement\n");
   setup(WIN_DIMS, false);
   shader.use               = order_shader_use;
   shader.get_prev_textures = fake_prev_textures_one;
   shader.mipmap_input      = fake_mipmap_input;
   shader.set_params        = record_stack_params;
   shader.set_coords        = fake_set_coords;
   shader.set_mvp           = fake_set_mvp;
   gl.shader                = &shader;
   gl.renderchain_data      = &chain;
   gl.flags                |= GL2_FLAG_HAVE_FBO | GL2_FLAG_FBO_INITED
      | GL2_FLAG_FBO_FEEDBACK_ENABLE;
   gl.views.preset          = true;
   gl.views.rect.prog       = 11;
   gl.views.layer.prog      = 22;
   gl.views.compose.prog    = 33;
   gl.views.compose.loc_clamp    = -1;
   gl.views.compose.loc_tex_size = -1;
   gl.views.compose.loc_compose  = -1;
   gl.views.member_target.made   = true;
   gl.views.member_target.dims   = VIDEO_SCALE_PACK(64, 64);
   gl.views.member.fbo           = 77;
   gl.views.member.tex           = 78;
   gl.fbo_feedback_pass     = 0;
   chain.fbo_pass           = 1;
   chain.fbo[0]             = 81;
   chain.fbo_texture[0]     = 82;
   gl.fbo_rect[0].img_dims  = VIDEO_SCALE_PACK(16, 16);
   gl.fbo_rect[0].dims      = VIDEO_SCALE_PACK(16, 16);
   gl.base_size             = 4;
   vi.shader_active         = true;
   vi.views.num_views       = 1;
   vi.views.views[0].width  = 16;
   vi.views.views[0].height = 16;
   vi.views.views[0].screen = 0;
   vi.views.image           = 1u << 2;
   vi.views.image_argb      = 1u << 2;
   vi.views.image_tex[2]    = 500;
   vi.views.image_dims[2]   = VIDEO_SCALE_PACK(16, 16);
   vi.views.image_gen[2]    = 1;
   vi.views.stack.count     = 1;
   vi.views.stack.order[0]  = 2;
   vi.views.stack.layers[2].root    = 0;
   vi.views.stack.layers[2].blend   = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   vi.views.stack.layers[2].opacity = 1.0f;

   /* Seed previous-frame history and feedback for view 0 and image 2. */
   gl.views.prev_live[0]            = true;
   gl.views.prev[0][0].tex          = 1001;
   gl.views.feedback[0].fbo         = 2001;
   gl.views.feedback[0].tex         = 2002;
   gl.views.feedback_dims[0]        = gl.fbo_rect[0].dims;
   gl.views.prev_live[img_slot]     = true;
   gl.views.prev[img_slot][0].tex   = 3001;
   gl.views.feedback[img_slot].fbo  = 4001;
   gl.views.feedback[img_slot].tex  = 4002;
   gl.views.feedback_dims[img_slot] = gl.fbo_rect[0].dims;

   view_prev_before = gl.views.prev[0][0].tex;
   view_fb_before   = gl.views.feedback[0].tex;
   img_prev_before  = gl.views.prev[img_slot][0].tex;
   img_fb_before    = gl.views.feedback[img_slot].tex;

   /* Eye 0: view 0 root + image 2 layer; Eye 1: view 0 root + image 2 layer. */
   memset(&layout, 0, sizeof(layout));
   layout.num_areas     = 2;
   layout.areas[0].pos  = VIDEO_POS_PACK(0, 0);
   layout.areas[0].dims = VIDEO_SCALE_PACK(320, 480);
   layout.areas[1].pos  = VIDEO_POS_PACK(320, 0);
   layout.areas[1].dims = VIDEO_SCALE_PACK(320, 480);
   layout.num_placements = 4;
   for (i = 0; i < 4; i++)
   {
      video_views_placement_t *p = &layout.placements[i];
      p->area     = i / 2;
      p->view     = (i & 1) ? 2 : 0;
      p->flags    = (i & 1)
         ? (VIDEO_VIEWS_PLACEMENT_IMAGE | VIDEO_VIEWS_PLACEMENT_LAYER)
         : VIDEO_VIEWS_PLACEMENT_STACK_ROOT;
      p->dst.pos  = VIDEO_POS_PACK((i / 2) * 320, 0);
      p->dst.dims = VIDEO_SCALE_PACK(64, 64);
   }

   memset(chains, 0, sizeof(chains));
   memset(rects, 0, sizeof(rects));
   memset(&picks, 0, sizeof(picks));
   chains[0]      = &gl;
   rects[0].dims  = VIDEO_SCALE_PACK(64, 64);
   picks.image[2] = &gl;
   seen_params_count = 0;

   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, 0, true, sw, 32 * 4, false, 1);

   /* Each placement calls set_params twice (pass 0 + final pass):
    * 0,1 = Eye 0 view 0; 2,3 = Eye 0 image 2;
    * 4,5 = Eye 1 view 0; 6,7 = Eye 1 image 2. */
   CHECK(seen_params_count == 8, "all 4 stereo stack placements shaded");
   CHECK(seen_prev_tex[0] == view_prev_before
         && seen_prev_tex[4] == view_prev_before,
         "both eyes of root view read the same PrevTexture");
   CHECK(seen_fb_tex[0] == view_fb_before
         && seen_fb_tex[4] == view_fb_before,
         "both eyes of root view read the same PassFeedback");
   CHECK(seen_prev_tex[2] == img_prev_before
         && seen_prev_tex[6] == img_prev_before,
         "both eyes of image layer read the same PrevTexture");
   CHECK(seen_fb_tex[2] == img_fb_before
         && seen_fb_tex[6] == img_fb_before,
         "both eyes of image layer read the same PassFeedback");
   CHECK(gl.views.prev[0][0].tex != view_prev_before
         && gl.views.prev[0][1].tex == view_prev_before,
         "root view PrevTexture advances once after last placement");
   CHECK(gl.views.prev[img_slot][0].tex != img_prev_before
         && gl.views.prev[img_slot][1].tex == img_prev_before,
         "image layer PrevTexture advances once after last placement");
   CHECK(gl.views.feedback[0].tex != view_fb_before
         && gl.views.feedback[img_slot].tex != img_fb_before,
         "both feedback targets swap once after last placement");
}

/* Through a preset, a blank inset placed after a view's inset is filled
 * after that view is drawn, so it goes over it */
static void test_views_blank_order(void)
{
   static uint32_t sw[32 * 16];
   static shader_backend_t       shader;
   static gl2_renderchain_data_t chain;
   static video_views_layout_t   layout;
   static const unsigned at[4][4] = {
      { 0, 0, 640, 480 }, { 0, 0, 64, 64 },
      { 100, 100, 200, 200 }, { 150, 150, 64, 64 } };
   static const unsigned flags[4] = { 0,
      VIDEO_VIEWS_PLACEMENT_BLANK | VIDEO_VIEWS_PLACEMENT_INSET,
      VIDEO_VIEWS_PLACEMENT_INSET,
      VIDEO_VIEWS_PLACEMENT_BLANK | VIDEO_VIEWS_PLACEMENT_INSET };
   void *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;

   printf("[gl2_window_ui] blank insets filled in placement order\n");
   setup(WIN_DIMS, false);
   shader.use               = order_shader_use;
   shader.get_prev_textures = fake_prev_textures;
   shader.set_params        = fake_set_params;
   shader.set_coords        = fake_set_coords;
   shader.set_mvp           = fake_set_mvp;
   gl.shader                = &shader;
   gl.renderchain_data      = &chain;
   gl.views.preset          = true;
   gl.base_size             = 4;
   vi.shader_active         = true;
   vi.views.num_views       = 2;
   for (i = 0; i < 2; i++)
   {
      vi.views.views[i].x      = i * 16;
      vi.views.views[i].width  = 16;
      vi.views.views[i].height = 16;
      vi.views.views[i].screen = i;
   }
   /* Screen 0 the base; over it a blank inset, screen 1's inset, and a
    * blank inset over that, both half opaque */
   memset(&layout, 0, sizeof(layout));
   for (i = 0; i < 4; i++)
   {
      video_views_placement_t *p = &layout.placements[i];
      p->view     = (i == 2) ? 1 : 0;
      p->dst.pos  = VIDEO_POS_PACK(at[i][0], at[i][1]);
      p->dst.dims = VIDEO_SCALE_PACK(at[i][2], at[i][3]);
      p->flags    = flags[i] | ((flags[i] & VIDEO_VIEWS_PLACEMENT_BLANK)
            ? VIDEO_VIEWS_PLACEMENT_ALPHA_BITS(128) : 0);
   }
   layout.num_placements = 4;
   layout.num_areas      = 1;
   layout.areas[0].dims  = MAIN_DIMS;
   memset(chains, 0, sizeof(chains));
   memset(rects, 0, sizeof(rects));
   chains[0] = chains[1] = &gl;
   __rglgen_glUseProgram = order_use_program;
   __rglgen_glBlendColor = fake_blend_color;
   drawn_len             = 0;

   gl2_views_render(&gl, &vi, &layout, MAIN_DIMS, &gl.views.canvas,
         chains, &picks, rects, false, false, true, sw, 32 * 4, false, 1);
   drawn_order[drawn_len] = '\0';
   printf("  drawn: %s\n", drawn_order);
   CHECK(!strncmp(drawn_order, "PFPF", 4),
         "the base, the first fill, the inset, then the fill over it");
   __rglgen_glUseProgram = fake_use_program;
}

static unsigned fallback_caps_calls;
static unsigned fallback_caps_seen[4];

static void fallback_layout_hook(unsigned caps, video_views_layout_t *out)
{
   if (fallback_caps_calls < 4)
      fallback_caps_seen[fallback_caps_calls] = caps;
   fallback_caps_calls++;
   memset(out, 0, sizeof(*out));
   if (caps & VIDEO_VIEWS_CAP_BLENDS)
   {
      /* Stereo stacked layout: offscreen canvas + root + blended layer. */
      out->offscreen               = true;
      out->canvas_dims             = VIDEO_SCALE_PACK(640, 240);
      out->num_areas               = 2;
      out->areas[0].dims           = WIN_DIMS;
      out->areas[1].pos            = VIDEO_POS_PACK(320, 0);
      out->areas[1].dims           = WIN_DIMS;
      out->num_placements          = 2;
      out->placements[0].view      = 0;
      out->placements[0].dst.dims  = WIN_DIMS;
      out->placements[0].flags     = VIDEO_VIEWS_PLACEMENT_STACK_ROOT;
      out->placements[1].view      = 0;
      out->placements[1].dst.dims  = WIN_DIMS;
      out->placements[1].flags     = VIDEO_VIEWS_PLACEMENT_LAYER
         | VIDEO_VIEWS_PLACEMENT_BLEND_BITS(RETRO_VIDEO_SCREEN_BLEND_ALPHA);
   }
   else
   {
      /* Fallback layout without blends: non-offscreen root only. */
      out->offscreen               = false;
      out->canvas_dims             = WIN_DIMS;
      out->num_areas               = 1;
      out->areas[0].dims           = WIN_DIMS;
      out->num_placements          = 1;
      out->placements[0].view      = 0;
      out->placements[0].dst.dims  = WIN_DIMS;
      out->placements[0].flags     = 0;
   }
}

/* Secondary-window compose-prepare failure falls back only that window
 * (leaving global compose_failed / compose_output_dims intact), refreshes
 * stereo blend / canvas target state on retry, avoids per-frame retry
 * thrash, and resets when the window resizes. */
static void test_window_compose_fallback(void)
{
   static shader_backend_t       shader;
   static gl2_renderchain_data_t chain;
   unsigned fbos_after_fail;

   printf("[gl2_window_ui] secondary window compose failure stays local\n");
   setup(WIN_DIMS, false);
   frame.window_ui[1]           = 0;
   frame.window_screens[1]      = 1u;
   frame.window_places[1]       = 1u;
   gl.flags                    &= ~GL2_FLAG_MENU_TEXTURE_ENABLE;
   shader.use                   = fake_shader_use;
   shader.get_prev_textures     = fake_prev_textures;
   shader.set_params            = fake_set_params;
   shader.set_coords            = fake_set_coords;
   shader.set_mvp               = fake_set_mvp;
   gl.shader                    = &shader;
   gl.renderchain_data          = &chain;
   gl.base_size                 = 4;
   gl.views.active              = true;
   gl.views.preset              = true;
   gl.views.rect.prog           = 1;
   gl.views.layer.prog          = 2;
   gl.views.anaglyph.prog       = 3;
   gl.views.interlaced.prog     = 4;
   gl.views.compose.prog        = 5;
   gl.views.chains.count        = 1;
   gl.views.chains.preset[0]    = &gl;
   gl.tex_info.tex              = 1;
   gl.tex_info.input_size[0]    = 16;
   gl.tex_info.input_size[1]    = 16;
   gl.tex_info.tex_size[0]      = 16;
   gl.tex_info.tex_size[1]      = 16;
   gl.views.compose_output_dims = MAIN_DIMS;
   vi.shader_active             = true;
   vi.views.num_screens         = 1;
   vi.views.num_views           = 1;
   vi.views.views[0].width      = 16;
   vi.views.views[0].height     = 16;
   vi.views.stack.caps          = VIDEO_VIEWS_CAP_BLENDS
      | VIDEO_VIEWS_CAP_UPRIGHT;
   vi.views.stack.count         = 1;
   frame.core                   = vi.views;

   /* FBO #1 is win->canvas (succeeds); FBO #2 is gl->views.member (fails). */
   fbo_fail_on                  = 2;
   fallback_caps_calls          = 0;
   stub_window_layout_caps_hook = fallback_layout_hook;

   CHECK(gl2_window_draw(&gl, &vi, 1, false), "window draws via fallback");
   CHECK(!gl.views.compose_failed
         && gl.views.compose_output_dims == MAIN_DIMS,
         "global compose_failed and compose_output_dims stay untouched");
   CHECK(gl.windows.win[1].compose_failed
         && gl.windows.win[1].compose_failed_dims == WIN_DIMS,
         "failure latches on the failing window only");
   CHECK(fallback_caps_calls == 2
         && (fallback_caps_seen[0] & VIDEO_VIEWS_CAP_BLENDS) != 0
         && (fallback_caps_seen[1] & VIDEO_VIEWS_CAP_BLENDS) == 0,
         "fallback retries layout without blends");
   CHECK(!gl.windows.win[1].canvas_target.made,
         "stale stereo canvas target is dropped on non-offscreen fallback");

   /* Next frame at same dims/shader does not retry FBO allocation. */
   fbos_after_fail     = fbos_made;
   fallback_caps_calls = 0;
   CHECK(gl2_window_draw(&gl, &vi, 1, false), "next frame draws root only");
   CHECK(fbos_made == fbos_after_fail && fallback_caps_calls == 1
         && (fallback_caps_seen[0] & VIDEO_VIEWS_CAP_BLENDS) == 0,
         "no per-frame FBO retry thrash while dims unchanged");

   /* Resizing clears the window latch and succeeds once FBOs succeed. */
   fbo_fail_on                   = 0;
   gl.windows.win[1].native.dims = OTHER_DIMS;
   fallback_caps_calls           = 0;
   CHECK(gl2_window_draw(&gl, &vi, 1, false),
         "resized window recovers stack compose");
   CHECK(!gl.windows.win[1].compose_failed
         && fallback_caps_calls == 1
         && (fallback_caps_seen[0] & VIDEO_VIEWS_CAP_BLENDS) != 0
         && gl.windows.win[1].canvas_target.made
         && gl.views.member_target.made,
         "resized window resets latch and builds compose targets");

   stub_window_layout_caps_hook = NULL;
   fbo_fail_on                  = 0;
   gl2_vv_target_drop(&gl, &gl.windows.win[1].canvas_target,
         &gl.windows.win[1].canvas);
   gl2_vv_target_drop(&gl, &gl.views.member_target, &gl.views.member);
}

/* Swapped, screen 1's window shows screen 0: a failure and a close are
 * still screen 1's */
static void test_window_attach_swapped(void)
{
   printf("[gl2_window_ui] a swapped window fails and closes as its own "
         "screen's\n");
   setup(WIN_DIMS, false);
   gl.windows.held.live    = 0;
   frame.window_screens[1] = 1u << 0;
   frame.window_places[1]  = 1u << 1;
   stub_attached           = 0;
   stub_closed             = 0;
   stub_close_restore      = 0;
   memset(stub_close_edit, 0, sizeof(stub_close_edit));
   gl2_window_attach(&gl, &frame, 1, false);
   CHECK(stub_attached == 1u << 1 && !stub_closed, "failed: screen 1's");
   gl2_window_attach(&gl, &frame, 1, true);
   CHECK(stub_closed == 1u << 1, "closed: screen 1's");
}

static void queue_close_event(unsigned screen, unsigned generation,
      bool user)
{
   video_window_event_t *ev = &queued_events[queued_event_count++];
   memset(ev, 0, sizeof(*ev));
   ev->screen     = screen;
   ev->generation = generation;
   ev->kind       = VIDEO_WINDOW_EVENT_CLOSE;
   ev->user       = user;
}

static void setup_mapping_window(unsigned w, unsigned place_screen,
      unsigned shown_screen, unsigned restore, unsigned edit,
      unsigned monitor)
{
   static shader_backend_t shader;
   setup(WIN_DIMS, false);
   memset(&frame, 0, sizeof(frame));
   memset(&shader, 0, sizeof(shader));
   shader.use                         = fake_shader_use;
   shader.get_prev_textures           = fake_prev_textures;
   gl.shader                          = &shader;
   gl.windows.held.live               = 0;
   gl.views.active                    = true;
   frame.monitors                     = true;
   frame.monitors_present             = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(monitor);
   frame.restore                      = restore;
   frame.retry                        = 2;
   frame.settings[place_screen].mode  = VIDEO_WINDOW_SEPARATE;
   frame.settings[place_screen].edit  = edit;
   frame.settings[place_screen].monitor = monitor;
   frame.settings[w]                  = frame.settings[place_screen];
   frame.window_places[w]             = 1u << place_screen;
   frame.window_screens[w]            = 1u << shown_screen;
   vi.windows                         = &frame;
   creates                            = 0;
   destroys                           = 0;
   presents                           = 0;
   window_binds                       = 0;
   queued_event_count                 = 0;
   stub_attached                      = 0;
   stub_closed                        = 0;
   stub_close_restore                 = restore;
   memset(stub_close_edit, 0, sizeof(stub_close_edit));
   stub_close_edit[place_screen]      = edit;
}

static void test_window_close_mapping_redraw(void)
{
   unsigned gen;

   printf("[gl2_window_ui] user close during mapping-transition redraw\n");
   setup_mapping_window(1, 1, 1, 5, 3, 2);
   gl2_windows_draw(&gl, &vi, false);
   gen = gl.windows.win[1].native.generation;
   CHECK(creates == 1 && gl.windows.held.live == (1u << 1) && gen != 0,
         "unaffected secondary window is live before mapping change");

   /* Mapping transition suppresses window targets (f == NULL) while a
    * generation-valid user close arrives on the live secondary. */
   presents              = 0;
   window_binds          = 0;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen, true);
   CHECK(!gl2_windows_draw(&gl, &vi, false),
         "no window draw reported while targets are suppressed");
   CHECK(presents == 0 && window_binds == 0,
         "no rendering or binding against stale ordinals when f == NULL");
   CHECK(destroys == 1 && gl.windows.held.live == 0,
         "live window retired on mapping-suppressed redraw");
   CHECK(stub_closed == (1u << 1) && stub_attached == 0,
         "generation-valid user close published with held identity");

   /* A consecutive suppressed f == NULL pass (e.g. queued NULL repeat ahead
    * of an already-built pre-fold frame) must not clear the latched close. */
   CHECK(!gl2_windows_draw(&gl, &vi, false),
         "consecutive suppressed redraw does not draw");

   /* Delivering a valid target on the new mapping does not reopen the
    * closed secondary, whether already in flight or folded by the app. */
   frame.settings[1].monitor = 3;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(3);
   vi.windows_suppressed     = false;
   vi.windows                = &frame;
   CHECK(!gl2_windows_draw(&gl, &vi, false),
         "in-flight target on new mapping does not draw closed secondary");
   CHECK(creates == 1 && gl.windows.held.live == 0,
         "in-flight target on new mapping does not reopen closed secondary");

   frame.window_places[1]  = 0;
   frame.window_screens[1] = 0;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 1 && gl.windows.held.live == 0,
         "app-folded target keeps closed secondary attached");

   /* Applicable screen edit reopens the secondary on the new mapping. */
   stub_closed               = 0;
   stub_close_edit[1]        = 4;
   frame.settings[1].edit    = 4;
   frame.window_places[1]    = 1u << 1;
   frame.window_screens[1]   = 1u << 1;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 2 && gl.windows.held.live == (1u << 1),
         "applicable screen edit reopens secondary");

   /* Single f == NULL close followed by edit while temporarily absent from
    * window_places (with window_ui keeping id 1 wanted): UI-only window opens
    * and returning Screen 1 to window_places needs no second edit. */
   gen                   = gl.windows.win[1].native.generation;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen, true);
   gl2_windows_draw(&gl, &vi, false);
   CHECK(stub_closed == (1u << 1) && gl.windows.held.live == 0,
         "close before absent-screen edit latches");
   vi.windows_suppressed     = false;
   stub_closed               = 0;
   stub_close_edit[1]        = 5;
   frame.settings[1].edit    = 5;
   frame.window_places[1]    = 0;
   frame.window_screens[1]   = 0;
   frame.window_ui[1]        = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   vi.windows                = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 3 && gl.windows.held.live == (1u << 1),
         "UI-only window opens while closed screen is absent");
   frame.window_ui[1]        = 0;
   frame.window_places[1]    = 1u << 1;
   frame.window_screens[1]   = 1u << 1;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(gl.windows.held.live == (1u << 1),
         "applicable screen edit while absent reopens secondary on return");

   /* Close again during f == NULL, then reopen via restore. */
   gen                   = gl.windows.win[1].native.generation;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen, true);
   gl2_windows_draw(&gl, &vi, false);
   CHECK(stub_closed == (1u << 1) && gl.windows.held.live == 0,
         "second mapping-transition close latches");
   vi.windows_suppressed = false;
   vi.windows            = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(gl.windows.held.live == 0,
         "stays closed before restore");
   stub_closed        = 0;
   stub_close_restore = 6;
   frame.restore      = 6;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(gl.windows.held.live == (1u << 1),
         "restore reopens closed secondary");

   /* Stale native window generation during f == NULL is rejected. */
   setup_mapping_window(1, 1, 1, 5, 3, 2);
   gl2_windows_draw(&gl, &vi, false);
   gen                   = gl.windows.win[1].native.generation;
   presents              = 0;
   window_binds          = 0;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen + 1, true);
   CHECK(!gl2_windows_draw(&gl, &vi, false)
         && presents == 0 && window_binds == 0,
         "stale generation redraw does not render");
   CHECK(stub_closed == 0,
         "stale native window generation does not publish close");
   frame.settings[1].monitor = 3;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(3);
   vi.windows_suppressed     = false;
   vi.windows                = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 2 && gl.windows.held.live == (1u << 1),
         "target reopens after stale native generation");

   /* Stale screen edit tag during f == NULL does not close edited target. */
   setup_mapping_window(1, 1, 1, 5, 3, 2);
   gl2_windows_draw(&gl, &vi, false);
   gen                   = gl.windows.win[1].native.generation;
   stub_close_edit[1]    = 4;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen, true);
   gl2_windows_draw(&gl, &vi, false);
   CHECK(stub_closed == 0,
         "stale edit tag does not close current edited target");
   frame.settings[1].edit    = 4;
   frame.settings[1].monitor = 3;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(3);
   vi.windows_suppressed     = false;
   vi.windows                = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 2 && gl.windows.held.live == (1u << 1),
         "edited target opens after stale-edit close");

   /* Stale restore tag during f == NULL does not close restored target. */
   setup_mapping_window(1, 1, 1, 5, 3, 2);
   gl2_windows_draw(&gl, &vi, false);
   gen                   = gl.windows.win[1].native.generation;
   stub_close_restore    = 6;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(1, gen, true);
   gl2_windows_draw(&gl, &vi, false);
   CHECK(stub_closed == 0,
         "stale restore tag does not close current restored target");
   frame.restore             = 6;
   frame.settings[1].monitor = 3;
   frame.monitors_present    = VIDEO_WINDOWS_ORDINAL_BIT(1)
      | VIDEO_WINDOWS_ORDINAL_BIT(3);
   vi.windows_suppressed     = false;
   vi.windows                = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 2 && gl.windows.held.live == (1u << 1),
         "restored target opens after stale-restore close");

   /* Game Screen 1 on spare window id 2 while swapped: reports screen 0's
    * own place and edit tag, and blocks a pre-fold frame that assigns
    * Game Screen 1 to a different spare window id 3. */
   setup_mapping_window(2, 0, 1, 7, 9, 2);
   gl2_windows_draw(&gl, &vi, false);
   gen                   = gl.windows.win[2].native.generation;
   vi.windows            = NULL;
   vi.windows_suppressed = true;
   queue_close_event(2, gen, true);
   gl2_windows_draw(&gl, &vi, false);
   CHECK(stub_closed == (1u << 0),
         "spare window close during f == NULL reports Game Screen 1");
   frame.window_places[2]  = 0;
   frame.window_screens[2] = 0;
   frame.settings[3]       = frame.settings[0];
   frame.window_places[3]  = 1u << 0;
   frame.window_screens[3] = 1u << 1;
   vi.windows_suppressed   = false;
   vi.windows              = &frame;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(creates == 1 && gl.windows.held.live == 0,
         "pre-fold spare window id shift stays suppressed for closed screen 0");
   /* Genuine windows-off pass clears held closed_screens once so idle
    * windows-off frames need not re-enter. */
   vi.windows            = NULL;
   vi.windows_suppressed = false;
   gl2_windows_draw(&gl, &vi, false);
   CHECK(gl.windows.held.closed_screens == 0,
         "windows-off pass clears held closed screens");
   gl2_window_retire(&gl, 1, false);
   gl2_window_retire(&gl, 2, false);
   gl2_window_retire(&gl, 3, false);
}

int main(void)
{
   unsigned away, draw;
   bool in_main;
   struct video_viewport vp;

   __rglgen_glGenFramebuffers         = fake_gen_framebuffers;
   __rglgen_glDeleteFramebuffers      = fake_delete_framebuffers;
   __rglgen_glBindFramebuffer         = fake_bind_framebuffer;
   __rglgen_glFramebufferTexture2D    = fake_framebuffer_texture_2d;
   __rglgen_glCheckFramebufferStatus  = fake_check_framebuffer_status;
   __rglgen_glUseProgram              = fake_use_program;
   __rglgen_glUniformMatrix4fv        = fake_uniform_matrix_4fv;
   __rglgen_glUniform1i               = fake_uniform_1i;
   __rglgen_glUniform1f               = fake_uniform_1f;
   __rglgen_glBindBuffer              = fake_bind_buffer;
   __rglgen_glBufferData              = fake_buffer_data;
   __rglgen_glEnableVertexAttribArray = fake_vertex_attrib_array;
   __rglgen_glDisableVertexAttribArray = fake_vertex_attrib_array;
   __rglgen_glVertexAttribPointer     = fake_vertex_attrib_pointer;
   __rglgen_glBlendEquation           = fake_blend_equation;
   __rglgen_glBlendFuncSeparate       = fake_blend_func_separate;
   __rglgen_glUniform4f               = fake_uniform_4f;
   __rglgen_glUniform4fv              = fake_uniform_4fv;
   __rglgen_glActiveTexture           = fake_active_texture;
   test_windows.create                = fake_create;
   test_windows.update                = fake_update;
   test_windows.poll                  = fake_poll;
   test_windows.bind_gl               = fake_bind_gl;
   test_windows.present_gl            = fake_present_gl;
   test_windows.destroy               = fake_destroy;
   test_ctx.windows                   = &test_windows;

   printf("[gl2_window_ui] menu laid out at its window's size\n");
   setup(WIN_DIMS, false);
   away = gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(away == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU),
         "the menu leaves the main window");
   CHECK(!draw && !in_main, "no image is drawn for it");
   CHECK(gl.windows.ui_direct == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU),
         "it goes straight to the window");
   CHECK(!fbos_made && !gl.windows.ui.fbo, "no offscreen image is made");
   vp = gl.vp;
   CHECK(gl2_window_draw(&gl, &vi, 1, true), "the window is drawn");
   CHECK(stub_menu_frames == 1, "the menu's frame ran once");
   CHECK(stub_menu_bound == 1, "with the window bound");
   CHECK(presents == 1 && !stub_bound_window,
         "the window presented, the main window bound again");
   CHECK(!memcmp(&vp, &gl.vp, sizeof(vp)),
         "the main window's viewport is as it was");
   CHECK(!gl.windows.ui_window && !gl.windows.ui_direct,
         "nothing is left for a fallback");
   CHECK(!fbos_made, "still no offscreen image");

   printf("[gl2_window_ui] menu laid out at another size\n");
   setup(OTHER_DIMS, false);
   away = gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(draw == VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU) && !in_main,
         "the image carries it");
   CHECK(!gl.windows.ui_direct, "not drawn straight to the window");
   CHECK(fbos_made == 1, "the image is made");

   printf("[gl2_window_ui] window not drawn after all\n");
   setup(WIN_DIMS, false);
   gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(gl2_window_ui_fallback(&gl, &vi),
         "the main window shows the menu instead");
   CHECK(stub_menu_frames == 1 && !stub_menu_bound,
         "its frame ran once, on the main window's image");
   CHECK(fbos_made == 1, "the image is made only now");
   CHECK(!gl.windows.ui_direct, "the direct layers are spent");

   printf("[gl2_window_ui] window not drawn, its layer waiting\n");
   setup(WIN_DIMS, true);
   gl2_window_ui_prepare(&gl, &vi, NULL, &draw, &in_main);
   CHECK(!gl2_window_ui_fallback(&gl, &vi), "nothing goes to the main window");
   CHECK(!stub_menu_frames && !fbos_made, "nor is anything drawn");

   test_overlay_layer();
   gl2_vv_target_drop(&gl, &gl.windows.ui_target, &gl.windows.ui);
   test_views_written();
   test_views_in_place();
   test_views_own();
   test_views_image();
   test_views_blank_order();
   test_views_copy_argb_alpha();
   test_views_stack_stereo_advance();
   test_window_compose_fallback();
   test_window_attach_swapped();
   test_window_close_mapping_redraw();
   if (fails)
   {
      printf("[gl2_window_ui] %d failure(s)\n", fails);
      return 1;
   }
   printf("[gl2_window_ui] all passed\n");
   return 0;
}
