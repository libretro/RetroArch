/* GL3's headset draw, copied out of gfx/drivers/gl3.c, with GL, the
 * runtime's textures and the chain's passes stubbed: each screen is
 * drawn straight into the texture the runtime gives, a new frame ends
 * the chain's frame, and a repeat draws a screen again only when it
 * moved or changed size, by replaying the last frame's final pass. A
 * blank screen's texture is only cleared, and so are the tracked eyes'
 * of a blank screen, whose views are not read. A slot's insets are
 * drawn into its texture after it, each in its rect. An image screen's
 * slot or inset is drawn from its picture, with no chain, or through its
 * screen's chain once that is ready, whose passes run each time. */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include "gfx/video_views.h"
#include "gfx/video_defines.h"
#include "gfx/video_xr.h"
#include "gfx/common/video_mvp.h"

typedef unsigned GLuint;
typedef int GLint;
typedef unsigned GLenum;
typedef unsigned char GLboolean;
typedef float GLfloat;
typedef int GLsizei;
typedef unsigned GLbitfield;

#define GL_FRAMEBUFFER               0x8D40
#define GL_DRAW_FRAMEBUFFER_BINDING  0x8CA6
#define GL_VIEWPORT                  0x0BA2
#define GL_SCISSOR_TEST              0x0C11
#define GL_BLEND                     0x0BE2
#define GL_COLOR_ATTACHMENT0         0x8CE0
#define GL_TEXTURE_2D                0x0DE1
#define GL_COLOR_BUFFER_BIT          0x00004000
#define GL_TEXTURE0                  0x84C0
#define GL_NEAREST                   0x2600
#define GL_LINEAR                    0x2601
#define GL_TEXTURE_MAG_FILTER        0x2800
#define GL_TEXTURE_MIN_FILTER        0x2801
#define GL_TEXTURE_WRAP_S            0x2802
#define GL_TEXTURE_WRAP_T            0x2803
#define GL_CLAMP_TO_EDGE             0x812F
#define GL_RGBA8                     0x8058
#define GL_FALSE                     0
#define GL_TRUE                      1

#ifndef VIDEO_NOINLINE
#define VIDEO_NOINLINE
#endif
#define MAT_ELEM_4X4(mat, r, c) ((mat).data[4 * (c) + (r)])

#define GL3_FLAG_HW_RENDER_BOTTOM_LEFT (1 << 0)

struct gl3_buffer_locations
{
   int mvp;
};

typedef struct
{
   float data[16];
} math_matrix_4x4;

typedef struct
{
   unsigned width;
   unsigned height;
} openxr_projection_t;

struct gl3_filter_chain_texture
{
   GLuint image;
   unsigned dims;
   unsigned padded_dims;
   unsigned origin;
   GLenum format;
};

struct gl3_viewport
{
   unsigned pos;
   unsigned dims;
};

typedef struct gl3_filter_chain gl3_filter_chain_t;
typedef struct gl_openxr gl_openxr_t;
typedef struct gl_media_pool gl_media_pool_t;

typedef struct
{
   video_views_map_t views;
   int headset_eye[2];
   bool frame_repeat;
} video_frame_info_t;

typedef struct gl3
{
   struct
   {
      GLuint tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned tex_dims[RETRO_VIDEO_VIEWS_MAX];
      GLenum tex_format[RETRO_VIDEO_VIEWS_MAX];
      unsigned copied;
      unsigned image_drawn;
      video_views_target_t member_target;
      struct { GLuint fbo, tex; } member;
   } views;
   struct
   {
      GLuint alpha_blend;
      struct gl3_buffer_locations alpha_blend_loc;
      GLuint views_compose;
      GLuint stock_rect;
   } pipelines;
   gl3_filter_chain_t *filter_chain;
   GLuint white_texture;
   struct
   {
      gl_openxr_t *host;
      video_views_chains_t own;
      unsigned chained;
      video_xr_quad_set_t set;
      struct
      {
         video_xr_slot_t info;
         video_xr_quad_t quads[4];
         video_xr_inset_t insets[RETRO_VIDEO_VIEWS_MAX];
         unsigned num_quads;
         unsigned num_insets;
         unsigned stock_screens;
         unsigned nearest;
         const void *main_chain;
         uint32_t preset_gen[RETRO_VIDEO_SCREENS_MAX][2];
         bool published;
      } shown[VIDEO_XR_MAX_SLOTS];
      unsigned stale;
      unsigned stock_screens;
      unsigned nearest;
      float mvp[16];
      GLuint fbo;
      GLuint samplers[2];
      bool proj_shown;
   } xr;
   math_matrix_4x4 mvp_no_rot;
   math_matrix_4x4 mvp_no_rot_yflip;
   gl_media_pool_t *media_pool;
   unsigned rotation_raw;
   unsigned flags;
} gl3_t;

struct gl3_views_draw
{
   const video_frame_info_t *video_info;
   const struct gl3_filter_chain_texture *src;
   const float *mvp;
   GLuint target;
   unsigned target_height;
   bool bottom_up;
};

static unsigned failures;

#define OPENXR_PROJECTION_SLOT VIDEO_XR_MAX_SLOTS

/* The runtime's textures are 0x100 + slot * 2 + layer; any other name
 * attached is an image of the driver's own. */
#define RUNTIME_TEX(s, l) (0x100u + (s) * 2u + (l))

static unsigned offscreen_passes, viewport_passes, replays, agains;
static unsigned frames_ended, last_pass_dims, last_pass_pos;
static unsigned scissors, last_scissor_pos, last_scissor_dims;
static bool chain_drawn = true;
static unsigned runtime_attaches, own_attaches, clears;
static unsigned tex_binds, quads_drawn, eye_dims;
static unsigned published[OPENXR_PROJECTION_SLOT + 1];
static video_xr_quad_set_t planned;
/* The frame's map, for its pictures' sizes */
static video_views_map_t frame_map;
static unsigned pictures, last_picture_dims, last_picture_pos;
static unsigned last_picture_size;
static uintptr_t last_picture;
static bool picture_solid = true;
static bool picture_nearest;
/* What the chains read and where their offscreen passes ran, and the
 * pictures drawn through a chain */
static struct gl3_filter_chain_texture last_input;
static unsigned last_offscreen_pos, last_offscreen_dims;
static unsigned picture_passes, picture_agains, picture_target_height;
static unsigned last_picture_screen;
static gl3_filter_chain_t *last_picture_chain;
static video_views_rect_t last_picture_dst;
static bool picture_target_ok = true;

static void glGetIntegerv(GLenum pname, GLint *v)
{
   (void)pname;
   v[0] = 0;
   if (pname == GL_VIEWPORT)
      v[1] = v[2] = v[3] = 0;
}
static GLboolean glIsEnabled(GLenum cap) { (void)cap; return 0; }
static void glEnable(GLenum cap) { (void)cap; }
static void glDisable(GLenum cap) { (void)cap; }
static void glGenFramebuffers(GLsizei n, GLuint *fbos)
{
   (void)n;
   fbos[0] = 1;
}
static void glBindFramebuffer(GLenum target, GLuint fbo)
{
   (void)target;
   (void)fbo;
}
static void glFramebufferTexture2D(GLenum target, GLenum att,
      GLenum textarget, GLuint tex, GLint level)
{
   (void)target;
   (void)att;
   (void)textarget;
   (void)level;
   if (!tex)
      return;
   if (tex >= RUNTIME_TEX(0, 0)
         && tex <= RUNTIME_TEX(OPENXR_PROJECTION_SLOT, 1))
      runtime_attaches++;
   else
      own_attaches++;
}
static void glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
   (void)x;
   (void)y;
   (void)w;
   (void)h;
}
static void glScissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
   scissors++;
   last_scissor_pos  = VIDEO_POS_PACK(x, y);
   last_scissor_dims = VIDEO_SCALE_PACK(w, h);
}
static void glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
   (void)r;
   (void)g;
   (void)b;
   (void)a;
}
static void glClear(GLbitfield mask) { (void)mask; clears++; }
static void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
   (void)r; (void)g; (void)b; (void)a;
}
static void gl3_filter_chain_set_scissor(gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp)
{
   (void)chain;
   if (vp)
   {
      scissors++;
      last_scissor_pos  = vp->pos;
      last_scissor_dims = vp->dims;
   }
}
static void gl3_views_compose_draw(gl3_t *gl, GLuint target,
      const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up,
      const struct gl3_viewport *vp, const struct gl3_viewport *cut,
      const float *mvp, bool smooth, const float *compose)
{
   (void)gl; (void)target; (void)src; (void)v; (void)bottom_up;
   (void)vp; (void)cut; (void)mvp; (void)smooth; (void)compose;
   quads_drawn++;
}
static void gl3_stock_rect_draw(gl3_t *gl,
      const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up,
      const struct gl3_viewport *vp, const struct gl3_viewport *cut,
      const float *mvp, bool smooth)
{
   (void)gl; (void)src; (void)v; (void)bottom_up;
   (void)vp; (void)cut; (void)mvp; (void)smooth;
   quads_drawn++;
}
static void glGenSamplers(GLsizei n, GLuint *samplers)
{
   (void)n;
   samplers[0] = 1;
   samplers[1] = 2;
}
static void glSamplerParameteri(GLuint sampler, GLenum pname, GLint param)
{
   (void)sampler;
   (void)pname;
   (void)param;
}
static void glBindSampler(GLuint unit, GLuint sampler)
{
   (void)unit;
   (void)sampler;
}
static void glActiveTexture(GLenum unit) { (void)unit; }
static void glBindTexture(GLenum target, GLuint tex)
{
   (void)target;
   if (tex)
      tex_binds++;
}
static void gl3_draw_textured_quad(gl3_t *gl, GLuint prog,
      const struct gl3_buffer_locations *loc, const float *mvp,
      float alpha)
{
   (void)gl;
   (void)prog;
   (void)loc;
   (void)mvp;
   (void)alpha;
   quads_drawn++;
}

static void gl3_filter_chain_set_input_texture(gl3_filter_chain_t *chain,
      const struct gl3_filter_chain_texture *in)
{
   (void)chain;
   last_input = *in;
}
static void gl3_filter_chain_build_offscreen_passes(
      gl3_filter_chain_t *chain, const struct gl3_viewport *vp)
{
   (void)chain;
   offscreen_passes++;
   last_offscreen_pos  = vp->pos;
   last_offscreen_dims = vp->dims;
}
/* A picture's name in the pool is its own plus 0x1000 */
static GLuint gl_media_pool_resolve(gl_media_pool_t *list, GLuint handle)
{
   (void)list;
   return handle + 0x1000u;
}
static bool gl3_filter_chain_replay_ready(const gl3_filter_chain_t *chain)
{
   (void)chain;
   return chain_drawn;
}
static void gl3_filter_chain_build_viewport_pass_replay(
      gl3_filter_chain_t *chain, const struct gl3_viewport *vp,
      const float *mvp)
{
   (void)chain;
   (void)mvp;
   replays++;
   last_pass_dims = vp->dims;
   last_pass_pos  = vp->pos;
}
static void gl3_filter_chain_build_viewport_pass(gl3_filter_chain_t *chain,
      const struct gl3_viewport *vp, const float *mvp)
{
   (void)chain;
   (void)mvp;
   viewport_passes++;
   last_pass_dims = vp->dims;
   last_pass_pos  = vp->pos;
}
static void gl3_filter_chain_build_viewport_pass_again(
      gl3_filter_chain_t *chain, const struct gl3_viewport *vp,
      const float *mvp)
{
   (void)chain;
   (void)mvp;
   agains++;
   last_pass_dims = vp->dims;
   last_pass_pos  = vp->pos;
}
static void gl3_filter_chain_end_frame(gl3_filter_chain_t *chain)
{
   (void)chain;
   frames_ended++;
}

/* Shaders on and a main preset loaded: only None screens draw stock */
static bool gl3_xr_stock(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   (void)gl;
   (void)video_info;
   return false;
}
static unsigned gl3_xr_stock_screens(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   (void)gl;
   return video_info->views.unshaded;
}
static void gl3_xr_plan(gl3_t *gl, const video_frame_info_t *video_info,
      bool views, bool eyes, unsigned frame_dims, unsigned src_dims,
      unsigned ui_dims)
{
   (void)views;
   (void)eyes;
   (void)frame_dims;
   (void)src_dims;
   (void)ui_dims;
   gl->xr.set     = planned;
   gl->xr.nearest = video_info->views.nearest;
}
static void gl3_xr_forget(gl3_t *gl, unsigned s, bool yield)
{
   (void)yield;
   gl->xr.shown[s].published = false;
}
static unsigned gl3_xr_eye_screens(const video_frame_info_t *video_info)
{
   (void)video_info;
   return 0;
}
unsigned gl_openxr_slot_refused(gl_openxr_t *xr, unsigned slot)
{
   (void)xr;
   (void)slot;
   return 0;
}
static bool target_ok = true;
bool gl_openxr_slot_target(gl_openxr_t *xr, unsigned slot,
      unsigned dims, unsigned layers, uint32_t textures[2])
{
   (void)xr;
   (void)dims;
   (void)layers;
   textures[0] = RUNTIME_TEX(slot, 0);
   textures[1] = RUNTIME_TEX(slot, 1);
   return target_ok;
}
void gl_openxr_slot_publish(gl_openxr_t *xr, unsigned slot,
      const video_xr_quad_set_t *quads, const void *projection)
{
   (void)xr;
   (void)quads;
   (void)projection;
   published[slot]++;
}
void gl_openxr_slot_forget(gl_openxr_t *xr, unsigned slot)
{
   (void)xr;
   (void)slot;
}
static void gl3_picture_draw(gl3_t *gl, GLuint target, uintptr_t image_tex,
      unsigned image_dims, const struct gl3_viewport *vp,
      const struct gl3_viewport *sc, bool blend, bool nearest, unsigned turn)
{
   pictures++;
   last_picture      = image_tex;
   last_picture_dims = image_dims;
   last_picture_pos  = vp->pos;
   last_picture_size = vp->dims;
   picture_nearest   = nearest;
   /* Into the runtime's texture, whole in its rect, opaque and never
    * turned with a screen layout */
   if (     target != gl->xr.fbo || blend || turn
         || sc->pos != vp->pos || sc->dims != vp->dims)
      picture_solid = false;
}
/* A picture through its chain: a first final pass, or "again" once the
 * screen's was drawn this frame, as the real one */
static void gl3_views_draw_image(gl3_t *gl,
      const struct gl3_views_draw *d, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, gl3_filter_chain_t *fc)
{
   (void)nearest;
   if (     !fc || d->target != gl->xr.fbo || d->video_info->views.num_views
         != frame_map.num_views || cut->pos != dst->pos
         || cut->dims != dst->dims)
      picture_target_ok = false;
   picture_target_height = d->target_height;
   last_picture_screen   = screen;
   last_picture_chain    = fc;
   last_picture_dst      = *dst;
   if (gl->views.image_drawn & (1u << screen))
      picture_agains++;
   else
      picture_passes++;
   gl->views.image_drawn |= 1u << screen;
}
static void gl3_xr_copy_ui(gl3_t *gl, unsigned s, GLuint tex,
      unsigned ui_dims)
{
   (void)gl;
   (void)s;
   (void)tex;
   (void)ui_dims;
}
unsigned gl_openxr_eye_dims(const gl_openxr_t *xr)
{
   (void)xr;
   return eye_dims;
}
void gl_openxr_projection(gl_openxr_t *xr, unsigned width,
      unsigned height, openxr_projection_t *out)
{
   (void)xr;
   out->width  = width;
   out->height = height;
}

#include "driver_code.inc"

#define CHECK(cond) do { if (!(cond)) { \
   printf("FAIL line %u: %s\n", (unsigned)__LINE__, #cond); \
   failures++; } } while (0)

/* Any chain: the pass steps are stubbed. */
#define FRAME_CHAIN ((gl3_filter_chain_t*)(uintptr_t)1)
#define IMAGE_CHAIN ((gl3_filter_chain_t*)(uintptr_t)2)

/* @screens screens drawn whole, no menu. */
static void plan(unsigned dims, unsigned screens, float x)
{
   unsigned s;
   memset(&planned, 0, sizeof(planned));
   for (s = 0; s < screens; s++)
   {
      planned.slots[s].dims         = dims;
      planned.slots[s].layers       = 1;
      planned.slots[s].view[0]      = -1;
      planned.quads[s].slot         = s;
      planned.quads[s].pose.position.x = x;
   }
   planned.num_quads = screens;
}

/* @chains: each view's, for a plan that draws views. */
static void draw_views(gl3_t *gl, bool new_frame, gl3_filter_chain_t **chains)
{
   video_frame_info_t info;
   struct gl3_filter_chain_texture frame;
   memset(&info, 0, sizeof(info));
   memset(&frame, 0, sizeof(frame));
   info.views  = frame_map;
   frame.image = 0x10;
   frame.dims  = VIDEO_SCALE_PACK(64, 32);
   info.frame_repeat = !new_frame;
   gl3_xr_draw(gl, &info, new_frame, true, false, chains, FRAME_CHAIN, NULL,
         &frame, frame.dims, 0);
}

static void draw(gl3_t *gl, bool new_frame)
{
   draw_views(gl, new_frame, NULL);
}

/* View @view over slot 0's bottom right quarter each way. */
static void plan_inset(int view)
{
   video_xr_inset_t *in = &planned.insets[planned.num_insets++];
   in->rect.x  = 0.75;
   in->rect.y  = 0.75;
   in->rect.w  = 0.25;
   in->rect.h  = 0.25;
   in->view[0] = view;
   in->view[1] = (planned.slots[0].layers > 1) ? view : -1;
   in->slot    = 0;
   in->screen  = 1;
}

static void reset(gl3_t *gl)
{
   memset(gl, 0, sizeof(*gl));
   offscreen_passes = viewport_passes = replays = agains = 0;
   frames_ended = last_pass_dims = last_pass_pos = 0;
   scissors = last_scissor_pos = last_scissor_dims = 0;
   chain_drawn = target_ok = true;
   runtime_attaches = own_attaches = clears = 0;
   tex_binds = quads_drawn = 0;
   eye_dims = VIDEO_SCALE_PACK(64, 32);
   memset(published, 0, sizeof(published));
   memset(&frame_map, 0, sizeof(frame_map));
   pictures = last_picture_dims = last_picture_pos = last_picture_size = 0;
   last_picture  = 0;
   picture_solid = true;
   picture_nearest = false;
   memset(&last_input, 0, sizeof(last_input));
   last_offscreen_pos = last_offscreen_dims = 0;
   picture_passes = picture_agains = picture_target_height = 0;
   last_picture_screen = 0;
   last_picture_chain  = NULL;
   memset(&last_picture_dst, 0, sizeof(last_picture_dst));
   picture_target_ok   = true;
}

/* A new frame: each screen straight into the runtime's texture, one
 * final pass each, and the chain's frame ended. */
static void test_direct(void)
{
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 2, 0.0f);
   draw(&gl, true);
   CHECK(offscreen_passes == 2 && viewport_passes == 2);
   CHECK(frames_ended == 2 && replays == 0);
   CHECK(runtime_attaches == 2 && own_attaches == 0);
   CHECK(published[0] == 1 && published[1] == 1);
}

/* A repeat of what was shown draws nothing. */
static void test_repeat_same(void)
{
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 1, 0.0f);
   draw(&gl, true);
   viewport_passes = frames_ended = runtime_attaches = 0;
   draw(&gl, false);
   CHECK(viewport_passes == 0 && replays == 0 && frames_ended == 0);
   CHECK(published[0] == 1);
}

/* Resized or moved while paused: the last frame's final pass replayed
 * at the new size straight into the runtime's texture. No other pass
 * runs and no frame ends, so shader feedback and history stay where
 * that frame left them. */
static void test_repeat_changed(void)
{
   gl3_t gl;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   reset(&gl);
   plan(dims, 1, 0.0f);
   draw(&gl, true);
   offscreen_passes = viewport_passes = frames_ended = 0;
   runtime_attaches = own_attaches = 0;
   plan(changed, 1, 0.0f);
   draw(&gl, false);
   CHECK(replays == 1 && offscreen_passes == 0 && viewport_passes == 0);
   CHECK(frames_ended == 0 && last_pass_dims == changed);
   CHECK(runtime_attaches == 1 && own_attaches == 0);
   replays = 0;
   plan(changed, 1, 0.5f);
   draw(&gl, false);
   CHECK(replays == 1 && offscreen_passes == 0 && frames_ended == 0);
   CHECK(published[0] == 3);
}

/* A slot whose texture missed a new frame - none to draw into, or its
 * screen hidden - runs its chains again, once, on the repeat that shows
 * it. */
static void test_repeat_missed(void)
{
   gl3_t gl;
   unsigned hidden;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   for (hidden = 0; hidden < 2; hidden++)
   {
      reset(&gl);
      plan(dims, 1, 0.0f);
      draw(&gl, true);
      if (hidden)
         planned.slots[0].dims = 0;
      else
         target_ok = false;
      draw(&gl, true);
      CHECK(offscreen_passes == 1 && published[0] == 1);
      planned.slots[0].dims = dims;
      target_ok             = false;
      draw(&gl, false);
      CHECK(offscreen_passes == 1 && published[0] == 1);
      target_ok = true;
      draw(&gl, false);
      CHECK(offscreen_passes == 2 && viewport_passes == 2 && replays == 0);
      CHECK(published[0] == 2);
      draw(&gl, false);
      CHECK(offscreen_passes == 2 && published[0] == 2);
   }
}

/* A repeat draws a slot again when its screen's Shader or Filter, or an
 * inset's, changed over a pause, and only that slot: slots 0 and 2, with
 * screen 1 an inset over slot 0. */
static void test_repeat_choice(void)
{
   static const unsigned unshaded[] = { 0x0, 0x0, 0x2, 0x2, 0x6 };
   static const unsigned nearest[]  = { 0x0, 0x4, 0x4, 0x4, 0x4 };
   static const unsigned shown0[]   = { 1, 1, 2, 2, 2 };
   static const unsigned shown2[]   = { 1, 2, 2, 2, 3 };
   unsigned i;
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 3, 0.0f);
   planned.slots[1].dims = 0;
   plan_inset(-1);
   draw(&gl, true);
   for (i = 0; i < 5; i++)
   {
      frame_map.unshaded = unshaded[i];
      frame_map.nearest  = nearest[i];
      draw(&gl, false);
      CHECK(published[0] == shown0[i] && published[2] == shown2[i]);
   }
}

/* A repeat draws a slot again when its screen's own or image chain, or
 * an inset's, became ready or went over a pause: slots 0 and 2, with
 * screen 0 a file's and image screen 1 an inset over slot 0. */
static void test_repeat_chained(void)
{
   static const unsigned chained[] = { 0x0, 0x1, 0x1, 0x0, 0x2, 0x0 };
   static const unsigned shown0[]  = { 1, 2, 2, 3, 4, 5 };
   unsigned i;
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 3, 0.0f);
   planned.slots[1].dims = 0;
   plan_inset(-1);
   frame_map.own   = 0x1;
   frame_map.image = 0x2;
   draw(&gl, true);
   for (i = 0; i < 6; i++)
   {
      gl.xr.chained = chained[i];
      draw(&gl, false);
      CHECK(published[0] == shown0[i] && published[2] == 1);
   }
}

/* A chain with no frame drawn since it was built has nothing to replay:
 * its passes run, and no frame ends. */
static void test_repeat_unready(void)
{
   gl3_t gl;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   reset(&gl);
   plan(dims, 1, 0.0f);
   draw(&gl, true);
   offscreen_passes = viewport_passes = frames_ended = 0;
   chain_drawn = false;
   plan(changed, 1, 0.0f);
   draw(&gl, false);
   CHECK(offscreen_passes == 1 && viewport_passes == 1);
   CHECK(replays == 0 && frames_ended == 0);
}

/* A blank screen's texture is cleared: no pass runs and no frame ends.
 * Going blank on a repeat clears it then, with no replay. */
static void test_blank(void)
{
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 2, 0.0f);
   planned.slots[1].blank = true;
   draw(&gl, true);
   CHECK(offscreen_passes == 1 && viewport_passes == 1);
   CHECK(frames_ended == 1 && replays == 0);
   CHECK(runtime_attaches == 2 && clears == 2);
   CHECK(published[0] == 1 && published[1] == 1);
   viewport_passes = clears = 0;
   planned.slots[0].blank = true;
   draw(&gl, false);
   CHECK(replays == 0 && viewport_passes == 0 && frames_ended == 1);
   CHECK(clears == 1 && published[0] == 2 && published[1] == 1);
}

/* The tracked eyes wait for their views' copies and are drawn from
 * them. A blank screen's are cleared with nothing read, and wait for no
 * copy: none is made. */
static void test_projection_blank(void)
{
   gl3_t gl;
   video_frame_info_t info;
   const unsigned s = OPENXR_PROJECTION_SLOT;
   reset(&gl);
   memset(&info, 0, sizeof(info));
   info.views.num_views       = 2;
   info.views.views[0].screen = 1;
   info.views.views[0].width  = 64;
   info.views.views[0].height = 32;
   info.views.views[1]        = info.views.views[0];
   info.headset_eye[0]        = 0;
   info.headset_eye[1]        = 1;
   gl.views.tex[0]            = 0x20;
   gl.views.tex[1]            = 0x21;
   gl.views.copied            = 0x1;
   CHECK(!gl3_xr_draw_projection(&gl, &info));
   CHECK(clears == 0 && published[s] == 0);
   gl.views.copied            = 0x3;
   CHECK(gl3_xr_draw_projection(&gl, &info));
   CHECK(clears == 2 && quads_drawn == 2 && tex_binds == 2);
   CHECK(runtime_attaches == 2 && published[s] == 1);

   reset(&gl);
   info.views.blank           = 1u << 1;
   CHECK(gl3_xr_eye_views(&info) == 0);
   CHECK(gl3_xr_draw_projection(&gl, &info));
   CHECK(clears == 2 && quads_drawn == 0 && tex_binds == 0);
   CHECK(runtime_attaches == 2 && published[s] == 1 && gl.xr.proj_shown);
}

/* An inset is drawn into its base's texture after it, by its view's
 * chain at its rect, which is given from the top and drawn from the
 * bottom; its frame ends too. One with a zero rect is not drawn. */
static void test_inset(void)
{
   gl3_t gl;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = FRAME_CHAIN;
   reset(&gl);
   plan(dims, 1, 0.0f);
   plan_inset(1);
   draw_views(&gl, true, chains);
   CHECK(offscreen_passes == 2 && viewport_passes == 2 && agains == 0);
   CHECK(frames_ended == 2 && replays == 0);
   CHECK(runtime_attaches == 1 && own_attaches == 0 && clears == 1);
   CHECK(last_pass_pos == VIDEO_POS_PACK(48, 0));
   CHECK(last_pass_dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(published[0] == 1);

   reset(&gl);
   plan(dims, 1, 0.0f);
   plan_inset(1);
   planned.insets[0].rect.w = 0.0;
   draw_views(&gl, true, chains);
   CHECK(offscreen_passes == 1 && viewport_passes == 1);
   CHECK(frames_ended == 1 && last_pass_dims == dims && clears == 1);
}

/* A blank inset's rect is cleared, and no pass runs for it. */
static void test_inset_blank(void)
{
   gl3_t gl;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = FRAME_CHAIN;
   reset(&gl);
   plan(dims, 1, 0.0f);
   plan_inset(1);
   planned.insets[0].blank = true;
   draw_views(&gl, true, chains);
   CHECK(offscreen_passes == 1 && viewport_passes == 1 && frames_ended == 1);
   CHECK(clears == 2 && scissors == 1);
   CHECK(last_scissor_pos == VIDEO_POS_PACK(48, 0));
   CHECK(last_scissor_dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(last_pass_dims == dims);
}

/* A repeat draws a slot again when its insets changed, and only then:
 * the base and the inset replay. */
static void test_inset_repeat(void)
{
   gl3_t gl;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = FRAME_CHAIN;
   reset(&gl);
   plan(dims, 2, 0.0f);
   plan_inset(1);
   draw_views(&gl, true, chains);
   offscreen_passes = viewport_passes = frames_ended = 0;
   draw_views(&gl, false, chains);
   CHECK(viewport_passes == 0 && replays == 0 && published[0] == 1);
   planned.insets[0].rect.x = 0.0;
   draw_views(&gl, false, chains);
   CHECK(replays == 2 && offscreen_passes == 0 && viewport_passes == 0);
   CHECK(frames_ended == 0 && last_pass_pos == VIDEO_POS_PACK(0, 0));
   CHECK(published[0] == 2 && published[1] == 1);
   /* Gone: the base alone again. */
   replays = 0;
   planned.num_insets = 0;
   draw_views(&gl, false, chains);
   CHECK(replays == 1 && published[0] == 3 && published[1] == 1);
}

/* A view over a stereo base is in both layers: its passes run and its
 * frame ends once, and the second layer draws its final pass again. */
static void test_inset_stereo(void)
{
   gl3_t gl;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[0] = chains[1] = chains[2] = FRAME_CHAIN;
   reset(&gl);
   plan(dims, 1, 0.0f);
   planned.slots[0].layers  = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   plan_inset(2);
   draw_views(&gl, true, chains);
   CHECK(offscreen_passes == 3 && viewport_passes == 3 && agains == 1);
   CHECK(frames_ended == 3 && replays == 0);
   CHECK(runtime_attaches == 2 && clears == 2);
   CHECK(last_pass_dims == VIDEO_SCALE_PACK(16, 8));
}

/* An image screen's slot is cleared and its picture drawn whole, with
 * no chain: not the whole frame. One not landed is only cleared. */
static void test_image(void)
{
   gl3_t gl;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   reset(&gl);
   plan(dims, 1, 0.0f);
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = 77;
   frame_map.image_dims[0]    = VIDEO_SCALE_PACK(48, 32);
   draw(&gl, true);
   CHECK(offscreen_passes == 0 && viewport_passes == 0 && frames_ended == 0);
   CHECK(clears == 1 && pictures == 1 && picture_solid);
   CHECK(last_picture == 77 && last_picture_dims == VIDEO_SCALE_PACK(48, 32));
   CHECK(last_picture_pos == 0 && last_picture_size == dims);
   CHECK(published[0] == 1 && !picture_nearest);

   /* Sampled as its screen's Filter says */
   reset(&gl);
   plan(dims, 1, 0.0f);
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = 77;
   frame_map.nearest          = 0x1;
   draw(&gl, true);
   CHECK(pictures == 1 && picture_nearest);

   reset(&gl);
   plan(dims, 1, 0.0f);
   planned.slots[0].image = true;
   draw(&gl, true);
   CHECK(offscreen_passes == 0 && viewport_passes == 0);
   CHECK(clears == 1 && pictures == 0 && published[0] == 1);
}

/* An image inset's picture is drawn into its rect, with no chain; one
 * not landed leaves the base there, and a blank one is cleared. */
static void test_image_inset(void)
{
   gl3_t gl;
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   for (i = 0; i < 3; i++)
   {
      reset(&gl);
      plan(dims, 1, 0.0f);
      plan_inset(-1);
      planned.insets[0].screen    = 2;
      planned.insets[0].image     = true;
      planned.insets[0].image_tex = (i == 1) ? 0 : 77;
      planned.insets[0].blank     = (i == 2);
      frame_map.image_dims[2]     = VIDEO_SCALE_PACK(48, 32);
      draw(&gl, true);
      CHECK(offscreen_passes == 1 && viewport_passes == 1);
      CHECK(frames_ended == 1 && last_pass_dims == dims);
      CHECK(pictures == (i ? 0u : 1u) && picture_solid);
      CHECK(clears == ((i == 2) ? 2u : 1u));
   }
   reset(&gl);
   plan(dims, 1, 0.0f);
   plan_inset(-1);
   planned.insets[0].screen    = 2;
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = 77;
   frame_map.image_dims[2]     = VIDEO_SCALE_PACK(48, 32);
   draw(&gl, true);
   CHECK(last_picture == 77 && last_picture_dims == VIDEO_SCALE_PACK(48, 32));
   CHECK(last_picture_pos == VIDEO_POS_PACK(48, 0));
   CHECK(last_picture_size == VIDEO_SCALE_PACK(16, 8));
   CHECK(!picture_nearest);
   frame_map.nearest = 0x4;
   draw(&gl, true);
   CHECK(pictures == 2 && picture_nearest);
}

/* Image screen 0 in its slot, its picture 48x32 */
static void plan_image(unsigned dims)
{
   plan(dims, 1, 0.0f);
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = 77;
   frame_map.image_tex[0]     = 77;
   frame_map.image_dims[0]    = VIDEO_SCALE_PACK(48, 32);
}

/* An image screen whose chain is ready draws its picture through it, in
 * its slot and as an inset: the picture whole as its input, its passes
 * at the slot's size or the inset's rect, then its final pass there and
 * its frame ended, on a repeat too. The window's drawn bits make no
 * "again" of the headset's first pass, and are kept. Not ready, the
 * picture is drawn as before. */
static void test_image_chain(void)
{
   gl3_t gl;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   reset(&gl);
   plan_image(dims);
   gl.xr.chained        = 0x1;
   gl.xr.own.image[0]   = IMAGE_CHAIN;
   gl.views.image_drawn = 0x1;
   draw(&gl, true);
   CHECK(offscreen_passes == 1 && viewport_passes == 0);
   CHECK(last_offscreen_pos == 0 && last_offscreen_dims == dims);
   CHECK(last_input.image == 77 + 0x1000u && last_input.format == GL_RGBA8);
   CHECK(last_input.dims == VIDEO_SCALE_PACK(48, 32));
   CHECK(pictures == 0 && picture_passes == 1 && picture_agains == 0);
   CHECK(last_picture_chain == IMAGE_CHAIN && last_picture_screen == 0);
   CHECK(last_picture_dst.pos == 0 && last_picture_dst.dims == dims);
   CHECK(picture_target_ok && picture_target_height == 32);
   CHECK(frames_ended == 1 && replays == 0 && clears == 1);
   CHECK(gl.views.image_drawn == 0x1 && published[0] == 1);
   plan_image(changed);
   draw(&gl, false);
   CHECK(offscreen_passes == 2 && last_offscreen_dims == changed);
   CHECK(picture_passes == 2 && frames_ended == 2 && replays == 0);

   reset(&gl);
   plan(dims, 1, 0.0f);
   plan_inset(-1);
   planned.insets[0].screen    = 2;
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = 77;
   frame_map.image_tex[2]      = 77;
   frame_map.image_dims[2]     = VIDEO_SCALE_PACK(48, 32);
   gl.xr.chained               = 0x4;
   gl.xr.own.image[2]          = IMAGE_CHAIN;
   draw(&gl, true);
   CHECK(offscreen_passes == 2 && viewport_passes == 1 && pictures == 0);
   CHECK(last_offscreen_pos == VIDEO_POS_PACK(48, 0));
   CHECK(last_offscreen_dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(picture_passes == 1 && last_picture_screen == 2);
   CHECK(last_picture_dst.pos == VIDEO_POS_PACK(48, 24));
   CHECK(last_picture_dst.dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(picture_target_ok && frames_ended == 2);

   reset(&gl);
   plan_image(dims);
   gl.xr.own.image[0] = IMAGE_CHAIN;
   draw(&gl, true);
   CHECK(offscreen_passes == 0 && picture_passes == 0 && pictures == 1);
   CHECK(frames_ended == 0);
}

/* A two-layer image slot through its chain: its passes run once, the
 * second layer draws its final pass again, and its frame ends once. */
static void test_image_layers(void)
{
   gl3_t gl;
   reset(&gl);
   plan_image(VIDEO_SCALE_PACK(64, 32));
   planned.slots[0].layers  = 2;
   planned.slots[0].view[1] = -1;
   gl.xr.chained            = 0x1;
   gl.xr.own.image[0]       = IMAGE_CHAIN;
   draw(&gl, true);
   CHECK(offscreen_passes == 1 && runtime_attaches == 2 && clears == 2);
   CHECK(picture_passes == 1 && picture_agains == 1);
   CHECK(frames_ended == 1 && gl.views.image_drawn == 0);
}

/* Stereo right-eye view[1] preset_gen changes invalidate a paused slot
 * for both a stereo root and a stereo packed layer, and a blended stack
 * layer whose member_target is unmade skips offscreen passes and
 * end_frame. */
static void test_stack_stereo_preset_gen_and_gate(void)
{
   gl3_t gl;
   gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);

   memset(chains, 0, sizeof(chains));
   chains[0] = FRAME_CHAIN;
   chains[1] = FRAME_CHAIN;
   chains[2] = FRAME_CHAIN;
   chains[3] = FRAME_CHAIN;

   reset(&gl);
   plan(dims, 1, 0.0f);
   planned.slots[0].layers = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   planned.slots[0].stack  = true;
   planned.slots[0].rect.x = 0.0;
   planned.slots[0].rect.y = 0.0;
   planned.slots[0].rect.w = 1.0;
   planned.slots[0].rect.h = 1.0;
   planned.num_insets      = 1;
   memset(&planned.insets[0], 0, sizeof(planned.insets[0]));
   planned.insets[0].slot    = 0;
   planned.insets[0].screen  = 1;
   planned.insets[0].layer   = true;
   planned.insets[0].blend   = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   planned.insets[0].opacity = 1.0f;
   planned.insets[0].rect.x  = 0.25;
   planned.insets[0].rect.y  = 0.25;
   planned.insets[0].rect.w  = 0.5;
   planned.insets[0].rect.h  = 0.5;
   planned.insets[0].view[0] = 2;
   planned.insets[0].view[1] = 3;
   gl.xr.own.own[0]          = FRAME_CHAIN;
   gl.xr.own.own_gen[0]      = 1;
   gl.xr.own.own[1]          = FRAME_CHAIN;
   gl.xr.own.own_gen[1]      = 1;
   gl.xr.own.own[2]          = IMAGE_CHAIN;
   gl.xr.own.own_gen[2]      = 1;
   gl.xr.own.own[3]          = IMAGE_CHAIN;
   gl.xr.own.own_gen[3]      = 1;
   gl.views.member_target.made = false;

   /* Unmade member_target: blended layer 1 skips offscreen passes and end_frame;
    * stereo root views 0 and 1 still run and end once each. */
   draw_views(&gl, true, chains);
   CHECK(offscreen_passes == 2 && viewport_passes == 2 && frames_ended == 2);
   CHECK(published[0] == 1);

   /* Same paused frame stays cached. */
   draw_views(&gl, false, chains);
   CHECK(published[0] == 1);

   /* Right-eye preset_gen change on stereo root view[1] invalidates slot 0. */
   gl.xr.own.own_gen[1] = 2;
   draw_views(&gl, false, chains);
   CHECK(published[0] == 2);

   /* Right-eye preset_gen change on stereo packed layer view[1] invalidates slot 0. */
   gl.xr.own.own_gen[3] = 2;
   draw_views(&gl, false, chains);
   CHECK(published[0] == 3);

   /* Clearing right-eye own chain on view[1] also invalidates slot 0. */
   gl.xr.own.own[1] = NULL;
   draw_views(&gl, false, chains);
   CHECK(published[0] == 4);
}

static void test_member_projection(void)
{
   static const float xy[4][2] = {{1,0}, {0,1}, {-1,0}, {0,-1}};
   gl3_t gl = {0};
   video_views_placement_t p = {0};
   float expected[16], scratch[16];
   unsigned bottom, turn, i;
   video_mvp_unit(gl.mvp_no_rot.data, 0);
   video_mvp_unit(gl.mvp_no_rot_yflip.data, 1);
   for (bottom = 0; bottom < 2; bottom++)
   {
      const float *base = bottom
         ? gl.mvp_no_rot.data : gl.mvp_no_rot_yflip.data;
      CHECK(gl3_views_turn_mvp(&gl, 0, bottom) == base);
      for (turn = 0; turn < 4; turn++)
      {
         float c = xy[turn][0], s = xy[turn][1];
         const float *mvp;
         p.flags = VIDEO_VIEWS_PLACEMENT_TURN_BITS(turn);
         mvp = gl3_views_member_mvp(&gl, &p, bottom, scratch);
         CHECK(mvp == gl3_views_turn_mvp(&gl, turn + 4, bottom));
         video_mvp_affine(expected, base, c, -s, s, c, 0, 0, 1);
         for (i = 0; i < 16; i++)
            CHECK(mvp[i] == expected[i]);

         p.flags |= VIDEO_VIEWS_PLACEMENT_CUT;
         p.src.width = 0.5f;
         p.src.height = 0.25f;
         p.src.x = 0.125f;
         p.src.y = 0.125f;
         mvp = gl3_views_member_mvp(&gl, &p, bottom, scratch);
         CHECK(mvp == scratch);
         video_mvp_affine(expected, base, 2*c, -2*s, 4*s, 4*c, 0.5f, -2, 1);
         for (i = 0; i < 16; i++)
            CHECK(mvp[i] == expected[i]);
      }
   }
}

int main(void)
{
   test_member_projection();
   test_direct();
   test_repeat_same();
   test_repeat_changed();
   test_repeat_missed();
   test_repeat_choice();
   test_repeat_chained();
   test_repeat_unready();
   test_blank();
   test_projection_blank();
   test_inset();
   test_inset_blank();
   test_inset_repeat();
   test_inset_stereo();
   test_image();
   test_image_inset();
   test_image_chain();
   test_image_layers();
   test_stack_stereo_preset_gen_and_gate();
   printf("%u failed (18 GL3 headset draw cases)\n", failures);
   return failures ? 1 : 0;
}
