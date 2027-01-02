/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2019 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* Modern OpenGL driver.
 *
 * Minimum version (desktop): OpenGL   3.2+ (2009)
 * Minimum version (mobile) : OpenGLES 3.0+ (2012)
 */

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../common/hdr_readback.h"
#include "../common/gl3_defines.h"
#include "../gfx_instrument.h"
#include "../gfx_menu_mask.h"
#include "../video_frame_held.h"
#include "../common/gl_common.h"
#include "../common/gl_nvdec.h"
#include "../common/rgba16_pack.h"
#include "../common/spirv_shaders.h"
#include "../drivers_shader/slang_process.h"

#include <compat/strl.h>
#include <encodings/utf.h>
#include <gfx/gl_capabilities.h>
#include <gfx/video_frame.h>
#include <glsym/glsym.h>
#include "../common/gl_capture.h"
#include "../common/gl_record.h"
#include <string/stdstring.h>
#include <retro_math.h>
#include "../common/video_mvp.h"
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <queues/task_queue.h>
#include <rthreads/rthreads.h>
#endif

#include "../../configuration.h"
#include "../../dynamic.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif

#include "../../retroarch.h"
#include "../../verbosity.h"

/* The hardware ring's per-slot sync, handed from the core's thread to
 * the video thread by exchange so that one thread waits and deletes
 * each. A backend without pointer atomics only serves single-core
 * targets, where a plain swap is the same. */
#ifndef GL_HW_RING_SYNC_T
#if defined(RETRO_ATOMIC_HAS_PTR)
#define GL_HW_RING_SYNC_T retro_atomic_ptr_t
#define GL_HW_RING_SYNC_SWAP(p, v, out) \
   ((out) = retro_atomic_exchange_ptr((p), (v)))
#else
#define GL_HW_RING_SYNC_T void *
#define GL_HW_RING_SYNC_SWAP(p, v, out) ((out) = *(p), *(p) = (v))
#endif
#endif

#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#ifdef HAVE_THREADS
#include "../video_thread_hw.h"
#endif
#endif

#include "../font_driver.h"
#include "../../record/record_driver.h"
#ifdef HAVE_PYROWAVE
#include "../../record/drivers/record_pyrowave.h"
#include "../../record/record_pyrowave_receiver.h"
#endif

/* Headset output: the slang chains draw its screens. */
#if defined(HAVE_OPENXR_GL) && defined(HAVE_SLANG)
#define HAVE_GL3_XR
#include "../common/gl_openxr.h"
#include "../video_xr.h"
#endif

#ifdef HAVE_GLSL
#include "../drivers_shader/shader_glsl.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_media_browser.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#define GL3_SET_TEXTURE_COORDS(coords, xamt, yamt) \
   coords[2] = xamt; \
   coords[6] = xamt; \
   coords[5] = yamt; \
   coords[7] = yamt

#if defined(HAVE_SLANG)
#define GL3_DEFAULT_SHADER_TYPE RARCH_SHADER_SLANG
#elif defined(HAVE_GLSL)
#define GL3_DEFAULT_SHADER_TYPE RARCH_SHADER_GLSL
#else
#define GL3_DEFAULT_SHADER_TYPE RARCH_SHADER_NONE
#endif

/* Holds under -Os too: its reason is stack, not speed */
#if defined(__GNUC__) || defined(__clang__)
#define GL3_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define GL3_NOINLINE __declspec(noinline)
#else
#define GL3_NOINLINE
#endif

struct gl3_streamed_texture
{
   GLuint tex;
   unsigned dims;
   unsigned frame_dims;   /* the part that a frame is in */
};

/* A render target views draw into: a texture and its framebuffer */
struct gl3_views_fbo
{
   GLuint fbo;
   GLuint tex;
};

#if defined(HAVE_SLANG) && defined(HAVE_VIDEO_WINDOWS)
/* Screens in windows of their own, or placed on displays of their own
 * with the UI there too */
#define GL3_WINDOWS

/* A window of screens' own: the context's record, which stays put
 * until its destroy, and this frame's draw of it, prepared with the
 * main window's views (gl3_windows_pick()): its layout, in the slot it
 * is published from, and its views' chains, whose passes the main
 * window's run */
struct gl3_window
{
   video_window_native_t native;
   /* Anaglyph and interlaced draw both eyes into it first */
   struct gl3_views_fbo  canvas;
   video_views_target_t  canvas_target;
   video_views_layout_t *layout;
   gl3_filter_chain_t   *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t   picks;
   /* A bit a view whose chain another window, or the main one, runs */
   unsigned              shared;
   /* Image screens whose chains this window owns this frame */
   unsigned              imaged;
   bool                  blend;
   bool                  compose;
   bool                  prepared;
};
#endif

#ifdef HAVE_GLSL
#define MEDIA_GEN_FB glGenFramebuffers
#define MEDIA_DELETE_FB glDeleteFramebuffers
#define MEDIA_BIND_FB(id) glBindFramebuffer(GL_FRAMEBUFFER, id)
#define MEDIA_FB_BINDING GL_FRAMEBUFFER_BINDING
#define MEDIA_ATTACH(tex) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0)
#define MEDIA_FB_COMPLETE() (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
#define gl_media_source_release gl3_media_source_release
#define gl_media_source_acquire gl3_media_source_acquire
#define gl_media_shader_retire gl3_media_shader_retire
#define gl_media_shader_references gl3_media_shader_references
#define gl_media_shader_preserve gl3_media_shader_preserve
#define gl_media_target_free gl3_media_target_free
#define gl_media_shader_free gl3_media_shader_free
#define gl_media_target_fit gl3_media_target_fit
#define gl_media_info gl3_media_info
#define gl_media_scale gl3_media_scale
#define gl_media_shader_changed gl3_media_shader_changed
#define gl_media_shader_draw gl3_media_shader_draw
#include "../common/gl_media_shader.h"
#endif

#include "../common/media_history.h"
#include "../common/gl_media_pool.h"

#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
struct gl3_glsl_effect
{
   gl_glsl_effect_t glsl;
   unsigned flags;
};
#endif

#ifdef HAVE_SHADERPIPELINE
struct gl3_effect
{
   GLuint prog;
   struct gl3_buffer_locations loc;
   unsigned flags;
};
#endif

/* Render chain for non-Slang shaders only. */
struct gl3_glsl_chain
{
   const shader_backend_t *shader;
   void *shader_data;
   unsigned num_fbo_passes;
   unsigned num_prev_textures;
   GLuint fbo_feedback;
   unsigned fbo_feedback_pass;
   GLuint fbo_feedback_texture;
   GLuint fbo[GFX_MAX_SHADERS];
   GLuint fbo_texture[GFX_MAX_SHADERS];
   struct video_fbo_rect fbo_rect[GFX_MAX_SHADERS];
   struct gfx_fbo_scale fbo_scale[GFX_MAX_SHADERS];
   struct video_tex_info tex_info;
   struct video_tex_info prev_info[GFX_MAX_TEXTURES];
   struct video_coords coords;
   const float *vertex_ptr;
   bool active;
   bool mipmap_active;
   bool fp_fbo_supported;
   bool srgb_fbo_supported;
   bool force_srgb_disable;
};

typedef struct gl3
{
   gl_media_pool_t *media_pool;
#ifdef HAVE_GLSL
   gl_media_shader_t *media_legacy_shader;
#endif
#if defined(HAVE_GLSL) || defined(HAVE_SLANG)
   uintptr_t media_last_texture;
#endif
#ifdef HAVE_SLANG
   gfx_media_history_t media_history;
   uintptr_t media_history_texture;
   uintptr_t media_borrow_texture;
   GLint media_borrow_format;
   bool media_borrow_single_level;
#endif
#ifdef HAVE_GL_MENU_BLOOM
   gl_menu_bloom_t *menu_bloom;
#endif
   /* Put back after a draw with states of its own, without asking GL:
    * the framebuffer the UI is drawn into, and whether the menu has
    * blending and the scissor test on */
   GLint ui_fbo;
   bool ui_blend;
   bool ui_scissor;
   GLint max_texture_size; /* GL_MAX_TEXTURE_SIZE; 0 until asked */
   const gfx_ctx_driver_t *ctx_driver;
#ifdef HAVE_RECORD_PYROWAVE_GL
   retro_atomic_int_t pyrowave_format;
#endif
   void *ctx_data;
   /* The frame's swap: how long it took, and whether it was one that
    * waits for the vertical blank (a swap interval set). For
    * gl3_get_last_present_wait(). */
   retro_time_t present_wait;
   bool present_vsynced;
   gl3_filter_chain_t *filter_chain;
   gl3_filter_chain_t *filter_chain_default;
#if defined(HAVE_MENU) && defined(HAVE_SLANG)
   char *preview_path;
   gl3_filter_chain_t *preview_chain;
#endif
   gl3_filter_chain_t *media_shader_chain;
#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
   /* A context of the window's share group that a preset's passes are
    * built in, on a task's thread; made with the first preset */
   gfx_ctx_shared_context_t load_ctx;
   bool load_ctx_ready;
   bool load_ctx_refused;
#endif
   uint64_t media_shader_frame;
   bool media_shader_enabled;
   bool media_shader_tried;  /* media_shader_chain is made or can't be */
   bool media_shader_wanted; /* ... and media waits for a load of it */
   bool media_shader_used;   /* media was drawn since the preset is on:
                              * the next one has the chain built with it */
   /* Views: one chain per view for the preset and for the stock
    * shader, the preset they came from, and each view's copy of its
    * rectangle of the frame. count is what set_view_count last asked
    * for; copied has a bit per view whose texture holds a copy;
    * copy_failed is the frame format a blit failed for, or 0;
    * copy_image is whether glCopyImageSubData copies instead. The
    * canvas holds both eyes for anaglyph and interlaced, the UI layer
    * the UI drawn once for both eyes. */
   struct
   {
      video_views_chains_t chains;
      GLuint tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned tex_dims[RETRO_VIDEO_VIEWS_MAX];
      GLenum tex_format[RETRO_VIDEO_VIEWS_MAX];
      bool tex_swizzle[RETRO_VIDEO_VIEWS_MAX];
      GLuint read_fbo;
      GLuint draw_fbo;
      struct gl3_views_fbo canvas;
      struct gl3_views_fbo stack_canvas;
      struct gl3_views_fbo member;
      struct gl3_views_fbo ui;
      video_views_target_t canvas_target;
      video_views_target_t stack_target;
      video_views_target_t member_target;
      video_views_target_t ui_target;
      video_views_ui_dims_t saved;
      char preset[PATH_MAX_LENGTH];
      /* What the parse read of it, for the chains made with it */
      void *files;
      unsigned copied;
      unsigned compose_output_dims;
      GLenum copy_failed;
      /* Whether views may be drawn, for get_flags on the main thread:
       * the scRGB fallback clears scrgb.active mid-frame. */
      retro_atomic_int_t allowed;
      /* Whether a map is drawn whole: the last frame's, or with none
       * whether one would be. For get_flags on the main thread. */
      retro_atomic_int_t fallback;
      bool stock_failed;
      /* The stereo blend programs were asked for. */
      bool blend_tried;
      /* Views have been drawn straight from the frame, and their
       * presets have read it where it lies. */
      bool direct_seen;
      bool in_place_seen;
      bool written_seen;
      bool active;
      /* Drawing into the UI layer. */
      bool ui_pass;
      bool copy_image;
      /* gl3_views_alpha's blend is on, and stock rects keep it. */
      bool alpha_blend;
      bool compose_failed;
      /* Screens' own chains built and not yet taken, and the wants */
      video_views_own_t own;
      /* Image screens drawn through their chains this frame */
      unsigned image_drawn;
   } views;
#ifdef GL3_WINDOWS
   /* The screens' own windows, by window id; [0] is the main window
    * and stays unused */
   struct
   {
      struct gl3_window    win[RETRO_VIDEO_VIEWS_MAX];
      const char          *ui_msg;
      video_windows_held_t held;
      /* The UI layers drawn at another size than they were laid out
       * at: in a window that is not their size, or over the main
       * window when theirs can't draw */
      struct gl3_views_fbo ui;
      video_views_target_t ui_target;
      /* This frame's UI layers for another window, VIDEO_WINDOW_UI_BIT()s,
       * the size they were laid out at, and the window they go to until
       * it draws them; 0 while it can't */
      unsigned             ui_layers;
      unsigned             ui_dims;
      unsigned             ui_window;
   } windows;
#endif
#ifdef HAVE_GL3_XR
   /* Headset output: the host, and the headset's own chains, one per
    * view and one for the whole frame, drawn from the views' copies, as
    * views.chains and views.stock are the window's: every headset image
    * is its chain's first draw at the image's size. */
   struct
   {
      gl_openxr_t *host;
      gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
      gl3_filter_chain_t *stock[RETRO_VIDEO_VIEWS_MAX];
      /* The stock chains' form for a source larger than its image. */
      gl3_filter_chain_t *shrink[RETRO_VIDEO_VIEWS_MAX];
      gl3_filter_chain_t *frame_chain;
      gl3_filter_chain_t *frame_stock;
      gl3_filter_chain_t *frame_shrink;
      /* Screens' own chains and image screens' chains of the headset's
       * own, read whole, kept while its last plan placed their views
       * and screens; chained: the screens they draw this frame */
      video_views_chains_t own;
      unsigned own_want_since[RETRO_VIDEO_VIEWS_MAX];
      unsigned image_want_since[RETRO_VIDEO_SCREENS_MAX];
      unsigned placed;
      unsigned images_placed;
      unsigned chained;
      video_xr_quad_set_t set;
      /* Each slot as it was last published: a repeat draws a slot again
       * only when its quads moved or its insets changed. */
      struct
      {
         video_xr_slot_t info;
         video_xr_quad_t quads[4];
         video_xr_inset_t insets[RETRO_VIDEO_VIEWS_MAX];
         unsigned num_quads;
         unsigned num_insets;
         /* stock_screens, nearest and preset generations as it was drawn */
         unsigned stock_screens;
         unsigned nearest;
         const void *main_chain;
         uint32_t preset_gen[RETRO_VIDEO_SCREENS_MAX][2];
         bool published;
      } shown[VIDEO_XR_MAX_SLOTS];
      /* The screens' slots whose image missed a new frame: the screen
       * hidden, the headset not drawn, no target to draw into */
      unsigned stale;
      /* This frame's screens drawn by the stock chains, and sampled
       * nearest; the views whose stock[] samples nearest. */
      unsigned stock_screens;
      unsigned nearest;
      unsigned stock_nearest;
      /* The window's projection for the frame, which the headset's
       * screens are drawn with. */
      float mvp[16];
      GLuint fbo;
      unsigned recenter;
      /* The eyes' samplers, nearest and linear. */
      GLuint samplers[2];
      /* The headset paces frames, so the window presents without
       * waiting; window_interval is what the window was asked for. */
      int window_interval;
      bool paced;
      /* The headset was given a projection to show. */
      bool proj_shown;
      bool recenter_seen;
      bool hdr_warned;
      bool stock_failed;
      bool shrink_failed;
   } xr;
#endif
   GLuint *overlay_tex;
   float *overlay_vertex_coord;
   float *overlay_tex_coord;
   uint16_t *overlay_color_coord; /* UNORM16 r, g, b, a per vertex */
   GLsync fences[GL_CORE_NUM_FENCES];
   gl_record_t record;
   struct gl_capture *capture;

   video_info_t video_info;
   video_viewport_t vp;
   struct gl3_viewport filter_chain_vp;
   struct gl3_streamed_texture textures[GL_CORE_NUM_TEXTURES];

   GLuint vao;
   GLuint menu_texture;
   /* Sampled by a quad drawn with no texture: solid colour */
   GLuint white_texture;

   struct gl3_glsl_chain chain;

#ifdef HAVE_SLANG
   struct
   {
      GLuint alpha_blend;
      GLuint xmb_plastic;
      GLuint xmb_font;
      GLuint font;
#ifdef HAVE_SHADERPIPELINE
      /* The ribbon's uniform block, and the menu effects' programs,
       * cross-compiled when installed */
      GLuint ribbon_ubo;
      float effect_params[4];
      struct gl3_effect effects[16];
      unsigned effect_count;
#endif /* HAVE_SHADERPIPELINE */
      struct gl3_buffer_locations alpha_blend_loc;
      struct gl3_buffer_locations xmb_plastic_loc;
      struct gl3_buffer_locations xmb_font_loc;
      struct gl3_buffer_locations font_loc;
      /* Half-float (linear scRGB) textures under the scRGB composite:
       * alpha_blend_linear.frag, made the first time one is drawn */
      GLuint alpha_blend_linear;
      struct gl3_buffer_locations alpha_blend_linear_loc;
      bool   alpha_blend_linear_tried;
      bool   xmb_plastic_tried;
      bool   xmb_font_tried;
      /* stock_rect.frag, made the first time the stock chain would draw
       * a view or a padded frame: with its nearest and linear samplers,
       * it draws them straight from the frame's texture. */
      GLuint stock_rect;
      GLuint stock_rect_samplers[2];
      struct gl3_buffer_locations stock_rect_loc;
      bool   stock_rect_tried;
      /* A padded frame has been drawn straight from its texture. */
      bool   stock_rect_frame_seen;
      GLuint views_compose;
      struct gl3_buffer_locations views_compose_loc;
      bool   views_compose_tried;
      GLuint hdr_scrgb;
      struct gl3_buffer_locations hdr_scrgb_loc;
      /* gfx_display meshes */
      GLuint mesh;
      struct gl3_buffer_locations mesh_loc;
      GLuint music_mesh;
      struct gl3_buffer_locations music_mesh_loc;
      GLuint stereo_anaglyph;
      GLuint stereo_interlaced;
      struct gl3_buffer_locations stereo_anaglyph_loc;
      struct gl3_buffer_locations stereo_interlaced_loc;
   } pipelines;
#endif /* HAVE_SLANG */

   /* scRGB (FP16) default framebuffer support: when the context
    * advertises GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER, everything (core
    * final pass + all UI) renders into this SDR offscreen, and one
    * encode pass writes the scRGB backbuffer at the end of the
    * frame. SDR contexts leave all of this at zero and every
    * pre-existing path untouched. */
   struct
   {
      GLuint   fbo;
      GLuint   tex;
      /* Separate layer for the SDR UI (menu, overlays, widgets, OSD)
       * when the content layer is PQ. The two cannot share a target:
       * one encode pass cannot treat some pixels as Rec.2020 PQ and
       * others as sRGB-ish gamma. Mirrors the Vulkan driver, which
       * likewise composites the menu in its own HDR pass. */
      GLuint   ui_fbo;
      GLuint   ui_tex;
      unsigned dims;
      bool     active;
      /* The SDR content layer, which the menu is drawn into, is FP16:
       * always, but while recording, which reads it back each frame
       * and keeps it RGBA8 for the copy the driver makes as it is */
      bool     tex_fp16;
      /* The backbuffer is 10-bit Rec.2020 PQ, not FP16 scRGB */
      bool     pq_out;
      /* active, for get_flags on the main thread. */
      retro_atomic_int_t active_published;
      retro_atomic_int_t texture_scrgb_published;
      /* The HDR settings this frame carried (video_frame_info_t), so the
       * thread that draws never reads what the menu writes */
      float    menu_nits;
      float    paper_white_nits;
      unsigned expand_gamut;
      unsigned content_hdr_mode;
      unsigned content_hdr_mode_built;
   } scrgb;

   /* In VIDEO_SCALE_PACK's layout. */
   unsigned video_dims;
   unsigned overlays;
   unsigned version_major;
   unsigned version_minor;
   unsigned out_vp_dims;
   unsigned rotation;
   unsigned rotation_raw;
   unsigned textures_index;
   /* The software frame textures[textures_index] holds: a redraw of it
    * is drawn from there, not uploaded again. */
   video_frame_held_t frame_held;
   unsigned scratch_vbo_index;
   unsigned fence_count;
   unsigned hw_render_max_dims;
   unsigned menu_texture_dims;
   GLuint unit_quad_vbo;
   GLuint scratch_vbos[GL_CORE_NUM_VBOS];
#ifdef HAVE_GL_FRAME_MEM
   gl_vertex_ring_t *vertex_ring;
#endif
   /* gfx_display meshes kept on the GPU, by mesh id: vertices, and
    * indices where the mesh has them. GL retires a deleted buffer once
    * nothing in flight reads it, so the one drawn longest ago simply
    * gives way when all are taken. The ribbon pipelines draw from
    * here too. */
   struct
   {
      GLuint vbo;
      GLuint ibo;
      uint64_t last_frame;
      uint32_t id;
   } meshes[8];
   uint64_t mesh_frame;
   struct
   {
      GLuint vbo;
      GLsync fence;
      unsigned capacity;
      bool busy;
   } mesh_stream[3];
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
   /* The menu effects made from their GLSL, in the dialect of the
    * context, where they cannot be cross-compiled from SPIR-V: without
    * slang, or when that fails */
   struct gl3_glsl_effect glsl_effects[16];
   unsigned glsl_effect_count;
#endif
   GLuint hw_render_texture;
   GLuint hw_render_fbo;
   GLuint hw_render_rb_ds;
   /* The threaded wrapper's hardware ring: a target per slot, made in
    * the core's context beside the driver's own, which is slot 0; the
    * fence the core's thread placed after rendering into each, for the
    * frame to wait before reading it. Sync objects are shared between
    * the two contexts. */
   GLuint hw_ring_texture[3];
   GLuint hw_ring_fbo[3];
   GL_HW_RING_SYNC_T hw_ring_sync[3]; /* GL_HW_RING_SYNC_SWAP */
   void  *hw_ring_done_sync; /* taken ahead of the swap */

   float menu_texture_alpha;
   math_matrix_4x4 mvp_rotated, mvp_no_rot;
   const math_matrix_4x4 *mvp;
   math_matrix_4x4 mvp_yflip;
   math_matrix_4x4 mvp_no_rot_yflip;

   uint32_t flags;

#ifdef HAVE_GL_TEXTURE_LEND
   gl_texture_lend_t *lend;
#endif
#ifdef HAVE_GL_FRAME_MEM
   gl_frame_mem_t *frame_mem;
   gl_sw_fb_t sw_fb;
#endif
#ifdef HAVE_GL_PLANAR
   gl_planar_t planar;
#ifdef HAVE_GL_NVDEC
   gl_nvdec_t nvdec;
#endif
   /* A movie frame shown in the core frame's place: converted from
    * the media core's planes, drawn until a core frame comes */
   GLuint movie_texture;
   unsigned movie_dims;
   bool movie_pending;  /* a frame imported since the last draw */
#endif

   bool menu_texture_rgb32;
   /* What the last frame said the menu filter should be:
    * set_texture_frame() is applied by the video thread in
    * thread_update_driver_state(), and reading the setting there races
    * the menu writing it. */
   bool frame_menu_linear_filter;
   /* 1 << TEXTURE_GPU_FORMAT_BCn for each one uploadable as-is */
   uint16_t texture_bc_formats;
} gl3_t;

typedef struct gl3_video_shader_ctx_init
{
   const char *path;
   const shader_backend_t *shader;
   void *data;
   void *shader_data;
   enum rarch_shader_type shader_type;
} gl3_video_shader_ctx_init_t;

static const float gl3_vertexes_flipped[8] = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

static const float gl3_vertexes[8]         = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const float gl3_tex_coords[8]       = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

static const float gl3_colors[16]          = {
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
};

/**
 * FORWARD DECLARATIONS
 */
static void gl3_set_viewport(gl3_t *gl,
      unsigned dims,
      bool force_full,   bool allow_rotate);
#ifdef HAVE_SLANG
static void gl3_views_free_chains(gl3_t *gl, unsigned first, bool frame);
static void gl3_views_free_copies(gl3_t *gl, unsigned first);
/* What a frame's placement draws read */
struct gl3_views_draw
{
   const video_frame_info_t *video_info;
   const struct gl3_filter_chain_texture *src;
   const float *mvp;
   GLuint target;
   unsigned target_height;
   unsigned img_turn;
   bool bottom_up;
   bool compose_ready;
};

static void gl3_stock_rect_init(gl3_t *gl);
static void gl3_views_compose_init(gl3_t *gl);
static bool gl3_views_has_stack(const video_views_layout_t *layout);
static void *gl3_views_create_stock(gl3_t *gl, bool nearest);
static bool gl3_views_retire_chain(gl3_t *gl, gl3_filter_chain_t *fc);
static void gl3_views_own_free(gl3_t *gl);
static void gl3_views_sync_params(gl3_t *gl, gl3_filter_chain_t *fc);
static void gl3_views_draw_direct(gl3_t *gl,
      const struct gl3_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void gl3_views_draw_image(gl3_t *gl,
      const struct gl3_views_draw *d, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, gl3_filter_chain_t *fc);
static const float *gl3_views_turn_mvp(const gl3_t *gl, unsigned turn,
      bool bottom_up);
static void gl3_views_draw_pass(gl3_t *gl, const struct gl3_views_draw *d,
      gl3_filter_chain_t *fc, const video_views_rect_t *dst,
      const video_views_rect_t *cut, bool again);
static void gl3_views_compose(gl3_t *gl,
      const struct gl3_views_draw *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      gl3_filter_chain_t *fc, bool nearest, bool again);
static void gl3_views_alpha(gl3_t *gl, unsigned alpha);
static void gl3_views_fill(gl3_t *gl, const struct gl3_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha);
static bool gl3_views_target_make(gl3_t *gl, struct gl3_views_fbo *t,
      unsigned dims);
static bool gl3_views_target_retire(gl3_t *gl, struct gl3_views_fbo *t);
static gl3_filter_chain_t *gl3_views_image_create(gl3_t *gl, unsigned s);

/* The views compositor, with the calls below bound in */
#define VV_FN(name)                     gl3_vv_##name
#define VV_DRV                          gl3_t
#define VV_CHAIN                        gl3_filter_chain_t
#define VV_PER_SCREEN
#define VV_CREATE_STOCK(drv, n)         gl3_views_create_stock(drv, n)
#define VV_RETIRE_CHAIN(drv, c)         gl3_views_retire_chain(drv, c)
#define VV_SYNC_PARAMS(drv, c)          gl3_views_sync_params(drv, c)
#define VV_DRAW                         struct gl3_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     gl3_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       gl3_views_draw_pass(p, d, f, r, c, a)
#define VV_COMPOSE(p, d, pl, r, c, f, n, a) \
   gl3_views_compose(p, d, pl, r, c, f, n, a)
#define VV_ALPHA(p, d, a)               gl3_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             gl3_views_fill(p, d, c, a)
#define VV_IMAGE_MAP(p, d)              (&(d)->video_info->views)
#define VV_IMAGE(p, d, s, r, c, n, ch)  gl3_views_draw_image(p, d, s, r, \
      c, n, ch)
#define VV_TARGET                       struct gl3_views_fbo
#define VV_TARGET_MAKE(drv, t, dims)    gl3_views_target_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        gl3_views_target_retire(drv, t)
#define VV_ROWS_UP
#define VV_OWN_RETIRE(p, c, s, g)       gl3_views_retire_chain(p, c)
#define VV_OWN_FREE(p, c)               gl3_filter_chain_free_retired(c)
#define VV_IMAGE_CREATE(p, s, xr)       gl3_views_image_create(p, s)
#define VV_IMAGE_LATER(p)               (*(p)->views.preset \
      && (p)->filter_chain && video_driver_views_load_want())
#ifdef GL3_WINDOWS
#define VV_WINDOWS
#endif
#ifdef HAVE_GL3_XR
#define VV_XR
#endif
#include "../video_views_draw.h"

/* The image screens with a place this frame: in the main window's
 * layout, blank too, or in a screen window */
static unsigned gl3_views_images_placed(
      const video_frame_info_t *video_info)
{
#ifdef GL3_WINDOWS
   return gl3_vv_images_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return gl3_vv_own_placed(&video_info->views_layout, true);
#endif
}

/* The views of @video_info's map whose screens have a place this frame,
 * as views_placed (video_views_draw.h) has it */
static unsigned gl3_views_placed(const video_frame_info_t *video_info)
{
#ifdef GL3_WINDOWS
   return gl3_vv_views_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return gl3_vv_own_placed(&video_info->views_layout, false);
#endif
}

/* The views the screen windows' last picks wanted own chains for, as
 * windows_wanted (video_views_draw.h) has it */
static unsigned gl3_views_windows_wanted(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
#ifdef GL3_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = gl->windows.win[w].picks.wanted;
   return gl3_vv_windows_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}

/* The image screens the screen windows' last picks wanted chains for,
 * of the screens each still holds that still want one */
static unsigned gl3_views_windows_images_wanted(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
#ifdef GL3_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = gl->windows.win[w].picks.images_wanted;
   return gl3_vv_windows_images_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}
#endif
#ifdef HAVE_GL3_XR
static void gl3_xr_start(gl3_t *gl);
static void gl3_xr_free(gl3_t *gl);
static unsigned gl3_xr_stock_screens(const gl3_t *gl,
      const video_frame_info_t *video_info);
#endif
#ifdef GL3_WINDOWS
static void gl3_windows_retire_all(gl3_t *gl);
static void gl3_windows_take(gl3_t *gl);
#endif

/* Straight alpha. Into the transparent UI layer, alpha accumulates as
 * coverage, so the layer composites as the UI drawn directly would. */
static void gl3_core_write_state_reset(void)
{
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
#ifdef GL_RASTERIZER_DISCARD
   glDisable(GL_RASTERIZER_DISCARD);
#endif
#if !defined(HAVE_OPENGLES)
   glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
   glDisable(GL_COLOR_LOGIC_OP);
   glDisable(GL_FRAMEBUFFER_SRGB);
#endif
}

static void gl3_blend_alpha(const gl3_t *gl)
{
   if (gl->views.ui_pass)
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   else
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

#ifdef HAVE_SLANG
/* Views: the slang chain only, and not with HDR output or an HDR10
 * source. */
static bool gl3_views_allowed(const gl3_t *gl)
{
   return !gl->chain.active && !gl->scrgb.active
      && !gl->video_info.source_hdr10;
}

static bool gl3_views_preset_hdr(const gl3_t *gl)
{
   const struct video_shader *preset;
   int mode;
   if (     !*gl->views.preset || !gl->filter_chain
         || !(preset = gl3_filter_chain_get_preset(gl->filter_chain)))
      return false;
   mode = video_shader_get_hdr_mode(preset);
   return mode > 0 || (mode < 0 && preset->slang_final_hdr);
}

static bool gl3_views_blends_ready(const gl3_t *gl)
{
   return gl->pipelines.stock_rect
      && gl->pipelines.views_compose
      && !gl->views.compose_failed
      && !gl->video_info.source_fp16
      && !gl3_views_preset_hdr(gl);
}
#endif

/* Only the render thread inspects the actual framebuffer layout. */
static void gl3_publish_texture_formats(gl3_t *gl)
{
   retro_atomic_store_release_int(&gl->scrgb.texture_scrgb_published,
         gl->scrgb.active && (gl->video_info.source_hdr10
            ? gl->scrgb.ui_fbo != 0 : gl->scrgb.tex_fp16));
}

/* What get_flags answers on the main thread, published by the video
 * thread wherever it can change. */
static void gl3_publish_flags(gl3_t *gl)
{
   gl3_publish_texture_formats(gl);
#ifdef HAVE_RECORD_PYROWAVE_GL
   retro_atomic_store_release_int(&gl->pyrowave_format,
         gl->scrgb.active ? GL_RGBA16F : GL_RGBA8);
#endif
#ifdef HAVE_SLANG
   {
      unsigned caps = 0;
      retro_atomic_store_release_int(&gl->scrgb.active_published,
            gl->scrgb.active ? 1 : 0);
      retro_atomic_store_release_int(&gl->views.allowed,
            gl3_views_allowed(gl) ? 1 : 0);
      if (gl3_views_allowed(gl) && gl->pipelines.stock_rect)
      {
         caps = VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_ROTATION;
         if (gl3_views_blends_ready(gl))
            caps |= VIDEO_VIEWS_CAP_BLENDS;
      }
      video_driver_views_publish_caps(caps);
   }
#endif
#ifdef HAVE_GL3_XR
   /* With HDR output the headset is shown nothing: no HMD either. */
   if (gl->xr.host)
      gl_openxr_set_hidden(gl->xr.host, !gl3_views_allowed(gl));
#endif
}

#ifdef HAVE_SLANG
static void gl3_views_compose_fail(gl3_t *gl, unsigned dims)
{
   gl->views.compose_output_dims = dims;
   if (!gl->views.compose_failed)
   {
      gl->views.compose_failed = true;
      gl3_publish_flags(gl);
   }
}

static void gl3_views_compose_reset(gl3_t *gl)
{
   gl->views.compose_failed      = false;
   gl->views.compose_output_dims = 0;
   if (!gl->views.stack_target.made)
      gl->views.stack_target.dims = 0;
   if (!gl->views.member_target.made)
      gl->views.member_target.dims = 0;
}
#endif

/**
 * GL3 COMMON
 */

void gl3_framebuffer_copy(
      GLuint fb_id,
      GLuint quad_program,
      GLuint quad_vbo,
      unsigned size_width, unsigned size_height,
      GLuint image)
{
   glBindFramebuffer(GL_FRAMEBUFFER, fb_id);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_2D, image);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glViewport(0, 0, size_width, size_height);
   glClear(GL_COLOR_BUFFER_BIT);

   glUseProgram(quad_program);

   /* Draw quad */
   glDisable(GL_CULL_FACE);
   glDisable(GL_BLEND);
   glDisable(GL_DEPTH_TEST);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void *)((uintptr_t)(0)));
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void *)((uintptr_t)(2 * sizeof(float))));
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);

   glUseProgram(0);
   glBindTexture(GL_TEXTURE_2D, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* @vbo: the quad of the last call, whose @vbo_rect is that call's rect:
 * a frame has the rect of the one before it, and the quad stands. */
void gl3_framebuffer_copy_partial(
      GLuint fb_id,
      GLuint quad_program,
      GLuint vbo, float *vbo_rect,
      unsigned size_width, unsigned size_height,
      GLuint image,
      float ox, float oy, float rx, float ry)
{
   /* C89: an aggregate initializer must be constant, and the corners'
    * texture coordinates are not; they are set after declaration. */
   float quad_data[16] = {
      0.0f, 0.0f, 0.0f, 0.0f,
      1.0f, 0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 0.0f,
      1.0f, 1.0f, 0.0f, 0.0f,
   };
   quad_data[2]  = ox;
   quad_data[3]  = oy;
   quad_data[6]  = ox + rx;
   quad_data[7]  = oy;
   quad_data[10] = ox;
   quad_data[11] = oy + ry;
   quad_data[14] = ox + rx;
   quad_data[15] = oy + ry;

   glBindFramebuffer(GL_FRAMEBUFFER, fb_id);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_2D, image);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glViewport(0, 0, size_width, size_height);
   glClear(GL_COLOR_BUFFER_BIT);

   glUseProgram(quad_program);
   glDisable(GL_CULL_FACE);
   glDisable(GL_BLEND);
   glDisable(GL_DEPTH_TEST);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);

   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   if (     vbo_rect[0] != ox || vbo_rect[1] != oy
         || vbo_rect[2] != rx || vbo_rect[3] != ry)
   {
      vbo_rect[0] = ox;
      vbo_rect[1] = oy;
      vbo_rect[2] = rx;
      vbo_rect[3] = ry;
      /* All of it, which gets fresh memory and waits for no draw */
      glBufferData(GL_ARRAY_BUFFER, sizeof(quad_data), quad_data,
            GL_DYNAMIC_DRAW);
   }
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void *)((uintptr_t)(0)));
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                         (void *)((uintptr_t)(2 * sizeof(float))));
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);
   glUseProgram(0);
   glBindTexture(GL_TEXTURE_2D, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/**
 * gl3_parse_version:
 * @version : GL_VERSION string (e.g. "4.6", "OpenGL ES 3.0", "OpenGL 4.5 …")
 * @major   : pointer receiving the major version number
 * @minor   : pointer receiving the minor version number
 *
 * Returns true if both major and minor were parsed successfully.
 */
static bool gl3_parse_version(const char *version,
      unsigned *major, unsigned *minor)
{
   const char *p = version;
   unsigned val;

   if (!p)
      return false;

   /* Skip any leading non-digit prefix
    * ("OpenGL ES ", "OpenGL ", etc.) */
   while (*p && (*p < '0' || *p > '9'))
      p++;

   if (*p < '0' || *p > '9')
      return false;

   /* Parse major */
   val = 0;
   while (*p >= '0' && *p <= '9')
      val = val * 10 + (*p++ - '0');
   *major = val;

   if (*p != '.')
      return false;
   p++;

   if (*p < '0' || *p > '9')
      return false;

   /* Parse minor */
   val = 0;
   while (*p >= '0' && *p <= '9')
      val = val * 10 + (*p++ - '0');
   *minor = val;

   return true;
}

#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES)
/* Kept local rather than added to the shared glsym headers: some of these
 * tokens double as feature tests on GLES class targets, where defining them
 * unconditionally would switch on desktop only entry points. */
#ifndef GL_NUM_SHADER_BINARY_FORMATS
#define GL_NUM_SHADER_BINARY_FORMATS 0x8DF9
#endif
#ifndef GL_SHADER_BINARY_FORMATS
#define GL_SHADER_BINARY_FORMATS 0x8DF8
#endif
#ifndef GL_SHADER_BINARY_FORMAT_SPIR_V_ARB
#define GL_SHADER_BINARY_FORMAT_SPIR_V_ARB 0x9551
#endif
#ifndef GL_NUM_EXTENSIONS
#define GL_NUM_EXTENSIONS 0x821D
#endif
#endif

/**
 * gl3_spirv_binary_supported:
 *
 * Reports whether SPIR-V modules can be handed straight to the driver via
 * GL_ARB_gl_spirv, letting the slang filter chain skip cross compilation to
 * GLSL entirely. Desktop GL only; the extension is explicitly not written
 * for OpenGL ES.
 *
 * The result is latched, so this is cheap to call per shader stage. It is
 * only ever consulted while a context is current.
 *
 * Returns: true if glShaderBinary/glSpecializeShader can consume SPIR-V.
 */
#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES)
/* The user toggle, latched at init and at every set_shader - both
 * blocking wrapper commands, so the read cannot race - which is
 * exactly the "takes effect on the next preset load" promise the
 * old per-call settings read made, minus the per-call settings read
 * from the video thread's lazy pass builds. */
static bool gl3_direct_spirv_enabled;

void gl3_spirv_refresh_direct_toggle(void)
{
   settings_t *settings    = config_get_ptr();
   gl3_direct_spirv_enabled =
         settings && settings->bools.video_gl_direct_spirv;
}
#else
void gl3_spirv_refresh_direct_toggle(void) { }
#endif

bool gl3_spirv_binary_supported(void)
{
#if defined(HAVE_OPENGLES3) || defined(HAVE_OPENGLES)
   return false;
#else
   static int supported = -1;
   GLint num_formats    = 0;
   GLint num_extensions = 0;
   GLint i;
   unsigned major       = 0;
   unsigned minor       = 0;
   bool have_extension  = false;

   if (!gl3_direct_spirv_enabled)
      return false;

   if (supported >= 0)
      return supported > 0;

   supported = 0;

   /* A kill switch, for bisecting driver specific breakage without
    * having to rebuild. */
   if (getenv("RETROARCH_GL3_DISABLE_SPIRV"))
   {
      RARCH_LOG("[GLCore] SPIR-V shader ingestion disabled by environment.\n");
      return false;
   }

   if (!glShaderBinary || !(glSpecializeShader || glSpecializeShaderARB))
      return false;

   /* Core since 4.6, otherwise the extension must be advertised. */
   if (gl3_parse_version((const char*)glGetString(GL_VERSION), &major, &minor))
      have_extension = (major > 4) || (major == 4 && minor >= 6);

   if (!have_extension)
   {
      glGetIntegerv(GL_NUM_EXTENSIONS, &num_extensions);
      for (i = 0; i < num_extensions; i++)
      {
         const char *ext = (const char*)glGetStringi(GL_EXTENSIONS, i);
         if (ext && string_is_equal(ext, "GL_ARB_gl_spirv"))
         {
            have_extension = true;
            break;
         }
      }
   }

   if (!have_extension)
      return false;

   /* Advertising the extension is not quite enough: the binary format has
    * to actually be accepted by ShaderBinary. */
   glGetIntegerv(GL_NUM_SHADER_BINARY_FORMATS, &num_formats);
   if (num_formats > 0)
   {
      GLint *formats = (GLint*)calloc((size_t)num_formats, sizeof(GLint));

      if (formats)
      {
         glGetIntegerv(GL_SHADER_BINARY_FORMATS, formats);
         for (i = 0; i < num_formats; i++)
         {
            if (formats[i] == GL_SHADER_BINARY_FORMAT_SPIR_V_ARB)
            {
               supported = 1;
               break;
            }
         }
         free(formats);
      }
   }

   RARCH_LOG("[GLCore] GL_ARB_gl_spirv: %s.\n",
         supported ? "available" : "unavailable");

   return supported > 0;
#endif
}

uint32_t gl3_get_cross_compiler_target_version(void)
{
   const char *version = (const char*)glGetString(GL_VERSION);
   unsigned major      = 0;
   unsigned minor      = 0;

#ifdef HAVE_OPENGLES3
   if (!gl3_parse_version(version, &major, &minor))
      return 300;

   if (major == 2 && minor == 0)
      return 100;
#else
   if (!gl3_parse_version(version, &major, &minor))
      return 150;

   if (major == 3)
   {
      switch (minor)
      {
         case 2:
            return 150;
         case 1:
            return 140;
         case 0:
            return 130;
      }
   }
   else if (major == 2)
   {
      switch (minor)
      {
         case 1:
            return 120;
         case 0:
            return 110;
      }
   }
#endif

   return 100 * major + 10 * minor;
}

#if defined(HAVE_SLANG) || (defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL))
/* The slot whose buffers hold @mesh, uploaded the first time it is
 * drawn; -1 when they cannot be had, and the mesh is streamed */
static int gl3_mesh_slot(gl3_t *gl, const gfx_display_mesh_t *mesh)
{
   uint64_t oldest = (uint64_t)-1;
   int slot        = -1;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(gl->meshes); i++)
   {
      if (gl->meshes[i].vbo && gl->meshes[i].id == mesh->id)
         return (int)i;
      if (!gl->meshes[i].vbo)
      {
         if (slot < 0 || gl->meshes[slot].vbo)
            slot = (int)i;
      }
      else if ((slot < 0 || gl->meshes[slot].vbo)
            && gl->meshes[i].last_frame < oldest)
      {
         oldest = gl->meshes[i].last_frame;
         slot   = (int)i;
      }
   }
   if (slot < 0)
      return -1;
   if (gl->meshes[slot].vbo)
      glDeleteBuffers(1, &gl->meshes[slot].vbo);
   if (gl->meshes[slot].ibo)
      glDeleteBuffers(1, &gl->meshes[slot].ibo);
   gl->meshes[slot].vbo = 0;
   gl->meshes[slot].ibo = 0;
   gl->meshes[slot].id  = 0;

   glGenBuffers(1, &gl->meshes[slot].vbo);
   if (!gl->meshes[slot].vbo)
      return -1;
   glBindBuffer(GL_ARRAY_BUFFER, gl->meshes[slot].vbo);
   glBufferData(GL_ARRAY_BUFFER,
         (GLsizeiptr)mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t),
         mesh->vertices, GL_STATIC_DRAW);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   if (mesh->indices)
   {
      glGenBuffers(1, &gl->meshes[slot].ibo);
      if (!gl->meshes[slot].ibo)
      {
         glDeleteBuffers(1, &gl->meshes[slot].vbo);
         gl->meshes[slot].vbo = 0;
         return -1;
      }
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gl->meshes[slot].ibo);
      glBufferData(GL_ELEMENT_ARRAY_BUFFER,
            (GLsizeiptr)mesh->index_count * sizeof(uint16_t),
            mesh->indices, GL_STATIC_DRAW);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   }
   gl->meshes[slot].id = mesh->id;
   return slot;
}
#endif

#if defined(HAVE_SLANG) || defined(HAVE_OVERLAY)
static void gl3_bind_scratch_vbo(gl3_t *gl, const void *data, size_t len)
{
   if (!gl->scratch_vbos[gl->scratch_vbo_index])
      glGenBuffers(1, &gl->scratch_vbos[gl->scratch_vbo_index]);
   glBindBuffer(GL_ARRAY_BUFFER, gl->scratch_vbos[gl->scratch_vbo_index]);
   glBufferData(GL_ARRAY_BUFFER, len, data, GL_STREAM_DRAW);
   gl->scratch_vbo_index++;
   if (gl->scratch_vbo_index >= GL_CORE_NUM_VBOS)
      gl->scratch_vbo_index = 0;
}

/* The position, texture coordinates and colour of @vertices as
 * attributes 0, 1 and 2, from the ring, or else from one buffer for a
 * draw of a few quads and one each for a longer one. A colour is four
 * floats, or with @color16 four 16-bit integers. */
static void gl3_bind_coords(gl3_t *gl, const float *vertex,
      const float *tex_coord, const void *color, bool color16,
      unsigned vertices)
{
   uint8_t packed[32 * 4 * 8];
   const void *src[3];
   size_t len[3], at[3];
   GLenum color_type = color16 ? GL_UNSIGNED_SHORT : GL_FLOAT;

   src[0] = vertex;
   src[1] = tex_coord;
   src[2] = color;
   len[0] = len[1] = 2 * sizeof(float) * vertices;
   len[2] = (color16 ? 4 * sizeof(uint16_t) : 4 * sizeof(float)) * vertices;
   at[0]  = at[1]  = at[2] = 0;

#ifdef HAVE_GL_FRAME_MEM
   if (!gl_vertex_ring_put(&gl->vertex_ring, src, len, at))
#endif
   {
      if (len[0] + len[1] + len[2] > sizeof(packed))
      {
         gl3_bind_scratch_vbo(gl, src[0], len[0]);
         glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
         gl3_bind_scratch_vbo(gl, src[1], len[1]);
         glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, NULL);
         gl3_bind_scratch_vbo(gl, src[2], len[2]);
         glVertexAttribPointer(2, 4, color_type, color16, 0, NULL);
         return;
      }
      at[1] = len[0];
      at[2] = len[0] + len[1];
      memcpy(packed,         src[0], len[0]);
      memcpy(packed + at[1], src[1], len[1]);
      memcpy(packed + at[2], src[2], len[2]);
      gl3_bind_scratch_vbo(gl, packed, at[2] + len[2]);
   }
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, (void*)(uintptr_t)at[0]);
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, (void*)(uintptr_t)at[1]);
   glVertexAttribPointer(2, 4, color_type, color16, 0, (void*)(uintptr_t)at[2]);
}
#endif


/**
 * DISPLAY DRIVER
 */

static void *gfx_display_gl3_get_default_mvp(void *data)
{
   gl3_t *gl3 = (gl3_t*)data;
   if (!gl3)
      return NULL;
   return &gl3->mvp_no_rot;
}

static const float *gfx_display_gl3_get_default_vertices(void)
{
   return &gl3_vertexes[0];
}

static const float *gfx_display_gl3_get_default_tex_coords(void)
{
   return &gl3_tex_coords[0];
}

#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
/* @effect, when it is one made from GLSL */
static const struct gl3_glsl_effect *gl3_glsl_effect(const gl3_t *gl,
      const void *effect)
{
   const struct gl3_glsl_effect *fx = (const struct gl3_glsl_effect*)effect;
   if (     fx >= gl->glsl_effects
         && fx <  gl->glsl_effects + gl->glsl_effect_count)
      return fx;
   return NULL;
}

/* An effect made from GLSL, as gl2 draws one: its own program, the
 * uniforms it reads at the locations found when it was made, and the
 * mesh from its buffer - a core profile reads nothing from client
 * memory. The chain's program is put back after. */
static void gl3_draw_glsl_effect(gl3_t *gl,
      const struct gl3_glsl_effect *fx, const gfx_display_ctx_draw_t *draw)
{
   gfx_display_t *p_disp          = disp_get_ptr();
   const gl_glsl_effect_t *prg    = &fx->glsl;
   unsigned first;
   const gfx_display_mesh_t *mesh = gfx_display_effect_mesh_range(p_disp, &first);
   int slot;

   if (     prg->vertex_coord < 0 || !mesh || !draw->coords
         || (slot = gl3_mesh_slot(gl, mesh)) < 0)
      return;

   if (fx->flags & GFX_EFFECT_BLEND_ADD)
      glBlendFunc(GL_ONE, GL_ONE);
   else if (fx->flags & GFX_EFFECT_BLEND_SCREEN)
      glBlendFunc(GL_DST_COLOR, GL_ONE);
   else
      gl3_blend_alpha(gl);

   glUseProgram(prg->prog);
   if (prg->time >= 0)
      glUniform1f(prg->time, p_disp->effect_time);
   if (prg->ribbon >= 0 && (fx->flags & GFX_EFFECT_RIBBON))
   {
      const float *ribbon = gfx_display_ribbon_data(p_disp);
      if (ribbon)
         glUniform4fv(prg->ribbon, 50, ribbon);
   }
   if (prg->output_size >= 0 && !(fx->flags & GFX_EFFECT_MESH))
      glUniform2f(prg->output_size, (float)VIDEO_SCALE_W(draw->dims),
            (float)VIDEO_SCALE_H(draw->dims));

   gl->meshes[slot].last_frame = gl->mesh_frame;
   glBindBuffer(GL_ARRAY_BUFFER, gl->meshes[slot].vbo);
   glEnableVertexAttribArray(prg->vertex_coord);
   glVertexAttribPointer(prg->vertex_coord, 2, GL_FLOAT, GL_FALSE,
         sizeof(gfx_display_mesh_vertex_t), (const GLvoid*)0);
   glDrawArrays(GL_TRIANGLE_STRIP, (GLint)first, draw->coords->vertices);
   glDisableVertexAttribArray(prg->vertex_coord);
   glBindBuffer(GL_ARRAY_BUFFER, 0);

   gl3_blend_alpha(gl);
   if (gl->chain.active && gl->chain.shader)
      gl->chain.shader->use(gl, gl->chain.shader_data,
            VIDEO_SHADER_STOCK_BLEND, true);
}
#endif

static void gfx_display_gl3_draw_pipeline(
      gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data,
      unsigned video_dims)
{
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
   {
      gl3_t *gl3 = (gl3_t*)data;
      if (gl3 && draw && gl3_glsl_effect(gl3, draw->effect))
      {
         /* Drawn from the effect's mesh, at the origin, under the
          * display's own MVP: gl3_draw_glsl_effect() */
         draw->pos         = VIDEO_POS_PACK(0, 0);
         draw->matrix_data = NULL;
         draw->coords      = gfx_display_effect_coords(p_disp);
         return;
      }
   }
#endif
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_SLANG)
   {
   static struct video_coords blank_coords;
   gl3_t *gl = (gl3_t*)data;
   const struct gl3_effect *fx;
   float *params;

   if (!gl || !draw || !(fx = (const struct gl3_effect*)draw->effect))
      return;

   draw->pos                     = VIDEO_POS_PACK(0, 0);
   draw->matrix_data             = NULL;
   params = gl->pipelines.effect_params;
   if (fx->flags & GFX_EFFECT_MESH)
   {
      if (!(draw->coords = gfx_display_effect_coords(p_disp)))
         return;
      if (fx->flags & GFX_EFFECT_RIBBON)
      {
         draw->backend_data = (void*)gfx_display_ribbon_ubo(p_disp, 1.0f);
         draw->backend_data_size = 51 * 4 * sizeof(float);
         return;
      }
      params[0] = p_disp ? p_disp->effect_time : 0.0f;
      params[1] = 1.0f;
      params[2] = draw->color ? draw->color[3] : 1.0f;
      params[3] = 0.0f;
   }
   else
   {
      params[0] = (float)VIDEO_SCALE_W(video_dims);
      params[1] = (float)VIDEO_SCALE_H(video_dims);
      params[2] = p_disp ? p_disp->effect_time : 0.0f;
      params[3] = (fx->flags & GFX_EFFECT_YFLIP) ? 1.0f : 0.0f;
      draw->coords          = &blank_coords;
      blank_coords.vertices = 4;
   }
   draw->backend_data      = params;
   draw->backend_data_size = sizeof(gl->pipelines.effect_params);
   }
#endif
}


/* The names of the half-float textures loaded: linear scRGB, which the
 * HDR composite shows through the linear program rather than as SDR.
 * Loaded, drawn and deleted on the context's own thread, so the table
 * needs no lock; it grows with them, so none is ever drawn as SDR for
 * want of a place in it. */
static GLuint  *gl3_fp16_tex;
static unsigned gl3_fp16_count;
static unsigned gl3_fp16_cap;

/* Room for one more name, made before the texture is: a half-float
 * texture the set could not hold would be drawn as an SDR one, so the
 * load is refused instead */
static bool gl3_fp16_reserve(void)
{
   unsigned cap;
   GLuint *grown;
   if (gl3_fp16_count < gl3_fp16_cap)
      return true;
   cap = gl3_fp16_cap ? gl3_fp16_cap * 2 : 32;
   if (!(grown = (GLuint*)realloc(gl3_fp16_tex, cap * sizeof(*grown))))
      return false;
   gl3_fp16_tex = grown;
   gl3_fp16_cap = cap;
   return true;
}

static void gl3_fp16_remember(GLuint id)
{
   gl3_fp16_tex[gl3_fp16_count++] = id;
}

static void gl3_fp16_forget(GLuint id)
{
   unsigned i;
   for (i = 0; i < gl3_fp16_count; i++)
      if (gl3_fp16_tex[i] == id)
      {
         gl3_fp16_tex[i] = gl3_fp16_tex[--gl3_fp16_count];
         return;
      }
}

/* With the context: its names are gone with it */
static void gl3_fp16_forget_all(void)
{
   free(gl3_fp16_tex);
   gl3_fp16_tex   = NULL;
   gl3_fp16_count = 0;
   gl3_fp16_cap   = 0;
}

#if defined(HAVE_SLANG) || defined(HAVE_GLSL) || defined(HAVE_GL_PLANAR)
/* Texture metadata belongs to the context; no driver query is needed. */
static bool gl3_fp16_is(GLuint id)
{
   unsigned i;
   for (i = 0; i < gl3_fp16_count; i++)
      if (gl3_fp16_tex[i] == id)
         return true;
   return false;
}

#endif

#ifdef HAVE_SLANG
static GLuint gl3_linear_program(gl3_t *gl);
static GLuint gl3_plastic_program(gl3_t *gl);
static GLuint gl3_font_plastic_program(gl3_t *gl);
#endif

/* The program the menu's draws lean on, bound by blend_begin and again
 * after a draw with one of its own */
static void gl3_menu_program(gl3_t *gl)
{
   if (gl->chain.active)
      gl->chain.shader->use(gl, gl->chain.shader_data,
            VIDEO_SHADER_STOCK_BLEND, true);
#ifdef HAVE_SLANG
   else
      glUseProgram(gl->pipelines.alpha_blend);
#endif
}

#ifdef HAVE_GL_PLANAR
/* What the menu's draws lean on, after gl_planar_resolve_target() */
static void gl3_ui_restore(gl3_t *gl)
{
   glBindVertexArray(gl->vao);
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   if (gl->ui_blend)
      glEnable(GL_BLEND);
   if (gl->ui_scissor)
      glEnable(GL_SCISSOR_TEST);
   gl3_menu_program(gl);
}

static bool gl3_media_referenced(void *context, GLuint image);
#endif
static GLuint gl3_media_resolve_into(gl3_t *gl, GLuint texture, int into)
{
#ifdef HAVE_GL_PLANAR
   unsigned width, height;
   if (gl_planar_pending(&gl->planar, texture, &width, &height))
   {
      GLuint destination;
      if (!gl_planar_prepare_rgb(&gl->planar, texture)) return 0;
      destination = gl_media_pool_prepare_ex(&gl->media_pool, texture, width, height,
            gl3_media_referenced, gl, GL_MEDIA_POOL_SWIZZLE | GL_MEDIA_POOL_UNPACK | GL_MEDIA_POOL_MUTABLE_MIPS);
      if (!destination) return 0;
#ifdef HAVE_SLANG
      if (!gl3_filter_chain_preserve_history(gl->media_shader_chain, destination)) return 0;
#endif
#ifdef HAVE_GLSL
      if (!gl3_media_shader_preserve(gl->media_legacy_shader, destination)) return 0;
#endif
      if (!gl_planar_resolve_target(&gl->planar, texture,
               destination, into)) return 0;
      if (into >= 0)
         gl3_ui_restore(gl);
      gl_media_pool_publish(gl->media_pool, texture, destination);
   }
#endif
   (void)into;
   return gl_media_pool_resolve(gl->media_pool, texture);
}

static GLuint gl3_media_resolve(gl3_t *gl, GLuint texture)
{
   return gl3_media_resolve_into(gl, texture, -1);
}

static void gfx_display_gl3_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   video_coords_t coords;
   gl3_t *gl                 = (gl3_t*)data;
#ifdef HAVE_SLANG
   GLuint lin_prog           = 0;
#endif

   if (!gl || !draw)
      return;

   /* Default the absent streams into a local copy rather than back
    * into the caller's struct; see gfx_display_gl2_draw(). */
   coords                    = *draw->coords;

   if (!coords.vertex)
      coords.vertex                 = gfx_display_gl3_get_default_vertices();
   if (!coords.tex_coord)
      coords.tex_coord              = &gl3_tex_coords[0];
   if (!coords.color)
      coords.color                  = &gl3_colors[0];

   glViewport(VIDEO_POS_X(draw->pos), VIDEO_POS_Y(draw->pos),
         VIDEO_SCALE_W(draw->dims), VIDEO_SCALE_H(draw->dims));
#ifdef HAVE_GL_PLANAR
   if (!draw->effect && !draw->pipeline_id
         && coords.vertices == 4 && draw->texture
         && gl_planar_render(&gl->planar, (unsigned)draw->texture,
            coords.vertex, coords.tex_coord, coords.color,
            draw->matrix_data ? (const float*)draw->matrix_data : gl->mvp_no_rot.data,
            &gl->vao))
   {
      gl3_menu_program(gl);
      return;
   }
#endif


#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
   {
      const struct gl3_glsl_effect *gfx = gl3_glsl_effect(gl, draw->effect);
      if (gfx)
      {
         gl3_draw_glsl_effect(gl, gfx, draw);
         return;
      }
   }
#endif

   /* An effect draws through its own program, whatever the chain */
   if (gl->chain.active && !draw->effect)
   {
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, draw->texture
            ? gl3_media_resolve(gl, (GLuint)draw->texture) : gl->white_texture);

      if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC)
         gl->chain.shader->use(gl, gl->chain.shader_data,
               VIDEO_SHADER_XMB_PLASTIC, true);
      gl->chain.shader->set_coords(gl->chain.shader_data, &coords);
      gl->chain.shader->set_mvp(gl->chain.shader_data,
            draw->matrix_data ? (math_matrix_4x4*)draw->matrix_data
         : (math_matrix_4x4*)&gl->mvp_no_rot);

      /* Menu draws use a triangle-strip layout. */
      glDrawArrays(GL_TRIANGLE_STRIP, 0, coords.vertices);
      if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC)
         gl->chain.shader->use(gl, gl->chain.shader_data,
               VIDEO_SHADER_STOCK_BLEND, true);
   }
#ifdef HAVE_SLANG
   else
   {
      const struct
         gl3_buffer_locations
         *loc                   = NULL;
      const struct gl3_buffer_locations *stock_loc = &gl->pipelines.alpha_blend_loc;
#ifdef HAVE_SHADERPIPELINE
      const struct gl3_effect *fx = (const struct gl3_effect*)draw->effect;
#endif

      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, draw->texture
            ? gl3_media_resolve(gl, (GLuint)draw->texture) : gl->white_texture);

#ifdef HAVE_SHADERPIPELINE
      if (fx && (fx->flags & GFX_EFFECT_BLEND_ADD))
         glBlendFunc(GL_ONE, GL_ONE);
      else if (fx && (fx->flags & GFX_EFFECT_BLEND_SCREEN))
         glBlendFunc(GL_DST_COLOR, GL_ONE);
      else
#endif
         gl3_blend_alpha(gl);

      switch (draw->effect ? 1 : 0)
      {
#ifdef HAVE_SHADERPIPELINE
         case 1:
            loc = &fx->loc;
            glUseProgram(fx->prog);
            if (     (fx->flags & GFX_EFFECT_RIBBON)
                  && loc->buffer_index_ubo_vertex != GL_INVALID_INDEX)
            {
               if (!gl->pipelines.ribbon_ubo)
                  glGenBuffers(1, &gl->pipelines.ribbon_ubo);
               glBindBuffer(GL_UNIFORM_BUFFER, gl->pipelines.ribbon_ubo);
               glBufferData(GL_UNIFORM_BUFFER, draw->backend_data_size,
                     draw->backend_data, GL_STREAM_DRAW);
               glUniformBlockBinding(fx->prog, loc->buffer_index_ubo_vertex, 0);
               glBindBufferBase(GL_UNIFORM_BUFFER, 0, gl->pipelines.ribbon_ubo);
            }
            break;
#endif /* HAVE_SHADERPIPELINE */

         default:
            if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC
                  && gl3_plastic_program(gl))
            {
               glUseProgram(gl->pipelines.xmb_plastic);
               stock_loc = &gl->pipelines.xmb_plastic_loc;
               break;
            }
            /* A half-float texture is linear scRGB: under the scRGB
             * composite, through the program that inverts its encode */
            if (     gl->scrgb.active
                  && gl3_fp16_is((GLuint)draw->texture)
                  && (lin_prog = gl3_linear_program(gl)))
               glUseProgram(lin_prog);
            else
               glUseProgram(gl->pipelines.alpha_blend);
            break;
      }

      if (loc)
      {
         if (loc->flat_ubo_vertex >= 0)
            glUniform4fv(loc->flat_ubo_vertex,
                  (GLsizei)((draw->backend_data_size + 15) / 16),
                  (const GLfloat*)draw->backend_data);

         if (loc->flat_ubo_fragment >= 0)
            glUniform4fv(loc->flat_ubo_fragment,
                  (GLsizei)((draw->backend_data_size + 15) / 16),
                  (const GLfloat*)draw->backend_data);
      }
      else
      {
         const math_matrix_4x4 *mat = draw->matrix_data
                        ? (const math_matrix_4x4*)draw->matrix_data
                        : (const math_matrix_4x4*)&gl->mvp_no_rot;
         if (lin_prog)
         {
            float params[4];
            params[0] = gl->scrgb.menu_nits;
            params[1] = (float)gl->scrgb.expand_gamut;
            params[2] = params[3] = 0.0f;
            glUniform4fv(gl->pipelines.alpha_blend_linear_loc.flat_ubo_vertex,
                  4, mat->data);
            glUniform4fv(gl->pipelines.alpha_blend_linear_loc.flat_ubo_fragment,
                  1, params);
         }
         else if (stock_loc->flat_ubo_vertex >= 0)
            glUniform4fv(stock_loc->flat_ubo_vertex,
                         4, mat->data);
      }

#ifdef HAVE_SHADERPIPELINE
      /* The two ribbon shaders declare only the position attribute:
       * it is bound from the ribbon mesh's own buffer, the others are
       * left disabled. */
      if (fx && (fx->flags & GFX_EFFECT_MESH))
      {
         /* From the mesh's own buffer, its position only */
         unsigned first;
         gfx_display_t *p_disp = disp_get_ptr();
         const gfx_display_mesh_t *mesh = gfx_display_effect_mesh_range(p_disp, &first);
         int slot;
         if (mesh && (slot = gl3_mesh_slot(gl, mesh)) >= 0)
         {
            gl->meshes[slot].last_frame = gl->mesh_frame;
            glBindBuffer(GL_ARRAY_BUFFER, gl->meshes[slot].vbo);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE,
                  sizeof(gfx_display_mesh_vertex_t), (void *)(uintptr_t)0);
            glDrawArrays(GL_TRIANGLE_STRIP, (GLint)first, p_disp->effect_vertices);
            glDisableVertexAttribArray(0);
         }
      }
      else
#endif
      {
         glEnableVertexAttribArray(0);
         glEnableVertexAttribArray(1);
         glEnableVertexAttribArray(2);

         gl3_bind_coords(gl, coords.vertex, coords.tex_coord, coords.color,
               false, coords.vertices);

         /* See the matching comment in the chain.active branch above:
          * every caller passes TRIANGLESTRIP. */
         glDrawArrays(GL_TRIANGLE_STRIP, 0, coords.vertices);

         glDisableVertexAttribArray(0);
         glDisableVertexAttribArray(1);
         glDisableVertexAttribArray(2);
      }
#ifdef HAVE_SHADERPIPELINE
      /* The chain's draws use the program they find bound */
      if (fx && gl->chain.active)
         gl->chain.shader->use(gl, gl->chain.shader_data,
               VIDEO_SHADER_STOCK_BLEND, true);
#endif
   }
#endif /* HAVE_SLANG */

   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
}

static void gfx_display_gl3_blend_begin(void *data)
{
   gl3_t *gl = (gl3_t*)data;

   glEnable(GL_BLEND);
   gl->ui_blend = true;
   gl3_blend_alpha(gl);
   gl3_menu_program(gl);
}

static void gfx_display_gl3_blend_end(void *data)
{
   gl3_t *gl = (gl3_t*)data;

   glDisable(GL_BLEND);
   gl->ui_blend = false;
}

#ifdef HAVE_SLANG
/* A completed fence lends a store; no orphaning or GPU wait on a draw. */
static int gl3_mesh_stream_fill(gl3_t *gl, const gfx_display_mesh_t *mesh)
{
#if defined(GL_MAP_WRITE_BIT) && defined(GL_MAP_UNSYNCHRONIZED_BIT) && defined(GL_SYNC_GPU_COMMANDS_COMPLETE)
   const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
   unsigned i, capacity = gfx_display_mesh_stream_capacity_for(mesh->vertex_count);
   if (!capacity || !glMapBufferRange || !glUnmapBuffer
         || !glFenceSync || !glClientWaitSync || !glDeleteSync) return -1;
   for (i = 0; i < ARRAY_SIZE(gl->mesh_stream); i++)
   {
      GLuint vbo = gl->mesh_stream[i].vbo;
      bool grown = gl->mesh_stream[i].capacity < mesh->vertex_count;
      bool written;
      void *mapped;
      if (gl->mesh_stream[i].busy)
      {
         GLenum ready;
         if (!gl->mesh_stream[i].fence) continue;
         ready = glClientWaitSync(gl->mesh_stream[i].fence, 0, 0);
         if (ready != GL_ALREADY_SIGNALED && ready != GL_CONDITION_SATISFIED) continue;
         glDeleteSync(gl->mesh_stream[i].fence);
         gl->mesh_stream[i].fence = NULL;
         gl->mesh_stream[i].busy = false;
      }
      if (grown)
      {
         glGenBuffers(1, &vbo);
         if (!vbo) return -1;
      }
      glBindBuffer(GL_ARRAY_BUFFER, vbo);
      if (grown) glBufferData(GL_ARRAY_BUFFER,
            (GLsizeiptr)capacity * sizeof(gfx_display_mesh_vertex_t), NULL, GL_STREAM_DRAW);
      mapped = glMapBufferRange(GL_ARRAY_BUFFER, 0,
            (GLsizeiptr)mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t),
            GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
      if (!mapped)
      {
         glBindBuffer(GL_ARRAY_BUFFER, 0);
         if (grown) glDeleteBuffers(1, &vbo);
         return -1;
      }
      written = gfx_display_mesh_stream_fill(stream, mesh->vertex_count,
            (gfx_display_mesh_vertex_t*)mapped);
      if (!glUnmapBuffer(GL_ARRAY_BUFFER)) written = false;
      glBindBuffer(GL_ARRAY_BUFFER, 0);
      if (!written)
      {
         if (grown) glDeleteBuffers(1, &vbo);
         return -1;
      }
      if (grown)
      {
         if (gl->mesh_stream[i].vbo) glDeleteBuffers(1, &gl->mesh_stream[i].vbo);
         gl->mesh_stream[i].vbo = vbo;
         gl->mesh_stream[i].capacity = capacity;
      }
      return (int)i;
   }
#else
   (void)gl; (void)mesh;
#endif
   return -1;
}

static bool gfx_display_gl3_mesh_draw_static(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   /* The vertex stage's UBO, flattened: a mat4, then a vec4 */
   float ubo[28];
   gl3_t *gl = (gl3_t*)data;
   int slot = -1, stream_slot = -1;
   GLuint vbo, ibo = 0;
   GLuint program;
   struct gl3_buffer_locations *loc;

   if (!gl || !mesh) return false;
   program = mesh->music ? gl->pipelines.music_mesh : gl->pipelines.mesh;
   loc = mesh->music ? &gl->pipelines.music_mesh_loc : &gl->pipelines.mesh_loc;
   if (!program || loc->flat_ubo_vertex < 0) return false;
   if (!mesh->id)
   {
      if ((stream_slot = gl3_mesh_stream_fill(gl, mesh)) < 0) return false;
      vbo = gl->mesh_stream[stream_slot].vbo;
   }
   else
   {
      if ((slot = gl3_mesh_slot(gl, mesh)) < 0) return false;
      gl->meshes[slot].last_frame = ++gl->mesh_frame;
      vbo = gl->meshes[slot].vbo;
      ibo = gl->meshes[slot].ibo;
   }

   video_mvp_unit_mesh(ubo, mvp, 0);
   memcpy(ubo + 16, tint, 4 * sizeof(float));
   if (mesh->music)
   {
      memcpy(ubo + 20, mesh->music, 8 * sizeof(float));
      /* Ordinary RGBA8 menu textures expose a BGRA swizzled view. */
      ubo[27] = 1.0f;
   }

   /* The whole display, as draw() sets it for a strip at the origin */
   glViewport(0, 0, VIDEO_SCALE_W(video_dims), VIDEO_SCALE_H(video_dims));
   /* Meshes are drawn blended, as every driver draws them */
   glEnable(GL_BLEND);
   gl3_blend_alpha(gl);

   glUseProgram(program);
   glUniform4fv(loc->flat_ubo_vertex, mesh->music ? 7 : 5, ubo);
   glActiveTexture(GL_TEXTURE1);
   if (mesh->music && glBindSampler) glBindSampler(1, 0);
   glBindTexture(GL_TEXTURE_2D, texture ? gl3_media_resolve(gl, (GLuint)texture) : gl->white_texture);

   /* Read as stored: three floats, two 16-bit and four 8-bit
    * normalised integers */
   glBindBuffer(GL_ARRAY_BUFFER, vbo);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glEnableVertexAttribArray(2);
   glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE,
         sizeof(gfx_display_mesh_vertex_t), (void *)(uintptr_t)0);
   glVertexAttribPointer(1, 2, GL_UNSIGNED_SHORT, GL_TRUE,
         sizeof(gfx_display_mesh_vertex_t), (void *)(uintptr_t)12);
   glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE,
         sizeof(gfx_display_mesh_vertex_t), (void *)(uintptr_t)16);
   if (mesh->id && mesh->indices)
   {
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
      glDrawElements(mesh->topology == GFX_MESH_TRIANGLE_STRIP
            ? GL_TRIANGLE_STRIP : GL_TRIANGLES,
            mesh->index_count, GL_UNSIGNED_SHORT, (void *)(uintptr_t)0);
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
   }
   else
      glDrawArrays(mesh->topology == GFX_MESH_TRIANGLE_STRIP
            ? GL_TRIANGLE_STRIP : GL_TRIANGLES, 0, mesh->vertex_count);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);
   glDisableVertexAttribArray(2);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
   glBindTexture(GL_TEXTURE_2D, 0);

   if (stream_slot >= 0)
   {
      gl->mesh_stream[stream_slot].busy = true;
      gl->mesh_stream[stream_slot].fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   }

   if (!gl->ui_blend)
      glDisable(GL_BLEND);
   gl3_menu_program(gl);
   return true;
}
static bool gfx_display_gl3_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   if (!mesh) return false;
   return gfx_display_gl3_mesh_draw_static(data, video_dims, mesh, mvp, texture, tint);
}

#endif

static void gfx_display_gl3_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   glScissor(x, video_height - y - height, width, height);
   glEnable(GL_SCISSOR_TEST);
   ((gl3_t*)data)->ui_scissor = true;
}

static void gfx_display_gl3_scissor_end(void *data, unsigned video_dims)
{
   glDisable(GL_SCISSOR_TEST);
   ((gl3_t*)data)->ui_scissor = false;
}

/**
 * FONT DRIVER
 */

/* TODO: Move viewport side effects to the caller: it's a source of bugs. */

#define GL_CORE_RASTER_FONT_EMIT(c, vx, vy) \
   font_vertex[     2 * (6 * i + c) + 0] = (x + (delta_x + off_x + vx * width) * scale) * inv_win_width; \
   font_vertex[     2 * (6 * i + c) + 1] = (y + (delta_y - off_y - vy * height) * scale) * inv_win_height; \
   font_tex_coords[ 2 * (6 * i + c) + 0] = (tex_x + vx * width) * inv_tex_size_x; \
   font_tex_coords[ 2 * (6 * i + c) + 1] = (tex_y + vy * height) * inv_tex_size_y

#define MAX_MSG_LEN_CHUNK 64

typedef struct
{
   gl3_t *gl;
   GLuint tex;
   /* The atlas size the texture was made at; the atlas may grow */
   unsigned tex_dims;
   /* The texture is read as white with the glyph as its alpha, as the
    * shader chain's programs want it; a new one is read as it is */
   bool tex_as_alpha;

   const font_renderer_driver_t *font_driver;
   void *font_data;
   struct font_atlas *atlas;

   video_font_raster_block_t *block;

   /* The chunk a line is built into before it is handed over. Here
    * rather than on the stack of the function that fills it: three
    * arrays of MAX_MSG_LEN_CHUNK glyphs are twelve kilobytes, and a
    * frame that size is three times what this tree allows. One font
    * renders at a time on the thread that draws, so one is enough. */
   GLfloat font_vertex[2 * 6 * MAX_MSG_LEN_CHUNK];
   GLfloat font_tex_coords[2 * 6 * MAX_MSG_LEN_CHUNK];
   GLfloat font_color[4 * 6 * MAX_MSG_LEN_CHUNK];
} gl3_raster_t;

static void gl3_raster_font_free(void *data,
      bool is_threaded)
{
   gl3_raster_t *font = (gl3_raster_t*)data;
   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (is_threaded)
      if (
            font->gl &&
            font->gl->ctx_driver &&
            font->gl->ctx_driver->make_current)
         font->gl->ctx_driver->make_current(true);

   glDeleteTextures(1, &font->tex);

   free(font);
}

static void gl3_raster_font_upload_atlas(gl3_raster_t *font)
{
   if (font->tex)
      glDeleteTextures(1, &font->tex);
   glGenTextures(1, &font->tex);
   glBindTexture(GL_TEXTURE_2D, font->tex);

   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8, font->atlas->width, font->atlas->height);
   font->tex_dims = VIDEO_SCALE_PACK(font->atlas->width,
         font->atlas->height);
   font->tex_as_alpha = false;
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                   font->atlas->width, font->atlas->height, GL_RED, GL_UNSIGNED_BYTE, font->atlas->buffer);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glBindTexture(GL_TEXTURE_2D, 0);
}

/* Update only the atlas dirty rectangle in place. glcore/GLES3 both
 * guarantee GL_UNPACK_ROW_LENGTH, so the exact sub-rectangle can be
 * uploaded without staging or respecifying the (immutable) storage. */
static void gl3_raster_font_update_atlas_region(gl3_raster_t *font,
      unsigned xy0, unsigned xy1)
{
   unsigned x0 = VIDEO_SCALE_W(xy0);
   unsigned y0 = VIDEO_SCALE_H(xy0);
   unsigned x1 = VIDEO_SCALE_W(xy1);
   unsigned y1 = VIDEO_SCALE_H(xy1);

   if (     x1 <= x0 || y1 <= y0
         || x1 > (unsigned)font->atlas->width
         || y1 > (unsigned)font->atlas->height)
      return;

   glBindTexture(GL_TEXTURE_2D, font->tex);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)font->atlas->width);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x0, (GLint)y0,
         (GLsizei)(x1 - x0), (GLsizei)(y1 - y0),
         GL_RED, GL_UNSIGNED_BYTE,
         font->atlas->buffer + (size_t)y0 * font->atlas->width + x0);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
}

static void *gl3_raster_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   gl3_raster_t *font = (gl3_raster_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   font->gl = (gl3_t*)data;

   if (!font_renderer_create_with_preload(
            &font->font_driver,
            &font->font_data, font_path, font_size, FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   if (is_threaded)
      if (
            font->gl &&
            font->gl->ctx_driver &&
            font->gl->ctx_driver->make_current)
         font->gl->ctx_driver->make_current(false);

   font->atlas      = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest texture there is */
   {
      GLint max_tex = 0;
      glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
      if (max_tex > 0)
         font->atlas->max_dims = VIDEO_SCALE_PACK(
               (unsigned)max_tex, (unsigned)max_tex);
   }

   /* The first draw uploads the glyphs requested during layout. */
   return font;
}

static int gl3_raster_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   gl3_raster_t *font = (gl3_raster_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* The bound font texture's, set where it is another than the last draw's */
static void gl3_raster_font_swizzle(gl3_raster_t *font, bool as_alpha)
{
   if (font->tex_as_alpha == as_alpha)
      return;
   font->tex_as_alpha = as_alpha;
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, as_alpha ? GL_ONE : GL_RED);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, as_alpha ? GL_ONE : GL_GREEN);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, as_alpha ? GL_ONE : GL_BLUE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, as_alpha ? GL_RED : GL_ALPHA);
}

static void gl3_raster_font_draw_vertices(gl3_t *gl,
      gl3_raster_t *font,
      const video_coords_t *coords)
{
   if (!font->tex || font->atlas->dirty)
   {
      /* Immutable storage: an atlas that grew needs a texture of its
       * own size */
      if (     font->tex
            && font->tex_dims == VIDEO_SCALE_PACK(font->atlas->width,
               font->atlas->height))
         gl3_raster_font_update_atlas_region(font,
               font->atlas->dirty_xy0, font->atlas->dirty_xy1);
      else
         gl3_raster_font_upload_atlas(font);
      font->atlas->dirty   = false;
   }

   if (gl->chain.active)
   {
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, font->tex);
      gl3_raster_font_swizzle(font, true);

      if (font->block && font->block->xmb_plastic)
         gl->chain.shader->use(gl, gl->chain.shader_data,
               VIDEO_SHADER_XMB_FONT_PLASTIC, true);
      gl->chain.shader->set_coords(gl->chain.shader_data, coords);
      gl->chain.shader->set_mvp(gl->chain.shader_data, &gl->mvp_no_rot);

      glDrawArrays(GL_TRIANGLES, 0, coords->vertices);
      if (font->block && font->block->xmb_plastic)
         gl->chain.shader->use(gl, gl->chain.shader_data,
               VIDEO_SHADER_STOCK_BLEND, true);
   }
#ifdef HAVE_SLANG
   else
   {
      struct gl3_buffer_locations *loc = &gl->pipelines.font_loc;
      if (font->block && font->block->xmb_plastic
            && gl3_font_plastic_program(gl))
      {
         glUseProgram(gl->pipelines.xmb_font);
         loc = &gl->pipelines.xmb_font_loc;
      }
      else
         glUseProgram(gl->pipelines.font);
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, font->tex);
      gl3_raster_font_swizzle(font, false);

      if (loc->flat_ubo_vertex >= 0)
         glUniform4fv(loc->flat_ubo_vertex,
                      4, gl->mvp_no_rot.data);

      glEnableVertexAttribArray(0);
      glEnableVertexAttribArray(1);
      glEnableVertexAttribArray(2);

      gl3_bind_coords(gl, coords->vertex, coords->tex_coord, coords->color,
            false, coords->vertices);

      glDrawArrays(GL_TRIANGLES, 0, coords->vertices);
      glDisableVertexAttribArray(0);
      glDisableVertexAttribArray(1);
      glDisableVertexAttribArray(2);
   }
#endif

   glBindBuffer(GL_ARRAY_BUFFER, 0);
}

#define GL3_RASTER_FONT_FLUSH() \
   do \
   { \
      coords.tex_coord     = font_tex_coords; \
      coords.vertex        = font_vertex; \
      coords.color         = font_color; \
      coords.vertices      = i * 6; \
      coords.lut_tex_coord = font_tex_coords; \
      if (font->block) \
         video_coord_array_append(&font->block->carr, \
               &coords, coords.vertices); \
      else \
         gl3_raster_font_draw_vertices(gl, font, &coords); \
      i = 0; \
   } while (0)

static void gl3_raster_font_render_message(
      gl3_t *gl,
      gl3_raster_t *font, const char *msg, size_t msg_len,
      GLfloat scale, GLfloat x_scale, const GLfloat color[4],
      GLfloat pos_x, GLfloat pos_y, unsigned text_align)
{
   struct video_coords coords;
   GLfloat color_block[4 * 6];
   int n;
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   int i                                  = 0;
   int x                                  = 0;
   int y                                  = 0;
   GLfloat *font_tex_coords               = font->font_tex_coords;
   GLfloat *font_vertex                   = font->font_vertex;
   GLfloat *font_color                    = font->font_color;
   float inv_tex_size_x                   = 1.0f / font->atlas->width;
   float inv_tex_size_y                   = 1.0f / font->atlas->height;
   float win_width                        = VIDEO_SCALE_W(gl->vp.dims) / x_scale;
   float inv_win_width                    = 1.0f / win_width;
   float inv_win_height                   = 1.0f / VIDEO_SCALE_H(gl->vp.dims);
   int pre_x                              = roundf(pos_x * win_width);
   const struct font_glyph* (*get_glyph)(void*, uint32_t)
                                          = font->font_driver->get_glyph;
   void *font_data                        = font->font_data;
   const struct font_glyph *glyph_q       = get_glyph(font_data, '?');
   bool aligned                           = (text_align == TEXT_ALIGN_RIGHT
                                         || text_align == TEXT_ALIGN_CENTER);

   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height = line_metrics->height * scale / VIDEO_SCALE_H(gl->vp.dims);

   for (n = 0; n < 6; n++)
   {
      color_block[4 * n + 0] = color[0];
      color_block[4 * n + 1] = color[1];
      color_block[4 * n + 2] = color[2];
      color_block[4 * n + 3] = color[3];
   }

#define FONT_LAYOUT_ALIGNED aligned
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
   do \
   { \
      (void)(count); \
      x = pre_x; \
      y = roundf((pos_y - (float)(line) * line_height) \
            * VIDEO_SCALE_H(gl->vp.dims)); \
      if (text_align == TEXT_ALIGN_RIGHT) \
         x -= (int)((line_width) * scale); \
      else if (text_align == TEXT_ALIGN_CENTER) \
         x -= (int)((line_width) * scale) / 2; \
   } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   do \
   { \
      int off_x   = (glyph)->draw_offset_x; \
      int off_y   = (glyph)->draw_offset_y; \
      int tex_x   = VIDEO_SCALE_W((glyph)->atlas_pos); \
      int tex_y   = VIDEO_SCALE_H((glyph)->atlas_pos); \
      int width   = VIDEO_SCALE_W((glyph)->dims); \
      int height  = VIDEO_SCALE_H((glyph)->dims); \
      int delta_x = (pen_x); \
      int delta_y = -(pen_y); \
      GL_CORE_RASTER_FONT_EMIT(0, 0, 1); /* Bottom-left */ \
      GL_CORE_RASTER_FONT_EMIT(1, 1, 1); /* Bottom-right */ \
      GL_CORE_RASTER_FONT_EMIT(2, 0, 0); /* Top-left */ \
      GL_CORE_RASTER_FONT_EMIT(3, 1, 0); /* Top-right */ \
      GL_CORE_RASTER_FONT_EMIT(4, 0, 0); /* Top-left */ \
      GL_CORE_RASTER_FONT_EMIT(5, 1, 1); /* Bottom-right */ \
      memcpy(&font_color[4 * 6 * i], color_block, sizeof(color_block)); \
      if (++i == MAX_MSG_LEN_CHUNK) \
         GL3_RASTER_FONT_FLUSH(); \
   } while (0)
#define FONT_LAYOUT_LINE_END() \
   do \
   { \
      if (i) \
         GL3_RASTER_FONT_FLUSH(); \
   } while (0)
#include "../font_layout.h"
}

#undef GL3_RASTER_FONT_FLUSH

static void gl3_raster_font_setup_viewport(
      gl3_t *gl,
      unsigned dims,
      gl3_raster_t *font, bool full_screen)
{
   gl3_set_viewport(gl, dims, full_screen, false);

   glEnable(GL_BLEND);
   gl3_blend_alpha(gl);
   glBlendEquation(GL_FUNC_ADD);

   if (gl->chain.active)
   {
      if (gl->chain.shader && gl->chain.shader->use)
         gl->chain.shader->use(gl, gl->chain.shader_data, VIDEO_SHADER_STOCK_BLEND, true);
   }
#ifdef HAVE_SLANG
   else
      glUseProgram(gl->pipelines.font);
#endif
}

static void gl3_raster_font_render_msg(
      void *userdata,
      void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   GLfloat color[4];
   int drop_x, drop_y;
   GLfloat x, y, scale, drop_mod, drop_alpha;
   enum text_alignment text_align   = TEXT_ALIGN_LEFT;
   bool full_screen                 = false;
   gl3_raster_t           *font     = (gl3_raster_t*)data;
   gl3_t *gl                        = (gl3_t*)userdata;
   unsigned dims                    = gl->video_dims;

   if (!font || !msg || !*msg || !gl)
      return;

   /* Asked for before anything is laid out: it may have grown, and the
    * texture coordinates are taken from its size */
   font->atlas = font->font_driver->get_atlas(font->font_data);

   font_driver_resolve_params(params, &rp);
   x           = rp.x;
   y           = rp.y;
   scale       = rp.scale;
   full_screen = rp.full_screen;
   text_align  = rp.text_align;
   drop_x      = rp.drop_x;
   drop_y      = rp.drop_y;
   drop_mod    = rp.drop_mod;
   drop_alpha  = rp.drop_alpha;
   if (rp.color_hp)
   {
      color[0] = rp.color_hp[0];
      color[1] = rp.color_hp[1];
      color[2] = rp.color_hp[2];
      color[3] = rp.color_hp[3];
   }
   else
   {
      color[0] = rp.color[0];
      color[1] = rp.color[1];
      color[2] = rp.color[2];
      color[3] = rp.color[3];
   }
   /* If alpha is 0.0f, turn it into default 1.0f */
   if (color[3] <= 0.0f)
      color[3] = 1.0f;


   if (font->block)
      font->block->fullscreen = full_screen;
   else
      gl3_raster_font_setup_viewport(gl, dims, font, full_screen);

   if (  (msg && *msg)
         && font->font_data  && font->font_driver)
   {
      if (drop_x || drop_y)
      {
         GLfloat color_dark[4];

         color_dark[0] = color[0] * drop_mod;
         color_dark[1] = color[1] * drop_mod;
         color_dark[2] = color[2] * drop_mod;
         color_dark[3] = color[3] * drop_alpha;

         gl3_raster_font_render_message(gl, font, msg, msg_len, scale,
               rp.x_scale, color_dark,
               x + scale * drop_x * rp.x_scale / VIDEO_SCALE_W(gl->vp.dims),
               y + scale * drop_y / VIDEO_SCALE_H(gl->vp.dims), text_align);
      }

      gl3_raster_font_render_message(gl, font, msg, msg_len, scale,
            rp.x_scale, color,
            x, y, text_align);
   }

   if (!font->block)
   {
      glDisable(GL_BLEND);
      gl3_set_viewport(gl, dims, false, true);
   }
}

static const struct font_glyph *gl3_raster_font_get_glyph(
      void *data, uint32_t code)
{
   gl3_raster_t *font = (gl3_raster_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static void gl3_raster_font_flush_block(unsigned dims, void *data)
{
   gl3_raster_t          *font       = (gl3_raster_t*)data;
   video_font_raster_block_t *block  = font ? font->block : NULL;
   gl3_t *gl                         = font ? font->gl    : NULL;

   if (!font || !block || !block->carr.coords.vertices || !gl)
      return;

   gl3_raster_font_setup_viewport(gl, dims, font, block->fullscreen);
   gl3_raster_font_draw_vertices(gl, font, (video_coords_t*)&block->carr.coords);

   glDisable(GL_BLEND);
   gl3_set_viewport(gl, dims, block->fullscreen, true);
}

static void gl3_raster_font_bind_block(void *data, void *userdata)
{
   gl3_raster_t                *font = (gl3_raster_t*)data;
   video_font_raster_block_t *block = (video_font_raster_block_t*)userdata;

   if (font)
      font->block = block;
}

static bool gl3_raster_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   gl3_raster_t *font   = (gl3_raster_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

/**
 * VIDEO DRIVER
 */

static void gl3_deinit_fences(gl3_t *gl)
{
   size_t i;
   for (i = 0; i < gl->fence_count; i++)
   {
      if (gl->fences[i])
         glDeleteSync(gl->fences[i]);
   }
   gl->fence_count = 0;
   memset(gl->fences, 0, sizeof(gl->fences));
}

/* The frames from here on are read into buffers for a recording */
static void gl3_record_start(gl3_t *gl)
{
   if (gl->flags & GL3_FLAG_PBO_READBACK_ENABLE)
      return;
   gl_record_start(&gl->record);
   gl->flags |= GL3_FLAG_PBO_READBACK_ENABLE;
}

/* The frame drawn, for the recording, whose buffers go once it has
 * stopped. skip_in_menu: not while the menu is drawn, for which the
 * recording has the frame before it again. */
static void gl3_record_readback(gl3_t *gl, bool skip_in_menu)
{
   int slot;
   if (!(gl->flags & GL3_FLAG_PBO_READBACK_ENABLE))
      return;
   if (!(gl->flags & GL3_FLAG_GPU_RECORDING))
   {
      gl_record_free(&gl->record);
      gl->flags &= ~GL3_FLAG_PBO_READBACK_ENABLE;
      return;
   }
#ifdef HAVE_MENU
   if (skip_in_menu && (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE))
      return;
#endif
   if ((slot = gl_record_bind(&gl->record, gl->vp.dims)) < 0)
      return;
   glPixelStorei(GL_PACK_ALIGNMENT, 4);
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   /* See the screenshot read-back: under scRGB, recording reads the
    * pre-encode SDR offscreen, roundtrip-free. */
   if (gl->scrgb.active && gl->scrgb.fbo)
      glBindFramebuffer(GL_READ_FRAMEBUFFER, gl->scrgb.fbo);
#ifndef HAVE_OPENGLES
   else
      glReadBuffer(GL_BACK);
#endif
   glReadPixels(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims),
         GL_RECORD_FMT, GL_RECORD_TYPE, NULL);
   if (gl->scrgb.active && gl->scrgb.fbo)
      glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
   gl_record_put(&gl->record, slot, gl->vp.dims, true);
}

static void gl3_fence_iterate(gl3_t *gl, unsigned hard_sync_frames)
{
   if (gl->fence_count < GL_CORE_NUM_FENCES)
   {
      /*
       * We need to do some work after the flip, or we risk fencing too early.
       * Do as little work as possible.
       */
      glEnable(GL_SCISSOR_TEST);
      glScissor(0, 0, 1, 1);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClear(GL_COLOR_BUFFER_BIT);
      glDisable(GL_SCISSOR_TEST);

      gl->fences[gl->fence_count++] = glFenceSync(
            GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   }

   while (gl->fence_count > hard_sync_frames)
   {
      glClientWaitSync(gl->fences[0], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000);
      glDeleteSync(gl->fences[0]);
      gl->fence_count--;
      memmove(gl->fences, gl->fences + 1, gl->fence_count * sizeof(GLsync));
   }
}

/* The streamed vertex buffers and the meshes kept on the GPU */
static void gl3_free_scratch_vbos(gl3_t *gl)
{
   int i;
   if (gl->unit_quad_vbo)
   {
      glDeleteBuffers(1, &gl->unit_quad_vbo);
      gl->unit_quad_vbo = 0;
   }
   for (i = 0; i < (int)ARRAY_SIZE(gl->mesh_stream); i++)
   {
      if (gl->mesh_stream[i].fence) glDeleteSync(gl->mesh_stream[i].fence);
      if (gl->mesh_stream[i].vbo) glDeleteBuffers(1, &gl->mesh_stream[i].vbo);
      memset(&gl->mesh_stream[i], 0, sizeof(gl->mesh_stream[i]));
   }
#ifdef HAVE_GL_FRAME_MEM
   gl_vertex_ring_free(&gl->vertex_ring);
#endif
   for (i = 0; i < GL_CORE_NUM_VBOS; i++)
      if (gl->scratch_vbos[i])
         glDeleteBuffers(1, &gl->scratch_vbos[i]);
   for (i = 0; i < (int)ARRAY_SIZE(gl->meshes); i++)
   {
      if (gl->meshes[i].vbo)
         glDeleteBuffers(1, &gl->meshes[i].vbo);
      if (gl->meshes[i].ibo)
         glDeleteBuffers(1, &gl->meshes[i].ibo);
      gl->meshes[i].vbo = 0;
      gl->meshes[i].ibo = 0;
      gl->meshes[i].id  = 0;
   }
}

#ifdef HAVE_OVERLAY
static void gl3_free_overlay(gl3_t *gl)
{
   if (gl->overlay_tex && !(gl->flags & GL3_FLAG_OVERLAY_BORROWED))
      glDeleteTextures(gl->overlays, gl->overlay_tex);
   gl->flags &= ~GL3_FLAG_OVERLAY_BORROWED;

   /* The three coordinate arrays are views into the overlay_tex block. */
   free(gl->overlay_tex);
   gl->overlay_tex          = NULL;
   gl->overlay_vertex_coord = NULL;
   gl->overlay_tex_coord    = NULL;
   gl->overlay_color_coord  = NULL;
   gl->overlays             = 0;
}

#include "../overlay_rotation.h"

static void gl3_overlay_vertex_rotate(void *data, unsigned image,
      float x, float y, float w, float h, float radians)
{
   gl3_t *gl = (gl3_t*)data;
   GLfloat *v;
   if (!gl || !gl->overlay_vertex_coord || image >= gl->overlays)
      return;
   v = &gl->overlay_vertex_coord[image * 8];
   overlay_rotate_quad(x, 1.0f - y, w, -h, radians,
         v, v+1, v+2, v+3, v+4, v+5, v+6, v+7);
}

static void gl3_overlay_vertex_geom(void *data,
      unsigned image,
      float x, float y,
      float w, float h)
{
   GLfloat *vertex = NULL;
   gl3_t       *gl = (gl3_t*)data;

   if (!gl || !gl->overlay_vertex_coord)
      return;

   if (image >= gl->overlays)
      return;

   vertex          = (GLfloat*)&gl->overlay_vertex_coord[image * 8];

   /* Flipped, so we preserve top-down semantics. */
   y               = 1.0f - y;
   h               = -h;

   vertex[0]       = x;
   vertex[1]       = y;
   vertex[2]       = x + w;
   vertex[3]       = y;
   vertex[4]       = x;
   vertex[5]       = y + h;
   vertex[6]       = x + w;
   vertex[7]       = y + h;
}

static void gl3_overlay_tex_geom(void *data,
      unsigned image,
      GLfloat x, GLfloat y,
      GLfloat w, GLfloat h)
{
   GLfloat *tex = NULL;
   gl3_t *gl    = (gl3_t*)data;

   if (!gl || !gl->overlay_tex_coord)
      return;

   if (image >= gl->overlays)
      return;

   tex          = (GLfloat*)&gl->overlay_tex_coord[image * 8];

   tex[0]       = x;
   tex[1]       = y;
   tex[2]       = x + w;
   tex[3]       = y;
   tex[4]       = x;
   tex[5]       = y + h;
   tex[6]       = x + w;
   tex[7]       = y + h;
}

static void gl3_render_overlay(gl3_t *gl,
      unsigned width, unsigned height)
{
   size_t i;

   if (!gl->overlay_tex || !gl->overlays)
      return;

   glEnable(GL_BLEND);
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_TEST);
   gl3_blend_alpha(gl);
   glBlendEquation(GL_FUNC_ADD);

   /* Views place themselves in the whole window, and so does the
    * overlay, as the input side hit-tests it. */
   if ((gl->flags & GL3_FLAG_OVERLAY_FULLSCREEN) || gl->views.active)
      glViewport(0, 0, width, height);

#ifdef HAVE_SLANG
   /* Ensure that we reset the attrib array. */
   glUseProgram(gl->pipelines.alpha_blend);
   if (gl->pipelines.alpha_blend_loc.flat_ubo_vertex >= 0)
      glUniform4fv(gl->pipelines.alpha_blend_loc.flat_ubo_vertex, 4, gl->mvp_no_rot.data);
#endif

   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glEnableVertexAttribArray(2);

   gl3_bind_coords(gl, gl->overlay_vertex_coord, gl->overlay_tex_coord,
         gl->overlay_color_coord, true, 4 * gl->overlays);

   for (i = 0; i < gl->overlays; i++)
   {
      /* Name 0 is black only on a core context; a GLES driver may
       * sample whatever the unit last held. */
      if (!gl->overlay_tex[i])
         continue;
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, gl3_media_resolve(gl, gl->overlay_tex[i]));
      glDrawArrays(GL_TRIANGLE_STRIP, (GLint)(4 * i), 4);
   }

   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);
   glDisableVertexAttribArray(2);

   glDisable(GL_BLEND);
   glBindTexture(GL_TEXTURE_2D, 0);
   if ((gl->flags & GL3_FLAG_OVERLAY_FULLSCREEN) || gl->views.active)
      glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos), VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
}
#endif

static void gl3_deinit_hw_render(gl3_t *gl)
{
   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);

   {
      unsigned i;
      for (i = 1; i < 3; i++)
      {
         if (gl->hw_ring_fbo[i])
            glDeleteFramebuffers(1, &gl->hw_ring_fbo[i]);
         if (gl->hw_ring_texture[i])
            glDeleteTextures(1, &gl->hw_ring_texture[i]);
         gl->hw_ring_fbo[i]     = 0;
         gl->hw_ring_texture[i] = 0;
      }
      gl->hw_ring_fbo[0]     = 0;
      gl->hw_ring_texture[0] = 0;
   }
   if (gl->hw_render_fbo)
      glDeleteFramebuffers(1, &gl->hw_render_fbo);
   if (gl->hw_render_rb_ds)
      glDeleteRenderbuffers(1, &gl->hw_render_rb_ds);
   if (gl->hw_render_texture)
      glDeleteTextures(1, &gl->hw_render_texture);

   gl->hw_render_fbo     = 0;
   gl->hw_render_rb_ds   = 0;
   gl->hw_render_texture = 0;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   gl->flags &= ~GL3_FLAG_HW_RENDER_ENABLE;
}

/* @chain's preset and the targets of its passes, let go */
static void gl3_glsl_chain_drop(struct gl3_glsl_chain *chain)
{
   if (chain->shader)
      chain->shader->deinit(chain->shader_data);
   if (chain->num_fbo_passes)
   {
      glDeleteFramebuffers(chain->num_fbo_passes, chain->fbo);
      glDeleteTextures(chain->num_fbo_passes, chain->fbo_texture);
   }
   if (chain->fbo_feedback)
      glDeleteFramebuffers(1, &chain->fbo_feedback);
   if (chain->fbo_feedback_texture)
      glDeleteTextures(1, &chain->fbo_feedback_texture);
   chain->shader               = NULL;
   chain->shader_data          = NULL;
   chain->num_fbo_passes       = 0;
   chain->fbo_feedback         = 0;
   chain->fbo_feedback_texture = 0;
}

static void gl3_destroy_resources(gl3_t *gl)
{
   int i;
   if (!gl)
      return;

   /* (none to unbind where the context never came up) */
   if ((gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) && gl->ctx_driver)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

#ifdef HAVE_SLANG
#ifdef HAVE_MENU
   if (gl->preview_chain)
      gl3_filter_chain_free(gl->preview_chain);
   free(gl->preview_path);
   gl->preview_chain = NULL;
   gl->preview_path = NULL;
#endif
   if (gl->filter_chain)
      gl3_filter_chain_free(gl->filter_chain);
#endif
   gl->filter_chain = NULL;

#ifdef HAVE_SLANG
   if (gl->filter_chain_default)
      gl3_filter_chain_free(gl->filter_chain_default);
#endif
   gl->filter_chain_default = NULL;
#ifdef HAVE_SLANG
   gl3_filter_chain_free(gl->media_shader_chain);
#endif
   gl->media_shader_chain = NULL;
   gl->media_shader_tried = false;

#ifdef GL3_WINDOWS
   /* Before the context, which sweeps what is left */
   if (gl->ctx_driver && gl->ctx_driver->windows)
      gl3_windows_retire_all(gl);
#endif
#ifdef HAVE_SLANG
   gl3_views_free_chains(gl, 0, true);
   gl3_views_own_free(gl);
   gl3_views_free_copies(gl, 0);
   if (gl->views.read_fbo)
      glDeleteFramebuffers(1, &gl->views.read_fbo);
   if (gl->views.draw_fbo)
      glDeleteFramebuffers(1, &gl->views.draw_fbo);
   gl->views.read_fbo = 0;
   gl->views.draw_fbo = 0;
   gl3_vv_target_drop(gl, &gl->views.canvas_target, &gl->views.canvas);
   gl3_vv_target_drop(gl, &gl->views.stack_target, &gl->views.stack_canvas);
   gl3_vv_target_drop(gl, &gl->views.member_target, &gl->views.member);
   gl3_vv_target_drop(gl, &gl->views.ui_target, &gl->views.ui);
#endif

#ifdef HAVE_GLSL
   gl3_media_shader_free(&gl->media_legacy_shader);
#endif
   gl_media_pool_free(&gl->media_pool);
   gl3_glsl_chain_drop(&gl->chain);

   /* Nothing was made on a context that never came up, and on the
    * null context there are no GL entry points to call. */
   if (gl->vao != 0)
   {
      glBindVertexArray(0);
      glDeleteVertexArrays(1, &gl->vao);
   }

   for (i = 0; i < GL_CORE_NUM_TEXTURES; i++)
   {
      if (gl->textures[i].tex != 0)
         glDeleteTextures(1, &gl->textures[i].tex);
   }
   memset(gl->textures, 0, sizeof(gl->textures));

   if (gl->menu_texture != 0)
      glDeleteTextures(1, &gl->menu_texture);
   if (gl->white_texture != 0)
      glDeleteTextures(1, &gl->white_texture);

#ifdef HAVE_SLANG
   if (gl->pipelines.alpha_blend)
   {
      glDeleteProgram(gl->pipelines.alpha_blend);
      gl->pipelines.alpha_blend = 0;
   }
   if (gl->pipelines.xmb_plastic)
      glDeleteProgram(gl->pipelines.xmb_plastic);
   gl->pipelines.xmb_plastic = 0;
   gl->pipelines.xmb_plastic_tried = false;
   if (gl->pipelines.xmb_font)
      glDeleteProgram(gl->pipelines.xmb_font);
   gl->pipelines.xmb_font = 0;
   gl->pipelines.xmb_font_tried = false;

   if (gl->pipelines.alpha_blend_linear)
   {
      glDeleteProgram(gl->pipelines.alpha_blend_linear);
      gl->pipelines.alpha_blend_linear = 0;
   }
   gl->pipelines.alpha_blend_linear_tried = false;
   if (gl->pipelines.music_mesh)
   {
      glDeleteProgram(gl->pipelines.music_mesh);
      gl->pipelines.music_mesh = 0;
   }
   if (gl->pipelines.mesh)
   {
      glDeleteProgram(gl->pipelines.mesh);
      gl->pipelines.mesh = 0;
   }
   if (gl->pipelines.font)
   {
      glDeleteProgram(gl->pipelines.font);
      gl->pipelines.font = 0;
   }
   if (gl->pipelines.hdr_scrgb)
   {
      glDeleteProgram(gl->pipelines.hdr_scrgb);
      gl->pipelines.hdr_scrgb = 0;
   }
   if (gl->pipelines.stereo_anaglyph)
   {
      glDeleteProgram(gl->pipelines.stereo_anaglyph);
      gl->pipelines.stereo_anaglyph = 0;
   }
   if (gl->pipelines.stereo_interlaced)
   {
      glDeleteProgram(gl->pipelines.stereo_interlaced);
      gl->pipelines.stereo_interlaced = 0;
   }
   if (gl->pipelines.stock_rect)
   {
      glDeleteProgram(gl->pipelines.stock_rect);
      gl->pipelines.stock_rect = 0;
   }
   if (gl->pipelines.stock_rect_samplers[0])
      glDeleteSamplers(2, gl->pipelines.stock_rect_samplers);
   gl->pipelines.stock_rect_samplers[0] = 0;
   gl->pipelines.stock_rect_samplers[1] = 0;
   gl->pipelines.stock_rect_tried       = false;
   if (gl->pipelines.views_compose)
   {
      glDeleteProgram(gl->pipelines.views_compose);
      gl->pipelines.views_compose = 0;
   }
   gl->pipelines.views_compose_tried    = false;
   gl->views.blend_tried                = false;
   if (gl->scrgb.fbo)
   {
      glDeleteFramebuffers(1, &gl->scrgb.fbo);
      gl->scrgb.fbo = 0;
   }
   if (gl->scrgb.tex)
   {
      glDeleteTextures(1, &gl->scrgb.tex);
      gl->scrgb.tex = 0;
   }
   if (gl->scrgb.ui_fbo)
   {
      glDeleteFramebuffers(1, &gl->scrgb.ui_fbo);
      gl->scrgb.ui_fbo = 0;
   }
   if (gl->scrgb.ui_tex)
   {
      glDeleteTextures(1, &gl->scrgb.ui_tex);
      gl->scrgb.ui_tex = 0;
   }
#ifdef HAVE_SHADERPIPELINE
   if (gl->pipelines.ribbon_ubo)
      glDeleteBuffers(1, &gl->pipelines.ribbon_ubo);
   gl->pipelines.ribbon_ubo = 0;
   {
      unsigned e;
      for (e = 0; e < gl->pipelines.effect_count; e++)
         glDeleteProgram(gl->pipelines.effects[e].prog);
      gl->pipelines.effect_count = 0;
   }
#endif /* HAVE_SHADERPIPELINE */
#endif /* HAVE_SLANG */

#ifdef HAVE_OVERLAY
   gl3_free_overlay(gl);
#endif
   gl3_free_scratch_vbos(gl);
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
   {
      unsigned e;
      for (e = 0; e < gl->glsl_effect_count; e++)
         glDeleteProgram(gl->glsl_effects[e].glsl.prog);
      gl->glsl_effect_count = 0;
   }
#endif
   gl3_deinit_fences(gl);
   gl_record_free(&gl->record);
   gl3_deinit_hw_render(gl);
}

static bool gl3_hw_ring_expected(void);
static bool gl3_core_context_is_mains(gl3_t *gl);

static bool gl3_init_hw_render(gl3_t *gl, unsigned width, unsigned height)
{
   GLint max_fbo_size;
   GLint max_rb_size;
   GLenum status;
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);

   RARCH_LOG("[GLCore] Initializing HW render (%ux%u).\n", width, height);
   glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_fbo_size);
   glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE, &max_rb_size);
   RARCH_LOG("[GLCore] Max texture size: %d px, renderbuffer size: %d px.\n",
             max_fbo_size, max_rb_size);

   if (width > (unsigned)max_fbo_size)
       width = max_fbo_size;
   if (width > (unsigned)max_rb_size)
       width = max_rb_size;
   if (height > (unsigned)max_fbo_size)
       height = max_fbo_size;
   if (height > (unsigned)max_rb_size)
       height = max_rb_size;

   glGenFramebuffers(1, &gl->hw_render_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, gl->hw_render_fbo);
   glGenTextures(1, &gl->hw_render_texture);
   glBindTexture(GL_TEXTURE_2D, gl->hw_render_texture);
   /* A core that declared RETRO_PIXEL_FORMAT_HDR10_2101010 renders PQ
    * Rec.2020 code values here. Narrowing those to 8 bits is much worse
    * than it is for SDR: PQ allocates its code space perceptually across
    * 10,000 nits, so 8-bit PQ bands heavily in the darks. RGB10_A2 costs
    * exactly the same bandwidth as RGBA8 and is the format the pixel
    * format names, so there is no reason to make it optional. */
   glTexStorage2D(GL_TEXTURE_2D, 1,
         gl->video_info.source_fp16 ? GL_RGBA16F
            : (gl->video_info.source_hdr10 ? GL_RGB10_A2 : GL_RGBA8),
         width, height);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl->hw_render_texture, 0);

   gl->hw_render_rb_ds = 0;
   if (hwr->bottom_left_origin)
      gl->flags |=  GL3_FLAG_HW_RENDER_BOTTOM_LEFT;
   else
      gl->flags &= ~GL3_FLAG_HW_RENDER_BOTTOM_LEFT;

   if (hwr->depth)
   {
      glGenRenderbuffers(1, &gl->hw_render_rb_ds);
      glBindRenderbuffer(GL_RENDERBUFFER, gl->hw_render_rb_ds);
      glRenderbufferStorage(GL_RENDERBUFFER, hwr->stencil ? GL_DEPTH24_STENCIL8 : GL_DEPTH_COMPONENT16,
                            width, height);
      glBindRenderbuffer(GL_RENDERBUFFER, 0);

      if (hwr->stencil)
         glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, gl->hw_render_rb_ds);
      else
         glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, gl->hw_render_rb_ds);
   }

   status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
   if (status != GL_FRAMEBUFFER_COMPLETE)
   {
      RARCH_ERR("[GLCore] Framebuffer is not complete.\n");
      if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
      return false;
   }

   if (hwr->depth && hwr->stencil)
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
   else if (hwr->depth)
      glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
   else
      glClear(GL_COLOR_BUFFER_BIT);

   gl->flags               |= GL3_FLAG_HW_RENDER_ENABLE;
   gl->hw_render_max_dims   = VIDEO_SCALE_PACK(width, height);

   /* The ring's other slots: the same target again, sharing the depth
    * renderbuffer, which only the core's rendering touches and never
    * two slots at once. Slot 0 is the driver's own. */
   gl->hw_ring_texture[0] = gl->hw_render_texture;
   gl->hw_ring_fbo[0]     = gl->hw_render_fbo;
   if (gl3_hw_ring_expected())
   {
      unsigned i;
      for (i = 1; i < 3; i++)
      {
         glGenFramebuffers(1, &gl->hw_ring_fbo[i]);
         glBindFramebuffer(GL_FRAMEBUFFER, gl->hw_ring_fbo[i]);
         glGenTextures(1, &gl->hw_ring_texture[i]);
         glBindTexture(GL_TEXTURE_2D, gl->hw_ring_texture[i]);
         glTexStorage2D(GL_TEXTURE_2D, 1,
               gl->video_info.source_fp16 ? GL_RGBA16F
            : (gl->video_info.source_hdr10 ? GL_RGB10_A2 : GL_RGBA8),
               width, height);
         glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
               GL_TEXTURE_2D, gl->hw_ring_texture[i], 0);
         if (gl->hw_render_rb_ds)
         {
            if (hwr->stencil)
               glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
                     GL_RENDERBUFFER, gl->hw_render_rb_ds);
            else
               glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT,
                     GL_RENDERBUFFER, gl->hw_render_rb_ds);
         }
         glClear(GL_COLOR_BUFFER_BIT);
      }
   }

   glBindTexture(GL_TEXTURE_2D, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   return true;
}

static const gfx_ctx_driver_t *gl3_get_context(gl3_t *gl)
{
   unsigned major;
   unsigned minor;
   enum gfx_ctx_api api;
   gfx_ctx_flags_t flags;
   const gfx_ctx_driver_t *gfx_ctx      = NULL;
   void                      *ctx_data  = NULL;
   settings_t                 *settings = config_get_ptr();
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();

#ifdef HAVE_OPENGLES3
   api = GFX_CTX_OPENGL_ES_API;
   major = 3;
   minor = 0;
   if (hwr && hwr->context_type == RETRO_HW_CONTEXT_OPENGLES_VERSION)
   {
      major = hwr->version_major;
      minor = hwr->version_minor;
   }
#else
   api   = GFX_CTX_OPENGL_API;
   if (hwr && hwr->context_type != RETRO_HW_CONTEXT_NONE)
   {
      major = hwr->version_major;
      minor = hwr->version_minor;
      gl_query_core_context_set(hwr->context_type == RETRO_HW_CONTEXT_OPENGL_CORE);
      if (hwr->context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
      {
         flags.flags = 0;
         BIT32_SET(flags.flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);
         video_context_driver_set_flags(&flags);
      }
   }
   else
   {
      major = 3;
      minor = 2;
      gl_query_core_context_set(true);
      flags.flags = 0;
      BIT32_SET(flags.flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);
      video_context_driver_set_flags(&flags);
   }
#endif

   /* Force shared context. */
   if (hwr)
   {
      if (hwr->context_type != RETRO_HW_CONTEXT_NONE)
         gl->flags |=  GL3_FLAG_USE_SHARED_CONTEXT;
      else
         gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
   }

   gfx_ctx = video_context_driver_init_first(gl,
         settings->arrays.video_context_driver,
         api, major, minor,
         (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) ? true : false,
         &ctx_data);

   if (!gfx_ctx)
   {
      gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
      return NULL;
   }

   if (ctx_data)
      gl->ctx_data = ctx_data;

   /* A context that cannot share (one GL context per process) gets
    * no shared context asked of it: a hardware core is handed this
    * one - by the ring between the threads under the wrapper, as the
    * driver's own unthreaded. */
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && gfx_ctx->get_flags
         && BIT32_GET(gfx_ctx->get_flags(ctx_data), GFX_CTX_FLAGS_NO_SHARED_CONTEXT))
   {
      gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
      RARCH_LOG("[GLCore] No shared context on \"%s\": the core shares this driver's.\n",
            gfx_ctx->ident);
   }

   /* Need to force here since video_context_driver_init also checks for global option. */
   if (gfx_ctx->bind_hw_render)
      gfx_ctx->bind_hw_render(ctx_data, (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) ? true : false);
   return gfx_ctx;
}

static bool gl3_recreate_fbo(
      struct video_fbo_rect *fbo_rect,
      GLuint fbo,
      GLuint* texture)
{
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glDeleteTextures(1, texture);
   glGenTextures(1, texture);
   glBindTexture(GL_TEXTURE_2D, *texture);
   glTexImage2D(GL_TEXTURE_2D,
         0, GL_RGBA8,
         VIDEO_SCALE_W(fbo_rect->dims),
         VIDEO_SCALE_H(fbo_rect->dims),
         0, GL_RGBA,
         GL_UNSIGNED_BYTE, NULL);

   glFramebufferTexture2D(GL_FRAMEBUFFER,
         GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
         *texture, 0);

   if (glCheckFramebufferStatus(GL_FRAMEBUFFER)
         == GL_FRAMEBUFFER_COMPLETE)
      return true;

   RARCH_WARN("[GLCore] Failed to reinitialize FBO texture.\n");
   return false;
}

/* The unit projection is independent of viewport dimensions. */
static void gl3_update_rotation(gl3_t *gl)
{
   float cosine, sine;
   video_mvp_quarter_turn(gl->rotation / 90, &cosine, &sine);
   video_mvp_affine(gl->mvp_rotated.data, gl->mvp_no_rot.data,
         cosine, -sine, sine, cosine, 0, 0, 0);
   video_mvp_affine(gl->mvp_yflip.data, gl->mvp_no_rot.data,
         cosine, -sine, -sine, -cosine, 0, 0, 0);
   gl->mvp = &gl->mvp_rotated;
}

static void gl3_set_viewport(gl3_t *gl,
      unsigned dims,
      bool force_full, bool allow_rotate)
{
   gl->vp.full_dims   = dims;
   /* Views place themselves in the whole window, which a GPU
    * screenshot then reads. */
   video_driver_update_viewport(&gl->vp, force_full || gl->views.active,
         (gl->flags & GL3_FLAG_KEEP_ASPECT) ? true : false, false);

   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos), VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   gl->mvp = allow_rotate ? &gl->mvp_rotated : &gl->mvp_no_rot;

   /* Set last backbuffer viewport. */
   if (!force_full)
   {
      gl->out_vp_dims   = gl->vp.dims;
   }

   gl->filter_chain_vp.pos    = gl->vp.pos;
   gl->filter_chain_vp.dims   = gl->vp.dims;
}

#ifdef HAVE_SLANG
static GLuint gl3_plastic_program(gl3_t *gl)
{
   if (!gl->pipelines.xmb_plastic_tried)
   {
      gl->pipelines.xmb_plastic_tried = true;
      gl->pipelines.xmb_plastic = gl3_cross_compile_program(
            spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
            spirv_xmb_plastic_frag, spirv_xmb_plastic_frag_size,
            &gl->pipelines.xmb_plastic_loc, true);
   }
   return gl->pipelines.xmb_plastic;
}

static GLuint gl3_font_plastic_program(gl3_t *gl)
{
   if (!gl->pipelines.xmb_font_tried)
   {
      gl->pipelines.xmb_font_tried = true;
      gl->pipelines.xmb_font = gl3_cross_compile_program(
            spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
            spirv_xmb_font_frag, spirv_xmb_font_frag_size,
            &gl->pipelines.xmb_font_loc, true);
   }
   return gl->pipelines.xmb_font;
}

/* The flattened fragment arrays start with four unused MVP vectors.
 * Query the next element directly, since uniform locations need not be consecutive. */
static GLuint gl3_split_program(const uint32_t *vert, size_t vert_size,
      const uint32_t *frag, size_t frag_size,
      struct gl3_buffer_locations *loc)
{
   GLuint prog = gl3_cross_compile_program(
         vert, vert_size, frag, frag_size, loc, true);
   if (prog)
   {
      loc->flat_ubo_fragment = glGetUniformLocation(prog,
            "RARCH_UBO_FRAGMENT[4]");
      if (loc->flat_ubo_vertex < 0 || loc->flat_ubo_fragment < 0)
      {
         glDeleteProgram(prog);
         return 0;
      }
   }
   return prog;
}

/* The program for a half-float texture under the scRGB composite, made
 * the first time one is drawn; 0 where it cannot be. */
static GLuint gl3_linear_program(gl3_t *gl)
{
   if (     !gl->pipelines.alpha_blend_linear
         && !gl->pipelines.alpha_blend_linear_tried)
   {
      gl->pipelines.alpha_blend_linear_tried = true;
      gl->pipelines.alpha_blend_linear       = gl3_split_program(
            spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
            spirv_alpha_blend_linear_frag, spirv_alpha_blend_linear_frag_size,
            &gl->pipelines.alpha_blend_linear_loc);
   }
   return gl->pipelines.alpha_blend_linear;
}

#ifdef HAVE_SHADERPIPELINE
/* A menu effect's program, made when the menu installs it */
static void *gl3_effect_install_spirv(gl3_t *gl,
      const gfx_display_effect_desc_t *desc)
{
   struct gl3_effect *fx;
   if ( !desc->spirv_vertex || !desc->spirv_fragment
         || gl->pipelines.effect_count >= ARRAY_SIZE(gl->pipelines.effects))
      return NULL;
   fx = &gl->pipelines.effects[gl->pipelines.effect_count];
   if (!(desc->flags & GFX_EFFECT_MESH))
   {
      fx->prog = gl3_split_program(desc->spirv_vertex, desc->spirv_vertex_size,
            desc->spirv_fragment, desc->spirv_fragment_size, &fx->loc);
      if (!fx->prog)
         return NULL;
      /* Fullscreen effects share a fixed projection. Only the fragment
       * parameters change on subsequent draws. */
      glUseProgram(fx->prog);
      glUniform4fv(fx->loc.flat_ubo_vertex, 4, gl->mvp_no_rot.data);
      glUseProgram(0);
      fx->loc.flat_ubo_vertex = -1;
   }
   /* The ribbon's 51 vec4s go in a real uniform block */
   else if (!(fx->prog = gl3_cross_compile_program(
               desc->spirv_vertex, desc->spirv_vertex_size,
               desc->spirv_fragment, desc->spirv_fragment_size,
               &fx->loc, !(desc->flags & GFX_EFFECT_RIBBON))))
      return NULL;
   fx->flags = desc->flags;
   gl->pipelines.effect_count++;
   return fx;
}
#endif /* HAVE_SHADERPIPELINE */
#endif /* HAVE_SLANG */

#if defined(HAVE_SHADERPIPELINE) && (defined(HAVE_SLANG) || defined(HAVE_GLSL))
/* A menu effect's program, made when the menu installs it: from its
 * SPIR-V where slang can cross-compile it, else from its GLSL in the
 * context's dialect, as a build without slang has always drawn them */
static void *gfx_display_gl3_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   gl3_t *gl = (gl3_t*)data;
   void *fx  = NULL;
   if (!gl || !desc)
      return NULL;
#ifdef HAVE_SLANG
   if ((fx = gl3_effect_install_spirv(gl, desc)))
      return fx;
#endif
#ifdef HAVE_GLSL
   if (gl->glsl_effect_count < ARRAY_SIZE(gl->glsl_effects))
   {
      struct gl3_glsl_effect *gfx = &gl->glsl_effects[gl->glsl_effect_count];
      if (gl_glsl_effect_compile(&gfx->glsl, desc, gl->mvp_no_rot.data))
      {
         gfx->flags = desc->flags;
         gl->glsl_effect_count++;
         fx         = gfx;
      }
   }
#endif
   return fx;
}
#endif

#ifdef HAVE_SLANG
static bool gl3_init_pipelines(gl3_t *gl)
{
   if (!gl->pipelines.alpha_blend)
      gl->pipelines.alpha_blend = gl3_cross_compile_program(spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
                                                             spirv_alpha_blend_frag, spirv_alpha_blend_frag_size,
                                                             &gl->pipelines.alpha_blend_loc, true);
   if (!gl->pipelines.alpha_blend)
      return false;

   if (!gl->pipelines.music_mesh)
      gl->pipelines.music_mesh = gl3_cross_compile_program(spirv_music_mesh_vert, spirv_music_mesh_vert_size,
            spirv_music_mesh_frag, spirv_music_mesh_frag_size, &gl->pipelines.music_mesh_loc, true);
   /* Without it meshes are streamed through the alpha-blend program */
   if (!gl->pipelines.mesh)
      gl->pipelines.mesh = gl3_cross_compile_program(spirv_mesh_vert, spirv_mesh_vert_size,
                                                      spirv_alpha_blend_frag, spirv_alpha_blend_frag_size,
                                                      &gl->pipelines.mesh_loc, true);

   if (!gl->pipelines.font)
      gl->pipelines.font = gl3_cross_compile_program(spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
                                                      spirv_font_frag, spirv_font_frag_size,
                                                      &gl->pipelines.font_loc, true);
   if (!gl->pipelines.font)
      return false;

   if (gl->scrgb.active && !gl->pipelines.hdr_scrgb)
   {
      gl->pipelines.hdr_scrgb = gl3_split_program(
            spirv_hdr_scrgb_vert, spirv_hdr_scrgb_vert_size,
            spirv_hdr_scrgb_frag, spirv_hdr_scrgb_frag_size,
            &gl->pipelines.hdr_scrgb_loc);
      if (!gl->pipelines.hdr_scrgb)
         return false;

      /* Both output paths always draw the same upright quad. */
      glUseProgram(gl->pipelines.hdr_scrgb);
      glUniform4fv(gl->pipelines.hdr_scrgb_loc.flat_ubo_vertex,
            4, gl->mvp_no_rot.data);
      glUseProgram(0);
   }

   if (!gl->pipelines.stock_rect_tried)
      gl3_stock_rect_init(gl);
   if (!gl->pipelines.views_compose_tried)
      gl3_views_compose_init(gl);

   return true;
}
#endif /* HAVE_SLANG */

/**
 * gl3_get_fallback_shader_type:
 * @type                      : shader type which should be used if possible
 *
 * Returns a supported fallback shader type in case the given one is not supported.
 * For gl3, shader support is completely defined by the context driver shader flags.
 *
 * gl3_get_fallback_shader_type(RARCH_SHADER_NONE) returns a default shader type.
 * if gl3_get_fallback_shader_type(type) != type, type was not supported.
 *
 * Returns: A supported shader type.
 *  If RARCH_SHADER_NONE is returned, no shader backend is supported.
 **/
static enum rarch_shader_type gl3_get_fallback_shader_type(enum rarch_shader_type type)
{
#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
   int i;
   gfx_ctx_flags_t flags;
   flags.flags     = 0;
   video_context_driver_get_flags(&flags);

   /* No context driver advertises GFX_CTX_FLAGS_SHADERS_CG for the
    * "glcore" video driver -- audited x_ctx.c, wgl_ctx.c, drm_ctx.c,
    * wayland_ctx.c, etc.  Cg requires the legacy fixed-function / ARB
    * asm pipeline that Core Profile contexts don't expose, so no
    * RARCH_SHADER_CG path is wired up here.  GLSL and slang are both
    * Core Profile-compatible and remain valid: context drivers
    * advertise SLANG for glcore, or GLSL where the build has no slang
    * to draw through. */
   if (type != RARCH_SHADER_GLSL && type != RARCH_SHADER_SLANG)
   {
      type = GL3_DEFAULT_SHADER_TYPE;

      if (type != RARCH_SHADER_GLSL && type != RARCH_SHADER_SLANG)
         type = RARCH_SHADER_SLANG;
   }

   for (i = 0; i < 2; i++)
   {
      switch (type)
      {
         case RARCH_SHADER_GLSL:
#ifdef HAVE_GLSL
            if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL))
               return type;
#endif
            type = RARCH_SHADER_SLANG;
            break;

         case RARCH_SHADER_SLANG:
#ifdef HAVE_SLANG
            if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG))
               return type;
#endif
            type = RARCH_SHADER_GLSL;
            break;

         default:
            return RARCH_SHADER_NONE;
      }
   }
#endif
   return RARCH_SHADER_NONE;
}

#ifdef HAVE_SLANG
static bool gl3_init_default_filter_chain(gl3_t *gl)
{
   if (!gl->ctx_driver)
      return false;

   if (gl->filter_chain_default)
      return true;

   gl->filter_chain_default = gl3_filter_chain_create_default(
         gl->video_info.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST);

   if (!gl->filter_chain_default)
   {
      RARCH_ERR("[GLCore] Failed to create default filter chain.\n");
      return false;
   }

   return true;
}

/* Frees the view chains from index first on, and with frame the
 * headset's whole-frame chains. */
static void gl3_views_free_chains(gl3_t *gl, unsigned first, bool frame)
{
   unsigned i;
   video_views_chains_t *set = &gl->views.chains;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (set->preset[i])
         gl3_filter_chain_free((gl3_filter_chain_t*)set->preset[i]);
      if (set->stock[i])
         gl3_filter_chain_free((gl3_filter_chain_t*)set->stock[i]);
      set->preset[i] = NULL;
      set->stock[i]  = NULL;
#ifdef HAVE_GL3_XR
      if (gl->xr.chains[i])
         gl3_filter_chain_free(gl->xr.chains[i]);
      if (gl->xr.stock[i])
         gl3_filter_chain_free(gl->xr.stock[i]);
      if (gl->xr.shrink[i])
         gl3_filter_chain_free(gl->xr.shrink[i]);
      gl->xr.chains[i] = NULL;
      gl->xr.stock[i]  = NULL;
      gl->xr.shrink[i] = NULL;
#endif
   }
#ifdef HAVE_GL3_XR
   if (frame)
   {
      if (gl->xr.frame_chain)
         gl3_filter_chain_free(gl->xr.frame_chain);
      if (gl->xr.frame_stock)
         gl3_filter_chain_free(gl->xr.frame_stock);
      if (gl->xr.frame_shrink)
         gl3_filter_chain_free(gl->xr.frame_shrink);
      gl->xr.frame_chain  = NULL;
      gl->xr.frame_stock  = NULL;
      gl->xr.frame_shrink = NULL;
   }
   gl->xr.stock_failed  = false;
   gl->xr.shrink_failed = false;
#endif
   gl->views.copy_failed  = 0;
}

/* Frees the views' copies of the frame from index first on. */
static void gl3_views_free_copies(gl3_t *gl, unsigned first)
{
   unsigned i;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (gl->views.tex[i])
         glDeleteTextures(1, &gl->views.tex[i]);
      gl->views.tex[i]      = 0;
      gl->views.tex_dims[i] = 0;
   }
   gl->views.copied &= (1u << first) - 1u;
}

/* Preset chains for views [0, count). Never called from frame():
 * parsing a preset reads settings and replaces the file-watch list, so
 * it runs only where the main thread waits. */
static void gl3_views_build_chains(gl3_t *gl)
{
   unsigned i;
   video_views_chains_t *set = &gl->views.chains;
   set->preset_failed        = false;
   set->preset_waits         = false;
   if (!*gl->views.preset)
      return;
   for (i = 0; i < set->count; i++)
   {
      if (set->preset[i])
         continue;
      /* A view is a rectangle of the frame: read where it lies. */
      set->preset[i] = gl3_filter_chain_create_from_preset(
            gl->views.preset, gl->video_info.smooth
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST, true, false, false,
            gl->filter_chain, &gl->views.files);
      if (!set->preset[i])
      {
         set->preset_failed = true;
         RARCH_ERR("[GLCore] Failed to create view %u's preset: \"%s\".\n",
               i, gl->views.preset);
      }
   }
#ifdef HAVE_GL3_XR
   /* With a headset, its own: one per view and one for the whole frame,
    * drawn from copies. */
   for (i = 0; gl->xr.host && i <= gl->views.chains.count; i++)
   {
      gl3_filter_chain_t **chain = (i < gl->views.chains.count)
         ? &gl->xr.chains[i] : &gl->xr.frame_chain;
      if (*chain)
         continue;
      *chain = gl3_filter_chain_create_from_preset(gl->views.preset,
            gl->video_info.smooth
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST, false, true, false,
            gl->filter_chain, &gl->views.files);
      if (!*chain)
         RARCH_ERR("[OpenXR] Failed to create the headset's preset: \"%s\".\n",
               gl->views.preset);
   }
#endif
   video_shader_files_free(gl->views.files);
   gl->views.files = NULL;
}

/* The media viewer's chain for the preset. Its passes convert HDR
 * pictures for an HDR output only. */
static gl3_filter_chain_t *gl3_media_chain(gl3_t *gl, void **files)
{
   if (!gl->media_shader_tried && *gl->views.preset && gl->filter_chain)
   {
      gl->media_shader_tried = true;
      gl->media_shader_chain = gl3_filter_chain_create_from_preset(
            gl->views.preset, gl->video_info.smooth
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST, false, false, gl->scrgb.active,
            gl->filter_chain, files);
   }
   return gl->media_shader_chain;
}

/* Of @count chains that a load built for the views, those they lack put
 * in their place, and NULL after */
static void gl3_views_take_ready(gl3_t *gl, gl3_filter_chain_t **ready,
      unsigned count)
{
   unsigned i;
   for (i = 0; i < count && i < gl->views.chains.count; i++)
      if (     ready[i] && !gl->views.chains.preset[i]
            && gl3_filter_chain_finalize(ready[i], gl->filter_chain))
      {
         gl->views.chains.preset[i] = ready[i];
         ready[i]                   = NULL;
      }
}

/* Likewise for image screens, @screens[] each one's. One that got another
 * chain meanwhile asks again if it still wants this one; with @failed
 * they do not until the preset changes. */
static void gl3_views_take_images(gl3_t *gl, gl3_filter_chain_t **ready,
      const uint8_t *screens, unsigned count, bool failed)
{
   unsigned i;
   video_views_chains_t *set = &gl->views.chains;
   for (i = 0; i < count; i++)
   {
      unsigned s = screens[i];
      if (set->image[s])
         continue;
      if (failed || !gl3_filter_chain_finalize(ready[i], gl->filter_chain))
      {
         gl->views.own.image_failed |= 1u << s;
         RARCH_ERR("[GLCore] Failed to create screen %u's preset: \"%s\".\n",
               s + 1, gl->views.preset);
         continue;
      }
      set->image[s]      = ready[i];
      set->image_gen[s]  = 0;
      set->image_slot[s] = 0;
      ready[i]           = NULL;
   }
}

/* The view chains follow the main chain's preset; NULL or empty for
 * none. @ready: @count chains of it a load built ahead for the views, or
 * NULL; those taken are NULL after. */
static void gl3_views_set_preset(gl3_t *gl, const char *path,
      gl3_filter_chain_t **ready, unsigned count)
{
   unsigned i;
   gl3_views_compose_reset(gl);
   strlcpy(gl->views.preset, path ? path : "", sizeof(gl->views.preset));
   gl3_views_free_chains(gl, 0, true);
   gl->views.chains.stock_failed = false;
   /* Image chains from the main preset borrow it: they go with it */
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (gl->views.chains.image[i] && !gl->views.chains.image_gen[i])
      {
         gl3_filter_chain_free_retired(
               (gl3_filter_chain_t*)gl->views.chains.image[i]);
         gl->views.chains.image[i] = NULL;
      }
#ifdef HAVE_GL3_XR
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (gl->xr.own.image[i] && !gl->xr.own.image_gen[i])
      {
         gl3_filter_chain_free_retired(
               (gl3_filter_chain_t*)gl->xr.own.image[i]);
         gl->xr.own.image[i] = NULL;
      }
#endif
   gl->views.own.image_failed = 0;
   gl3_views_take_ready(gl, ready, count);
   gl3_views_build_chains(gl);
   gl3_filter_chain_free(gl->media_shader_chain);
   gl->media_shader_chain = NULL;
   gl->media_shader_tried = false;
   gl->media_shader_wanted = false;
   if (*gl->views.preset)
      gl->media_shader_used = false;
   gl3_publish_flags(gl);
}

static bool gl3_init_filter_chain_preset(gl3_t *gl, const char *shader_path)
{
   void *files     = NULL;
   bool media_used = gl->media_shader_used;
   if (!gl->ctx_driver)
      return false;

   gl->filter_chain = gl3_filter_chain_create_from_preset(
         shader_path,
         gl->video_info.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST,
         (gl->flags & GL3_FLAG_HW_RENDER_ENABLE) != 0, false, false, NULL,
         &files);

   if (!gl->filter_chain)
   {
      RARCH_ERR("[GLCore] Failed to create preset: \"%s\".\n", shader_path);
      video_shader_files_free(files);
      return false;
   }

   if (!video_shader_check_hdr_output(
            gl3_filter_chain_get_preset(gl->filter_chain),
            gl->scrgb.active ? (gl->scrgb.pq_out ? 1 : 2) : 0))
   {
      RARCH_ERR("[GLCore] Shader HDR encoding requires a matching output.\n");
      gl3_filter_chain_free(gl->filter_chain);
      gl->filter_chain = NULL;
      video_shader_files_free(files);
      return false;
   }

   gl->views.files = video_shader_files_ref(files);
   gl3_views_set_preset(gl, shader_path, NULL, 0);
   if (media_used)
      gl3_media_chain(gl, &files);
   video_shader_files_free(files);

   return true;
}
#endif /* HAVE_SLANG */

static const shader_backend_t *gl3_shader_driver_set_backend(
      enum rarch_shader_type type)
{
   enum rarch_shader_type fallback = gl3_get_fallback_shader_type(type);
   if (fallback != type)
      RARCH_ERR("[GLCore] Shader backend %d not supported, falling back to %d.\n", type, fallback);

   switch (fallback)
   {
#ifdef HAVE_GLSL
      case RARCH_SHADER_GLSL:
         RARCH_LOG("[GLCore] Using GLSL shader backend.\n");
         return &gl_glsl_backend;
#endif
      default:
         RARCH_LOG("[GLCore] No supported shader backend.\n");
         return NULL;
   }
}

static bool gl3_shader_driver_init(gl3_video_shader_ctx_init_t *init)
{
   void            *tmp = NULL;

   if (!init->shader || !init->shader->init)
   {
      init->shader = gl3_shader_driver_set_backend(init->shader_type);

      if (!init->shader)
         return false;
   }

   tmp = init->shader->init(init->data, init->path);

   if (!tmp)
      return false;

   init->shader_data = tmp;

   return true;
}

static void gl3_renderchain_recompute_pass_sizes(
      gl3_t *gl,
      unsigned width, unsigned height,
      unsigned vp_width, unsigned vp_height)
{
   size_t i;
   bool size_modified      = false;
   GLint max_size          = 0;
   unsigned last_dims      = VIDEO_SCALE_PACK(width, height);
   unsigned last_max_dims  = VIDEO_SCALE_PACK(
         RARCH_SCALE_BASE * gl->video_info.input_scale,
         RARCH_SCALE_BASE * gl->video_info.input_scale);
   /* width x height stays the core's frame while last_dims moves on
    * with each pass; an "original" pass is sized from it, and from
    * the largest frame the core can send */
   unsigned orig_max       = RARCH_SCALE_BASE * gl->video_info.input_scale;

   /* Every frame comes by here: asked once */
   if (!gl->max_texture_size)
      glGetIntegerv(GL_MAX_TEXTURE_SIZE, &gl->max_texture_size);
   max_size                = gl->max_texture_size;

   /* Calculate viewports for FBOs. */
   for (i = 0; i < gl->chain.num_fbo_passes; i++)
   {
      struct video_fbo_rect *fbo_rect    = &gl->chain.fbo_rect[i];
      struct gfx_fbo_scale *fbo_scale    = &gl->chain.fbo_scale[i];
      /* The axes scale apart from each other -- a pass can be absolute
       * on one and relative on the other -- so each is found on its own
       * here and the two are joined only when they are stored, which is
       * what stops a pass ever holding half an update. */
      unsigned img_w                     = VIDEO_SCALE_W(fbo_rect->img_dims);
      unsigned img_h                     = VIDEO_SCALE_H(fbo_rect->img_dims);
      unsigned max_img_w                 =
            VIDEO_SCALE_W(fbo_rect->max_img_dims);
      unsigned max_img_h                 =
            VIDEO_SCALE_H(fbo_rect->max_img_dims);

      switch (fbo_scale->type_x)
      {
         case RARCH_SCALE_INPUT:
            img_w     = fbo_scale->scale_x * VIDEO_SCALE_W(last_dims);
            max_img_w = VIDEO_SCALE_W(last_max_dims) * fbo_scale->scale_x;
            break;

         case RARCH_SCALE_ABSOLUTE:
            img_w     = max_img_w = fbo_scale->abs_x;
            break;

         case RARCH_SCALE_VIEWPORT:
            if (gl->rotation % 180 == 90)
               img_w  = max_img_w = fbo_scale->scale_x * vp_height;
            else
               img_w  = max_img_w = fbo_scale->scale_x * vp_width;
            break;

         case RARCH_SCALE_ORIGINAL:
            img_w     = width      * fbo_scale->scale_x;
            max_img_w = orig_max   * fbo_scale->scale_x;
            break;
      }

      switch (fbo_scale->type_y)
      {
         case RARCH_SCALE_INPUT:
            img_h     = VIDEO_SCALE_H(last_dims) * fbo_scale->scale_y;
            max_img_h = VIDEO_SCALE_H(last_max_dims) * fbo_scale->scale_y;
            break;

         case RARCH_SCALE_ABSOLUTE:
            img_h     = max_img_h = fbo_scale->abs_y;
            break;

         case RARCH_SCALE_VIEWPORT:
            if (gl->rotation % 180 == 90)
               img_h  = max_img_h = fbo_scale->scale_y * vp_width;
            else
               img_h  = max_img_h = fbo_scale->scale_y * vp_height;
            break;

         case RARCH_SCALE_ORIGINAL:
            img_h     = height     * fbo_scale->scale_y;
            max_img_h = orig_max   * fbo_scale->scale_y;
            break;
      }

      if (img_w > (unsigned)max_size)
      {
         size_modified = true;
         img_w         = max_size;
      }

      if (img_h > (unsigned)max_size)
      {
         size_modified = true;
         img_h         = max_size;
      }

      if (max_img_w > (unsigned)max_size)
      {
         size_modified = true;
         max_img_w     = max_size;
      }

      if (max_img_h > (unsigned)max_size)
      {
         size_modified = true;
         max_img_h     = max_size;
      }

      if (size_modified)
         RARCH_WARN("[GLCore] FBO textures exceeded maximum size of GPU (%dx%d). Resizing to fit.\n", max_size, max_size);

      fbo_rect->img_dims     = VIDEO_SCALE_PACK(img_w, img_h);
      fbo_rect->max_img_dims = VIDEO_SCALE_PACK(max_img_w, max_img_h);

      last_dims              = fbo_rect->img_dims;
      last_max_dims          = fbo_rect->max_img_dims;
   }
}

static void gl3_create_fbo_texture(gl3_t *gl,
      unsigned pass, GLuint texture)
{
   GLint mag_filter;
   GLint min_filter;
   bool smooth;
   bool fp_fbo       = false;
   bool srgb_fbo     = false;
   unsigned tex_w    = VIDEO_SCALE_W(gl->chain.fbo_rect[pass].dims);
   unsigned tex_h    = VIDEO_SCALE_H(gl->chain.fbo_rect[pass].dims);

   if (!gl->chain.shader->filter_type(gl->chain.shader_data, pass + 2, &smooth))
      smooth = gl->video_info.smooth;

   mag_filter = smooth ? GL_LINEAR : GL_NEAREST;
   min_filter = gl->chain.shader->mipmap_input(gl->chain.shader_data, pass + 2)
      ? (smooth ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST)
      : mag_filter;

   glBindTexture(GL_TEXTURE_2D, texture);

   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);

   fp_fbo = gl->chain.fbo_scale[pass].flags & FBO_SCALE_FLAG_FP_FBO;
   if (fp_fbo && !gl->chain.fp_fbo_supported)
   {
      RARCH_ERR("[GLCore] Floating-point FBO was requested, but is not supported. Falling back to UNORM. Result may band/clip/etc.!\n");
      fp_fbo = false;
   }
   if (fp_fbo)
   {
      RARCH_LOG("[GLCore] FBO pass #%d is floating-point.\n", pass);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, tex_w, tex_h, 0,
            GL_RGBA, GL_FLOAT, NULL);
   }
   else
   {
      srgb_fbo = gl->chain.fbo_scale[pass].flags & FBO_SCALE_FLAG_SRGB_FBO;
      if (srgb_fbo && !gl->chain.srgb_fbo_supported)
      {
         RARCH_ERR("[GLCore] sRGB FBO was requested, but is not supported. Falling back to UNORM. Result may band/clip/etc.!\n");
         srgb_fbo = false;
      }
      if (srgb_fbo && !gl->chain.force_srgb_disable)
      {
         RARCH_LOG("[GLCore] FBO pass #%d is sRGB.\n", pass);
         glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, tex_w, tex_h, 0,
               GL_RGBA, GL_UNSIGNED_BYTE, NULL);
      }
      else
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex_w, tex_h, 0,
               GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   }

   glBindTexture(GL_TEXTURE_2D, 0);
}

/* The filter and wrap that a GLSL preset's first pass reads the frame
 * with, for the texture that is bound */
static void gl3_chain_frame_params(gl3_t *gl)
{
   GLint mag_filter;
   bool smooth;
   if (!gl->chain.shader->filter_type(gl->chain.shader_data, 1, &smooth))
      smooth  = gl->video_info.smooth;
   mag_filter = smooth ? GL_LINEAR : GL_NEAREST;
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
         gl->chain.mipmap_active
         ? (smooth ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST)
         : mag_filter);
}

static bool gl3_create_fbo_targets(gl3_t *gl)
{
   unsigned i;
   struct gfx_fbo_scale scale, scale_last;

   gl->chain.active               = true;
   gl->chain.mipmap_active        = gl->chain.shader->mipmap_input(gl->chain.shader_data, 1);
   gl->chain.fp_fbo_supported     = gl_check_capability(GL_CAPS_FP_FBO);
   gl->chain.srgb_fbo_supported   = gl_check_capability(GL_CAPS_SRGB_FBO);
   gl->chain.force_srgb_disable   = config_get_ptr()->bools.video_force_srgb_disable;
   gl->chain.fbo_feedback         = 0;
   gl->chain.fbo_feedback_pass    = 0;
   gl->chain.fbo_feedback_texture = 0;
   gl->chain.num_fbo_passes       = gl->chain.shader->num_shaders(gl->chain.shader_data);
   gl->chain.num_prev_textures    = gl->chain.shader->get_prev_textures(gl->chain.shader_data);
   if (gl->chain.num_prev_textures < 1)
      gl->chain.num_prev_textures = 1;

   memcpy(gl->chain.tex_info.coord, gl3_vertexes, sizeof(gl->chain.tex_info.coord));
   gl->chain.coords.vertex        = gl->chain.vertex_ptr;
   gl->chain.coords.tex_coord     = gl->chain.tex_info.coord;
   gl->chain.coords.color         = gl3_colors;
   gl->chain.coords.lut_tex_coord = gl3_vertexes;
   gl->chain.coords.vertices      = 4;

   for (i = 0; i < gl->chain.num_prev_textures; i++)
   {
      gl->chain.prev_info[i].tex           = gl->textures[0].tex;
      gl->chain.prev_info[i].input_size[0] = RARCH_SCALE_BASE * gl->video_info.input_scale;
      gl->chain.prev_info[i].input_size[1] = RARCH_SCALE_BASE * gl->video_info.input_scale;
      gl->chain.prev_info[i].tex_size[0]   = RARCH_SCALE_BASE * gl->video_info.input_scale;
      gl->chain.prev_info[i].tex_size[1]   = RARCH_SCALE_BASE * gl->video_info.input_scale;
      memcpy(gl->chain.prev_info[i].coord, gl3_vertexes, sizeof(gl->chain.prev_info[i].coord));
   }

   if (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
   {
      /* Every slot of a threaded core's ring is drawn as the frame in
       * its turn, not only the one current now: one left as made
       * repeats and filters linearly, which bleeds the far edge into
       * the frame's border. */
      for (i = 0; i < 3; i++)
      {
         GLuint tex = gl->hw_ring_texture[i];
         if (!i && !tex)
            tex = gl->hw_render_texture;
         if (!tex)
            continue;
         glBindTexture(GL_TEXTURE_2D, tex);
         gl3_chain_frame_params(gl);
      }
   }
   else
   {
      /* Slang sets these at each draw, GLSL once: what it left is on
       * the textures that stay */
      for (i = 0; i < GL_CORE_NUM_TEXTURES; i++)
      {
         if (!gl->textures[i].tex)
            continue;
         glBindTexture(GL_TEXTURE_2D, gl->textures[i].tex);
         gl3_chain_frame_params(gl);
      }
   }
   glBindTexture(GL_TEXTURE_2D, 0);

   if (gl->chain.num_fbo_passes == 0)
      return true;

   scale_last.flags = 0;
   gl->chain.shader->shader_scale(gl->chain.shader_data, gl->chain.num_fbo_passes, &scale_last);

   /* The last pass gets an FBO of its own, drawn to the backbuffer by
    * the stock pass after it, only when the image would differ drawn
    * straight there: a scale other than the viewport at 1.0, an FBO
    * format, or the feedback the preset asks of it. */
   {
      unsigned feedback_pass;
      bool last_fbo = (scale_last.flags & FBO_SCALE_FLAG_VALID)
         && (  !GFX_FBO_SCALE_IS_VIEWPORT(&scale_last)
             || (  gl->chain.shader->get_feedback_pass(gl->chain.shader_data,
                      &feedback_pass)
                && feedback_pass == gl->chain.num_fbo_passes - 1));
      if (!last_fbo && --gl->chain.num_fbo_passes == 0)
         return true;
   }

   scale.flags = 0;
   gl->chain.shader->shader_scale(gl->chain.shader_data, 1, &scale);

   if (!(scale.flags & FBO_SCALE_FLAG_VALID))
   {
      scale.scale_x    = 1.0f;
      scale.scale_y    = 1.0f;
      scale.type_x     = RARCH_SCALE_INPUT;
      scale.type_y     = RARCH_SCALE_INPUT;
      scale.flags     |= FBO_SCALE_FLAG_VALID;
   }

   gl->chain.fbo_scale[0] = scale;

   for (i = 1; i < gl->chain.num_fbo_passes; i++)
   {
      gl->chain.shader->shader_scale(gl->chain.shader_data, i + 1, &gl->chain.fbo_scale[i]);

      if (!(gl->chain.fbo_scale[i].flags & FBO_SCALE_FLAG_VALID))
      {
         gl->chain.fbo_scale[i].scale_x = gl->chain.fbo_scale[i].scale_y = 1.0f;
         gl->chain.fbo_scale[i].type_x  = gl->chain.fbo_scale[i].type_y  =
            RARCH_SCALE_INPUT;
         gl->chain.fbo_scale[i].flags  |= FBO_SCALE_FLAG_VALID;
      }
   }

   gl3_renderchain_recompute_pass_sizes(
         gl,
         RARCH_SCALE_BASE * gl->video_info.input_scale,
         RARCH_SCALE_BASE * gl->video_info.input_scale,
         VIDEO_SCALE_W(gl->video_dims),
         VIDEO_SCALE_H(gl->video_dims));

   glGenFramebuffers(gl->chain.num_fbo_passes, gl->chain.fbo);
   glGenTextures(gl->chain.num_fbo_passes, gl->chain.fbo_texture);

   for (i = 0; i < gl->chain.num_fbo_passes; i++)
   {
      unsigned img_dims              = gl->chain.fbo_rect[i].img_dims;

      gl->chain.fbo_rect[i].dims     = VIDEO_SCALE_PACK(
            next_pow2(VIDEO_SCALE_W(img_dims)),
            next_pow2(VIDEO_SCALE_H(img_dims)));
      RARCH_LOG("[GLCore] Creating FBO %d @ %ux%u.\n", i,
            VIDEO_SCALE_W(gl->chain.fbo_rect[i].dims),
            VIDEO_SCALE_H(gl->chain.fbo_rect[i].dims));

      if (gl->chain.fbo[i] == 0 || gl->chain.fbo_texture[i] == 0)
         goto error;

      gl3_create_fbo_texture(gl, i, gl->chain.fbo_texture[i]);

      glBindFramebuffer(GL_FRAMEBUFFER, gl->chain.fbo[i]);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl->chain.fbo_texture[i], 0);
      if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
         goto error;
   }

   if (gl->chain.shader->get_feedback_pass(gl->chain.shader_data, &gl->chain.fbo_feedback_pass))
   {
      if (gl->chain.fbo_feedback_pass < gl->chain.num_fbo_passes)
      {
         unsigned fb_dims =
               gl->chain.fbo_rect[gl->chain.fbo_feedback_pass].dims;

         RARCH_LOG("[GLCore] Creating feedback FBO %d @ %ux%u.\n", i,
               VIDEO_SCALE_W(fb_dims), VIDEO_SCALE_H(fb_dims));

         glGenFramebuffers(1, &gl->chain.fbo_feedback);
         if (!gl->chain.fbo_feedback)
            goto error;

         glGenTextures(1, &gl->chain.fbo_feedback_texture);
         if (!gl->chain.fbo_feedback_texture)
            goto error;

         gl3_create_fbo_texture(gl, gl->chain.fbo_feedback_pass, gl->chain.fbo_feedback_texture);

         glBindFramebuffer(GL_FRAMEBUFFER, gl->chain.fbo_feedback);
         glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl->chain.fbo_feedback_texture, 0);
         if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            goto error;
      }
      else
         RARCH_WARN("[GLCore] Tried to create feedback FBO of pass #%u, but there are only %d FBO passes. Will use input texture as feedback texture.\n",
               gl->chain.fbo_feedback_pass, gl->chain.num_fbo_passes);
   }

   return true;

error:
   RARCH_ERR("[GLCore] Failed to set up frame buffer objects. Multi-pass shading will not work.\n");
   if (gl->chain.fbo_feedback_texture)
   {
      glDeleteTextures(1, &gl->chain.fbo_feedback_texture);
      gl->chain.fbo_feedback_texture = 0;
   }
   if (gl->chain.fbo_feedback)
   {
      glDeleteFramebuffers(1, &gl->chain.fbo_feedback);
      gl->chain.fbo_feedback = 0;
   }
   glDeleteTextures(gl->chain.num_fbo_passes, gl->chain.fbo_texture);
   glDeleteFramebuffers(gl->chain.num_fbo_passes, gl->chain.fbo);
   gl->chain.num_fbo_passes = 0;
   return false;
}

/* @later: @shader_path is left for the frontend to load */
static bool gl3_init_filter_chain_with_path(gl3_t *gl,
      const char *shader_path, bool later)
{
   enum rarch_shader_type parse_type = video_shader_parse_type(shader_path);
   enum rarch_shader_type type       = gl3_get_fallback_shader_type(parse_type);

   gl->filter_chain            = NULL;
   gl->chain.shader            = NULL;
   gl->chain.shader_data       = NULL;
   gl->chain.num_fbo_passes    = 0;
   gl->chain.num_prev_textures = 0;
   gl->chain.active               = false;
   gl->chain.mipmap_active        = false;
   gl->chain.fbo_feedback_texture = 0;

   if (type == RARCH_SHADER_NONE)
   {
      RARCH_ERR("[GLCore] The current context supports no available shader backend.\n");
      return false;
   }

   if (type != parse_type)
   {
      if (shader_path && *shader_path)
         RARCH_WARN("[GLCore] Shader preset %s is using unsupported shader type %s, falling back to stock %s.\n",
            shader_path, video_shader_type_to_str(parse_type), video_shader_type_to_str(type));

      shader_path = NULL;
   }

#ifdef HAVE_GLSL
   /* Whatever the backend: a menu effect that cannot be cross-compiled
    * is made from GLSL in this dialect */
   gl_glsl_set_context_type(
#ifdef HAVE_OPENGLES
            false,
#else
            true,
#endif
            gl->version_major, gl->version_minor);
   gl_glsl_set_viewer_hdr(gl->scrgb.active);
#endif

#ifdef HAVE_SLANG
   /* The menu/HDR compositor belongs to the context, including when a
    * GLSL preset draws the content. Compile it during preset loading. */
   if (!gl3_init_pipelines(gl))
   {
      RARCH_ERR("[GLCore] Failed to cross-compile menu pipelines.\n");
      return false;
   }
   if (type == RARCH_SHADER_SLANG)
   {
      RARCH_LOG("[GLCore] Using Slang shader backend.\n");

      gl->chain.active = false;

      if (!shader_path || !*shader_path || later)
      {
         RARCH_LOG("[GLCore] Loading stock shader.\n");
         return gl3_init_default_filter_chain(gl);
      }
      else if (!gl3_init_filter_chain_preset(gl, shader_path))
         return gl3_init_default_filter_chain(gl);
      else
         return true;
   }
   else
#endif
   {
      gl3_video_shader_ctx_init_t init_data;
      bool ret = false;

      gl->chain.active = true;

      init_data.shader_type             = type;
      init_data.shader                  = NULL;
      init_data.shader_data             = NULL;
      init_data.data                    = gl;
      init_data.path                    = later ? NULL : shader_path;

      if (gl3_shader_driver_init(&init_data))
      {
         gl->chain.shader               = init_data.shader;
         gl->chain.shader_data          = init_data.shader_data;

         return gl3_create_fbo_targets(gl);
      }

      RARCH_ERR("[GLCore] Failed to initialize shader, falling back to stock.\n");

      init_data.shader                  = NULL;
      init_data.shader_data             = NULL;
      init_data.path                    = NULL;

      ret                               = gl3_shader_driver_init(&init_data);

      gl->chain.shader                  = init_data.shader;
      gl->chain.shader_data             = init_data.shader_data;

      return ret && gl3_create_fbo_targets(gl);
   }
}

#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
static bool gl3_load_ctx_get(gl3_t *gl);
#endif

static bool gl3_init_filter_chain(gl3_t *gl)
{
   const char *path = video_shader_get_current_shader_preset();
   bool later       = false;
#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
   /* The frontend loads one that is left, beside the frames */
   if (gl->video_info.shader_later && path && *path)
   {
      enum rarch_shader_type type = video_shader_parse_type(path);
      later = (type == RARCH_SHADER_SLANG || type == RARCH_SHADER_GLSL)
         && gl3_get_fallback_shader_type(type) == type
         && gl3_load_ctx_get(gl);
   }
#endif
   return gl3_init_filter_chain_with_path(gl, path, later);
}

#ifdef GL_DEBUG
#ifdef HAVE_OPENGLES3
#define DEBUG_CALLBACK_TYPE GL_APIENTRY
#define GL_DEBUG_SOURCE_API GL_DEBUG_SOURCE_API_KHR
#define GL_DEBUG_SOURCE_WINDOW_SYSTEM GL_DEBUG_SOURCE_WINDOW_SYSTEM_KHR
#define GL_DEBUG_SOURCE_SHADER_COMPILER GL_DEBUG_SOURCE_SHADER_COMPILER_KHR
#define GL_DEBUG_SOURCE_THIRD_PARTY GL_DEBUG_SOURCE_THIRD_PARTY_KHR
#define GL_DEBUG_SOURCE_APPLICATION GL_DEBUG_SOURCE_APPLICATION_KHR
#define GL_DEBUG_SOURCE_OTHER GL_DEBUG_SOURCE_OTHER_KHR
#define GL_DEBUG_TYPE_ERROR GL_DEBUG_TYPE_ERROR_KHR
#define GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR_KHR
#define GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR_KHR
#define GL_DEBUG_TYPE_PORTABILITY GL_DEBUG_TYPE_PORTABILITY_KHR
#define GL_DEBUG_TYPE_PERFORMANCE GL_DEBUG_TYPE_PERFORMANCE_KHR
#define GL_DEBUG_TYPE_MARKER GL_DEBUG_TYPE_MARKER_KHR
#define GL_DEBUG_TYPE_PUSH_GROUP GL_DEBUG_TYPE_PUSH_GROUP_KHR
#define GL_DEBUG_TYPE_POP_GROUP GL_DEBUG_TYPE_POP_GROUP_KHR
#define GL_DEBUG_TYPE_OTHER GL_DEBUG_TYPE_OTHER_KHR
#define GL_DEBUG_SEVERITY_HIGH GL_DEBUG_SEVERITY_HIGH_KHR
#define GL_DEBUG_SEVERITY_MEDIUM GL_DEBUG_SEVERITY_MEDIUM_KHR
#define GL_DEBUG_SEVERITY_LOW GL_DEBUG_SEVERITY_LOW_KHR
#else
#define DEBUG_CALLBACK_TYPE APIENTRY
#endif
static void DEBUG_CALLBACK_TYPE gl3_debug_cb(GLenum source, GLenum type,
      GLuint id, GLenum severity, GLsizei length,
      const GLchar *message, void *userParam)
{
   const char      *src = NULL;
   const char *typestr  = NULL;
   gl3_t *gl = (gl3_t*)userParam; /* Useful for debugger. */

   (void)gl;
   (void)id;
   (void)length;

   switch (source)
   {
      case GL_DEBUG_SOURCE_API:
         src = "API";
         break;
      case GL_DEBUG_SOURCE_WINDOW_SYSTEM:
         src = "Window system";
         break;
      case GL_DEBUG_SOURCE_SHADER_COMPILER:
         src = "Shader compiler";
         break;
      case GL_DEBUG_SOURCE_THIRD_PARTY:
         src = "3rd party";
         break;
      case GL_DEBUG_SOURCE_APPLICATION:
         src = "Application";
         break;
      case GL_DEBUG_SOURCE_OTHER:
         src = "Other";
         break;
      default:
         src = "Unknown";
         break;
   }

   switch (type)
   {
      case GL_DEBUG_TYPE_ERROR:
         typestr = "Error";
         break;
      case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR:
         typestr = "Deprecated behavior";
         break;
      case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR:
         typestr = "Undefined behavior";
         break;
      case GL_DEBUG_TYPE_PORTABILITY:
         typestr = "Portability";
         break;
      case GL_DEBUG_TYPE_PERFORMANCE:
         typestr = "Performance";
         break;
      case GL_DEBUG_TYPE_MARKER:
         typestr = "Marker";
         break;
      case GL_DEBUG_TYPE_PUSH_GROUP:
         typestr = "Push group";
         break;
      case GL_DEBUG_TYPE_POP_GROUP:
        typestr = "Pop group";
        break;
      case GL_DEBUG_TYPE_OTHER:
        typestr = "Other";
        break;
      default:
        typestr = "Unknown";
        break;
   }

   switch (severity)
   {
      case GL_DEBUG_SEVERITY_HIGH:
         RARCH_ERR("[GL debug (High, %s, %s)] %s\n", src, typestr, message);
         break;
      case GL_DEBUG_SEVERITY_MEDIUM:
         RARCH_WARN("[GL debug (Medium, %s, %s)] %s\n", src, typestr, message);
         break;
      case GL_DEBUG_SEVERITY_LOW:
         RARCH_LOG("[GL debug (Low, %s, %s)] %s\n", src, typestr, message);
         break;
   }
}

static void gl3_begin_debug(gl3_t *gl)
{
   if (gl_check_capability(GL_CAPS_DEBUG))
   {
#ifdef HAVE_OPENGLES3
      glDebugMessageCallbackKHR(gl3_debug_cb, gl);
      glDebugMessageControlKHR(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
      glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
      glEnable(GL_DEBUG_OUTPUT_KHR);
#else
      glDebugMessageCallback(gl3_debug_cb, gl);
      glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE, GL_DONT_CARE, 0, NULL, GL_TRUE);
      glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
      glEnable(GL_DEBUG_OUTPUT);
#endif
      RARCH_LOG("[GLCore] GL debugging enabled.\n");
   }
   else
      RARCH_ERR("[GLCore] Neither GL_KHR_debug nor GL_ARB_debug_output are implemented. Cannot start GL debugging.\n");
}
#endif

static void gl3_set_viewport_wrapper(void *data,
      unsigned dims,
      bool force_full, bool allow_rotate)
{
   gl3_t *gl = (gl3_t*)data;
   gl3_set_viewport(gl, dims,
         force_full, allow_rotate);
}


static void *gl3_init(const video_info_t *video)
{
   unsigned full_x, full_y;
   settings_t *settings                 = config_get_ptr();
   bool video_gpu_record                = settings->bools.video_gpu_record;
   bool force_fullscreen                = false;
   int interval                         = 0;
   unsigned mode_dims                  = 0;
   unsigned win_dims                    = 0;
   unsigned temp_dims                  = 0;
   const char *vendor                   = NULL;
   const char *renderer                 = NULL;
   const char *version                  = NULL;
   char *err_string                     = NULL;
   gl3_t *gl                            = (gl3_t*)calloc(1, sizeof(gl3_t));
   const gfx_ctx_driver_t *ctx_driver   = NULL;
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();

   /* gl must exist before the context lookup writes its flags. */
   if (!gl || !(ctx_driver = gl3_get_context(gl)))
      goto error;
   video_mvp_unit(gl->mvp_no_rot.data, 0);
   video_mvp_unit(gl->mvp_no_rot_yflip.data, 1);
   gl3_update_rotation(gl);
#ifdef HAVE_RECORD_PYROWAVE_GL
   retro_atomic_int_init(&gl->pyrowave_format, 0);
#endif

   /* Latched here, inside the wrapper's blocking CMD_INIT (the main
    * thread is parked in send-and-wait, so the settings read is
    * race-free), for every later gl3_core_context_is_mains() -
    * including the frame path, where main runs free. */
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active() && video_thread_hw_allowed())
      gl->flags |= GL3_FLAG_HW_RING_EXPECTED;
#endif

   /* Seed the raw rotation latch inside the same blocking window;
    * set_rotation keeps it current from here on. */
   gl->rotation_raw = retroarch_get_rotation();
   gl3_spirv_refresh_direct_toggle();

   video_context_driver_set(ctx_driver);

   gl->ctx_driver = ctx_driver;
   gl->video_info = *video;
   gl->scrgb.content_hdr_mode = video->source_fp16 ? 2 :
      (video->source_hdr10 ? 1 : 0);

   RARCH_LOG("[GLCore] Found GL context: \"%s\".\n", ctx_driver->ident);

   /* The null context comes up with no OpenGL behind it: nothing to
    * load the entry points from, and the first call would be through
    * a null pointer. */
   if (!ctx_driver->get_proc_address)
   {
      RARCH_ERR("[GLCore] The \"%s\" context has no OpenGL.\n",
            ctx_driver->ident);
      goto error;
   }

   if (gl->ctx_driver->get_video_size)
      gl->ctx_driver->get_video_size(gl->ctx_data,
               &mode_dims);

   if (!video->fullscreen && !gl->ctx_driver->has_windowed)
   {
      RARCH_DBG("[GLCore] Config requires windowed mode, but context driver does not support it. "
                "Forcing fullscreen for this session.\n");
      force_fullscreen = true;
   }

   full_x      = VIDEO_SCALE_W(mode_dims);
   full_y      = VIDEO_SCALE_H(mode_dims);
   mode_dims  = 0;
   interval    = 0;

   RARCH_LOG("[GLCore] Detecting screen resolution: %ux%u.\n", full_x, full_y);

   if (video->vsync)
      interval = video->swap_interval;

   if (gl->ctx_driver->swap_interval)
   {
      bool adaptive_vsync_enabled            = video_driver_test_all_flags(
            GFX_CTX_FLAGS_ADAPTIVE_VSYNC) && video->adaptive_vsync;
      if (adaptive_vsync_enabled && interval == 1)
         interval = -1;
      gl->ctx_driver->swap_interval(gl->ctx_data, interval);
   }
#ifdef HAVE_GL3_XR
   gl->xr.window_interval = interval;
#endif
   gl->present_vsynced = (interval != 0);

   win_dims   = video->dims;

   /* Neither axis set is the whole word clear */
   if (video->fullscreen && (win_dims == 0))
      win_dims = VIDEO_SCALE_PACK(full_x, full_y);
   /* If fullscreen had to be forced, VIDEO_SCALE_W(video->dims)/height is incorrect */
   else if (force_fullscreen)
      win_dims = VIDEO_SCALE_PACK(settings->uints.video_fullscreen_x,
            settings->uints.video_fullscreen_y);

   if (     !gl->ctx_driver->set_video_mode
         || !gl->ctx_driver->set_video_mode(gl->ctx_data, win_dims,
            (video->fullscreen || force_fullscreen)))
   {
      /* A context driver that failed has let its contexts go, and the
       * clean-up must not ask it for the core's */
      gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
      goto error;
   }

   /* A context driver that makes its contexts with the window says
    * only now that it could not share */
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && gl->ctx_driver->get_flags
         && BIT32_GET(gl->ctx_driver->get_flags(gl->ctx_data),
            GFX_CTX_FLAGS_NO_SHARED_CONTEXT))
   {
      gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
      RARCH_LOG("[GLCore] No shared context on \"%s\": the core shares this driver's.\n",
            gl->ctx_driver->ident);
   }

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   rglgen_resolve_symbols(ctx_driver->get_proc_address);

   if (hwr && hwr->context_type != RETRO_HW_CONTEXT_NONE)
      gl3_init_hw_render(gl, RARCH_SCALE_BASE * video->input_scale, RARCH_SCALE_BASE * video->input_scale);

#ifdef GL_DEBUG
   gl3_begin_debug(gl);
   if (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
   {
      if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      gl3_begin_debug(gl);
      if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
   }
#endif

   /* Clear out potential error flags in case we use cached context. */
   glGetError();

   vendor   = (const char*)glGetString(GL_VENDOR);
   renderer = (const char*)glGetString(GL_RENDERER);
   version  = (const char*)glGetString(GL_VERSION);

   /* The scRGB / HDR10 encode needs the slang pipelines */
#ifdef HAVE_SLANG
   {
      gfx_ctx_flags_t ctx_flags;
      ctx_flags.flags = 0;
      video_context_driver_get_flags(&ctx_flags);
      if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_HDR10_FRAMEBUFFER))
      {
         /* The same offscreen and encode as scRGB, finished in PQ */
         gl->scrgb.active = true;
         gl->scrgb.pq_out = true;
         RARCH_LOG("[GLCore] HDR10 backbuffer active; the frame will be encoded to Rec.2020 PQ.\n");
      }
      else if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER))
      {
         gl->scrgb.active = true;
         RARCH_LOG("[GLCore] scRGB backbuffer active; SDR content will be encoded for HDR output.\n");
      }
   }
#endif

   /* Whether the source is PQ decides every later composition choice, it
    * arrives only through video_info, and getting it wrong is silent --
    * the image is merely graded oddly, with no error anywhere. State it
    * once at init, as the Vulkan driver does. */
   RARCH_LOG("[GLCore] Source is %s (%s), output %s.\n",
         video->source_fp16 ? "FP16 linear scRGB"
            : (video->source_hdr10 ? "HDR10 PQ Rec.2020"
               : (video->source_10bit ? "10-bit SDR" : "SDR")),
         video->source_fp16 ? "64-bit" : (video->rgb32 ? "32-bit" : "16-bit"),
         gl->scrgb.active ? "scRGB" : "SDR");

   RARCH_LOG("[GLCore] Vendor: %s, Renderer: %s.\n", vendor, renderer);
   RARCH_LOG("[GLCore] Version: %s.\n", version);

   if (string_is_equal(ctx_driver->ident, "null"))
      goto error;

   if (version && *version)
      gl3_parse_version(version, &gl->version_major, &gl->version_minor);

#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES)
   gl->views.copy_image = glCopyImageSubData
      && (gl->version_major > 4
         || (gl->version_major == 4 && gl->version_minor >= 3)
         || gl_query_extension("ARB_copy_image"));
#endif
   RARCH_LOG("[GLCore] Views copied by %s.\n", gl->views.copy_image
         ? "glCopyImageSubData" : "framebuffer blits");

   video_state_get_ptr()->local_memory_mb = gl_local_memory_mb();

   /* Block-compressed upload support, asked of the extension list once
    * here rather than walked again for every DDS image loaded */
   if (gl_check_capability(GL_CAPS_TEX_BC1))
      gl->texture_bc_formats |= 1u << TEXTURE_GPU_FORMAT_BC1;
   if (gl_check_capability(GL_CAPS_TEX_BC2))
      gl->texture_bc_formats |= 1u << TEXTURE_GPU_FORMAT_BC2;
   if (gl_check_capability(GL_CAPS_TEX_BC3))
      gl->texture_bc_formats |= 1u << TEXTURE_GPU_FORMAT_BC3;
   if (gl_check_capability(GL_CAPS_TEX_BC7))
      gl->texture_bc_formats |= 1u << TEXTURE_GPU_FORMAT_BC7;
   if (gl_check_capability(GL_CAPS_TEX_BC4))
      gl->texture_bc_formats |= (1u << TEXTURE_GPU_FORMAT_BC4)
                              | (1u << TEXTURE_GPU_FORMAT_BC5);

#ifdef _WIN32
   if (   string_is_equal(vendor,   "Microsoft Corporation"))
      if (string_is_equal(renderer, "GDI Generic"))
#ifdef HAVE_OPENGL1
         video_driver_force_fallback("gl1");
#else
         video_driver_force_fallback("gdi");
#endif
#endif

   if (video->vsync)
      gl->flags   |= GL3_FLAG_VSYNC;
   if (video->fullscreen || force_fullscreen)
      gl->flags   |= GL3_FLAG_FULLSCREEN;
   if (video->force_aspect)
      gl->flags   |= GL3_FLAG_KEEP_ASPECT;

   mode_dims      = 0;

   if (gl->ctx_driver->get_video_size)
      gl->ctx_driver->get_video_size(gl->ctx_data,
               &mode_dims);

   temp_dims     = mode_dims;

   /* Get real known video size, which might have been altered by context. */

   /* One axis alone is not a size, so both have to be set */
   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
      video_driver_set_output_dims(temp_dims);
   else
      temp_dims = video_driver_get_output_dims();
   gl->video_dims   = temp_dims;

   RARCH_LOG("[GLCore] Using resolution %ux%u.\n",
         VIDEO_SCALE_W(temp_dims), VIDEO_SCALE_H(temp_dims));

   /* Set the viewport to fix recording, since it needs to know
    * the viewport sizes before we start running. */
   gl3_set_viewport_wrapper(gl, temp_dims, false, true);

   if (gl->ctx_driver->input_driver)
   {
      const char *joypad_name = settings->arrays.input_joypad_driver;
      gl->ctx_driver->input_driver(
            gl->ctx_data, joypad_name);
   }

   gl->chain.vertex_ptr = hwr && hwr->bottom_left_origin ? gl3_vertexes : gl3_vertexes_flipped;
   if (!gl3_init_filter_chain(gl))
   {
      RARCH_ERR("[GLCore] Failed to init filter chain.\n");
      goto error;
   }


   if (video_gpu_record && recording_state_get_ptr()->enable)
      gl3_record_start(gl);

   if (!gl_check_error(&err_string))
   {
      RARCH_ERR("[GLCore] %s\n", err_string);
      free(err_string);
      goto error;
   }

   glGenVertexArrays(1, &gl->vao);
   glBindVertexArray(gl->vao);
   glBindVertexArray(0);

   {
      static const uint32_t white = 0xffffffff;
      glGenTextures(1, &gl->white_texture);
      glBindTexture(GL_TEXTURE_2D, gl->white_texture);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA,
            GL_UNSIGNED_BYTE, &white);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glBindTexture(GL_TEXTURE_2D, 0);
   }
   if (video->source_fp16 && !gl->scrgb.active)
      goto error;
   gl3_publish_flags(gl);
#ifdef GL3_WINDOWS
   gl3_windows_take(gl);
#endif
#ifdef HAVE_GL3_XR
   gl3_xr_start(gl);
#endif

#ifdef HAVE_GL_NVDEC
   gl_nvdec_init(&gl->nvdec, gl->ctx_driver->get_proc_address,
         config_get_ptr()->uints.video_hw_decode);
#endif
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   return gl;

error:
   video_context_driver_free();
   gl3_destroy_resources(gl);
   if (gl)
      free(gl);
   return NULL;
}

static unsigned gl3_num_miplevels(unsigned width, unsigned height)
{
   unsigned levels = 1;
   if (width < height)
      width = height;
   while (width > 1)
   {
      levels++;
      width >>= 1;
   }
   return levels;
}

static void video_texture_load_gl3(
      const struct texture_image *ti,
      enum texture_filter_type filter_type,
      GLuint *idptr)
{
   /* Generate the OpenGL texture object */
   GLuint id;
   unsigned levels;
   GLenum mag_filter, min_filter;

   *idptr = 0;
   if (ti->fp16 && !gl3_fp16_reserve())
      return;
   glGenTextures(1, &id);
   *idptr = id;
   glBindTexture(GL_TEXTURE_2D, id);

   levels = 1;
   if (filter_type == TEXTURE_FILTER_MIPMAP_LINEAR || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST)
      levels = gl3_num_miplevels(ti->width, ti->height);

   /* A pix10 image is XRGB2101010, the core frames' layout: RGB10_A2
    * storage, and the R<->B swizzle below serves both, since
    * GL_RGBA/UNSIGNED_INT_2_10_10_10_REV reads R from bits 9:0. */
   glTexStorage2D(GL_TEXTURE_2D, levels,
           ti->fp16  ? GL_RGBA16F
         : ti->pix10 ? GL_RGB10_A2 : GL_RGBA8, ti->width, ti->height);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

   switch (filter_type)
   {
      case TEXTURE_FILTER_LINEAR:
         mag_filter = GL_LINEAR;
         min_filter = GL_LINEAR;
         break;

      case TEXTURE_FILTER_NEAREST:
         mag_filter = GL_NEAREST;
         min_filter = GL_NEAREST;
         break;

      case TEXTURE_FILTER_MIPMAP_NEAREST:
         mag_filter = GL_LINEAR;
         min_filter = GL_LINEAR_MIPMAP_NEAREST;
         break;

      case TEXTURE_FILTER_MIPMAP_LINEAR:
      default:
         mag_filter = GL_LINEAR;
         min_filter = GL_LINEAR_MIPMAP_LINEAR;
         break;
   }
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);

   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                   ti->width, ti->height, GL_RGBA,
                     ti->fp16  ? GL_HALF_FLOAT
                   : ti->pix10 ? GL_UNSIGNED_INT_2_10_10_10_REV
                               : GL_UNSIGNED_BYTE,
                   ti->pixels);

   if (levels > 1)
      glGenerateMipmap(GL_TEXTURE_2D);
   /* Half floats are stored R,G,B,A as sampled; the rest are BGRA words
    * uploaded as RGBA, which the swizzle puts back. */
   if (!ti->fp16)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
   }
   else
      gl3_fp16_remember(id);
   glBindTexture(GL_TEXTURE_2D, 0);
}

#ifdef HAVE_OVERLAY
/* The texture names and the vertex, texture and colour coordinate
 * arrays of a page's images come out of one zeroed block, each region
 * starting on a 64-byte boundary; overlay_tex owns it. Geometry starts
 * as the whole screen, colour as opaque white. Names come from
 * @textures when the page shows the pack's textures, else are made
 * by the upload that follows. */
static bool gl3_overlay_alloc(gl3_t *gl, unsigned num_images,
      const uintptr_t *textures)
{
   size_t o_vertex, o_tex, o_color;
   unsigned i, j;

   gl3_free_overlay(gl);
   o_vertex = ((num_images * sizeof(GLuint)) + 63) & ~(size_t)63;
   o_tex    = o_vertex + ((2 * 4 * num_images * sizeof(GLfloat) + 63) & ~(size_t)63);
   o_color  = o_tex    + ((2 * 4 * num_images * sizeof(GLfloat) + 63) & ~(size_t)63);
   gl->overlay_tex = (GLuint*)
      calloc(1, o_color + 4 * 4 * num_images * sizeof(uint16_t));

   if (!gl->overlay_tex)
      return false;

   gl->overlay_vertex_coord = (GLfloat*)((uint8_t*)gl->overlay_tex + o_vertex);
   gl->overlay_tex_coord    = (GLfloat*)((uint8_t*)gl->overlay_tex + o_tex);
   gl->overlay_color_coord  = (uint16_t*)((uint8_t*)gl->overlay_tex + o_color);

   gl->overlays = num_images;
   if (textures)
   {
      for (i = 0; i < num_images; i++)
         gl->overlay_tex[i] = (GLuint)textures[i];
      gl->flags |= GL3_FLAG_OVERLAY_BORROWED;
   }

   for (i = 0; i < num_images; i++)
   {
      gl3_overlay_tex_geom   (gl, i, 0, 0, 1, 1);
      gl3_overlay_vertex_geom(gl, i, 0, 0, 1, 1);
      for (j = 0; j < 16; j++)
         gl->overlay_color_coord[16 * i + j] = 0xFFFF;
   }
   return true;
}

static bool gl3_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   unsigned i;
   GLuint id;
   gl3_t *gl = (gl3_t*)data;
   const struct texture_image *images =
      (const struct texture_image*)image_data;

   if (!gl || !gl3_overlay_alloc(gl, num_images, NULL))
      return false;

   for (i = 0; i < num_images; i++)
   {
      video_texture_load_gl3(&images[i], TEXTURE_FILTER_LINEAR, &id);
      gl->overlay_tex[i] = id;
   }
   return true;
}

/* A page of the pack's textures: no upload, no GL call but the
 * geometry setup. The names are gl3_load_texture's, valid on this
 * context. */
static bool gl3_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   return gl3_overlay_alloc(gl, num_textures, textures);
}

static void gl3_overlay_enable(void *data, bool state)
{
   gl3_t *gl = (gl3_t*)data;

   if (!gl)
      return;

   if (state)
      gl->flags |=  GL3_FLAG_OVERLAY_ENABLE;
   else
      gl->flags &= ~GL3_FLAG_OVERLAY_ENABLE;

   if ((gl->flags & GL3_FLAG_FULLSCREEN) && gl->ctx_driver->show_mouse)
      gl->ctx_driver->show_mouse(gl->ctx_data, state);
}

static void gl3_overlay_full_screen(void *data, bool enable)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl)
   {
      if (enable)
         gl->flags |=  GL3_FLAG_OVERLAY_FULLSCREEN;
      else
         gl->flags &= ~GL3_FLAG_OVERLAY_FULLSCREEN;
   }
}

static void gl3_overlay_set_tint(void *data, unsigned image, uint32_t rgb)
{
   gl3_t *gl = (gl3_t*)data;
   unsigned i;
   uint16_t *color;
   if (!gl || !gl->overlay_color_coord || image >= gl->overlays)
      return;
   color = &gl->overlay_color_coord[image * 16];
   for (i = 0; i < 16; i += 4)
   {
      color[i]     = (rgb >> 16) * 257u;
      color[i + 1] = ((rgb >> 8) & 255) * 257u;
      color[i + 2] = (rgb & 255) * 257u;
   }
}

static void gl3_overlay_set_alpha(void *data, unsigned image, float mod)
{
   uint16_t *color = NULL;
   uint16_t a;
   gl3_t *gl = (gl3_t*)data;
   /* As the geometry setters: no page loaded is a NULL array, and an
    * index off the end of the page is the neighbouring block. */
   if (!gl || !gl->overlay_color_coord || image >= gl->overlays)
      return;

   a              = (uint16_t)rgba16_unorm(mod);
   color          = &gl->overlay_color_coord[image * 16];

   color[ 0 + 3]  = a;
   color[ 4 + 3]  = a;
   color[ 8 + 3]  = a;
   color[12 + 3]  = a;
}

static const video_overlay_interface_t gl3_overlay_interface = {
   gl3_overlay_enable,
   gl3_overlay_load,
   gl3_overlay_load_textures,
   gl3_overlay_tex_geom,
   gl3_overlay_vertex_geom,
   gl3_overlay_full_screen,
   gl3_overlay_set_alpha,
   NULL,
   gl3_overlay_vertex_rotate,
   gl3_overlay_set_tint,
};

static void gl3_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   (void)data;
   *iface = &gl3_overlay_interface;
}
#endif

#ifdef HAVE_GL_PLANAR
#ifdef HAVE_GL_NVDEC
static enum video_texture_update gl3_import_texture(void*, uintptr_t*, const video_frame_import_t*, enum texture_filter_type);
static bool gl3_media_retire(void*, GLuint);
#endif
static void gl3_movie_drop(gl3_t *gl)
{
   if (gl->movie_texture)
   {
      gl_planar_forget(&gl->planar, gl->movie_texture);
#ifdef HAVE_GL_NVDEC
      if (!gl_media_pool_forget(&gl->media_pool, gl->movie_texture, gl3_media_retire, gl))
#endif
         glDeleteTextures(1, &gl->movie_texture);
   }
   gl->movie_texture = 0;
   gl->movie_dims    = 0;
   gl->movie_pending = false;
}

/* What the frame draws: a core frame ends the movie, otherwise the
 * movie stands in for it, at its size. True when a movie frame came
 * since the last draw. */
static bool gl3_movie_prepare(gl3_t *gl, const void **frame, unsigned *dims)
{
   bool fresh        = gl->movie_pending;
   gl->movie_pending = false;
   if (!gl->movie_texture)
      return false;
   if (*frame && *frame != RETRO_HW_FRAME_BUFFER_VALID)
   {
      gl3_movie_drop(gl);
      return false;
   }
   *frame = NULL;
   *dims  = gl->movie_dims;
   return fresh;
}

/* A movie frame in memory, converted by the planar upload into one
 * texture kept across frames; NULL drops it. The planes are released
 * once the upload has read them. */
static enum video_texture_update gl3_import_movie_frame(void *data,
      const video_frame_import_t *f)
{
   struct texture_image img;
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!f || (gl->movie_texture && gl->movie_dims != f->dims))
      gl3_movie_drop(gl);
   if (!f)
      return VIDEO_TEXTURE_UPDATE_DONE;
#ifdef HAVE_GL_NVDEC
   if (!VIDEO_FRAME_IMPORT_IS_CPU(f))
   {
      uintptr_t texture = gl->movie_texture;
      enum video_texture_update result = gl3_import_texture(gl, &texture, f, TEXTURE_FILTER_LINEAR);
      if (result == VIDEO_TEXTURE_UPDATE_DONE)
      { gl->movie_texture = (GLuint)texture; gl->movie_dims = f->dims; gl->movie_pending = true; }
      return result;
   }
#endif
   if (     !VIDEO_FRAME_IMPORT_IS_CPU(f) || !GL_PLANAR_OK(&gl->planar)
         || !VIDEO_SCALE_W(f->dims) || !VIDEO_SCALE_H(f->dims))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&img, 0, sizeof(img));
   img.width  = VIDEO_SCALE_W(f->dims);
   img.height = VIDEO_SCALE_H(f->dims);
   img.planar = &f->planar;
   if (gl->movie_texture)
   {
      if (!gl_planar_update(&gl->planar, gl->movie_texture, &img))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   else
   {
      if (!(gl->movie_texture = gl_planar_load(&gl->planar, &img,
                  true, true)))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      /* The chain samples with a mip filter: its one level makes it
       * complete, as the storage of a streamed texture does */
      glBindTexture(GL_TEXTURE_2D, gl->movie_texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      glBindTexture(GL_TEXTURE_2D, 0);
      RARCH_LOG("[GLCore] Movie frames of %ux%u converted from their "
            "planes.\n", img.width, img.height);
   }
   gl->movie_dims    = f->dims;
   gl->movie_pending = true;
   if (f->abandon)
      f->abandon(f->owner, f->done, f->done_value);
   return VIDEO_TEXTURE_UPDATE_DONE;
}
#endif

static void gl3_free(void *data)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
#ifdef HAVE_GL_MENU_BLOOM
   gl_menu_bloom_free(&gl->menu_bloom);
#endif
#ifdef HAVE_GL3_XR
   gl3_xr_free(gl);
#endif
   gl3_destroy_resources(gl);
#ifdef HAVE_GL_PLANAR
   gl3_movie_drop(gl);
#ifdef HAVE_GL_NVDEC
   gl_nvdec_free(&gl->nvdec);
#endif
   gl_planar_free(&gl->planar);
#endif
   gl3_fp16_forget_all();
#ifdef HAVE_GL_TEXTURE_LEND
   gl_texture_lend_free(&gl->lend);
#endif
#ifdef HAVE_GL_FRAME_MEM
   gl_sw_fb_free(gl->frame_mem, &gl->sw_fb);
   gl_frame_mem_destroy(&gl->frame_mem);
#endif
#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
   if (gl->load_ctx_ready)
      gl->ctx_driver->shared_context_free(&gl->load_ctx);
#endif
   if (gl->ctx_driver && gl->ctx_driver->destroy)
      gl->ctx_driver->destroy(gl->ctx_data);
   video_context_driver_free();
   free(gl);
}

static bool gl3_alive(void *data)
{
   bool ret             = false;
   bool quit            = false;
   bool resize          = false;
   gl3_t *gl        = (gl3_t*)data;
   unsigned temp_dims  = gl->video_dims;

   gl->ctx_driver->check_window(gl->ctx_data,
         &quit, &resize, &temp_dims);

#ifdef __WINRT__
   if (is_running_on_xbox())
   {
      /* We can set it to 1920x1080 as xbox uwp windowsize is guaranteed
       * to be 1920x1080 and currently there is now way to set ANGLE to
       * use a variable resolution swapchain so regardless of the size
       * the window is always 1080p */
      temp_dims  = VIDEO_SCALE_PACK(1920,
            1080);
   }
#endif

   if (quit)
      gl->flags        |= GL3_FLAG_QUITTING;
   else if (resize)
      gl->flags        |= GL3_FLAG_SHOULD_RESIZE;

   ret = !(gl->flags & GL3_FLAG_QUITTING);

   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
   {
      video_driver_set_output_dims(temp_dims);
      gl->video_dims   = temp_dims;
   }

   return ret;
}

static void gl3_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   int interval            = 0;
   gl3_t         *gl       = (gl3_t*)data;

   if (!gl)
      return;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
   if (!state)
      interval = swap_interval;

   if (gl->ctx_driver->swap_interval)
   {
      if (adaptive_vsync_enabled && interval == 1)
         interval = -1;
#ifdef HAVE_GL3_XR
      /* Kept for when the headset stops pacing. */
      gl->xr.window_interval = interval;
      if (gl->xr.paced)
         interval = 0;
#endif
      gl->ctx_driver->swap_interval(gl->ctx_data, interval);
   }
   gl->present_vsynced = (interval != 0);

   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
}

static bool gl3_suppress_screensaver(void *data, bool enable)
{
   bool enabled                = enable;
   gl3_t         *gl       = (gl3_t*)data;
   if (gl->ctx_data && gl->ctx_driver->suppress_screensaver)
      return gl->ctx_driver->suppress_screensaver(gl->ctx_data, enabled);
   return false;
}

/* The format of the texture that a frame from memory is written to, and
 * whether its red and blue are swapped back as it is sampled */
static GLenum gl3_streamed_format(const gl3_t *gl)
{
   if (gl->video_info.source_fp16)
      return GL_RGBA16F;
   if (gl->video_info.source_10bit)
      return GL_RGB10_A2;
   return gl->video_info.rgb32 ? GL_RGBA8 : GL_RGB565;
}

static bool gl3_streamed_swapped(const gl3_t *gl)
{
   return !gl->video_info.source_fp16
      && (gl->video_info.rgb32 || gl->video_info.source_10bit);
}

/* ---- Deferred (per-frame) shader loading for GL Core ---- */

#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
/* Whether a preset can be built beside the frames: it takes a task's
 * thread and a context driver that makes shared contexts. On the thread
 * that draws, with the window's context current. */
static bool gl3_load_ctx_get(gl3_t *gl)
{
   const gfx_ctx_driver_t *ctx = gl->ctx_driver;
   if (gl->load_ctx_ready)
      return task_queue_is_threaded();
   if (     gl->load_ctx_refused
         || !task_queue_is_threaded()
         || !ctx->shared_context_new
         || !ctx->shared_context_bind
         || !ctx->shared_context_free)
      return false;
   gl->load_ctx_ready   = ctx->shared_context_new(gl->ctx_data,
         &gl->load_ctx);
   gl->load_ctx_refused = !gl->load_ctx_ready;
   if (gl->load_ctx_refused)
      RARCH_WARN("[GLCore] No shared context: presets are built between frames.\n");
   return gl->load_ctx_ready;
}
#endif

#ifdef HAVE_GLSL
/* A GLSL preset built beside the one on screen: by a task in a context
 * of its own where there is one, a step between frames otherwise */
typedef struct gl3_glsl_load
{
   void     *build;    /* a gl_glsl_backend instance */
   unsigned  builds;   /* its steps; away, first draws follow */
   gl_glsl_targets_t targets;
#ifdef HAVE_THREADS
   uintptr_t drawer;   /* the thread that draws, which ends it */
#endif
   bool      away;
   bool      failed;
   struct gl3_glsl_chain old; /* the one on screen, while its follower
                               * gets its targets */
} gl3_glsl_load_t;

#ifdef HAVE_THREADS
/* For the first draws: what the frame's texture and
 * gl3_create_fbo_texture() are made as */
static void gl3_glsl_load_targets(const gl3_t *gl,
      gl_glsl_targets_t *targets)
{
   bool hw                 = (gl->flags & GL3_FLAG_HW_RENDER_ENABLE) != 0;
   targets->frame.internal = hw ? GL_RGBA8 : gl3_streamed_format(gl);
   targets->frame.format   = GL_RGBA;
   targets->frame.type     = GL_UNSIGNED_BYTE;
   targets->frame_storage  = true;
   targets->unorm.internal = GL_RGBA8;
   targets->unorm.format   = GL_RGBA;
   targets->unorm.type     = GL_UNSIGNED_BYTE;
   targets->frame_swapped  = !hw && gl3_streamed_swapped(gl);
   targets->frame_pow2     = !hw;
   targets->fp             = gl_check_capability(GL_CAPS_FP_FBO);
   targets->srgb           = gl_check_capability(GL_CAPS_SRGB_FBO)
      && !config_get_ptr()->bools.video_force_srgb_disable;
   targets->edge           = true;
   targets->dither         = true;
   targets->smooth         = gl->video_info.smooth;
   /* WGL's is the window itself: not for a task to touch */
   targets->own_surface    = gl->load_ctx.kind != GFX_CTX_SHARED_WGL
      && !gl->scrgb.active;
}
#endif

static bool gl3_glsl_load_begin(gl3_t *gl, shader_load_deferred_t *d)
{
   gl3_glsl_load_t *ld;

   /* A screen's own preset is slang alone here */
   if (     d->lent
         || gl3_get_fallback_shader_type(RARCH_SHADER_GLSL)
            != RARCH_SHADER_GLSL
         || !(ld = (gl3_glsl_load_t*)calloc(1, sizeof(*ld))))
      return false;
   ld->build          = gl_glsl_load_begin(d->preset_path, NULL,
         d->parsed);
   d->parsed          = NULL;
   if (!ld->build)
   {
      free(ld);
      return false;
   }
   d->total_passes    = gl_glsl_load_steps(ld->build);
   ld->builds         = d->total_passes;
   d->preset          = gl_glsl_backend.get_current_shader(ld->build);
#ifdef HAVE_THREADS
   ld->drawer         = sthread_get_current_thread_id();
   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
   if ((ld->away = gl3_load_ctx_get(gl)))
   {
      gl3_glsl_load_targets(gl, &ld->targets);
      d->total_passes += gl_glsl_first_draws(ld->build);
   }
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   d->step_any_thread = ld->away;
#endif
   d->driver_data     = ld;
   RARCH_LOG("[GLCore] Deferred: loading \"%s\" %s.\n", d->preset_path,
         ld->away ? "beside the frames" : "between frames");
   return true;
}

/* The built preset in the place of the one on screen, which stays when
 * the new one's targets cannot be made */
static bool gl3_glsl_load_finalize(gl3_t *gl, gl3_glsl_load_t *ld)
{
   ld->old               = gl->chain;
   gl->chain.shader      = &gl_glsl_backend;
   gl->chain.shader_data = ld->build;
   if (!gl3_create_fbo_targets(gl))
   {
      gl->chain          = ld->old;
      return false;
   }
   ld->build             = NULL;
   gl3_media_shader_free(&gl->media_legacy_shader);
   gl3_glsl_chain_drop(&ld->old);
#ifdef HAVE_SLANG
   if (gl->filter_chain)
      gl3_filter_chain_free(gl->filter_chain);
   gl->filter_chain      = NULL;
   gl3_views_set_preset(gl, NULL, NULL, 0);
#else
   gl3_publish_flags(gl);
#endif
   return true;
}

static bool gl3_glsl_load_step(gl3_t *gl, shader_load_deferred_t *d)
{
   gl3_glsl_load_t *ld = (gl3_glsl_load_t*)d->driver_data;
   bool more           = false;
   bool ok             = false;

#ifdef HAVE_THREADS
   if (     ld->away && d->current_pass < d->total_passes
         && sthread_get_current_thread_id() != ld->drawer)
   {
      const gfx_ctx_driver_t *ctx = gl->ctx_driver;
      if (!ctx->shared_context_bind(&gl->load_ctx, true))
      {
         RARCH_ERR("[GLCore] Deferred: the shared context could not be bound.\n");
         ld->failed      = true;
         d->current_pass = d->total_passes;
         return true;
      }
      /* A failure is left to the last step, on the thread that draws */
      if (d->current_pass >= ld->builds)
         gl_glsl_first_draw(ld->build, d->current_pass++ - ld->builds,
               &ld->targets);
      else if (gl_glsl_load_step(ld->build, d->current_pass,
               d->include_cache))
         d->current_pass++;
      else
      {
         ld->failed      = true;
         d->current_pass = d->total_passes;
      }
      /* The window's context sees the objects once these are through */
      if (d->current_pass == d->total_passes)
         glFinish();
      ctx->shared_context_bind(&gl->load_ctx, false);
      return true;
   }
#endif

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   /* This thread's own frames are the first draws */
   if (d->current_pass >= ld->builds)
      d->current_pass = d->total_passes;

   if (d->state == SHADER_LOAD_COMPILING && !ld->failed)
   {
      if (d->current_pass == d->total_passes)
         ok = gl3_glsl_load_finalize(gl, ld);
      else if ((more = gl_glsl_load_step(ld->build, d->current_pass,
               d->include_cache)))
         d->current_pass++;
   }

   if (!more)
   {
      if (ld->build)
         gl_glsl_backend.deinit(ld->build);
      free(ld);
      d->driver_data = NULL;
      d->state       = ok ? SHADER_LOAD_DONE : SHADER_LOAD_FAILED;
   }
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   return more;
}
#endif

#ifdef HAVE_SLANG

typedef struct gl3_deferred_state
{
   gl3_filter_chain_t *new_chain;   /* chain being built          */
   gl3_filter_chain_t *old_chain;   /* previous, kept as fallback */
   gl3_filter_chain_t *media_chain;
   unsigned core_passes, media_passes;
   unsigned builds;   /* both; built away, as many first draws follow */
   enum glslang_filter_chain_filter filter;
   struct slang_text_target text;
   bool image;   /* a screen load's chain reads an image screen's picture */
   bool xr;      /* ... or is the headset's, reading its source whole */
#ifdef HAVE_THREADS
   uintptr_t drawer;   /* the thread that began it, whose context draws */
   bool away;    /* its passes are built on another thread */
#endif
   bool failed;  /* a pass was not built: the finalizing step ends it */
   bool media_failed; /* media_chain's: media is drawn without the preset */
   /* The views' chains of the preset, built after the main chain's and
    * the media viewer's passes: those from view_first on, view_passes
    * each, in the steps from view_base */
   gl3_filter_chain_t *views[RETRO_VIDEO_VIEWS_MAX];
   unsigned views_count;
   unsigned view_first;
   unsigned view_base;
   unsigned view_passes;
   bool views_failed;           /* they are made as it is shown */
   /* deferred->views: new_chain is the one on screen, which another
    * thread does not look at. With images, views[] are the chains of
    * the image screens in screens[]; with media_passes the load is for
    * the media viewer's chain. */
   bool views_only;
   bool images;
   uint8_t screens[RETRO_VIDEO_VIEWS_MAX];
   bool last_pass_known;
   struct glslang_last_pass last_pass; /* as the begin was given it */
#ifdef HAVE_THREADS
   GLenum view_format;          /* gl3_filter_chain_set_away_formats() */
   bool view_swapped;
   bool view_own_surface;
#endif
} gl3_deferred_state_t;

/* Screen load @deferred's chain from its lent preset, made as the views'
 * preset chains are, or with *@image reading an image screen's picture
 * whole, or with *@xr the headset's; its passes that set no filter
 * sample as the oldest want does */
static gl3_filter_chain_t *gl3_views_own_create(gl3_t *gl,
      shader_load_deferred_t *deferred,
      enum glslang_filter_chain_filter *filter, bool *image, bool *xr)
{
   unsigned bit = 1u << deferred->screen_slot;
   bool nearest = (gl->views.own.want_known & bit)
      ? (gl->views.own.want_nearest & bit) != 0
      : !gl->video_info.smooth;
   *image  = (gl->views.own.want_known & gl->views.own.want_image & bit)
      != 0;
   *xr     = (gl->views.own.want_known & gl->views.own.want_xr & bit) != 0;
   *filter = nearest
      ? GLSLANG_FILTER_CHAIN_NEAREST
      : GLSLANG_FILTER_CHAIN_LINEAR;
   return gl3_filter_chain_create_deferred_lent(deferred->lent,
         deferred->last_pass, *filter,
         !*image && !*xr, &deferred->total_passes, false);
}

/* Screen load @deferred's last step: its chain waits for the views
 * that want it, or the generation failed */
static void gl3_views_own_finalize(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   unsigned slot = deferred->screen_slot;
   int gen       = deferred->screen_gen;
   if (     gl->views.own.pending_count >= VIDEO_VIEWS_OWN_PENDING
         || !gl3_filter_chain_finalize(ds->new_chain, NULL))
   {
      gl3_vv_own_load_failed(gl, &gl->views.own, ds->new_chain, slot, gen);
      deferred->state = SHADER_LOAD_FAILED;
      return;
   }
   gl3_vv_own_load_built(&gl->views.own, ds->new_chain, slot, gen,
         ds->filter == GLSLANG_FILTER_CHAIN_NEAREST, ds->image, ds->xr);
   deferred->state = SHADER_LOAD_DONE;
}

/* The passes of the preset's chains so far are built: whether the
 * driver's views want chains of it that are not made yet, which are then
 * the load's next steps, so that they are not built in the frame that
 * shows it */
static bool gl3_deferred_want_views(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   unsigned i;
   unsigned passes = 0;
   unsigned count  = gl->views.chains.count;
   if (     deferred->lent || ds->views_failed || ds->images
         || count <= ds->views_count
         || (ds->views_only && ds->media_passes))
      return false;
   ds->view_first  = ds->views_count;
   for (i = ds->view_first; i < count; i++)
   {
      if (ds->views_only && i == ds->view_first
            && gl->views.chains.preset[i])
      {
         ds->views_count = ++ds->view_first;
         continue;
      }
      /* A view is a rectangle of the frame: read where it lies. */
      ds->views[i] = gl3_filter_chain_create_deferred_beside(ds->new_chain,
            ds->last_pass_known ? &ds->last_pass : NULL, ds->filter, true,
            &passes, false);
      if (!ds->views[i])
      {
         ds->views_failed = true;
         return false;
      }
      ds->views_count = i + 1;
      if (ds->views_only)
         gl3_filter_chain_share_luts(ds->views[i], ds->new_chain);
#ifdef HAVE_THREADS
      if (ds->away)
         gl3_filter_chain_set_away_formats(ds->views[i], ds->view_format,
               ds->view_swapped, ds->view_own_surface);
#endif
   }
   ds->view_base           = deferred->total_passes;
   ds->view_passes         = passes;
   deferred->total_passes += passes * (count - ds->view_first);
#ifdef HAVE_THREADS
   /* The others' programs are the first one's: drawn once */
   if (ds->away && (!ds->view_first || ds->views_only))
      deferred->total_passes += passes;
#endif
   return passes != 0;
}

/* Step @step of theirs: a pass of one built, or with @away and once they
 * all are, the first one's first draws */
static void gl3_deferred_views_step(shader_load_deferred_t *deferred,
      gl3_deferred_state_t *ds, unsigned step, bool away)
{
   unsigned i  = ds->view_first + step / ds->view_passes;
   unsigned at = step % ds->view_passes;
   bool ok     = true;
#ifdef HAVE_THREADS
   /* The first one's programs are the others' too, and its own those of
    * the chain on screen only where that is not drawing meanwhile */
   unsigned first             = ds->views_only ? ds->view_first : 0;
   gl3_filter_chain_t *beside = (i != first) ? ds->views[first]
      : ds->views_only ? NULL : ds->new_chain;
#endif
   if (i >= ds->views_count)
   {
#ifdef HAVE_THREADS
      if (away)
         gl3_filter_chain_first_draw_away(ds->views[first], at);
#endif
   }
#ifdef HAVE_THREADS
   else if (away)
      ok = gl3_filter_chain_compile_pass_away(ds->views[i], at, ds->filter,
            deferred->include_cache, beside);
#endif
   else
      ok = gl3_filter_chain_compile_pass(ds->views[i], at, ds->filter,
            deferred->include_cache);
   /* they are made again as the preset is shown, and say why */
   if (!ok)
      ds->views_failed = true;
}

#ifdef HAVE_THREADS
/* Pass @pass of @deferred on a task's thread. A failure is left to the
 * finalizing step, on the thread that draws. */
static void gl3_shader_load_away(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds,
      unsigned pass)
{
   const gfx_ctx_driver_t *ctx = gl->ctx_driver;
   unsigned step               = ds->builds ? pass % ds->builds : 0;
   bool core                   = step < ds->core_passes;
   gl3_filter_chain_t *chain   = core ? ds->new_chain : ds->media_chain;
   unsigned at                 = core ? step : step - ds->core_passes;
   gl3_filter_chain_t *beside  = (core || ds->views_only)
      ? NULL : ds->new_chain;

   if (!ctx->shared_context_bind(&gl->load_ctx, true))
   {
      RARCH_ERR("[GLCore] Deferred: the shared context could not be bound.\n");
      ds->failed = true;
      return;
   }
   if (ds->views_count)
      gl3_deferred_views_step(deferred, ds, pass - ds->view_base, true);
   else if (!core && ds->media_failed)
   {
      /* its other steps have nothing to do */
   }
   else if (pass >= ds->builds)
      gl3_filter_chain_first_draw_away(chain, at);
   else if (!gl3_filter_chain_compile_pass_away(chain, at, ds->filter,
            deferred->include_cache, beside))
   {
      RARCH_ERR("[GLCore] Deferred: failed to compile pass %u.\n", pass);
      if (core)
         ds->failed       = true;
      else
         ds->media_failed = true;
   }
   /* The window's context sees the objects once these are through */
   if (ds->failed || ds->views_failed || pass + 1 == deferred->total_passes)
      glFinish();
   ctx->shared_context_bind(&gl->load_ctx, false);
}
#endif

#ifdef HAVE_THREADS
/* Whether the load's passes are built on a task's thread */
static void gl3_deferred_set_away(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   bool hw          = (gl->flags & GL3_FLAG_HW_RENDER_ENABLE) != 0;
   ds->drawer       = sthread_get_current_thread_id();
   ds->away         = gl3_load_ctx_get(gl);
   ds->view_format  = hw ? GL_RGBA8 : gl3_streamed_format(gl);
   ds->view_swapped = !hw && gl3_streamed_swapped(gl);
   /* WGL's draws to the window itself: not for a task to touch */
   ds->view_own_surface = gl->load_ctx.kind != GFX_CTX_SHARED_WGL
      && !gl->scrgb.active;
   deferred->step_any_thread = ds->away;
   /* Asks the context once, here: the passes may be built elsewhere */
   gl3_spirv_binary_supported();
}
#endif

/* A load for views only, and no view lacks a chain: the image screens
 * that wait for one, from the preset on screen, as
 * gl3_views_image_create() makes it */
static bool gl3_deferred_want_images(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   unsigned s;
   unsigned passes = 0;
   unsigned wanted = gl->views.own.image_later & ~gl->views.own.image_failed;
   const struct video_shader *preset =
      gl3_filter_chain_get_preset(gl->filter_chain);
   ds->images      = true;
   if (!preset)
      return false;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX
         && ds->views_count < RETRO_VIDEO_VIEWS_MAX; s++)
   {
      gl3_filter_chain_t *fc;
      if (!(wanted & (1u << s)) || gl->views.chains.image[s])
         continue;
      if (!(fc = gl3_filter_chain_create_deferred_lent(preset, NULL,
                  ds->filter, false, &passes, false)))
      {
         gl->views.own.image_failed |= 1u << s;
         continue;
      }
      gl3_filter_chain_share_luts(fc, gl->filter_chain);
#ifdef HAVE_THREADS
      /* as gl3_load_texture() makes a picture */
      if (ds->away)
         gl3_filter_chain_set_away_formats(fc, GL_RGBA8, true,
               ds->view_own_surface);
#endif
      ds->screens[ds->views_count] = (uint8_t)s;
      ds->views[ds->views_count++] = fc;
   }
   ds->view_passes        = passes;
   deferred->total_passes = passes * ds->views_count;
#ifdef HAVE_THREADS
   if (ds->away)
      deferred->total_passes += passes;
#endif
   return ds->views_count && passes;
}

/* A load of the preset on screen for media: the viewer's chain, without
 * which gfx_display_gl3_media_slang_draw() draws until then */
static bool gl3_deferred_begin_media(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   if (!gl->media_shader_wanted || gl->media_shader_tried)
      return false;
   gl->media_shader_wanted = false;
   if (!(ds->media_chain = gl3_filter_chain_create_deferred_beside(
               ds->new_chain, NULL, ds->filter, false, &ds->media_passes,
               gl->scrgb.active)))
   {
      gl->media_shader_tried = true;
      return false;
   }
   gl3_filter_chain_share_luts(ds->media_chain, ds->new_chain);
   ds->builds             = ds->media_passes;
   deferred->total_passes = ds->builds;
#ifdef HAVE_THREADS
   if (ds->away)
   {
      deferred->total_passes += ds->builds;
      gl3_filter_chain_set_away_formats(ds->media_chain, GL_RGBA8, true,
            false);
   }
#endif
   deferred->driver_data  = ds;
   RARCH_LOG("[GLCore] Deferred: prepared %u passes for media.\n",
         deferred->total_passes);
   return true;
}

/* A load for views only: the chains of the preset on screen that views
 * were counted without, or that image screens asked for, or the media
 * viewer. False if there are none to build. */
static bool gl3_deferred_begin_views(gl3_t *gl,
      shader_load_deferred_t *deferred, gl3_deferred_state_t *ds)
{
   unsigned i;
   if (!gl->filter_chain || !*gl->views.preset)
      return false;
   ds->views_only          = true;
   ds->new_chain           = gl->filter_chain;
   ds->filter              = gl->video_info.smooth
      ? GLSLANG_FILTER_CHAIN_LINEAR
      : GLSLANG_FILTER_CHAIN_NEAREST;
   deferred->total_passes  = 0;
#ifdef HAVE_THREADS
   gl3_deferred_set_away(gl, deferred, ds);
#endif
   if (     gl->views.chains.preset_waits
         && !gl3_deferred_want_views(gl, deferred, ds))
   {
      for (i = 0; i < ds->views_count; i++)
         gl3_filter_chain_free_retired(ds->views[i]);
      memset(ds->views, 0, sizeof(ds->views));
      ds->views_count  = 0;
      ds->view_first   = 0;
      ds->views_failed = false;
      /* what failed says why, or there is the headset's alone to make */
      gl3_views_build_chains(gl);
   }
   if (     !deferred->total_passes
         && !gl3_deferred_want_images(gl, deferred, ds))
   {
      for (i = 0; i < ds->views_count; i++)
         gl3_filter_chain_free_retired(ds->views[i]);
      memset(ds->views, 0, sizeof(ds->views));
      ds->views_count = 0;
      ds->view_passes = 0;
      ds->images      = false;
      return gl3_deferred_begin_media(gl, deferred, ds);
   }
   deferred->driver_data   = ds;
   RARCH_LOG("[GLCore] Deferred: prepared %u passes for the %s.\n",
         deferred->total_passes, ds->images ? "images" : "views");
   return true;
}

static bool gl3_slang_load_begin(gl3_t *gl,
      shader_load_deferred_t *deferred)
{
   gl3_deferred_state_t *ds;

   if (     deferred->type != RARCH_SHADER_SLANG
         || gl3_get_fallback_shader_type(RARCH_SHADER_SLANG)
            != RARCH_SHADER_SLANG)
      return false;

   ds = (gl3_deferred_state_t*)calloc(1, sizeof(*ds));
   if (!ds)
      return false;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   if (deferred->views)
   {
      bool begun = gl3_deferred_begin_views(gl, deferred, ds);
      if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
            && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      if (!begun)
         free(ds);
      return begun;
   }

   if (deferred->lent)
      ds->new_chain = gl3_views_own_create(gl, deferred, &ds->filter,
            &ds->image, &ds->xr);
   else
   {
      /* Keep old chain alive — it continues rendering
       * while the new one is being compiled. */
      if ((ds->last_pass_known = deferred->last_pass != NULL))
         ds->last_pass = *deferred->last_pass;
      ds->old_chain = gl->filter_chain;
      ds->filter    = gl->video_info.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST;

      ds->new_chain = gl3_filter_chain_create_deferred(
            video_shader_deferred_preset(deferred),
            deferred->last_pass,
            ds->filter,
            (gl->flags & GL3_FLAG_HW_RENDER_ENABLE) != 0,
            &deferred->total_passes, false);
   }

   if (!ds->new_chain)
   {
      RARCH_ERR("[GLCore] Deferred: failed to create chain for \"%s\".\n",
            deferred->preset_path);
      if ((gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      free(ds);
      return false;
   }

   if (!video_shader_check_hdr_output(
            gl3_filter_chain_get_preset(ds->new_chain),
            gl->scrgb.active ? (gl->scrgb.pq_out ? 1 : 2) : 0))
   {
      RARCH_ERR("[GLCore] Shader HDR encoding requires a matching output.\n");
      gl3_filter_chain_free(ds->new_chain);
      if ((gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      free(ds);
      return false;
   }

   /* The media viewer's chain beside it, where there is media to draw
    * with it; made by the first draw otherwise. A screen's has none. */
   ds->core_passes = deferred->total_passes;
   if (     gl->media_shader_used && !deferred->lent && !deferred->preview
         && !(ds->media_chain = gl3_filter_chain_create_deferred_beside(
               ds->new_chain, NULL, ds->filter, false, &ds->media_passes,
               gl->scrgb.active)))
      ds->media_passes = 0;
   deferred->total_passes += ds->media_passes;
   ds->builds              = deferred->total_passes;
#ifdef HAVE_THREADS
   gl3_deferred_set_away(gl, deferred, ds);
   if (ds->away)
   {
      deferred->total_passes += ds->builds;
      gl3_filter_chain_set_away_formats(ds->new_chain, ds->view_format,
            ds->view_swapped, ds->view_own_surface);
      if (ds->media_chain)
         gl3_filter_chain_set_away_formats(ds->media_chain, GL_RGBA8,
               true, false);
   }
#endif
   gl3_filter_chain_text_target(&ds->text);
   deferred->text   = &ds->text;
   deferred->preset = gl3_filter_chain_get_preset(ds->new_chain);

   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);

   RARCH_LOG("[GLCore] Deferred: prepared %u passes for \"%s\".\n",
         deferred->total_passes, deferred->preset_path);

   deferred->driver_data = ds;
   return true;
}

static bool gl3_slang_load_step(gl3_t *gl,
      shader_load_deferred_t *deferred)
{
   gl3_deferred_state_t *ds = (gl3_deferred_state_t*)deferred->driver_data;
   unsigned pass            = deferred->current_pass;
   unsigned i;

#ifdef HAVE_THREADS
   if (     ds->away && pass < deferred->total_passes
         && sthread_get_current_thread_id() != ds->drawer)
   {
      if (pass < ds->builds)
         RARCH_LOG("[GLCore] Deferred: compiling pass %u/%u...\n",
               pass + 1, ds->builds);
      gl3_shader_load_away(gl, deferred, ds, pass);
      deferred->current_pass = ds->failed || ds->views_failed
         ? deferred->total_passes : pass + 1;
      return true;
   }
#endif

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   if (ds->views_count && pass < deferred->total_passes)
   {
      gl3_deferred_views_step(deferred, ds, pass - ds->view_base, false);
      deferred->current_pass = ds->views_failed
         ? deferred->total_passes : pass + 1;
      if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
            && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      return true;
   }

   /* This thread's own frames are the first draws */
   if (pass >= ds->builds)
      pass = deferred->current_pass = deferred->total_passes;

   if (pass < deferred->total_passes)
   {
      RARCH_LOG("[GLCore] Deferred: compiling pass %u/%u...\n",
            pass + 1, ds->builds);

      if (!gl3_filter_chain_compile_pass(
               pass < ds->core_passes ? ds->new_chain : ds->media_chain,
               pass < ds->core_passes ? pass : pass - ds->core_passes, ds->filter,
               deferred->include_cache))
      {
         RARCH_ERR("[GLCore] Deferred: failed to compile pass %u.\n", pass);
         if (pass >= ds->core_passes)
         {
            /* the media viewer's, the load's last here */
            ds->media_failed       = true;
            deferred->current_pass = deferred->total_passes;
            if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
                  && !gl3_core_context_is_mains(gl))
               gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
            return true;
         }
         if (deferred->lent)
            gl3_filter_chain_free_retired(ds->new_chain);
         else
         {
            gl3_filter_chain_free(ds->new_chain);
            /* Restore old chain */
            gl->filter_chain = ds->old_chain;
         }
         deferred->state  = SHADER_LOAD_FAILED;
         goto cleanup;
      }

      deferred->current_pass++;

      if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
            && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);

      return true; /* more work remains */
   }

   /* Check if this is a cancellation (state was changed externally).
    * Don't try to finalize a partially compiled chain — just clean up. */
   if (     deferred->state != SHADER_LOAD_COMPILING
         || (ds->failed && !ds->views_only))
   {
      RARCH_LOG("[GLCore] Deferred: cancelled, cleaning up.\n");
      if (deferred->lent)
         gl3_filter_chain_free_retired(ds->new_chain);
      else if (!ds->views_only)
      {
         gl3_filter_chain_free(ds->new_chain);
         gl->filter_chain = ds->old_chain;
      }
      deferred->state  = SHADER_LOAD_FAILED;
      goto cleanup;
   }

   if (!deferred->preview && gl3_deferred_want_views(gl, deferred, ds))
   {
      if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
            && !gl3_core_context_is_mains(gl))
         gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
      return true;
   }

   if (ds->views_only && ds->media_passes)
   {
      /* The preset is as begun: another one ends the load */
      if (     !ds->failed && !ds->media_failed && !gl->media_shader_tried
            && gl3_filter_chain_finalize(ds->media_chain, gl->filter_chain))
      {
         gl->media_shader_chain = ds->media_chain;
         ds->media_chain        = NULL;
      }
      gl->media_shader_tried = true;
      deferred->state        = SHADER_LOAD_DONE;
      RARCH_LOG("[GLCore] Deferred: media %s the preset.\n",
            gl->media_shader_chain ? "has" : "goes without");
      goto cleanup;
   }

   if (ds->views_only)
   {
      if (ds->images)
         gl3_views_take_images(gl, ds->views, ds->screens, ds->views_count,
               ds->views_failed);
      else
      {
         if (!ds->views_failed)
            gl3_views_take_ready(gl, ds->views, ds->views_count);
         /* The headset's, and any that failed */
         gl3_views_build_chains(gl);
         gl3_publish_flags(gl);
      }
      deferred->state = SHADER_LOAD_DONE;
      RARCH_LOG("[GLCore] Deferred: the %s have the preset.\n",
            ds->images ? "images" : "views");
      goto cleanup;
   }

   /* All passes compiled — finalize the chain */
   RARCH_LOG("[GLCore] Deferred: finalizing chain...\n");

   if (deferred->lent)
   {
      gl3_views_own_finalize(gl, deferred, ds);
      goto cleanup;
   }

   if (gl3_filter_chain_finalize(ds->new_chain, NULL))
   {
#ifdef HAVE_MENU
      if (deferred->preview)
      {
         if (string_is_equal(gl->preview_path, deferred->preset_path))
         {
            gl->preview_chain = ds->new_chain;
            menu_quick_shader_preview_set_active(true);
         }
         else
            gl3_filter_chain_free(ds->new_chain);
         deferred->state = SHADER_LOAD_DONE;
         goto cleanup;
      }
#endif
      if (     ds->media_chain && !ds->media_failed
            && !gl3_filter_chain_finalize(ds->media_chain, ds->new_chain))
         ds->media_failed = true;

      /* Tear down old chain */
      if (ds->old_chain)
         gl3_filter_chain_free(ds->old_chain);
#ifdef HAVE_GLSL
      gl3_media_shader_free(&gl->media_legacy_shader);
#endif
      gl3_glsl_chain_drop(&gl->chain);
      gl->chain.active = false;

      /* Swap in the new chain */
      gl->filter_chain = ds->new_chain;
      deferred->state  = SHADER_LOAD_DONE;

      gl3_views_set_preset(gl, deferred->preset_path, ds->views,
            ds->views_failed ? 0 : ds->views_count);
      gl->media_shader_tried = ds->media_chain != NULL;
      if (ds->media_failed)
         RARCH_ERR("[GLCore] Deferred: media goes without the preset.\n");
      else
      {
         gl->media_shader_chain = ds->media_chain;
         ds->media_chain        = NULL;
      }

      RARCH_LOG("[GLCore] Deferred: shader loaded successfully.\n");
   }
   else
   {
      RARCH_ERR("[GLCore] Deferred: finalize failed.\n");
      gl3_filter_chain_free(ds->new_chain);
      gl->filter_chain = ds->old_chain;
      deferred->state  = SHADER_LOAD_FAILED;
   }

cleanup:
   if (!deferred->lent)
      gl3_filter_chain_free(ds->media_chain);
   for (i = 0; i < ds->views_count; i++)
      if (ds->views[i])
         gl3_filter_chain_free_retired(ds->views[i]);
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   free(ds);
   deferred->driver_data = NULL;
   return false; /* no more work */
}
#endif /* HAVE_SLANG */

#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
static bool gl3_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
#ifdef HAVE_GLSL
   if (deferred->type == RARCH_SHADER_GLSL)
      return gl3_glsl_load_begin(gl, deferred);
#endif
#ifdef HAVE_SLANG
   return gl3_slang_load_begin(gl, deferred);
#else
   return false;
#endif
}

static bool gl3_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl || !deferred->driver_data)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }
#ifdef HAVE_GLSL
   if (deferred->type == RARCH_SHADER_GLSL)
      return gl3_glsl_load_step(gl, deferred);
#endif
#ifdef HAVE_SLANG
   return gl3_slang_load_step(gl, deferred);
#else
   return false;
#endif
}
#endif

static bool gl3_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   bool ok;
   gl3_t *gl = (gl3_t *)data;
#ifdef HAVE_SLANG
   gl3_filter_chain_t *old;
#endif
   if (!gl)
      return false;

   /* Blocking window: refresh the direct-SPIR-V toggle latch, the
    * "next preset load" moment its semantics promise. Without a preset
    * it is none (shader_off_posts), and no moment for it either. */
   if (path && *path)
      gl3_spirv_refresh_direct_toggle();

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

#ifdef HAVE_SLANG
   /* The outgoing chain lives until the new one is built, so the
    * stages and programs both have are taken from it instead of
    * compiled and linked again. */
   old              = gl->filter_chain;
   gl->filter_chain = NULL;
   gl3_views_set_preset(gl, NULL, NULL, 0);
#endif

#ifdef HAVE_GLSL
   gl3_media_shader_free(&gl->media_legacy_shader);
#endif
   gl3_glsl_chain_drop(&gl->chain);

#if defined(HAVE_MENU) && defined(HAVE_SLANG)
   if (gl->preview_chain && type == RARCH_SHADER_SLANG &&
         menu_quick_shader_preview_take(&gl->preview_path))
   {
      gl->filter_chain = gl->preview_chain;
      gl->preview_chain = NULL;
      gl3_views_set_preset(gl, path, NULL, 0);
      ok = true;
   }
   else
#endif
      ok = gl3_init_filter_chain_with_path(gl, path, false);
#ifdef HAVE_SLANG
   if (old)
      gl3_filter_chain_free(old);
#endif
   gl3_publish_flags(gl);
   if (!ok)
      return false;

   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);

   return true;
}

static void gl3_set_rotation(void *data, unsigned rotation)
{
   gl3_t *gl = (gl3_t*)data;

   if (!gl)
      return;

   /* Raw 0-3 value alongside the transformed degrees: the frame
    * path feeds it to the filter chain, and reading it here -
    * written only inside blocking wrapper commands - replaces a
    * per-frame retroarch_get_rotation() from the video thread. */
   gl->rotation_raw = rotation;
   if (video_driver_is_hw_context() && (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT))
      gl->rotation = 90 * rotation;
   else
      gl->rotation = 270 * rotation;
   gl3_update_rotation(gl);
}

static void gl3_viewport_info(void *data, struct video_viewport *vp)
{
   unsigned top_y, top_dist;
   gl3_t *gl       = (gl3_t*)data;
   unsigned width  = VIDEO_SCALE_W(gl->video_dims);
   unsigned height = VIDEO_SCALE_H(gl->video_dims);

   *vp             = gl->vp;
   vp->full_dims   = VIDEO_SCALE_PACK(width, height);

   /* Adjust as GL viewport is bottom-up. */
   top_y           = VIDEO_POS_Y(vp->pos) + VIDEO_SCALE_H(vp->dims);
   top_dist        = height - top_y;
   VIDEO_POS_PUT_Y(vp->pos, top_dist);
}

static void gl3_capture_viewport(gl3_t *gl);

/* Native (no tone-map) HDR read-back: read the encoded FP16 scRGB
 * backbuffer in batches and convert to 48-bit PQ-coded
 * RGB bottom-up (GL rows already come bottom-up, so the buffer is
 * filled sequentially). Metadata matches the other drivers' scRGB
 * tagging: PQ transfer, BT.709 primaries, D65, measured cLLI and the
 * same 1000 / 0.001 nit mastering defaults. */
static bool gl3_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
   gl3_t *gl = (gl3_t*)data;
   struct gl_capture shot;
   hdr_readback_light_t light = {0};

   /* Reads the backbuffer as FP16 scRGB; a PQ one is not */
   if (!gl || !(gl->scrgb.active) || gl->scrgb.pq_out)
      return false;
   if (!buffer)
      return true;
   if (gl->capture)
      return false;

   shot.buffer = NULL;
   shot.dims   = gl->vp.dims;
   shot.bgrx   = false;
   shot.done   = false;
   shot.hdr    = buffer;
   shot.light  = &light;
#ifdef GL_CAPTURE_LATER
   shot.later  = NULL;
#endif
   gl->capture = &shot;
   if (is_idle)
      gl3_capture_viewport(gl);
   else
      video_driver_cached_frame();
   gl->capture = NULL;
   if (!shot.done)
      return false;

   if (out_meta)
      hdr_readback_meta_scrgb(out_meta, &light, VIDEO_SCALE_W(shot.dims),
            VIDEO_SCALE_H(shot.dims));
   return true;
}

#ifdef GL_CAPTURE_LATER
static void gl3_screenshot_bind(void *data, bool ours)
{
   gl3_t *gl = (gl3_t*)data;
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && (ours || !gl3_core_context_is_mains(gl)))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, !ours);
}

static bool gl3_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   /* What read_viewport_hdr has */
   hdr = hdr && gl->scrgb.active && !gl->scrgb.pq_out;
   return gl_screenshot_begin(gl, gl->vp.dims, hdr, &gl->capture,
         gl3_screenshot_bind, rb);
}
#endif

static void gl3_capture_viewport(gl3_t *gl)
{
   /* Under scRGB output there is an SDR frame behind the encoded one */
   bool offscreen = gl->scrgb.active && gl->scrgb.fbo
         && !gl->video_info.source_hdr10;
#ifdef GL_CAPTURE_LATER
   if (gl->capture->later && gl->capture->later->hdr)
      offscreen   = false;
#endif
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   if (gl->capture->hdr)
   {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
      gl_capture_hdr(gl->capture, gl->ctx_driver, gl->version_major,
            gl->vp.pos, gl->vp.dims, gl->video_dims);
      return;
   }
   /* Under scRGB output, read the SDR offscreen instead of the
    * encoded FP16 backbuffer: it holds the exact pre-encode frame,
    * so SDR screenshots are roundtrip-free (no paper-white /
    * gamma / gamut inversion at all -- the other HDR drivers can
    * only approximate this with a tonemap). */
   if (offscreen)
      glBindFramebuffer(GL_READ_FRAMEBUFFER, gl->scrgb.fbo);
#ifndef HAVE_OPENGLES
   else
      glReadBuffer(GL_BACK);
#endif
   gl_capture_pixels(gl->capture, gl->vp.pos, gl->vp.dims, gl->video_dims);
   if (offscreen)
      glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

/* bgrx selects bottom-up BGRX instead of bottom-up BGR24. */
static bool gl3_read_viewport_internal(gl3_t *gl, uint8_t *buffer,
      bool is_idle, bool bgrx)
{
   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   if (gl->flags & GL3_FLAG_GPU_RECORDING)
      gl3_record_start(gl);
   if (gl->flags & GL3_FLAG_PBO_READBACK_ENABLE)
   {
      if (!gl_record_next(&gl->record, gl->vp.dims, buffer, bgrx))
         goto error;
   }
   else
   {
      struct gl_capture shot;
      if (!buffer || gl->capture)
         goto error;
      shot.buffer = buffer;
      shot.dims   = gl->vp.dims;
      shot.bgrx   = bgrx;
      shot.done   = false;
      shot.hdr    = NULL;
      shot.light  = NULL;
#ifdef GL_CAPTURE_LATER
      shot.later  = NULL;
#endif
      gl->capture = &shot;
      if (is_idle)
         gl3_capture_viewport(gl);
      else
         video_driver_cached_frame();
      gl->capture = NULL;
      if (!shot.done)
         goto error;
   }

   /* Init leaves the core's context current for context_reset on this
    * thread; when the wrapper's ring will drive the core, the main
    * thread takes that context itself and this one must not hold it. */
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   return true;

error:
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   return false;
}

static bool gl3_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   return gl3_read_viewport_internal(gl, buffer, is_idle, false);
}

static bool gl3_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   /* glReadPixels returns the bottom row first. */
   *bottom_up = true;
   return gl3_read_viewport_internal(gl, buffer, is_idle, true);
}

/* @width x @height texels of a software frame, @pitch bytes a row, into
 * the texture bound at (0, 0): read out of a frame memory buffer by the
 * GL where the frame is in one. */
static void gl3_write_cpu_texture(gl3_t *gl, const void *frame,
      unsigned width, unsigned height, unsigned pitch)
{
#ifdef HAVE_GL_FRAME_MEM
   int fm_slot     = -1;
   /* A frame in one of the threaded wrapper's buffers is read out of it
    * by the GL, the upload queued rather than copied here */
   {
      size_t bpp    = gl->video_info.source_fp16 ? 8
         : ((gl->video_info.rgb32 || gl->video_info.source_10bit) ? 4 : 2);
      size_t extent = height ? (size_t)(height - 1) * pitch
         + (size_t)width * bpp : 0;
      size_t off    = 0;
      fm_slot       = gl_frame_mem_bind(gl->frame_mem, frame, extent, &off);
      if (fm_slot >= 0)
         frame      = (const void*)off;
   }
#else
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
#endif
   if (gl->video_info.source_fp16)
   {
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch >> 3);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
            width, height, GL_RGBA, GL_HALF_FLOAT, frame);
   }
   else if (gl->video_info.source_10bit)
   {
      /* Packed 2-10-10-10, one word per pixel like the 8-bit path. */
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch >> 2);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                      width, height, GL_RGBA,
                      GL_UNSIGNED_INT_2_10_10_10_REV, frame);
   }
   else if (gl->video_info.rgb32)
   {
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch >> 2);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                      width, height, GL_RGBA, GL_UNSIGNED_BYTE, frame);
   }
   else
   {
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch >> 1);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                      width, height, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, frame);
   }
#ifdef HAVE_GL_FRAME_MEM
   gl_sw_fb_pushed(&gl->sw_fb, fm_slot);
   if (fm_slot >= 0)
   {
      GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
      gl_frame_mem_unbind(gl->frame_mem, fm_slot);
   }
#endif
}

/* Black in all of @tex, for once in a while: it asks GL what is bound */
static void gl3_clear_texture(GLuint tex)
{
   GLuint fbo;
   GLint bound = 0;
   glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
   glGenFramebuffers(1, &fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, tex, 0);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
   {
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)bound);
   glDeleteFramebuffers(1, &fbo);
}

/* The streamed texture made for a frame of @dims, bound, and with
 * @write the frame written into it */
static void gl3_update_cpu_texture(gl3_t *gl,
      struct gl3_streamed_texture *streamed,
      const void *frame, unsigned dims, unsigned pitch, bool write)
{
   /* The frame's own size, which is all there is to write */
   unsigned frame_w = VIDEO_SCALE_W(dims);
   unsigned frame_h = VIDEO_SCALE_H(dims);
   unsigned width   = frame_w;
   unsigned height  = frame_h;
   if (gl->chain.active)
   {
      /* A square with sides a power of two when not using Slang, of
       * the core's largest frame: tex_size and the coordinates that
       * gl3_update_input_size() makes are of that one */
      unsigned max       = width > height ? width : height;
      unsigned pow2_size = RARCH_SCALE_BASE * gl->video_info.input_scale;
      if (max > pow2_size)
         pow2_size       = next_pow2(max);
      width              = pow2_size;
      height             = pow2_size;
      dims  = VIDEO_SCALE_PACK(width, height);
   }

   if (dims != streamed->dims)
   {
      if (streamed->tex != 0)
         glDeleteTextures(1, &streamed->tex);
      glGenTextures(1, &streamed->tex);
      glBindTexture(GL_TEXTURE_2D, streamed->tex);
      glTexStorage2D(GL_TEXTURE_2D, 1,
            gl3_streamed_format(gl),
            width, height);
      streamed->dims = dims;
      if (gl->chain.active)
         gl3_chain_frame_params(gl);

      /* Both 32-bit source formats arrive with the red and blue channels
       * the other way round from what GL reads back out of the packed
       * type (XRGB8888 vs GL_RGBA/UNSIGNED_BYTE, and XRGB2101010 =
       * A2R10G10B10 vs GL_RGBA/UNSIGNED_INT_2_10_10_10_REV, which places
       * A in 31:30 but R in 9:0), so both want the same view swizzle. */
      if (gl3_streamed_swapped(gl))
      {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
         /* Their X can be anything, and a shader may read alpha */
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
      }
   }
   else
   {
      glBindTexture(GL_TEXTURE_2D, streamed->tex);
      /* A filter reads past a smaller frame's edge */
      if (     gl->chain.active
            && streamed->frame_dims != VIDEO_SCALE_PACK(frame_w, frame_h))
         gl3_clear_texture(streamed->tex);
   }
   streamed->frame_dims = VIDEO_SCALE_PACK(frame_w, frame_h);

   /* The frame alone: the texture is a power-of-two square around it,
    * and the core's buffer holds no more than the frame */
   if (write)
      gl3_write_cpu_texture(gl, frame, frame_w, frame_h, pitch);
}

#ifdef HAVE_SLANG
/* Reuse the unit positions as texture coordinates for whole images.
 * Subrectangles need only the eight varying texture coordinates. */
static void gl3_draw_unit_quad(gl3_t *gl, const float *uv)
{
   if (!gl->unit_quad_vbo)
   {
      glGenBuffers(1, &gl->unit_quad_vbo);
      if (!gl->unit_quad_vbo)
         return;
      glBindBuffer(GL_ARRAY_BUFFER, gl->unit_quad_vbo);
      glBufferData(GL_ARRAY_BUFFER, sizeof(gl3_vertexes), gl3_vertexes,
            GL_STATIC_DRAW);
   }
   else
      glBindBuffer(GL_ARRAY_BUFFER, gl->unit_quad_vbo);
   glEnableVertexAttribArray(0);
   glEnableVertexAttribArray(1);
   glDisableVertexAttribArray(2);
   glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   if (uv)
      gl3_bind_scratch_vbo(gl, uv, 8 * sizeof(float));
   glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, NULL);
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   glDisableVertexAttribArray(0);
   glDisableVertexAttribArray(1);
   glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void gl3_draw_bound_quad(gl3_t *gl,
      const struct gl3_buffer_locations *loc, const float *mvp,
      float u0, float v0, float u1, float v1)
{
   if (loc->flat_ubo_vertex >= 0)
      glUniform4fv(loc->flat_ubo_vertex, 4, mvp);
   if (u0 == 0.0f && v0 == 0.0f && u1 == 1.0f && v1 == 1.0f)
      gl3_draw_unit_quad(gl, NULL);
   else
   {
      float uv[8];
      uv[0] = uv[4] = u0;
      uv[1] = uv[3] = v0;
      uv[2] = uv[6] = u1;
      uv[5] = uv[7] = v1;
      gl3_draw_unit_quad(gl, uv);
   }
}

static void gl3_draw_textured_quad(gl3_t *gl, GLuint prog,
      const struct gl3_buffer_locations *loc, const float *mvp,
      float alpha)
{
   glUseProgram(prog);
   if (loc->flat_ubo_vertex >= 0)
      glUniform4fv(loc->flat_ubo_vertex, 4, mvp);
   glVertexAttrib4f(2, 1.0f, 1.0f, 1.0f, alpha);
   gl3_draw_unit_quad(gl, NULL);
}
#endif

#if defined(HAVE_MENU)
static void gl3_draw_menu_texture(gl3_t *gl,
      unsigned width, unsigned height)
{
   struct video_viewport vp;

   glEnable(GL_BLEND);
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_TEST);
   gl3_blend_alpha(gl);
   glBlendEquation(GL_FUNC_ADD);

   if (gl->flags & GL3_FLAG_MENU_TEXTURE_FULLSCREEN)
      glViewport(0, 0, width, height);
   else if (gl->views.active)
   {
      /* gl->vp is the whole window while views are active, so fit the
       * menu to this pass's target here. */
      vp.full_dims = VIDEO_SCALE_PACK(width, height);
      video_driver_update_viewport(&vp, false,
            (gl->flags & GL3_FLAG_KEEP_ASPECT) ? true : false, false);
      glViewport(VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos), VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
   }
   else
      glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos), VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));

   glActiveTexture(GL_TEXTURE0 + 1);
   glBindTexture(GL_TEXTURE_2D, gl->menu_texture);

   if (gl->chain.active)
   {
      gl->chain.shader->use(gl,
            gl->chain.shader_data, VIDEO_SHADER_STOCK_BLEND, true);

      gl->chain.coords.vertices    = 4;

      gl->chain.shader->set_coords(gl->chain.shader_data, &gl->chain.coords);
      gl->chain.shader->set_mvp(gl->chain.shader_data, &gl->mvp_no_rot);

      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   }
#ifdef HAVE_SLANG
   else
      gl3_draw_textured_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, gl->mvp_no_rot_yflip.data,
            gl->menu_texture_alpha);
#endif

   glDisable(GL_BLEND);
}
#endif

/* (Re)create the SDR offscreen the frame renders into under scRGB
 * output. Returns the FBO every final-target bind in the frame should
 * use: the offscreen when scRGB is active, the backbuffer otherwise. */
/* True when the frame must go through the offscreen + encode pass even
 * though there is no scRGB backbuffer: the core supplied PQ, which
 * cannot be handed to an SDR presentation path as-is. See
 * video_driver_supports_10bit_source() - the frontend has to accept or
 * refuse HDR10 before it can know what this context will provide, so it
 * accepts and the driver reconciles it here. */
static bool gl3_needs_pq_downconvert(gl3_t *gl)
{
#ifdef HAVE_SLANG
   return gl->scrgb.content_hdr_mode == 1 && !gl->scrgb.active;
#else
   /* Nothing to downconvert with */
   (void)gl;
   return false;
#endif
}

/* The SDR content layer's format: FP16 unless recording reads it back
 * (see gl3_frame_target_fbo); a PQ source's content layer is RGB10_A2
 * and its UI has its own FP16 layer. */
static bool gl3_scrgb_wants_fp16(const gl3_t *gl)
{
   return gl->scrgb.content_hdr_mode == 2
      || (gl->scrgb.content_hdr_mode != 1
          && !(gl->flags & GL3_FLAG_PBO_READBACK_ENABLE));
}

static GLuint gl3_frame_target_fbo(gl3_t *gl, unsigned dims)
{
   if (!gl->scrgb.active && !gl3_needs_pq_downconvert(gl))
      return 0;

   if (     !gl->scrgb.fbo || gl->scrgb.dims != dims
         || gl->scrgb.content_hdr_mode_built != gl->scrgb.content_hdr_mode
         || gl->scrgb.tex_fp16 != gl3_scrgb_wants_fp16(gl))
   {
      unsigned width  = VIDEO_SCALE_W(dims);
      unsigned height = VIDEO_SCALE_H(dims);
      if (gl->scrgb.fbo)
         glDeleteFramebuffers(1, &gl->scrgb.fbo);
      if (gl->scrgb.tex)
         glDeleteTextures(1, &gl->scrgb.tex);
      gl->scrgb.content_hdr_mode_built = gl->scrgb.content_hdr_mode;
      glGenTextures(1, &gl->scrgb.tex);
      glBindTexture(GL_TEXTURE_2D, gl->scrgb.tex);
      /* PQ content needs 10 bits here for the same reason the hw render
       * target does: this offscreen holds the frame between the shader
       * chain's viewport pass and the encode, and 8-bit PQ bands. */
      if (gl->scrgb.content_hdr_mode == 1)
      {
         gl->scrgb.tex_fp16 = false;
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2, width, height, 0,
               GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, NULL);
      }
      /* SDR content, with the menu drawn here too: FP16, so its alpha
       * keeps every step and a linear texture's values above menu white
       * reach the encode - but RGBA8 while recording, which reads this
       * layer back each frame (gl3_pbo_async_readback): RGBA8 into
       * GL_UNSIGNED_BYTE is the copy the driver makes without
       * converting. The linear path is offered only while it is FP16
       * (TEXTURE_GPU_FORMAT_SCRGB), so a recording keeps the tone-mapped
       * previews it had. */
      else if ((gl->scrgb.tex_fp16 = gl3_scrgb_wants_fp16(gl)))
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
               GL_RGBA, GL_HALF_FLOAT, NULL);
      else
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0,
               GL_RGBA, GL_UNSIGNED_BYTE, NULL);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glGenFramebuffers(1, &gl->scrgb.fbo);
      glBindFramebuffer(GL_FRAMEBUFFER, gl->scrgb.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, gl->scrgb.tex, 0);
      if (glCheckFramebufferStatus(GL_FRAMEBUFFER)
            != GL_FRAMEBUFFER_COMPLETE)
      {
         RARCH_ERR("[GLCore] scRGB offscreen FBO incomplete; falling back to direct rendering.\n");
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
         glDeleteFramebuffers(1, &gl->scrgb.fbo);
         glDeleteTextures(1, &gl->scrgb.tex);
         gl->scrgb.fbo    = 0;
         gl->scrgb.tex    = 0;
         gl->scrgb.active = false;
         gl3_publish_flags(gl);
         return 0;
      }
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      gl->scrgb.dims   = dims;

      /* Sized and lifetimed with the content offscreen; only the PQ
       * path allocates it (SDR keeps the single-target behaviour and
       * its screenshot shortcut untouched). */
      if (gl->scrgb.ui_fbo)
      {
         glDeleteFramebuffers(1, &gl->scrgb.ui_fbo);
         gl->scrgb.ui_fbo = 0;
      }
      if (gl->scrgb.ui_tex)
      {
         glDeleteTextures(1, &gl->scrgb.ui_tex);
         gl->scrgb.ui_tex = 0;
      }
      if (gl->scrgb.content_hdr_mode != 0)
      {
         glGenTextures(1, &gl->scrgb.ui_tex);
         glBindTexture(GL_TEXTURE_2D, gl->scrgb.ui_tex);
         /* Half floats: nothing reads this layer back, so its alpha
          * keeps every step and a linear texture's values above menu
          * white reach the encode at no readback cost */
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, width, height, 0,
               GL_RGBA, GL_HALF_FLOAT, NULL);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
         glGenFramebuffers(1, &gl->scrgb.ui_fbo);
         glBindFramebuffer(GL_FRAMEBUFFER, gl->scrgb.ui_fbo);
         glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
               GL_TEXTURE_2D, gl->scrgb.ui_tex, 0);
         if (glCheckFramebufferStatus(GL_FRAMEBUFFER)
               != GL_FRAMEBUFFER_COMPLETE)
         {
            RARCH_ERR("[GLCore] scRGB UI layer FBO incomplete; UI will be composited with the frame.\n");
            glDeleteFramebuffers(1, &gl->scrgb.ui_fbo);
            glDeleteTextures(1, &gl->scrgb.ui_tex);
            gl->scrgb.ui_fbo = 0;
            gl->scrgb.ui_tex = 0;
         }
      }
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      gl3_publish_texture_formats(gl);
   }
   return gl->scrgb.fbo;
}

/* Target every UI draw should go to. Under PQ content that is the
 * separate UI layer, cleared to transparent once per frame here; the
 * encode pass composites it over the decoded content at its own
 * brightness. Otherwise it is the frame target, unchanged. */
static GLuint gl3_ui_target_fbo(gl3_t *gl, unsigned dims)
{
   GLuint fbo = gl3_frame_target_fbo(gl, dims);

   if ((gl->scrgb.content_hdr_mode != 0)
         && gl->scrgb.ui_fbo
         && !gl3_needs_pq_downconvert(gl))
   {
      glBindFramebuffer(GL_FRAMEBUFFER, gl->scrgb.ui_fbo);
      glDisable(GL_SCISSOR_TEST);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      return gl->scrgb.ui_fbo;
   }
   return fbo;
}

static void gl3_update_input_size(gl3_t *gl, unsigned width, unsigned height)
{
   float xamt = (float)width  / (RARCH_SCALE_BASE * gl->video_info.input_scale);
   float yamt = (float)height / (RARCH_SCALE_BASE * gl->video_info.input_scale);
   GL3_SET_TEXTURE_COORDS(gl->chain.tex_info.coord, xamt, yamt);
}

static void gl3_renderchain_start_render(
      gl3_t *gl)
{
   /* Used when rendering to an FBO.
    * Texture coords have to be aligned
    * with vertex coordinates. */
   static const GLfloat fbo_vertexes[] = {
      0, 0,
      1, 0,
      0, 1,
      1, 1
   };
   glBindFramebuffer(GL_FRAMEBUFFER, gl->chain.fbo[0]);

   gl3_set_viewport(gl,
         gl->chain.fbo_rect[0].img_dims, true, false);

   /* Need to preserve the "flipped" state when in FBO
    * as well to have consistent texture coordinates.
    *
    * We will "flip" it in place on last pass. */
   gl->chain.coords.vertex = fbo_vertexes;

#ifndef HAVE_OPENGLES
   if (gl->chain.srgb_fbo_supported)
      glEnable(GL_FRAMEBUFFER_SRGB);
#endif

   glBindTexture(GL_TEXTURE_2D, 0);
}

static GL3_NOINLINE void gl3_renderchain_render(
      gl3_t *gl,
      uint64_t frame_count,
      const struct video_tex_info *tex_info,
      const struct video_tex_info *feedback_info)
{
   unsigned i;
   video_shader_ctx_params_t params;
   static GLfloat fbo_tex_coords[8] = {0.0f};
   struct video_tex_info fbo_tex_info[GFX_MAX_SHADERS];
   struct video_tex_info *fbo_info        = NULL;
   const struct video_fbo_rect *prev_rect = NULL;
   GLfloat xamt                           = 0.0f;
   GLfloat yamt                           = 0.0f;
   unsigned mip_level                     = 0;
   unsigned fbo_tex_info_cnt              = 0;
   unsigned width                         = VIDEO_SCALE_W(gl->video_dims);
   unsigned height                        = VIDEO_SCALE_H(gl->video_dims);

   /* Render the rest of our passes. */
   gl->chain.coords.tex_coord = fbo_tex_coords;

   /* Calculate viewports, texture coordinates etc,
    * and render all passes from FBOs, to another FBO. */
   for (i = 1; i < gl->chain.num_fbo_passes; i++)
   {
      const struct video_fbo_rect *rect = &gl->chain.fbo_rect[i];

      prev_rect = &gl->chain.fbo_rect[i - 1];
      fbo_info  = &fbo_tex_info[i - 1];

      xamt      = (GLfloat)VIDEO_SCALE_W(prev_rect->img_dims)
            / VIDEO_SCALE_W(prev_rect->dims);
      yamt      = (GLfloat)VIDEO_SCALE_H(prev_rect->img_dims)
            / VIDEO_SCALE_H(prev_rect->dims);

      GL3_SET_TEXTURE_COORDS(fbo_tex_coords, xamt, yamt);

      fbo_info->tex           = gl->chain.fbo_texture[i - 1];
      fbo_info->input_size[0] = VIDEO_SCALE_W(prev_rect->img_dims);
      fbo_info->input_size[1] = VIDEO_SCALE_H(prev_rect->img_dims);
      fbo_info->tex_size[0]   = VIDEO_SCALE_W(prev_rect->dims);
      fbo_info->tex_size[1]   = VIDEO_SCALE_H(prev_rect->dims);
      memcpy(fbo_info->coord, fbo_tex_coords, sizeof(fbo_tex_coords));
      fbo_tex_info_cnt++;

      glBindFramebuffer(GL_FRAMEBUFFER, gl->chain.fbo[i]);

      gl->chain.shader->use(gl, gl->chain.shader_data,
            i + 1, true);

      glBindTexture(GL_TEXTURE_2D, gl->chain.fbo_texture[i - 1]);

      mip_level = i + 1;

      if (gl->chain.shader->mipmap_input(gl->chain.shader_data, mip_level))
         glGenerateMipmap(GL_TEXTURE_2D);

      glClear(GL_COLOR_BUFFER_BIT);

      /* Render to FBO with certain size. */
      gl3_set_viewport(gl, rect->img_dims, true, false);

      params.vp_dims       = gl->out_vp_dims;
      params.dims          = prev_rect->img_dims;
      params.tex_dims      = prev_rect->dims;
      params.out_dims      = gl->vp.dims;
      params.frame_counter = (unsigned int)frame_count;
      /* Intermediate passes of the same present: the outer frame's
       * count, read from the shared state since video_info does not
       * reach this far in. */
      params.swap_counter  = (unsigned int)video_thread_swap_count();
      params.info          = tex_info;
      params.prev_info     = gl->chain.prev_info;
      params.feedback_info = feedback_info;
      params.fbo_info      = fbo_tex_info;
      params.fbo_info_cnt  = fbo_tex_info_cnt;

      gl->chain.shader->set_params(&params, gl->chain.shader_data);

      gl->chain.coords.vertices = 4;

      gl->chain.shader->set_coords(gl->chain.shader_data, &gl->chain.coords);
      gl->chain.shader->set_mvp(gl->chain.shader_data, gl->mvp);

      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   }

#ifndef HAVE_OPENGLES
   if (gl->chain.srgb_fbo_supported)
      glDisable(GL_FRAMEBUFFER_SRGB);
#endif

   /* Render our last FBO texture directly to screen. */
   prev_rect = &gl->chain.fbo_rect[gl->chain.num_fbo_passes - 1];
   xamt      = (GLfloat)VIDEO_SCALE_W(prev_rect->img_dims)
         / VIDEO_SCALE_W(prev_rect->dims);
   yamt      = (GLfloat)VIDEO_SCALE_H(prev_rect->img_dims)
         / VIDEO_SCALE_H(prev_rect->dims);

   GL3_SET_TEXTURE_COORDS(fbo_tex_coords, xamt, yamt);

   /* Push final FBO to list. */
   fbo_info                = &fbo_tex_info[gl->chain.num_fbo_passes - 1];

   fbo_info->tex           = gl->chain.fbo_texture[gl->chain.num_fbo_passes - 1];
   fbo_info->input_size[0] = VIDEO_SCALE_W(prev_rect->img_dims);
   fbo_info->input_size[1] = VIDEO_SCALE_H(prev_rect->img_dims);
   fbo_info->tex_size[0]   = VIDEO_SCALE_W(prev_rect->dims);
   fbo_info->tex_size[1]   = VIDEO_SCALE_H(prev_rect->dims);
   memcpy(fbo_info->coord, fbo_tex_coords, sizeof(fbo_tex_coords));
   fbo_tex_info_cnt++;

   /* Render our FBO texture to back buffer (or, under scRGB output,
    * into the SDR offscreen the end-of-frame encode consumes). */
   glBindFramebuffer(GL_FRAMEBUFFER,
         gl3_frame_target_fbo(gl, gl->video_dims));

   gl->chain.shader->use(gl, gl->chain.shader_data,
         gl->chain.num_fbo_passes + 1, true);

   glBindTexture(GL_TEXTURE_2D, gl->chain.fbo_texture[gl->chain.num_fbo_passes - 1]);

   mip_level = gl->chain.num_fbo_passes + 1;

   if (gl->chain.shader->mipmap_input(gl->chain.shader_data, mip_level))
      glGenerateMipmap(GL_TEXTURE_2D);

   glClear(GL_COLOR_BUFFER_BIT);
   gl3_set_viewport(gl, VIDEO_SCALE_PACK(width, height), false, true);

   params.vp_dims       = gl->out_vp_dims;
   params.dims          = prev_rect->img_dims;
   params.tex_dims      = prev_rect->dims;
   params.out_dims      = gl->vp.dims;
   params.frame_counter = (unsigned int)frame_count;
   params.swap_counter  = (unsigned int)video_thread_swap_count();
   params.info          = tex_info;
   params.prev_info     = gl->chain.prev_info;
   params.feedback_info = feedback_info;
   params.fbo_info      = fbo_tex_info;
   params.fbo_info_cnt  = fbo_tex_info_cnt;

   gl->chain.shader->set_params(&params, gl->chain.shader_data);

   gl->chain.coords.vertex    = gl->chain.vertex_ptr;

   gl->chain.coords.vertices  = 4;

   gl->chain.shader->set_coords(gl->chain.shader_data, &gl->chain.coords);
   gl->chain.shader->set_mvp(gl->chain.shader_data, gl->mvp);

   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

   gl->chain.coords.tex_coord = gl->chain.tex_info.coord;
}

/* Tonemap a PQ frame from the offscreen into the currently bound target
 * (the backbuffer). Used only when the core supplied HDR10 but this
 * context turned out to have no scRGB backbuffer; the UI is then drawn
 * over the converted image in the ordinary SDR way, so none of the
 * linear-light compositing applies. */
static void gl3_encode_pq_to_sdr(gl3_t *gl, unsigned width, unsigned height)
{
#ifdef HAVE_SLANG
   float ubo_data[8];
   static bool warned = false;

   if (!gl->scrgb.fbo || !gl->pipelines.hdr_scrgb)
      return;

   if (!warned)
   {
      warned = true;
      RARCH_WARN("[GLCore] Core supplied HDR10 PQ but this context has no scRGB backbuffer; tonemapping to SDR. Turn on HDR output, or set the core to a 24-bit colour format.\n");
   }

   /* Driver-owned, latched by the HDR poke path: the frame path
    * (video thread, main running free) reads no live settings. The
    * settings null-check this replaces was a vestige of the fetch
    * that once supplied the value. */
   ubo_data[0] = gl->scrgb.paper_white_nits;
   ubo_data[1] = 0.0f;
   ubo_data[2] = 2.0f;   /* PQ -> SDR */
   ubo_data[3] = 0.0f;   /* no separate UI layer on this path */
   ubo_data[4] = 0.0f;   /* an SDR output, never PQ */
   ubo_data[5] = 0.0f;
   ubo_data[6] = 0.0f;
   ubo_data[7] = 0.0f;

   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   glViewport(0, 0, width, height);
   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   glUseProgram(gl->pipelines.hdr_scrgb);

   glUniform4fv(gl->pipelines.hdr_scrgb_loc.flat_ubo_fragment, 2, ubo_data);

   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_2D, gl->scrgb.tex);
   glActiveTexture(GL_TEXTURE2);
   glBindTexture(GL_TEXTURE_2D, gl->scrgb.tex);

   gl3_draw_unit_quad(gl, NULL);
   glBindTexture(GL_TEXTURE_2D, 0);
   glActiveTexture(GL_TEXTURE1);
   glBindTexture(GL_TEXTURE_2D, 0);
   glActiveTexture(GL_TEXTURE0);
   glUseProgram(0);
#else
   (void)gl;
   (void)width;
   (void)height;
#endif
}

/* The ring's fence for this frame, taken ahead of the swap: a driver
 * that queues swaps completes a fence behind one only once the swap is
 * released, at the display's rate. */
static void gl3_hw_ring_drawn(gl3_t *gl)
{
   if (!gl3_core_context_is_mains(gl))
      return;
   if (gl->hw_ring_done_sync)
      glDeleteSync((GLsync)gl->hw_ring_done_sync);
   gl->hw_ring_done_sync = (void*)glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
}

#ifdef HAVE_SLANG
static void *gl3_views_create_stock(gl3_t *gl, bool nearest)
{
   (void)gl;
   return gl3_filter_chain_create_default(nearest
         ? GLSLANG_FILTER_CHAIN_NEAREST : GLSLANG_FILTER_CHAIN_LINEAR);
}

/* Freed at once: GL keeps what queued commands still use. */
static bool gl3_views_retire_chain(gl3_t *gl, gl3_filter_chain_t *fc)
{
   (void)gl;
   gl3_filter_chain_free_retired(fc);
   return true;
}

/* Parameter edits land in the main chain's preset. */
static void gl3_views_sync_params(gl3_t *gl, gl3_filter_chain_t *fc)
{
   unsigned j;
   struct video_shader *live   = gl3_filter_chain_get_preset(gl->filter_chain);
   struct video_shader *preset = gl3_filter_chain_get_preset(fc);
   if (live && preset && preset->num_parameters == live->num_parameters)
      for (j = 0; j < live->num_parameters; j++)
         video_shader_param_set(&preset->parameters[j],
               video_shader_param_get(&live->parameters[j]));
}

static bool gl3_views_stock(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   return !video_info->shader_active
      || !gl->filter_chain
      || gl->filter_chain == gl->filter_chain_default;
}

/* Without a map, whether one would be drawn whole: views not allowed,
 * or the chains its views would take could not be made */
static bool gl3_views_whole(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   return !gl3_views_allowed(gl)
      || gl->views.chains.stock_failed
      || (   !gl3_views_stock(gl, video_info)
          && gl->views.chains.preset_failed && gl->views.chains.drew_preset);
}

#ifdef GL3_WINDOWS
/* Events a frame takes from the context's windows */
#define GL3_WINDOW_EVENTS 8

static void gl3_views_init_blend(gl3_t *gl);
static void gl3_views_quad(gl3_t *gl, GLuint prog,
      const struct gl3_buffer_locations *loc, GLuint tex);

/* Window @w let go: its canvas, then the context's window, which @keep
 * leaves up for the next driver where the context can, and input stops
 * mapping into it */
static void gl3_window_retire(gl3_t *gl, unsigned w, bool keep)
{
   struct gl3_window *win             = &gl->windows.win[w];
   const gfx_ctx_window_driver_t *ctx = gl->ctx_driver->windows;
   gl3_vv_target_drop(gl, &win->canvas_target, &win->canvas);
   if (keep && ctx->keep)
      ctx->keep(gl->ctx_data, &win->native);
   else
      ctx->destroy(gl->ctx_data, &win->native);
   video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   memset(win, 0, sizeof(*win));
   gl->windows.held.live &= ~(1u << w);
}

/* At teardown, before the context, which sweeps what is left: each
 * window kept as last drawn */
static void gl3_windows_retire_all(gl3_t *gl)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (gl->windows.held.live & (1u << w))
         gl3_window_retire(gl, w, true);
   gl3_vv_target_drop(gl, &gl->windows.ui_target, &gl->windows.ui);
}

/* Window @w can be drawn this frame: made, configured, presentable and
 * not kept */
static bool gl3_window_ready(const gl3_t *gl,
      const video_windows_frame_t *f, unsigned w)
{
   const struct gl3_window *win = &gl->windows.win[w];
   return (gl->windows.held.live & (1u << w))
      && !(f->window_keep & (1u << w))
      && win->native.configured && win->native.presentable
      && VIDEO_SCALE_W(win->native.dims)
      && VIDEO_SCALE_H(win->native.dims);
}

/* The windows the last driver left up, taken where the screens still
 * want them */
static void gl3_windows_take(gl3_t *gl)
{
   static const video_views_layout_t no_layout = {0};
   static const video_views_map_t no_map = {0};
   unsigned w;
   const gfx_ctx_window_driver_t *ctx = gl->ctx_driver
      ? gl->ctx_driver->windows : NULL;
   if (!ctx || !ctx->take)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct gl3_window *win = &gl->windows.win[w];
      unsigned display       = 0;
      if (!ctx->take(gl->ctx_data, w, &win->native, &display))
         continue;
      gl->windows.held.live       |= 1u << w;
      gl->windows.held.display[w]  = display;
      video_driver_publish_window_layout(w, win->native.generation,
            display, &no_layout, &no_map, 0, win->native.dims);
   }
}

/* Window @w's screens back in the main window: closed by the @user
 * until the next restore or an edit of their rows, failed until the
 * next retry */
static void gl3_window_attach(gl3_t *gl, const video_windows_frame_t *f,
      unsigned w, bool user)
{
   if (user)
   {
      video_driver_close_windows(f, f->window_places[w]);
      gl->windows.held.closed_edit[w] = f->settings[w].edit;
      gl->windows.held.closed        |= 1u << w;
   }
   else
   {
      video_driver_attach_windows(f->window_places[w], f->retry);
      gl->windows.held.failed        |= 1u << w;
   }
   if (gl->windows.held.live & (1u << w))
      gl3_window_retire(gl, w, false);
}

/* What @f asks of window @w, at the generation it has */
static void gl3_window_request(gl3_t *gl, const video_windows_frame_t *f,
      unsigned w, video_window_request_t *out)
{
   memset(out, 0, sizeof(*out));
   out->screen     = w;
   out->screens    = f->window_places[w] & ~(f->core.over | f->core.layer);
   out->generation = gl->windows.win[w].native.generation;
   out->settings   = f->settings[w];
   out->display    = f->display;
}

/* Window @w for @f's screens there, on @f's display */
static bool gl3_window_make(gl3_t *gl, const video_windows_frame_t *f,
      unsigned w)
{
   video_views_names_t names;
   video_window_request_t request;
   struct gl3_window *win = &gl->windows.win[w];

   memset(win, 0, sizeof(*win));
   gl3_window_request(gl, f, w, &request);
   /* Read once: a rename shows when the window is made again */
   video_driver_get_screen_names(&names);
   strlcpy(request.name, names.name[video_window_title_screen(&request)],
         sizeof(request.name));
   request.generation = video_driver_window_generation();
   if (     !request.generation
         || !gl->ctx_driver->windows->create(gl->ctx_data, &request,
            &win->native))
      return false;
   gl->windows.held.live       |= 1u << w;
   gl->windows.held.display[w]  = f->display;
   return true;
}

/* The screens' own windows before this frame's views: their events
 * taken, made, let go of and updated. Nothing is drawn yet. */
static VIDEO_NOINLINE void gl3_windows_prepare(gl3_t *gl,
      const video_frame_info_t *video_info)
{
   unsigned w, retire, create;
   unsigned closed                    = 0;
   unsigned user_closed               = 0;
   const video_windows_frame_t *f     = video_info->windows;
   const gfx_ctx_window_driver_t *ctx = gl->ctx_driver->windows;

   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      gl->windows.win[w].prepared = false;
   if (gl->windows.held.live)
   {
      unsigned i, count;
      video_window_event_t events[GL3_WINDOW_EVENTS];
      count = ctx->poll(gl->ctx_data, events, GL3_WINDOW_EVENTS);
      for (i = 0; i < count; i++)
      {
         unsigned id = events[i].screen;
         if (     !id || id >= RETRO_VIDEO_VIEWS_MAX
               || !(gl->windows.held.live & (1u << id))
               || gl->windows.win[id].native.generation
                  != events[i].generation)
            continue;
         if (events[i].kind == VIDEO_WINDOW_EVENT_CLOSE)
         {
            closed |= 1u << id;
            if (events[i].user)
               user_closed |= 1u << id;
         }
         else if (     events[i].kind == VIDEO_WINDOW_EVENT_GEOMETRY
                    && events[i].save_dims
                    && (gl->windows.held.made_known & (1u << id)))
         {
            video_driver_publish_window_bounds(id,
                  gl->windows.held.made_screens[id],
                  gl->windows.held.made[id].edit, events[i].save_pos,
                  events[i].save_dims, events[i].save_moved);
            video_windows_held_saved(&gl->windows.held, id,
                  events[i].save_pos, events[i].save_dims,
                  events[i].save_moved);
         }
         else if (     events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN
                    || events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_LOSS)
            video_driver_publish_window_focus(id, events[i].generation,
                  events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN);
      }
   }
   if (!f)
   {
      unsigned screens = video_windows_close_held(&gl->windows.held,
            user_closed, video_info->windows_suppressed, &retire);
      if (screens)
         video_driver_close_held_windows(&gl->windows.held, screens);
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (retire & (1u << w))
            gl3_window_retire(gl, w, false);
      return;
   }
   video_windows_steps(&gl->windows.held, f, &retire, &create);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (retire & (1u << w))
         gl3_window_retire(gl, w, false);
   /* Marked after steps(), which clears the marks when this frame's
    * counts moved, so a closed window waits for the next one */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (closed & (1u << w))
            && (f->window_screens[w] || f->window_ui[w]))
         gl3_window_attach(gl, f, w, (user_closed & (1u << w)) != 0);
   create &= ~closed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (!(create & (1u << w)) || gl3_window_make(gl, f, w))
         continue;
      RARCH_WARN("[GLCore] A screen window can't be made. "
            "What it shows stays in the main window.\n");
      gl3_window_attach(gl, f, w, false);
   }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (gl->windows.held.update & gl->windows.held.live & (1u << w))
      {
         video_window_request_t request;
         gl3_window_request(gl, f, w, &request);
         ctx->update(gl->ctx_data, &gl->windows.win[w].native, &request);
      }
}

/* With the main window's views picked into @chains and @rects: each
 * window that shows screens laid out in its own slot, and its views'
 * chains picked there too, into @chains and @rects as well, so the
 * frame's copies and its chains' passes cover them. A view whose chain
 * runs for another window, its history moving once a frame, is drawn
 * through it there only. */
static void gl3_windows_pick(gl3_t *gl, const video_frame_info_t *video_info,
      bool stock, gl3_filter_chain_t **chains, video_views_rect_t *rects)
{
   unsigned w, i;
   const video_windows_frame_t *f = video_info->windows;
   bool can_compose               = gl3_views_blends_ready(gl)
      && video_info->views.stack.count != 0;

   if (!f)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      video_views_rect_t win_rects[RETRO_VIDEO_VIEWS_MAX];
      struct gl3_window *win = &gl->windows.win[w];
      unsigned dims          = win->native.dims;
      unsigned caps          = can_compose ? f->core.stack.caps
         : (f->core.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS);
      bool all_areas;
      win->prepared          = false;
      win->compose           = false;
      win->imaged            = 0;
      if (     !f->window_screens[w]
            || !gl3_window_ready(gl, f, w)
            /* Laid out in the slot it is published in: no copy of it,
             * nor a layout again while it is laid out from the same */
            || !(win->layout = video_driver_window_layout_lent_caps(f,
                  &video_info->views_settings, w, f->window_screens[w],
                  dims, caps)))
         continue;
      if (win->layout->offscreen && !gl->views.blend_tried)
         gl3_views_init_blend(gl);
      win->blend = win->layout->offscreen
         && gl->pipelines.stereo_anaglyph && gl->pipelines.stereo_interlaced
         && gl3_vv_target_ensure(gl, &win->canvas_target, &win->canvas,
               win->layout->canvas_dims);
      if (!win->layout->offscreen)
         gl3_vv_target_drop(gl, &win->canvas_target, &win->canvas);
      all_areas = win->blend || !win->layout->offscreen;
      if (!gl3_vv_pick_chains(gl, &gl->views.chains, &video_info->views,
               win->layout, stock, all_areas,
               win->blend ? win->layout->canvas_dims : dims, win->chains,
               win_rects, &win->picks))
         continue;
      win->shared = 0;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         if (!win->chains[i])
            continue;
         if (chains[i])
         {
            win->shared |= 1u << i;
            continue;
         }
         chains[i] = win->chains[i];
         rects[i]  = win_rects[i];
      }
      win->compose  = can_compose && gl3_views_has_stack(win->layout);
      win->prepared = true;
   }
}

/* The image screens the windows prepared this frame draw through their
 * chains and @taken does not, their chains and first drawn placements
 * put in @chains and @rects beside the main window's, as gl3_vv_imaged()
 * gives them, so each chain's passes run once a frame */
static unsigned gl3_windows_imaged(gl3_t *gl,
      const video_frame_info_t *video_info, unsigned taken,
      gl3_filter_chain_t **chains, video_views_rect_t *rects)
{
   unsigned w, s;
   unsigned imaged = 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned found;
      gl3_filter_chain_t *win_chains[RETRO_VIDEO_SCREENS_MAX];
      video_views_rect_t win_rects[RETRO_VIDEO_SCREENS_MAX];
      struct gl3_window *win = &gl->windows.win[w];
      win->imaged = 0;
      if (!win->prepared)
         continue;
      found = gl3_vv_imaged(win->layout, &video_info->views,
            win->blend || !win->layout->offscreen,
            win->blend ? win->layout->canvas_dims : win->native.dims,
            &win->picks, win_chains, win_rects) & ~(taken | imaged);
      for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
         if (found & (1u << s))
         {
            chains[s] = win_chains[s];
            rects[s]  = win_rects[s];
         }
      win->imaged = found;
      imaged |= found;
   }
   return imaged;
}

/* Layout turn of the window that owns view @view this frame;
 * @fallback when the main window owns or shares it. */
static unsigned gl3_windows_view_turn(const gl3_t *gl, unsigned view,
      unsigned fallback)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      const struct gl3_window *win = &gl->windows.win[w];
      if (     win->prepared && win->layout && win->chains[view]
            && !(win->shared & (1u << view)))
         return win->layout->turn;
   }
   return fallback;
}

/* Likewise for image screen @s's chain owned by a window. */
static unsigned gl3_windows_image_turn(const gl3_t *gl, unsigned s,
      unsigned fallback)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      const struct gl3_window *win = &gl->windows.win[w];
      if (     win->prepared && win->layout
            && (win->imaged & (1u << s)))
         return win->layout->turn;
   }
   return fallback;
}

/* This frame's UI layers that go to another window, as
 * VIDEO_WINDOW_UI_BIT()s, which the main window leaves out; 0 when every
 * layer stays there. Those with something to draw go to their window,
 * once it can draw, or with *@in_main over the main window at once
 * where it can't and they don't wait for it. Before the views, which
 * draw them in a window of screens. */
static unsigned gl3_window_ui_prepare(gl3_t *gl,
      const video_frame_info_t *video_info, const char *msg,
      bool *in_main)
{
   unsigned l, drawn;
   unsigned w                     = 0;
   unsigned dims                  = 0;
   unsigned away                  = 0;
   const video_windows_frame_t *f = video_info->windows;
   bool ready;

   *in_main              = false;
   gl->windows.ui_window = 0;
   gl->windows.ui_layers = 0;
   if (f)
      for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
      {
         unsigned lw = f->ui[l].window;
         if (!lw || lw >= RETRO_VIDEO_VIEWS_MAX || (w && lw != w))
            continue;
         if (!w)
         {
            w    = lw;
            dims = f->ui[l].dims;
         }
         away |= VIDEO_WINDOW_UI_BIT(l);
      }
   if (!away)
   {
      gl3_vv_target_drop(gl, &gl->windows.ui_target, &gl->windows.ui);
      return 0;
   }
   /* The scRGB composite takes one target: the UI stays in it */
   if (gl->scrgb.active)
      return 0;
   /* Not drawn again by the BFI light dupes */
   if (gl->flags & GL3_FLAG_FRAME_DUPE_LOCK)
      return away;
   drawn = VIDEO_WINDOW_UI_DRAWN(away,
         (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE) ? true : false,
         (gl->flags & GL3_FLAG_OVERLAY_ENABLE) ? true : false, msg,
         video_info->statistics_show, video_info->widgets_visible);
   if (!drawn)
      return away;
   ready = gl3_window_ready(gl, f, w);
   for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
      if (     (drawn & VIDEO_WINDOW_UI_BIT(l))
            && (ready || !f->ui[l].wait))
         gl->windows.ui_layers |= VIDEO_WINDOW_UI_BIT(l);
   if (!gl->windows.ui_layers)
      return away;
   gl->windows.ui_dims = dims;
   gl->windows.ui_msg  = msg;
   if (ready)
      gl->windows.ui_window = w;
   else
      *in_main            = true;
   /* Laid out at its window's size: drawn on its back buffer, no image */
   if (ready && dims == gl->windows.win[w].native.dims)
      gl3_vv_target_drop(gl, &gl->windows.ui_target, &gl->windows.ui);
   return away;
}

#ifdef HAVE_OVERLAY
/* The overlay across the whole target, as the touch screen's touches
 * are read */
static void gl3_window_ui_overlay(gl3_t *gl, unsigned width,
      unsigned height)
{
   uint32_t full = gl->flags & GL3_FLAG_OVERLAY_FULLSCREEN;
   gl->flags    |= GL3_FLAG_OVERLAY_FULLSCREEN;
   gl3_render_overlay(gl, width, height);
   if (!full)
      gl->flags &= ~GL3_FLAG_OVERLAY_FULLSCREEN;
}
#endif

/* This frame's window UI layers on the bound target, @width x @height */
static void gl3_window_ui_layers(gl3_t *gl, video_frame_info_t *video_info,
      unsigned width, unsigned height)
{
   unsigned layers = gl->windows.ui_layers;
   const char *msg = gl->windows.ui_msg;
   bool notes      = (layers
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS)) ? true : false;
#ifdef HAVE_OVERLAY
   bool overlay    = (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY))
      && (gl->flags & GL3_FLAG_OVERLAY_ENABLE);
   if (overlay && video_info->overlay_behind_menu)
      gl3_window_ui_overlay(gl, width, height);
#endif
#if defined(HAVE_MENU)
   if (     (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU))
         && (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE))
   {
      bool post_menu = menu_driver_frame_before_texture(
            (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false,
            video_info);
      if (gl->menu_texture)
         gl3_draw_menu_texture(gl, width, height);
      if (post_menu)
         menu_driver_frame_after_texture(video_info);
   }
   else if (notes && !(gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE)
         && video_info->statistics_show)
      font_driver_render_msg(gl, video_info->stat_text,
            video_info->stat_text_len,
            (const struct font_params*)&video_info->osd_stat_params, NULL);
#endif
   if (notes)
   {
#ifdef HAVE_GFX_WIDGETS
      if (video_info->widgets_active)
         gfx_widgets_frame(video_info);
#endif
      if (msg && *msg)
         font_driver_render_msg(gl, msg, strlen(msg), NULL, NULL);
   }
#ifdef HAVE_OVERLAY
   if (overlay && !video_info->overlay_behind_menu)
      gl3_window_ui_overlay(gl, width, height);
#endif
}

/* This frame's window UI layers over @target, sized @target_dims: drawn
 * on it where they were laid out at its size, else into the image at
 * theirs, then that over it. The main window's viewport as it was. */
static void gl3_window_ui_draw(gl3_t *gl, video_frame_info_t *video_info,
      GLuint target, unsigned target_dims)
{
   video_views_ui_dims_t saved;
   struct video_viewport vp     = gl->vp;
   struct gl3_viewport chain_vp = gl->filter_chain_vp;
   unsigned out_vp_dims         = gl->out_vp_dims;
   unsigned dims                = gl->windows.ui_dims;
   bool image                   = dims != target_dims;

   if (     image
         && !gl3_vv_target_ensure(gl, &gl->windows.ui_target,
            &gl->windows.ui, dims))
      return;
   gl->ui_fbo = (GLint)(image ? gl->windows.ui.fbo : target);
   glDisable(GL_SCISSOR_TEST);
   if (image)
   {
      glBindTexture(GL_TEXTURE_2D, gl->windows.ui.tex);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glBindTexture(GL_TEXTURE_2D, 0);
      glBindFramebuffer(GL_FRAMEBUFFER, gl->windows.ui.fbo);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      gl->views.ui_pass = true;
   }
   /* Menus and widgets size from video_info->dims, fonts from
    * video_dims */
   video_views_ui_enter(&saved, &video_info->dims, &gl->video_dims, dims);
   gl3_set_viewport(gl, video_info->dims, false, true);
   gl3_window_ui_layers(gl, video_info, VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims));
   video_views_ui_leave(&saved, &video_info->dims, &gl->video_dims);
   if (image)
   {
      /* Drawn over transparent black: its colour is premultiplied */
      gl->views.ui_pass = false;
      glBindFramebuffer(GL_FRAMEBUFFER, target);
      glViewport(0, 0, VIDEO_SCALE_W(target_dims),
            VIDEO_SCALE_H(target_dims));
      glDisable(GL_SCISSOR_TEST);
      glEnable(GL_BLEND);
      glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      glBlendEquation(GL_FUNC_ADD);
      gl3_views_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, gl->windows.ui.tex);
      glDisable(GL_BLEND);
   }
   gl->vp              = vp;
   gl->filter_chain_vp = chain_vp;
   gl->out_vp_dims     = out_vp_dims;
   glViewport(VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos),
         VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
}

/* After the main window's UI: this frame's window UI layers in their
 * window where no screens drew it, cleared and swapped, its touches
 * mapping off-screen; or with @in_main, or once it fails, over the main
 * window's back buffer, unless they all wait for it */
static VIDEO_NOINLINE void gl3_windows_ui(gl3_t *gl,
      video_frame_info_t *video_info, bool in_main)
{
   unsigned l;
   unsigned w                         = gl->windows.ui_window;
   const video_windows_frame_t *f     = video_info->windows;
   const gfx_ctx_window_driver_t *ctx = gl->ctx_driver->windows;

   gl->windows.ui_window = 0;
   if (w && (gl->windows.held.live & (1u << w)))
   {
      struct gl3_window *win = &gl->windows.win[w];
      unsigned dims          = win->native.dims;
      if (ctx->bind_gl(gl->ctx_data, &win->native))
      {
         video_views_layout_t *layout;
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
         glDisable(GL_SCISSOR_TEST);
         glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         gl3_window_ui_draw(gl, video_info, 0, dims);
         /* False: not shown this time, its last image stays */
         ctx->present_gl(gl->ctx_data, &win->native);
         ctx->bind_gl(gl->ctx_data, NULL);
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         if ((layout = video_driver_window_layout_blank(w, dims)))
            video_driver_publish_window_layout(w, win->native.generation,
                  gl->windows.held.display[w], layout, &f->core,
                  f->core_dims, dims);
         return;
      }
      ctx->bind_gl(gl->ctx_data, NULL);
      RARCH_WARN("[GLCore] A screen window can't be drawn. "
            "What it shows stays in the main window.\n");
      gl3_window_attach(gl, f, w, false);
   }
   if (w)
   {
      for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
         if (f->ui[l].wait)
            gl->windows.ui_layers &= ~VIDEO_WINDOW_UI_BIT(l);
      in_main = gl->windows.ui_layers != 0;
   }
   if (in_main)
      gl3_window_ui_draw(gl, video_info, 0, video_info->dims);
}

/* The windows prepared this frame, drawn after the main window's
 * placements and before its chains end the frame: each placement
 * through its view's chain, whose passes the main window ran, or for
 * the views in @direct straight from @src, as @d draws the main
 * window's, and
 * this frame's window UI layers over the window they go to; then
 * swapped at interval 0, the main window's swap staying the only one
 * that waits. */
static void gl3_windows_draw(gl3_t *gl, video_frame_info_t *video_info,
      const struct gl3_views_draw *d, unsigned direct)
{
   unsigned w;
   bool bound                         = false;
   const video_windows_frame_t *f     = d->video_info->windows;
   const gfx_ctx_window_driver_t *ctx = gl->ctx_driver->windows;

   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned i, target_dims;
      struct gl3_views_draw wd;
      gl3_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
      struct gl3_window *win = &gl->windows.win[w];
      unsigned dims          = win->native.dims;
      if (!win->prepared)
         continue;
      win->prepared = false;
      /* Straight from the frame a view may be drawn twice; through a
       * chain only where its passes ran for it */
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         chains[i] = (!(direct & (1u << i)) && (win->shared & (1u << i)))
            ? NULL : win->chains[i];
      if (!ctx->bind_gl(gl->ctx_data, &win->native))
      {
         ctx->bind_gl(gl->ctx_data, NULL);
         RARCH_WARN("[GLCore] A screen window can't be drawn. "
               "What it shows stays in the main window.\n");
         gl3_window_attach(gl, f, w, false);
         continue;
      }
      bound            = true;
      target_dims      = win->blend ? win->layout->canvas_dims : dims;
      wd               = *d;
      wd.mvp           = gl3_views_turn_mvp(gl,
            (gl->rotation_raw + win->layout->turn) & 3u,
            (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT) != 0);
      wd.img_turn      = win->layout->turn & 3u;
      wd.target        = win->blend ? win->canvas.fbo : 0;
      wd.target_height = VIDEO_SCALE_H(target_dims);
      wd.compose_ready = win->compose;
      glBindFramebuffer(GL_FRAMEBUFFER, wd.target);
      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_BLEND);
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
      glClearColor(0.0f, 0.0f, 0.0f,
            (win->blend && !win->compose) ? 0.0f : 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      gl3_vv_draw_placements(gl, &wd, win->layout, chains,
            win->blend || !win->layout->offscreen, target_dims, &win->picks,
            direct, win->blend);
      if (win->blend)
      {
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
         glViewport(0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
         glDisable(GL_BLEND);
         if (win->layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
            gl3_views_quad(gl, gl->pipelines.stereo_interlaced,
                  &gl->pipelines.stereo_interlaced_loc, win->canvas.tex);
         else
            gl3_views_quad(gl, gl->pipelines.stereo_anaglyph,
                  &gl->pipelines.stereo_anaglyph_loc, win->canvas.tex);
      }
      if (gl->windows.ui_window == w)
      {
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
         gl3_window_ui_draw(gl, video_info, 0, dims);
         gl->windows.ui_window = 0;
      }
      /* False: not shown this time, its last image stays */
      ctx->present_gl(gl->ctx_data, &win->native);
      video_driver_publish_window_layout(w, win->native.generation,
            gl->windows.held.display[w], win->layout, &f->core,
            f->core_dims, dims);
   }
   if (!bound)
      return;
   /* The main window's drawable, target and clear colour again */
   ctx->bind_gl(gl->ctx_data, NULL);
   glBindFramebuffer(GL_FRAMEBUFFER, d->target);
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
}
#endif

/* Each drawn view's chain, as pick_chains (video_views_draw.h), and in
 * *stock whether they are the stock chains. Preset chains come from
 * gl3_views_build_chains() only. */
static bool gl3_views_prepare(gl3_t *gl,
      const video_frame_info_t *video_info, bool all_areas, unsigned dims,
      gl3_filter_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks, bool *stock)
{
   unsigned i;
   *stock = gl3_views_stock(gl, video_info);
   if (     gl3_views_allowed(gl)
         && gl3_vv_pick_chains(gl, &gl->views.chains, &video_info->views,
            &video_info->views_layout, *stock, all_areas, dims, chains,
            rects, picks))
   {
#ifdef GL3_WINDOWS
      if (gl->windows.held.live)
         gl3_windows_pick(gl, video_info, *stock, chains, rects);
#endif
      return true;
   }
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      chains[i] = NULL;
   return false;
}

#ifdef HAVE_GL3_XR
/* Before the headset's picks, as video_views_draw.h's xr_own_take */
static void gl3_xr_own_take(gl3_t *gl, const video_views_map_t *map)
{
   gl3_vv_xr_own_take(gl, &gl->views.own, &gl->xr.own, map,
         gl->views.chains.count, gl->xr.placed, gl->xr.images_placed);
}
#endif

/* After the frame's picks, as video_views_draw.h's own_settle, the
 * headset's chains too */
static void gl3_views_own_settle(gl3_t *gl, const video_views_map_t *map,
      unsigned wanted, unsigned placed, unsigned images_wanted,
      unsigned images_placed)
{
   video_views_own_tally_t tally;
   if (!gl3_vv_own_settle(gl, &gl->views.own, &gl->views.chains, map,
            wanted, placed, images_wanted, images_placed, &tally))
      return;
#ifdef HAVE_GL3_XR
   gl3_vv_xr_own_settle(gl, &gl->views.own, &gl->xr.own, map,
         gl->xr.placed, gl->xr.images_placed, gl->xr.own_want_since,
         gl->xr.image_want_since, &tally);
#endif
   gl3_vv_own_release(gl, &gl->views.own, map, &tally);
}

/* Own, image and pending chains */
static void gl3_views_own_free(gl3_t *gl)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      gl3_filter_chain_free_retired(
            (gl3_filter_chain_t*)gl->views.chains.own[i]);
      gl->views.chains.own[i] = NULL;
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      gl3_filter_chain_free_retired(
            (gl3_filter_chain_t*)gl->views.chains.image[i]);
      gl->views.chains.image[i] = NULL;
   }
   for (i = 0; i < gl->views.own.pending_count; i++)
      gl3_filter_chain_free_retired(
            (gl3_filter_chain_t*)gl->views.own.pending[i].chain);
   gl->views.own.pending_count = 0;
#ifdef HAVE_GL3_XR
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      gl3_filter_chain_free_retired(
            (gl3_filter_chain_t*)gl->xr.own.own[i]);
      gl->xr.own.own[i] = NULL;
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      gl3_filter_chain_free_retired(
            (gl3_filter_chain_t*)gl->xr.own.image[i]);
      gl->xr.own.image[i] = NULL;
   }
#endif
}

/* Image screen @s's chain from the main chain's parsed preset, which it
 * borrows until gl3_views_set_preset() drops it: built in one frame, as
 * the preset's view chains are, reading the picture whole */
static gl3_filter_chain_t *gl3_views_image_create(gl3_t *gl, unsigned s)
{
   unsigned i;
   unsigned passes = 0;
   void *include_cache;
   gl3_filter_chain_t *fc;
   const struct video_shader *preset;
   enum glslang_filter_chain_filter filter = gl->video_info.smooth
      ? GLSLANG_FILTER_CHAIN_LINEAR : GLSLANG_FILTER_CHAIN_NEAREST;
   if (     !*gl->views.preset || !gl->filter_chain
         || !(preset = gl3_filter_chain_get_preset(gl->filter_chain)))
      goto error;
   if (!(fc = gl3_filter_chain_create_deferred_lent(preset, NULL, filter,
               false, &passes, false)))
      goto error;
   include_cache = glslang_include_cache_new();
   for (i = 0; i < passes; i++)
      if (!gl3_filter_chain_compile_pass(fc, i, filter, include_cache))
         break;
   glslang_include_cache_free(include_cache);
   if (i < passes || !gl3_filter_chain_finalize(fc, gl->filter_chain))
   {
      gl3_filter_chain_free_retired(fc);
      goto error;
   }
   return fc;

error:
   RARCH_ERR("[GLCore] Failed to create screen %u's preset: \"%s\".\n",
         s + 1, gl->views.preset);
   return NULL;
}

/* @fc reads screen @s's picture whole, its offscreen passes sized for
 * @vp */
static void gl3_views_image_passes(gl3_t *gl, gl3_filter_chain_t *fc,
      const video_views_map_t *map, unsigned s,
      const struct gl3_viewport *vp)
{
   struct gl3_filter_chain_texture tex;
   tex.image       = gl_media_pool_resolve(gl->media_pool,
         (GLuint)map->image_tex[s]);
   tex.dims        = map->image_dims[s];
   tex.padded_dims = tex.dims;
   tex.origin      = 0;
   tex.format      = GL_RGBA8;
   gl3_filter_chain_set_input_texture(fc, &tex);
   gl3_filter_chain_build_offscreen_passes(fc, vp);
}

/* Gives view i a texture of its rectangle's size in format. */
static void gl3_views_tex(gl3_t *gl, unsigned i,
      const struct retro_video_view *v, GLenum format, bool swizzle)
{
   unsigned dims = VIDEO_SCALE_PACK(v->width, v->height);
   if (     gl->views.tex[i]
         && gl->views.tex_dims[i]    == dims
         && gl->views.tex_format[i]  == format
         && gl->views.tex_swizzle[i] == swizzle)
      return;
   if (gl->views.tex[i])
      glDeleteTextures(1, &gl->views.tex[i]);
   glGenTextures(1, &gl->views.tex[i]);
   glBindTexture(GL_TEXTURE_2D, gl->views.tex[i]);
   glTexStorage2D(GL_TEXTURE_2D, 1, format, v->width, v->height);
   if (swizzle)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
   }
   glBindTexture(GL_TEXTURE_2D, 0);
   gl->views.tex_dims[i]    = dims;
   gl->views.tex_format[i]  = format;
   gl->views.tex_swizzle[i] = swizzle;
}

/* The texture row of a view's first row: the frame's rows count from
 * its top, or for a bottom-up hardware frame from its bottom. */
static GLint gl3_views_src_y(const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up)
{
   return bottom_up
      ? (GLint)(VIDEO_SCALE_H(src->dims) - (v->y + v->height))
      : (GLint)v->y;
}

/* gl3_views_copy() by framebuffer blits, which need both textures
 * renderable: false when a view can't be copied, as RGB565 can't where
 * it isn't renderable. */
static bool gl3_views_blit(gl3_t *gl, const video_frame_info_t *video_info,
      unsigned which, const struct gl3_filter_chain_texture *src,
      bool bottom_up, bool swizzle)
{
   unsigned i;
   bool ok;
   unsigned copied = 0;

   /* Completeness goes with the format: no retry every frame. */
   if (src->format == gl->views.copy_failed)
      return false;

   if (!gl->views.read_fbo)
      glGenFramebuffers(1, &gl->views.read_fbo);
   if (!gl->views.draw_fbo)
      glGenFramebuffers(1, &gl->views.draw_fbo);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, gl->views.read_fbo);
   glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, src->image, 0);
   ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER)
      == GL_FRAMEBUFFER_COMPLETE;
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, gl->views.draw_fbo);
   glDisable(GL_SCISSOR_TEST);

   for (i = 0; ok && i < video_info->views.num_views; i++)
   {
      GLint sy;
      const struct retro_video_view *v = &video_info->views.views[i];

      if (!(which & (1u << i)))
         continue;
      gl3_views_tex(gl, i, v, src->format, swizzle);

      glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, gl->views.tex[i], 0);
      if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)
            != GL_FRAMEBUFFER_COMPLETE)
      {
         ok = false;
         break;
      }
      sy = gl3_views_src_y(src, v, bottom_up);
      glBlitFramebuffer((GLint)v->x, sy,
            (GLint)(v->x + v->width), sy + (GLint)v->height,
            0, 0, (GLint)v->width, (GLint)v->height,
            GL_COLOR_BUFFER_BIT, GL_NEAREST);
      copied |= 1u << i;
   }

   /* Held attachments would keep a replaced texture alive. */
   glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, 0, 0);
   glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, 0, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);

   if (!ok)
   {
      RARCH_WARN("[GLCore] Can't copy views out of a 0x%04x frame. "
            "Drawing it whole.\n", (unsigned)src->format);
      gl->views.copy_failed = src->format;
   }
   gl->views.copied = ok ? copied : 0;
   return ok;
}

/* Copies each view in which, a bit a view, out of the frame's texture
 * into its own. Either way raw texels are copied: a view keeps the frame's
 * orientation, and a view of a red/blue-swapped upload samples with the
 * same swizzle. glCopyImageSubData needs neither texture renderable;
 * without it views are blitted. False when a view can't be copied. */
static bool gl3_views_copy(gl3_t *gl, const video_frame_info_t *video_info,
      unsigned which, const struct gl3_filter_chain_texture *src,
      bool bottom_up, bool swizzle)
{
#if !defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES)
   if (gl->views.copy_image)
   {
      unsigned i;
      unsigned copied = 0;
      for (i = 0; i < video_info->views.num_views; i++)
      {
         const struct retro_video_view *v = &video_info->views.views[i];
         if (!(which & (1u << i)))
            continue;
         gl3_views_tex(gl, i, v, src->format, swizzle);
         glCopyImageSubData(src->image, GL_TEXTURE_2D, 0,
               (GLint)v->x, gl3_views_src_y(src, v, bottom_up), 0,
               gl->views.tex[i], GL_TEXTURE_2D, 0, 0, 0, 0,
               (GLsizei)v->width, (GLsizei)v->height, 1);
         copied |= 1u << i;
      }
      gl->views.copied = copied;
      return true;
   }
#endif
   return gl3_views_blit(gl, video_info, which, src, bottom_up, swizzle);
}

/* Each view in which, a bit a view, of software frame @sw written
 * straight out of it into its own texture, as the frame would have been
 * written into @src: no copy. */
static void gl3_views_write(gl3_t *gl, const video_frame_info_t *video_info,
      unsigned which, const struct gl3_filter_chain_texture *src,
      const void *sw, unsigned pitch)
{
   unsigned i;
   unsigned bpp = gl->video_info.source_fp16 ? 8
      : ((gl->video_info.rgb32 || gl->video_info.source_10bit) ? 4 : 2);
   for (i = 0; i < video_info->views.num_views; i++)
   {
      const struct retro_video_view *v = &video_info->views.views[i];
      if (!(which & (1u << i)))
         continue;
      gl3_views_tex(gl, i, v, src->format,
            gl->video_info.rgb32 || gl->video_info.source_10bit);
      glBindTexture(GL_TEXTURE_2D, gl->views.tex[i]);
      gl3_write_cpu_texture(gl, (const uint8_t*)sw
            + (size_t)v->y * pitch + (size_t)v->x * bpp,
            v->width, v->height, pitch);
   }
   glBindTexture(GL_TEXTURE_2D, 0);
   gl->views.copied = which;
   if (!gl->views.written_seen)
   {
      gl->views.written_seen = true;
      RARCH_LOG("[GLCore] Views' presets have each view of a software "
            "frame written straight in.\n");
   }
}

/* A texture and framebuffer let go. GL keeps a deleted texture alive
 * for commands that still use it. */
static bool gl3_views_target_retire(gl3_t *gl, struct gl3_views_fbo *t)
{
   (void)gl;
   if (t->fbo)
      glDeleteFramebuffers(1, &t->fbo);
   if (t->tex)
      glDeleteTextures(1, &t->tex);
   t->fbo = 0;
   t->tex = 0;
   return true;
}

/* An FBO with an RGBA8 texture sized dims. */
static bool gl3_views_target_make(gl3_t *gl, struct gl3_views_fbo *t,
      unsigned dims)
{
   GLint max_size          = 0;
   bool ok                 = false;
   unsigned w              = VIDEO_SCALE_W(dims);
   unsigned h              = VIDEO_SCALE_H(dims);
   glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
   if (w <= (unsigned)max_size && h <= (unsigned)max_size)
   {
      glGenFramebuffers(1, &t->fbo);
      glGenTextures(1, &t->tex);
      glBindTexture(GL_TEXTURE_2D, t->tex);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glBindTexture(GL_TEXTURE_2D, 0);
      glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, t->tex, 0);
      ok = glCheckFramebufferStatus(GL_FRAMEBUFFER)
         == GL_FRAMEBUFFER_COMPLETE;
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
   }
   if (!ok)
   {
      RARCH_WARN("[GLCore] Views can't draw into a %ux%u image. "
            "Drawing without it.\n", w, h);
      /* Its attachment would keep a deleted texture's storage alive. */
      gl3_views_target_retire(gl, t);
   }
   return ok;
}

/* The stereo blend programs, compiled on first use: most sessions
 * never blend. Views fall back to the left eye without them. */
static void gl3_views_init_blend(gl3_t *gl)
{
   gl->views.blend_tried           = true;
   gl->pipelines.stereo_anaglyph   = gl3_cross_compile_program(
         spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
         spirv_stereo_anaglyph_frag, spirv_stereo_anaglyph_frag_size,
         &gl->pipelines.stereo_anaglyph_loc, true);
   gl->pipelines.stereo_interlaced = gl3_cross_compile_program(
         spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
         spirv_stereo_interlaced_frag, spirv_stereo_interlaced_frag_size,
         &gl->pipelines.stereo_interlaced_loc, true);
}

/* The program and samplers that draw a rectangle of a texture as the
 * stock chain would draw a texture of its own. Without them views and
 * padded frames are copied for the chain. */
static void gl3_stock_rect_init(gl3_t *gl)
{
   unsigned i;
   gl->pipelines.stock_rect_tried = true;
   gl->pipelines.stock_rect       = gl3_split_program(
         spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
         spirv_stock_rect_frag, spirv_stock_rect_frag_size,
         &gl->pipelines.stock_rect_loc);
   if (!gl->pipelines.stock_rect)
   {
      RARCH_WARN("[GLCore] Views and padded frames are copied for the "
            "stock chain.\n");
      return;
   }
   glGenSamplers(2, gl->pipelines.stock_rect_samplers);
   for (i = 0; i < 2; i++)
   {
      GLint filter = i ? GL_LINEAR : GL_NEAREST;
      GLuint smp   = gl->pipelines.stock_rect_samplers[i];
      glSamplerParameteri(smp, GL_TEXTURE_MIN_FILTER, filter);
      glSamplerParameteri(smp, GL_TEXTURE_MAG_FILTER, filter);
      glSamplerParameteri(smp, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glSamplerParameteri(smp, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   }
}

static void gl3_views_compose_init(gl3_t *gl)
{
   gl->pipelines.views_compose_tried = true;
   gl->pipelines.views_compose       = gl3_split_program(
         spirv_alpha_blend_vert, spirv_alpha_blend_vert_size,
         spirv_views_compose_frag, spirv_views_compose_frag_size,
         &gl->pipelines.views_compose_loc);
   if (!gl->pipelines.views_compose)
      RARCH_WARN("[GLCore] Failed to compile views compose program.\n");
}

static bool gl3_views_has_stack(const video_views_layout_t *layout)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
      if (layout->placements[i].flags & (VIDEO_VIEWS_PLACEMENT_LAYER
               | VIDEO_VIEWS_PLACEMENT_STACK_ROOT))
         return true;
   return false;
}

static gl3_filter_chain_t *gl3_views_placement_chain(
      const video_frame_info_t *info, const video_views_placement_t *p,
      gl3_filter_chain_t **chains, const video_views_picks_t *picks,
      unsigned direct)
{
   if (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
      return info->views.image_tex[p->view]
         ? (gl3_filter_chain_t*)picks->image[p->view] : NULL;
   return (direct & (1u << p->view)) ? NULL : chains[p->view];
}

static unsigned gl3_views_member_dims(const video_frame_info_t *video_info,
      const video_views_layout_t *layout, gl3_filter_chain_t *const *chains,
      const video_views_picks_t *picks, unsigned direct, bool all_areas,
      unsigned target_dims)
{
   unsigned i;
   unsigned member_dims = 0;
   for (i = 0; i < layout->num_placements; i++)
   {
      video_views_rect_t cut;
      const video_views_placement_t *p = &layout->placements[i];
      if (     !(p->flags & VIDEO_VIEWS_PLACEMENT_LAYER)
            || (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
            || VIDEO_VIEWS_PLACEMENT_BLEND(p->flags)
               == RETRO_VIDEO_SCREEN_BLEND_NONE
            || (!all_areas && p->area)
            || !video_views_visible(layout, p, target_dims, &cut)
            || !gl3_views_placement_chain(video_info, p,
                  (gl3_filter_chain_t**)chains, picks, direct))
         continue;
      member_dims = VIDEO_SCALE_MAX(member_dims, p->dst.dims);
   }
   return member_dims;
}

static bool gl3_views_prepare_compose(gl3_t *gl,
      const video_frame_info_t *video_info, gl3_filter_chain_t **chains,
      const video_views_picks_t *picks, unsigned direct, bool all_areas,
      unsigned target_dims, bool frame, bool views_stack, bool views_unorm,
      bool xr_active)
{
   unsigned member_dims = 0;
   unsigned max_dims    = target_dims;

   (void)xr_active;

   if (views_unorm)
   {
      if (!gl3_vv_target_ensure(gl, &gl->views.stack_target,
               &gl->views.stack_canvas, target_dims))
         return false;
   }
   else if (frame && gl->views.stack_target.made)
      gl3_vv_target_drop(gl, &gl->views.stack_target,
            &gl->views.stack_canvas);

   if (views_stack)
      member_dims = gl3_views_member_dims(video_info,
            &video_info->views_layout, chains, picks, direct,
            all_areas, target_dims);
#ifdef GL3_WINDOWS
   if (gl->windows.held.live && gl3_views_blends_ready(gl))
   {
      unsigned w, i;
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      {
         gl3_filter_chain_t *win_chains[RETRO_VIDEO_VIEWS_MAX];
         const struct gl3_window *win = &gl->windows.win[w];
         unsigned win_dims;
         if (!win->prepared || !win->compose)
            continue;
         for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
            win_chains[i] = (!(direct & (1u << i))
                  && (win->shared & (1u << i))) ? NULL : win->chains[i];
         win_dims    = win->blend ? win->layout->canvas_dims : win->native.dims;
         max_dims    = VIDEO_SCALE_MAX(max_dims, win_dims);
         member_dims = VIDEO_SCALE_MAX(member_dims,
               gl3_views_member_dims(video_info, win->layout, win_chains,
                  &win->picks, direct,
                  win->blend || !win->layout->offscreen, win_dims));
      }
   }
#endif
#ifdef HAVE_GL3_XR
   if (xr_active && gl3_views_blends_ready(gl))
   {
      unsigned i;
      unsigned xr_stock = gl3_xr_stock_screens(gl, video_info);
      for (i = 0; i < gl->xr.set.num_insets; i++)
      {
         video_views_rect_t cut;
         const video_xr_inset_t *in = &gl->xr.set.insets[i];
         unsigned sdims             = gl->xr.set.slots[in->slot].dims;
         bool has_chain;
         if (     !in->layer || in->blank
               || in->blend == RETRO_VIDEO_SCREEN_BLEND_NONE
               || !sdims || !video_xr_inset_px(in, sdims, &cut))
            continue;
         has_chain = in->image
            ? (in->image_tex && (gl->xr.chained & (1u << in->screen)))
            : ((in->view[0] >= 0 || in->view[1] >= 0)
               && !(xr_stock & (1u << in->screen)));
         if (!has_chain)
            continue;
         max_dims    = VIDEO_SCALE_MAX(max_dims, sdims);
         member_dims = VIDEO_SCALE_MAX(member_dims, cut.dims);
      }
   }
#endif

   if (member_dims)
   {
      unsigned w        = (VIDEO_SCALE_W(member_dims) + 63u) & ~63u;
      unsigned h        = (VIDEO_SCALE_H(member_dims) + 63u) & ~63u;
      unsigned capacity = VIDEO_SCALE_MAX(member_dims,
            VIDEO_SCALE_MIN(max_dims, VIDEO_SCALE_PACK(w, h)));
      if (!gl3_vv_target_ensure(gl, &gl->views.member_target,
               &gl->views.member,
               VIDEO_SCALE_MAX(gl->views.member_target.dims, capacity)))
         return false;
   }
   else if (frame && gl->views.member_target.made)
      gl3_vv_target_drop(gl, &gl->views.member_target, &gl->views.member);

   return true;
}

/* Whether the stock chain's draws can be made straight from the
 * frame's texture: not for a rolling scanline, which the chain's final
 * pass draws. */
static bool gl3_stock_rect_ready(gl3_t *gl,
      const video_frame_info_t *video_info)
{
   if (video_info->shader_subframes > 1 && video_info->scan_subframes)
      return false;
   if (!gl->pipelines.stock_rect_tried)
      gl3_stock_rect_init(gl);
   return gl->pipelines.stock_rect != 0;
}

/* Whether this frame draws its views, with their chains picked and
 * each drawn view's rectangle copied, by this frame or for a repeat by
 * the last; in *blend whether they draw into the canvas, in *direct
 * the stock chains' views, a bit a view, that draw straight from
 * texture instead, and in *in_place whether the other chains read each
 * view where it lies in the frame: either way with no copy. */
/* xr_views, a bit a view: the views the headset draws, from copies, so
 * those are copied too and none is read in place. *sw: a software frame
 * not yet written, whose views are written straight into their own
 * textures instead of copied; beside views drawn straight from it,
 * written whole here, *sw cleared, and theirs copied out of it. */
static bool gl3_views_setup(gl3_t *gl, const video_frame_info_t *video_info,
      const void *frame, const struct gl3_filter_chain_texture *texture,
      unsigned dims, bool *blend, unsigned *direct, bool *in_place,
      gl3_filter_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks, unsigned xr_views, bool xr_active,
      const void **sw, unsigned pitch, bool *held, bool *compose_retry)
{
   unsigned i;
   bool views;
   unsigned copies                    = 0;
   unsigned chained                   = 0;
   unsigned stocked                   = 0;
   bool stock                         = false;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool hw        = (gl->flags & GL3_FLAG_HW_RENDER_ENABLE) ? true : false;
   bool views_stack;
   bool views_unorm;
   bool all_areas;
   unsigned target_dims;

   if (offscreen && !gl->views.blend_tried)
      gl3_views_init_blend(gl);
   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. */
   *blend = offscreen
      && gl->pipelines.stereo_anaglyph && gl->pipelines.stereo_interlaced
      && gl3_vv_target_ensure(gl, &gl->views.canvas_target,
            &gl->views.canvas, layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. Not one
    * whose views are off: the canvas is made before the checks that
    * turn them off, so it would be remade every such frame. */
   if (frame && !offscreen)
      gl3_vv_target_drop(gl, &gl->views.canvas_target, &gl->views.canvas);
   all_areas   = *blend || !layout->offscreen;
   target_dims = *blend ? layout->canvas_dims : dims;
   views = video_info->views.num_views
      && gl3_views_prepare(gl, video_info, all_areas, target_dims,
            chains, rects, picks, &stock);
   if (views)
      stocked = picks->stocked;
#ifdef GL3_WINDOWS
   /* And those the screens' own windows picked */
   for (i = 1; views && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (gl->windows.win[i].prepared)
         stocked |= gl->windows.win[i].picks.stocked;
#endif
   *direct = (views && texture->image && !xr_views
         && gl3_stock_rect_ready(gl, video_info)) ? stocked : 0;
   views_stack = views && gl3_views_blends_ready(gl)
      && video_info->views.stack.count
      && gl3_views_has_stack(layout);
   views_unorm = views_stack && !*blend
      && gl->scrgb.active && gl3_scrgb_wants_fp16(gl);
   if (!gl3_views_prepare_compose(gl, video_info, chains, picks,
            *direct, all_areas, target_dims, frame != NULL,
            views_stack, views_unorm, xr_active))
   {
#ifdef GL3_WINDOWS
      for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      {
         gl->windows.win[i].prepared = false;
         gl->windows.win[i].compose  = false;
      }
#endif
      gl3_views_compose_fail(gl, dims);
      *compose_retry = true;
      *blend         = false;
      *direct        = 0;
      *in_place      = false;
      return false;
   }
   for (i = 0; views && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (chains[i] && !(*direct & (1u << i)))
         chained |= 1u << i;
   *in_place = views && chained && texture->image && !xr_views;
   for (i = 0; *in_place && i < video_info->views.num_views; i++)
      if (     (chained & (1u << i))
            && !gl3_filter_chain_reads_in_place(chains[i]))
         *in_place = false;
   /* The map was checked against the core's frame; threaded video can
    * crop it. A repeat read in place reads the frame again. */
   if (     views && (frame || *direct || *in_place)
         && !video_views_fit_frame(&video_info->views, texture->dims))
      views = false;

   copies = chained | xr_views;
   if (views && copies && !*in_place)
   {
      if (*sw && *direct)
      {
         glBindTexture(GL_TEXTURE_2D, texture->image);
         gl3_write_cpu_texture(gl, *sw, VIDEO_SCALE_W(texture->dims),
               VIDEO_SCALE_H(texture->dims), pitch);
         *sw = NULL;
      }
      if (*sw)
         gl3_views_write(gl, video_info, copies, texture, *sw, pitch);
      else if (frame)
         views = gl3_views_copy(gl, video_info, copies, texture,
               hw && (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT),
               !hw && (gl->video_info.rgb32 || gl->video_info.source_10bit));
      else
         for (i = 0; i < video_info->views.num_views; i++)
            if ((chained & (1u << i)) && !(gl->views.copied & (1u << i)))
            {
               views = false;
               *held = true;
            }
   }
   /* A later repeat must not draw copies this frame outdates, and
    * views read in place keep none. */
   if (frame && (!views || !copies || *in_place))
      gl->views.copied = 0;
   if (frame && views && *in_place)
      gl3_views_free_copies(gl, 0);
   *blend    = views && *blend;
   *direct   = views ? *direct : 0;
   *in_place = views && *in_place;
   if (*direct && !gl->views.direct_seen)
   {
      gl->views.direct_seen = true;
      RARCH_LOG("[GLCore] Views drawn straight from the frame.\n");
   }
   if (*in_place && !gl->views.in_place_seen)
   {
      gl->views.in_place_seen = true;
      RARCH_LOG("[GLCore] Views' presets read the frame where it "
            "lies.\n");
   }
   return views;
}

/* A top-left rectangle as a GL viewport in a target_height-high target. */
static void gl3_views_vp(const video_views_rect_t *r,
      unsigned target_height, struct gl3_viewport *vp)
{
   vp->pos  = VIDEO_POS_PACK(VIDEO_POS_X(r->pos), (int)target_height
         - (VIDEO_POS_Y(r->pos) + (int)VIDEO_SCALE_H(r->dims)));
   vp->dims = r->dims;
}

/* Draws tex over the current viewport with prog. The textures here are
 * GL-rendered, so no y flip. */
static void gl3_views_quad(gl3_t *gl, GLuint prog,
      const struct gl3_buffer_locations *loc, GLuint tex)
{

   glActiveTexture(GL_TEXTURE0 + 1);
   glBindTexture(GL_TEXTURE_2D, tex);
   gl3_draw_textured_quad(gl, prog, loc, gl->mvp_no_rot.data, 1.0f);
   glBindTexture(GL_TEXTURE_2D, 0);
}

/* Moves UI drawing into the UI layer, laid out at ui_dims: one eye's
 * size, or for a headset the window's. */
static void gl3_views_ui_begin(gl3_t *gl, video_frame_info_t *video_info,
      unsigned ui_dims)
{
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled; the headset scales its
    * own copy. */
   GLint filter = (   layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL
                   && ui_dims == layout->ui_dims)
      ? GL_NEAREST : GL_LINEAR;

   glBindTexture(GL_TEXTURE_2D, gl->views.ui.tex);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
   glBindTexture(GL_TEXTURE_2D, 0);

   gl->ui_fbo = (GLint)gl->views.ui.fbo;
   glBindFramebuffer(GL_FRAMEBUFFER, gl->views.ui.fbo);
   glDisable(GL_SCISSOR_TEST);
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
   glClear(GL_COLOR_BUFFER_BIT);

   /* Menus and widgets size from video_info->dims, fonts from
    * video_dims. */
   video_views_ui_enter(&gl->views.saved, &video_info->dims,
         &gl->video_dims, ui_dims);
   gl->views.ui_pass = true;
   gl3_set_viewport(gl, video_info->dims, true, true);
}

/* Back onto the frame target, and the UI layer into each eye's area, or
 * with whole over the window. It was drawn over transparent black, so
 * its colour is premultiplied. */
static void gl3_views_ui_end(gl3_t *gl, video_frame_info_t *video_info,
      bool whole)
{
   unsigned a;
   video_views_rect_t window;
   const video_views_layout_t *layout = &video_info->views_layout;
   const video_views_rect_t *areas    = layout->areas;
   unsigned num_areas                 = layout->num_areas;

   gl->views.ui_pass = false;
   video_views_ui_leave(&gl->views.saved, &video_info->dims,
         &gl->video_dims);

   gl->ui_fbo = (GLint)gl3_frame_target_fbo(gl, video_info->dims);
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl->ui_fbo);
   glDisable(GL_SCISSOR_TEST);
   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   glBlendEquation(GL_FUNC_ADD);
   if (whole)
   {
      window.pos  = 0;
      window.dims = video_info->dims;
      areas       = &window;
      num_areas   = 1;
   }
   for (a = 0; a < num_areas; a++)
   {
      struct gl3_viewport vp;
      gl3_views_vp(&areas[a], VIDEO_SCALE_H(video_info->dims), &vp);
      glViewport(VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos),
            VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
      gl3_views_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, gl->views.ui.tex);
   }
   glDisable(GL_BLEND);
   /* gl->vp is the window again, for the readbacks after. */
   gl3_set_viewport(gl, video_info->dims, false, true);
}

/* Draws rectangle v of texture src over vp, cut to cut, as the stock
 * chain draws a copy of it: the same texels, sampled linear when
 * smooth, stopping at the rectangle's edge as at a texture's. */
static void gl3_stock_rect_draw(gl3_t *gl,
      const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up,
      const struct gl3_viewport *vp, const struct gl3_viewport *cut,
      const float *mvp, bool smooth)
{
   /* The first and last texel centres. */
   float ubo[4];
   float tw = (float)VIDEO_SCALE_W(src->padded_dims);
   float th = (float)VIDEO_SCALE_H(src->padded_dims);
   float u0 = (float)v->x / tw;
   float u1 = (float)(v->x + v->width) / tw;
   float v0 = (float)gl3_views_src_y(src, v, bottom_up) / th;
   float v1 = v0 + (float)v->height / th;

   ubo[0] = u0 + 0.5f / tw;
   ubo[1] = v0 + 0.5f / th;
   ubo[2] = u1 - 0.5f / tw;
   ubo[3] = v1 - 0.5f / th;

   glViewport(VIDEO_POS_X(vp->pos), VIDEO_POS_Y(vp->pos),
         VIDEO_SCALE_W(vp->dims), VIDEO_SCALE_H(vp->dims));
   glEnable(GL_SCISSOR_TEST);
   glScissor(VIDEO_POS_X(cut->pos), VIDEO_POS_Y(cut->pos),
         VIDEO_SCALE_W(cut->dims), VIDEO_SCALE_H(cut->dims));
   if (!gl->views.alpha_blend)
      glDisable(GL_BLEND);
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_TEST);
#if !defined(HAVE_OPENGLES)
   glDisable(GL_FRAMEBUFFER_SRGB);
#endif
   glActiveTexture(GL_TEXTURE0 + 1);
   glBindTexture(GL_TEXTURE_2D, src->image);
   glBindSampler(1, gl->pipelines.stock_rect_samplers[smooth ? 1 : 0]);
   glUseProgram(gl->pipelines.stock_rect);
   glUniform4fv(gl->pipelines.stock_rect_loc.flat_ubo_fragment, 1, ubo);
   gl3_draw_bound_quad(gl,
         &gl->pipelines.stock_rect_loc, mvp, u0, v0, u1, v1);
   glBindSampler(1, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
   glDisable(GL_SCISSOR_TEST);
}

/* A placement straight from the frame, as the stock chain draws it. A
 * preset's last pass turns the blend off, so it goes on again here. */
static void gl3_views_draw_direct(gl3_t *gl,
      const struct gl3_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   struct gl3_viewport vp, sc;
   gl3_views_vp(dst, d->target_height, &vp);
   gl3_views_vp(cut, d->target_height, &sc);
   glBindFramebuffer(GL_FRAMEBUFFER, d->target);
   if (gl->views.alpha_blend)
      glEnable(GL_BLEND);
   gl3_stock_rect_draw(gl, d->src, &d->video_info->views.views[view],
         d->bottom_up, &vp, &sc, d->mvp, !nearest);
}

/* A map's image_tex, of image_dims, whole over vp in target, cut to sc,
 * turned by @turn. */
static void gl3_picture_draw(gl3_t *gl, GLuint target, uintptr_t image_tex,
      unsigned image_dims, const struct gl3_viewport *vp,
      const struct gl3_viewport *sc, bool blend, bool nearest, unsigned turn)
{
   struct retro_video_view whole;
   struct gl3_filter_chain_texture tex;

   if (!gl->pipelines.stock_rect_tried)
      gl3_stock_rect_init(gl);
   if (!gl->pipelines.stock_rect)
      return;
   tex.image          = gl_media_pool_resolve(gl->media_pool,
         (GLuint)image_tex);
   tex.dims           = image_dims;
   tex.padded_dims    = tex.dims;
   tex.origin         = 0;
   tex.format         = GL_RGBA8;
   whole.x            = 0;
   whole.y            = 0;
   whole.width        = VIDEO_SCALE_W(tex.dims);
   whole.height       = VIDEO_SCALE_H(tex.dims);
   whole.screen       = 0;
   whole.eye          = 0;
   whole.aspect_ratio = 0.0f;
   glBindFramebuffer(GL_FRAMEBUFFER, target);
   if (blend)
      glEnable(GL_BLEND);
   else
      glDisable(GL_BLEND);
   gl3_stock_rect_draw(gl, &tex, &whole, false, vp, sc,
         gl3_views_turn_mvp(gl, turn, false), !nearest);
}

/* Screen @screen's picture over @dst, cut to @cut, or chain @fc's final
 * pass, its Filter the chain's. A preset's last pass turns the blend
 * off, so the picture's draw turns it on again; through @fc it draws
 * solid. */
static void gl3_views_draw_image(gl3_t *gl,
      const struct gl3_views_draw *d, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, gl3_filter_chain_t *fc)
{
   struct gl3_viewport vp, sc;
   const video_views_map_t *map = &d->video_info->views;

   gl3_views_vp(dst, d->target_height, &vp);
   gl3_views_vp(cut, d->target_height, &sc);
   if (fc)
   {
      const float *mvp = gl3_views_turn_mvp(gl, d->img_turn, false);
      glBindFramebuffer(GL_FRAMEBUFFER, d->target);
      gl3_filter_chain_set_scissor(fc, &sc);
      if (gl->views.image_drawn & (1u << screen))
         gl3_filter_chain_build_viewport_pass_again(fc, &vp, mvp);
      else
         gl3_filter_chain_build_viewport_pass(fc, &vp, mvp);
      gl3_filter_chain_set_scissor(fc, NULL);
      gl->views.image_drawn |= 1u << screen;
      return;
   }
   gl3_picture_draw(gl, d->target, map->image_tex[screen],
         map->image_dims[screen], &vp, &sc, gl->views.alpha_blend, nearest,
         d->img_turn);
}

/* A placement through its view's chain */
static void gl3_views_draw_pass(gl3_t *gl, const struct gl3_views_draw *d,
      gl3_filter_chain_t *fc, const video_views_rect_t *dst,
      const video_views_rect_t *cut, bool again)
{
   struct gl3_viewport vp, sc;
   (void)gl;
   gl3_views_vp(dst, d->target_height, &vp);
   gl3_views_vp(cut, d->target_height, &sc);
   /* Each final pass leaves framebuffer 0 bound. */
   glBindFramebuffer(GL_FRAMEBUFFER, d->target);
   gl3_filter_chain_set_scissor(fc, &sc);
   if (again)
      gl3_filter_chain_build_viewport_pass_again(fc, &vp, d->mvp);
   else
      gl3_filter_chain_build_viewport_pass(fc, &vp, d->mvp);
   gl3_filter_chain_set_scissor(fc, NULL);
}

/* Quarter turns of the unit projection, with the source Y flip
 * applied before rotation. Keep the driver's existing upright pair. */
static const float *gl3_views_turn_mvp(const gl3_t *gl, unsigned turn,
      bool bottom_up)
{
   static const float rotated[2][3][16] = {
      {
         { 0, 2,0,0,  2, 0,0,0,  0,0,-1,0, -1,-1,0,1 },
         {-2, 0,0,0,  0, 2,0,0,  0,0,-1,0,  1,-1,0,1 },
         { 0,-2,0,0, -2, 0,0,0,  0,0,-1,0,  1, 1,0,1 }
      },
      {
         { 0, 2,0,0, -2, 0,0,0,  0,0,-1,0,  1,-1,0,1 },
         {-2, 0,0,0,  0,-2,0,0,  0,0,-1,0,  1, 1,0,1 },
         { 0,-2,0,0,  2, 0,0,0,  0,0,-1,0, -1, 1,0,1 }
      }
   };
   turn &= 3u;
   if (turn)
      return rotated[bottom_up ? 1 : 0][turn - 1];
   return bottom_up ? gl->mvp_no_rot.data : gl->mvp_no_rot_yflip.data;
}

/* The cut describes a rectangle after the turn, in normalized units. */
static const float *gl3_views_member_mvp(const gl3_t *gl,
      const video_views_placement_t *p, bool bottom_up,
      float *scratch)
{
   static const float turn_xy[4][2] = {
      { 1.0f, 0.0f }, { 0.0f, 1.0f }, { -1.0f, 0.0f }, { 0.0f, -1.0f }
   };
   unsigned turn               = VIDEO_VIEWS_PLACEMENT_TURN(p->flags);
   if (!(p->flags & VIDEO_VIEWS_PLACEMENT_CUT))
      return gl3_views_turn_mvp(gl, turn, bottom_up);
   {
      float c = turn_xy[turn][0];
      float s = turn_xy[turn][1];
      const float *base = bottom_up
         ? gl->mvp_no_rot.data : gl->mvp_no_rot_yflip.data;
      video_mvp_affine(scratch, base,
            c / p->src.width, -s / p->src.width,
            s / p->src.height, c / p->src.height,
            (1.0f - 2.0f * p->src.x) / p->src.width - 1.0f,
            (2.0f * p->src.y - 1.0f) / p->src.height + 1.0f, 1);
   }
   return scratch;
}

static void gl3_views_compose_draw(gl3_t *gl, GLuint target,
      const struct gl3_filter_chain_texture *src,
      const struct retro_video_view *v, bool bottom_up,
      const struct gl3_viewport *vp, const struct gl3_viewport *cut,
      const float *mvp, bool smooth, const float *compose)
{
   unsigned style = (unsigned)compose[1];
   float ubo[8];
   unsigned pdims = src->padded_dims ? src->padded_dims : src->dims;
   float tw = (float)VIDEO_SCALE_W(pdims);
   float th = (float)VIDEO_SCALE_H(pdims);
   float u0 = (float)v->x / tw;
   float u1 = (float)(v->x + v->width) / tw;
   float v0 = (float)gl3_views_src_y(src, v, bottom_up) / th;
   float v1 = v0 + (float)v->height / th;

   ubo[0] = u0 + 0.5f / tw;
   ubo[1] = v0 + 0.5f / th;
   ubo[2] = u1 - 0.5f / tw;
   ubo[3] = v1 - 0.5f / th;
   memcpy(&ubo[4], compose, 4 * sizeof(float));

   glBindFramebuffer(GL_FRAMEBUFFER, target);
   glViewport(VIDEO_POS_X(vp->pos), VIDEO_POS_Y(vp->pos),
         VIDEO_SCALE_W(vp->dims), VIDEO_SCALE_H(vp->dims));
   glEnable(GL_SCISSOR_TEST);
   glScissor(VIDEO_POS_X(cut->pos), VIDEO_POS_Y(cut->pos),
         VIDEO_SCALE_W(cut->dims), VIDEO_SCALE_H(cut->dims));
   glDisable(GL_CULL_FACE);
   glDisable(GL_DEPTH_TEST);
#if !defined(HAVE_OPENGLES)
   glDisable(GL_FRAMEBUFFER_SRGB);
#endif
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
   glBlendEquation(GL_FUNC_ADD);
   switch (style)
   {
      case RETRO_VIDEO_SCREEN_BLEND_ALPHA:
         glEnable(GL_BLEND);
         glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
         break;
      case RETRO_VIDEO_SCREEN_BLEND_ADD:
         glEnable(GL_BLEND);
         glBlendFunc(GL_ONE, GL_ONE);
         break;
      case RETRO_VIDEO_SCREEN_BLEND_MULTIPLY:
         glEnable(GL_BLEND);
         glBlendFunc(GL_DST_COLOR, GL_ZERO);
         break;
      default:
         glDisable(GL_BLEND);
         break;
   }
   glActiveTexture(GL_TEXTURE0 + 1);
   glBindTexture(GL_TEXTURE_2D, src->image);
   glBindSampler(1, gl->pipelines.stock_rect_samplers[smooth ? 1 : 0]);
   glUseProgram(gl->pipelines.views_compose);
   glUniform4fv(gl->pipelines.views_compose_loc.flat_ubo_fragment, 2, ubo);
   gl3_draw_bound_quad(gl,
         &gl->pipelines.views_compose_loc, mvp, u0, v0, u1, v1);
   glBindSampler(1, 0);
   glBindTexture(GL_TEXTURE_2D, 0);
   glUseProgram(0);
   glDisable(GL_SCISSOR_TEST);
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
   glBlendEquation(GL_FUNC_ADD);
   if (gl->views.alpha_blend)
   {
      glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
      glEnable(GL_BLEND);
   }
   else
   {
      glDisable(GL_BLEND);
      gl3_blend_alpha(gl);
   }
}

static void gl3_views_compose(gl3_t *gl,
      const struct gl3_views_draw *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      gl3_filter_chain_t *fc, bool nearest, bool again)
{
   const video_views_map_t *map = &d->video_info->views;
   unsigned flags               = p->flags;
   bool image                   = (flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0;
   bool blank                   = (flags & VIDEO_VIEWS_PLACEMENT_BLANK) != 0;
   bool layer                   = (flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
   bool member                  = map->stack.count && d->compose_ready
      && (layer || (flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT));
   unsigned screen              = image ? p->view : map->views[p->view].screen;
   unsigned style               = layer ? VIDEO_VIEWS_PLACEMENT_BLEND(flags)
      : RETRO_VIDEO_SCREEN_BLEND_NONE;
   bool src_bottom_up           = !image && !blank && d->bottom_up;
   struct gl3_filter_chain_texture tex;
   const struct gl3_filter_chain_texture *src_tex;
   struct retro_video_view whole;
   const struct retro_video_view *src_view;
   float scratch[16];
   const float *mvp;
   struct gl3_viewport vp, sc;
   float opts[4];

   if (layer && !member)
      return;

   gl3_views_vp(dst, d->target_height, &vp);
   gl3_views_vp(cut, d->target_height, &sc);
   mvp = gl3_views_member_mvp(gl, p, src_bottom_up, scratch);

   if (fc)
   {
      bool draw_again = again
         || (image && (gl->views.image_drawn & (1u << p->view)) != 0);
      if (image)
         gl->views.image_drawn |= 1u << p->view;
      if (!layer || style == RETRO_VIDEO_SCREEN_BLEND_NONE)
      {
         glBindFramebuffer(GL_FRAMEBUFFER, d->target);
         if (member)
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
         gl3_filter_chain_set_scissor(fc, &sc);
         if (draw_again)
            gl3_filter_chain_build_viewport_pass_again(fc, &vp, mvp);
         else
            gl3_filter_chain_build_viewport_pass(fc, &vp, mvp);
         gl3_filter_chain_set_scissor(fc, NULL);
         if (member)
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         return;
      }
      if (!gl->views.member_target.made)
         return;
      {
         struct gl3_viewport mv;
         mv.pos  = 0;
         mv.dims = dst->dims;
         glBindFramebuffer(GL_FRAMEBUFFER, gl->views.member.fbo);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         glEnable(GL_SCISSOR_TEST);
         glScissor(0, 0, VIDEO_SCALE_W(dst->dims),
               VIDEO_SCALE_H(dst->dims));
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         glDisable(GL_SCISSOR_TEST);
         gl3_filter_chain_set_scissor(fc, &mv);
         if (draw_again)
            gl3_filter_chain_build_viewport_pass_again(fc, &mv, mvp);
         else
            gl3_filter_chain_build_viewport_pass(fc, &mv, mvp);
         gl3_filter_chain_set_scissor(fc, NULL);
      }
      tex.image          = gl->views.member.tex;
      tex.dims           = dst->dims;
      tex.padded_dims    = gl->views.member_target.dims;
      tex.origin         = 0;
      tex.format         = GL_RGBA8;
      whole.x            = 0;
      whole.y            = 0;
      whole.width        = VIDEO_SCALE_W(dst->dims);
      whole.height       = VIDEO_SCALE_H(dst->dims);
      whole.screen       = 0;
      whole.eye          = 0;
      whole.aspect_ratio = 0.0f;
      opts[0]            = map->stack.layers[screen].opacity;
      opts[1]            = (float)style;
      opts[2]            = (float)(image && (map->image_argb & (1u << p->view)));
      opts[3]            = 0.0f;
      gl3_views_compose_draw(gl, d->target, &tex, &whole, true,
            &vp, &sc, gl->mvp_no_rot.data, false, opts);
      return;
   }

   if (blank || image)
   {
      tex.image          = blank ? gl->white_texture
         : gl_media_pool_resolve(gl->media_pool,
               (GLuint)map->image_tex[p->view]);
      tex.dims           = blank ? VIDEO_SCALE_PACK(1, 1)
         : map->image_dims[p->view];
      tex.padded_dims    = tex.dims;
      tex.origin         = 0;
      tex.format         = GL_RGBA8;
      whole.x            = 0;
      whole.y            = 0;
      whole.width        = VIDEO_SCALE_W(tex.dims);
      whole.height       = VIDEO_SCALE_H(tex.dims);
      whole.screen       = 0;
      whole.eye          = 0;
      whole.aspect_ratio = 0.0f;
      src_tex            = &tex;
      src_view           = &whole;
   }
   else
   {
      src_tex            = d->src;
      src_view           = &map->views[p->view];
   }

   if (member && d->compose_ready)
   {
      opts[0] = layer ? map->stack.layers[screen].opacity : 1.0f;
      opts[1] = (float)style;
      opts[2] = blank ? -1.0f
         : (float)(image && (map->image_argb & (1u << p->view)));
      opts[3] = !nearest;
      gl3_views_compose_draw(gl, d->target, src_tex, src_view,
            src_bottom_up, &vp, &sc, mvp, !nearest, opts);
      return;
   }

   if (!gl->pipelines.stock_rect)
      return;
   glBindFramebuffer(GL_FRAMEBUFFER, d->target);
   if (gl->views.alpha_blend)
      glEnable(GL_BLEND);
   else
      glDisable(GL_BLEND);
   gl3_stock_rect_draw(gl, src_tex, src_view, src_bottom_up,
         &vp, &sc, mvp, !nearest);
}

/* The draws that follow at @alpha, by a constant blend the shaders' own
 * alpha takes no part in; at 255 not blended */
static void gl3_views_alpha(gl3_t *gl, unsigned alpha)
{
   gl->views.alpha_blend = alpha < 255;
   if (gl->views.alpha_blend)
   {
      glBlendColor(0.0f, 0.0f, 0.0f, (GLfloat)alpha / 255.0f);
      glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
      glBlendEquation(GL_FUNC_ADD);
      glEnable(GL_BLEND);
   }
   else
      glDisable(GL_BLEND);
}

/* @cut black at @alpha, for a blank inset: cleared when solid, else
 * darkened under a quad whose colour the blend takes none of, at the
 * constant gl3_views_alpha set. A preset's last pass turns the blend
 * off, so it goes on again here. */
static void gl3_views_fill(gl3_t *gl, const struct gl3_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha)
{
   struct gl3_viewport sc;
   gl3_views_vp(cut, d->target_height, &sc);
   glBindFramebuffer(GL_FRAMEBUFFER, d->target);
   glEnable(GL_SCISSOR_TEST);
   glScissor(VIDEO_POS_X(sc.pos), VIDEO_POS_Y(sc.pos),
         VIDEO_SCALE_W(sc.dims), VIDEO_SCALE_H(sc.dims));
   if (alpha >= 255)
   {
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }
   else
   {
      glViewport(VIDEO_POS_X(sc.pos), VIDEO_POS_Y(sc.pos),
            VIDEO_SCALE_W(sc.dims), VIDEO_SCALE_H(sc.dims));
      glEnable(GL_BLEND);
      glBlendFunc(GL_ZERO, GL_ONE_MINUS_CONSTANT_ALPHA);
      gl3_views_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, gl->white_texture);
      glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
   }
   glDisable(GL_SCISSOR_TEST);
}

/* Shades every drawn view and draws its placements into the frame
 * target, sized dims, or with blend into the canvas, whose halves one
 * pass then blends into the frame target. A view placed twice runs its
 * final pass again, without a second feedback swap. The views in
 * direct draw straight from src, a bottom_up frame or not; with
 * in_place the others' chains read them there. */
static void gl3_views_render(gl3_t *gl,
      video_frame_info_t *video_info,
      gl3_filter_chain_t **chains, const video_views_picks_t *picks,
      const video_views_rect_t *rects, bool blend, unsigned dims,
      const struct gl3_filter_chain_texture *src, bool bottom_up,
      unsigned direct, bool in_place, gl3_filter_chain_t **image_chains,
      const video_views_rect_t *image_rects, unsigned imaged)
{
   unsigned i;
   GLuint target;
   struct gl3_views_draw d;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* View textures keep the frame's orientation, turned with the layout. */
   const float *mvp = gl3_views_turn_mvp(gl,
         (gl->rotation_raw + layout->turn) & 3u,
         (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT) != 0);
   unsigned target_dims   = blend ? layout->canvas_dims : dims;
   unsigned target_height = VIDEO_SCALE_H(target_dims);
   bool views_stack       = gl3_views_blends_ready(gl)
      && video_info->views.stack.count
      && gl3_views_has_stack(layout);
   bool views_unorm       = views_stack && !blend
      && gl->scrgb.active && gl3_scrgb_wants_fp16(gl)
      && gl->views.stack_target.made;

   for (i = 0; i < video_info->views.num_views; i++)
   {
      struct gl3_filter_chain_texture tex;
      struct gl3_viewport vp;
      if (!chains[i] || (direct & (1u << i)))
         continue;
      if (in_place)
      {
         const struct retro_video_view *v = &video_info->views.views[i];
         tex.image       = src->image;
         tex.dims        = VIDEO_SCALE_PACK(v->width, v->height);
         tex.padded_dims = src->padded_dims ? src->padded_dims : src->dims;
         tex.origin      = VIDEO_SCALE_PACK(v->x,
               (unsigned)gl3_views_src_y(src, v, bottom_up));
         tex.format      = src->format;
      }
      else
      {
         tex.image       = gl->views.tex[i];
         tex.dims        = gl->views.tex_dims[i];
         tex.padded_dims = tex.dims;
         tex.origin      = 0;
         tex.format      = gl->views.tex_format[i];
      }
      gl3_filter_chain_set_input_texture(chains[i], &tex);
      gl3_views_vp(&rects[i], target_height, &vp);
      gl3_filter_chain_build_offscreen_passes(chains[i], &vp);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      struct gl3_viewport vp;
      if (!(imaged & (1u << i)))
         continue;
      gl3_views_vp(&image_rects[i], target_height, &vp);
      gl3_views_image_passes(gl, image_chains[i], &video_info->views, i,
            &vp);
   }
   gl->views.image_drawn = 0;

   target = blend ? gl->views.canvas.fbo
      : views_unorm ? gl->views.stack_canvas.fbo
      : gl3_frame_target_fbo(gl, dims);
   glBindFramebuffer(GL_FRAMEBUFFER, target);
   glDisable(GL_SCISSOR_TEST);
   glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
   glClearColor(0.0f, 0.0f, 0.0f, views_stack ? 1.0f : 0.0f);
   glClear(GL_COLOR_BUFFER_BIT);

   d.video_info    = video_info;
   d.src           = src;
   d.mvp           = mvp;
   d.target        = target;
   d.target_height = target_height;
   d.img_turn      = layout->turn & 3u;
   d.bottom_up     = bottom_up;
   d.compose_ready = views_stack;
   gl3_vv_draw_placements(gl, &d, layout, chains,
         blend || !layout->offscreen, target_dims, picks, direct, blend);
#ifdef GL3_WINDOWS
   if (gl->windows.held.live)
      gl3_windows_draw(gl, video_info, &d, direct);
#endif

   for (i = 0; i < video_info->views.num_views; i++)
      if (chains[i] && !(direct & (1u << i)))
         gl3_filter_chain_end_frame(chains[i]);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (imaged & (1u << i))
         gl3_filter_chain_end_frame(image_chains[i]);

   if (blend)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, gl3_frame_target_fbo(gl, dims));
      glViewport(0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      glDisable(GL_BLEND);
      if (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
         gl3_views_quad(gl, gl->pipelines.stereo_interlaced,
               &gl->pipelines.stereo_interlaced_loc, gl->views.canvas.tex);
      else
         gl3_views_quad(gl, gl->pipelines.stereo_anaglyph,
               &gl->pipelines.stereo_anaglyph_loc, gl->views.canvas.tex);
   }
   else if (views_unorm)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, gl3_frame_target_fbo(gl, dims));
      glViewport(0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_BLEND);
      gl3_views_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, gl->views.stack_canvas.tex);
   }

   /* What follows, a non-fullscreen overlay for one, draws in the
    * current viewport. */
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
}
#endif /* HAVE_SLANG */

#ifdef HAVE_GL3_XR
/* Whether the headset's screens are drawn by its stock chains. */
static bool gl3_xr_stock(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   return !video_info->shader_active
      || !gl->filter_chain
      || gl->filter_chain == gl->filter_chain_default;
}

/* The screens the headset's stock chains draw, a bit a screen: all of
 * them as gl3_xr_stock() says but those with a file of their own, and
 * those drawn without a shader. */
static unsigned gl3_xr_stock_screens(const gl3_t *gl,
      const video_frame_info_t *video_info)
{
   if (!video_info->shader_active)
      return ~0u;
   return (gl3_xr_stock(gl, video_info) ? ~video_info->views.own : 0)
      | video_info->views.unshaded;
}

/* The stock chain's form for a source larger than its image, for a view
 * or, when view is negative, the whole frame. Made on first use, as the
 * stock chains are; NULL if it can't be. */
static gl3_filter_chain_t *gl3_xr_shrink_chain(gl3_t *gl, int view)
{
   gl3_filter_chain_t **chain = (view >= 0)
      ? &gl->xr.shrink[view] : &gl->xr.frame_shrink;
   if (*chain || gl->xr.shrink_failed)
      return *chain;
   if (!(*chain = gl3_filter_chain_create_shrink()))
   {
      gl->xr.shrink_failed = true;
      RARCH_ERR("[OpenXR] Failed to create the headset's shrinking chain.\n");
   }
   return *chain;
}

/* The headset's chain for a view, or for the whole frame when view is
 * negative, from the set the window uses this frame; NULL if none.
 * shrink: the source is larger than its image, which the stock chain
 * then draws smoothly. */
static gl3_filter_chain_t *gl3_xr_chain(gl3_t *gl,
      const video_frame_info_t *video_info, int view, bool shrink)
{
   unsigned j;
   struct video_shader *live;
   struct video_shader *preset;
   gl3_filter_chain_t **chain;
   gl3_filter_chain_t *shrinking;
   unsigned bit                 = (view >= 0) ? 1u << view : 0;
   bool stock                   = gl3_xr_stock(gl, video_info);
   bool nearest                 = !gl->video_info.smooth;

   /* A threaded frame queued before the count shrank. */
   if (view >= (int)gl->views.chains.count)
      return NULL;
   /* A view takes its screen's choice. */
   if (view >= 0)
   {
      unsigned s = 1u << video_info->views.views[view].screen;
      stock      = (gl3_xr_stock_screens(gl, video_info) & s) != 0;
      nearest    = (video_info->views.nearest & s) != 0;
      /* A file's own chain, stock until it is built or when it failed */
      if (!stock && (video_info->views.own & s))
      {
         if (gl3_vv_xr_own_ready(&video_info->views, &gl->xr.own,
                  (unsigned)view))
            return (gl3_filter_chain_t*)gl->xr.own.own[view];
         stock = true;
      }
   }
   if (view >= 0 && gl->views.chains.preset_waits && !gl->xr.chains[view])
      stock = true;
   if (stock && shrink && (shrinking = gl3_xr_shrink_chain(gl, view)))
      return shrinking;
   if (view >= 0)
      chain = stock ? &gl->xr.stock[view] : &gl->xr.chains[view];
   else
      chain = stock ? &gl->xr.frame_stock : &gl->xr.frame_chain;
   /* Another filter's, freed at once as the window's are; kept while a
    * stock build has failed, which would leave the view none. */
   if (     bit && stock && *chain && !gl->xr.stock_failed
         && ((gl->xr.stock_nearest & bit) != 0) != nearest)
   {
      gl3_filter_chain_free_retired(*chain);
      *chain = NULL;
   }
   if (!*chain && stock && !gl->xr.stock_failed)
   {
      *chain = gl3_filter_chain_create_default(nearest
            ? GLSLANG_FILTER_CHAIN_NEAREST
            : GLSLANG_FILTER_CHAIN_LINEAR);
      gl->xr.stock_failed = !*chain;
      gl->xr.stock_nearest &= ~bit;
      if (nearest)
         gl->xr.stock_nearest |= bit;
   }
   if (!*chain || stock)
      return *chain;
   /* Parameter edits land in the main chain's preset. */
   live   = gl3_filter_chain_get_preset(gl->filter_chain);
   preset = gl3_filter_chain_get_preset(*chain);
   if (live && preset && preset->num_parameters == live->num_parameters)
      for (j = 0; j < live->num_parameters; j++)
         video_shader_param_set(&preset->parameters[j],
               video_shader_param_get(&live->parameters[j]));
   return *chain;
}

/* A headset chain's state for this frame, as the window's chains get,
 * turned by @rot. */
static void gl3_xr_chain_frame(gl3_filter_chain_t *fc,
      const video_frame_info_t *video_info, uint64_t frame_count,
      float core_aspect, uint32_t rot)
{
   gl3_filter_chain_set_frame_count(fc, frame_count);
   gl3_filter_chain_set_swap_count(fc, video_info->swap_count);
#ifdef HAVE_REWIND
   gl3_filter_chain_set_frame_direction(fc,
         state_manager_frame_is_reversed() ? -1 : 1);
#else
   gl3_filter_chain_set_frame_direction(fc, 1);
#endif
   gl3_filter_chain_set_frame_time_delta(fc,
         (uint32_t)video_driver_get_frame_time_delta_usec());
   gl3_filter_chain_set_original_fps(fc, video_driver_get_original_fps());
   gl3_filter_chain_set_rotation(fc, rot);
   gl3_filter_chain_set_core_aspect(fc, core_aspect);
   gl3_filter_chain_set_core_aspect_rot(fc,
         (rot == 1 || rot == 3) ? 1.0f / core_aspect : core_aspect);
   /* The headset shows each core frame once. */
   gl3_filter_chain_set_shader_subframes(fc, 1);
   gl3_filter_chain_set_current_shader_subframe(fc, 1);
}

/* The screens the tracked eyes are on, which the projection shows. */
static unsigned gl3_xr_eye_screens(const video_frame_info_t *video_info)
{
   const video_views_map_t *map = &video_info->views;
   int l                        = video_info->headset_eye[0];
   int r                        = video_info->headset_eye[1];
   if (     l < 0 || r < 0
         || l >= (int)map->num_views || r >= (int)map->num_views)
      return 0;
   return (1u << map->views[l].screen) | (1u << map->views[r].screen);
}

/* The tracked eyes' views the projection reads: none of a blank
 * screen's. */
static unsigned gl3_xr_eye_views(const video_frame_info_t *video_info)
{
   unsigned e;
   unsigned views               = 0;
   const video_views_map_t *map = &video_info->views;
   for (e = 0; e < 2; e++)
   {
      int v = video_info->headset_eye[e];
      if (!(map->blank & (1u << map->views[v].screen)))
         views |= 1u << v;
   }
   return views;
}

/* Whether the projection can take the tracked eyes: at a size the
 * runtime has not refused, and on a repeat only once it has them, or on
 * a software repeat while none is shown, if the views the frame was
 * drawn from still hold. Otherwise their screen stays a quad. */
static bool gl3_xr_projection_ok(const gl3_t *gl, bool new_frame,
      bool kept_frame)
{
   unsigned dims = gl_openxr_eye_dims(gl->xr.host);
   return dims
      && gl_openxr_slot_refused(gl->xr.host, OPENXR_PROJECTION_SLOT) != dims
      && (   new_frame || gl->xr.proj_shown
          || (kept_frame && gl_openxr_has_given(gl->xr.host)));
}

/* This frame's quads: the views' screens, or the whole frame at
 * frame_dims' shape from a source of src_dims, and the UI when ui_dims
 * is set; eyes: the tracked eyes' screen is the projection's. */
static void gl3_xr_plan(gl3_t *gl, const video_frame_info_t *video_info,
      bool views, bool eyes, unsigned frame_dims, unsigned src_dims,
      unsigned ui_dims)
{
   unsigned s;
   video_xr_params_t p;
   gl_openxr_t *xr = gl->xr.host;

   memset(&p, 0, sizeof(p));
   p.map           = views ? &video_info->views : NULL;
   if (VIDEO_SCALE_H(frame_dims))
      p.frame_aspect = (float)VIDEO_SCALE_W(frame_dims)
         / (float)VIDEO_SCALE_H(frame_dims);
   p.frame_dims    = src_dims;
   video_xr_pose_identity(&p.anchor);
   /* A frame shown whole despite a map is not screen 1. */
   p.screens       = (views || !video_info->views.num_views)
      ? video_info->headset_screens : NULL;
   p.edit_seq      = video_info->headset_edit_seq;
   p.menu          = video_info->headset_menu_placed
      ? &video_info->headset_menu : NULL;
   p.menu_follow   = video_info->headset_menu_follow;
   p.distance      = video_info->headset_distance;
   p.width         = video_info->headset_width;
   p.px_per_rad    = gl_openxr_pixels_per_radian(xr);
   p.max_dim       = gl_openxr_max_dim(xr);
   p.screen_layout = video_info->views_settings.screen_layout;
   p.rotation      = gl->rotation_raw;
   p.core_rotation = video_info->views_settings.core_rotation;
   p.ui_dims       = ui_dims;
   p.swap_eyes     = video_info->stereo_swap_eyes;
   p.stock         = views ? gl3_xr_stock_screens(gl, video_info)
      : (gl3_xr_stock(gl, video_info) ? ~0u : 0);
   if (views && eyes)
      p.skip_screens = gl3_xr_eye_screens(video_info);
   video_xr_place(&p, &gl->xr.set);
   /* The whole frame's filter is no screen's */
   gl->xr.nearest       = views ? video_info->views.nearest : 0;
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      gl->xr.set.slots[s].dims = video_xr_keep_dims(
            gl->xr.set.slots[s].dims,
            gl->xr.shown[s].published ? gl->xr.shown[s].info.dims : 0,
            video_info->headset_editing);
}

static uint32_t gl3_xr_preset_gen(const gl3_t *gl, unsigned screen,
      bool image, int view)
{
   if (image)
   {
      if (     screen < RETRO_VIDEO_SCREENS_MAX
            && (gl->xr.chained & (1u << screen)))
         return 0x08000000u
            | ((uint32_t)gl->xr.own.image_slot[screen] << 28)
            | ((uint32_t)gl->xr.own.image_gen[screen] & 0x07ffffffu);
      return 0;
   }
   if (view >= 0 && view < RETRO_VIDEO_VIEWS_MAX && gl->xr.own.own[view])
      return 0x08000000u
         | ((uint32_t)gl->xr.own.own_slot[view] << 28)
         | ((uint32_t)gl->xr.own.own_gen[view] & 0x07ffffffu);
   return 0;
}

/* Whether slot s's plan this frame is what it last published, and its
 * screens' choices what it was drawn with. */
static bool gl3_xr_same(const gl3_t *gl, unsigned s)
{
   unsigned i;
   unsigned n                     = 0;
   unsigned screens               = 1u << s;
   const video_xr_quad_set_t *set = &gl->xr.set;
   const video_xr_slot_t *slot    = &set->slots[s];
   if (     gl->xr.shown[s].main_chain != gl->filter_chain
         || memcmp(slot, &gl->xr.shown[s].info, sizeof(*slot)))
      return false;
   if (s < RETRO_VIDEO_SCREENS_MAX)
   {
      uint32_t g0 = gl3_xr_preset_gen(gl, s, slot->image, slot->view[0]);
      uint32_t g1 = (slot->layers == 2 && !slot->image
            && slot->view[1] != slot->view[0])
         ? gl3_xr_preset_gen(gl, s, false, slot->view[1]) : 0;
      if (     g0 != gl->xr.shown[s].preset_gen[s][0]
            || g1 != gl->xr.shown[s].preset_gen[s][1])
         return false;
   }
   for (i = 0; i < set->num_quads; i++)
      if (set->quads[i].slot == s)
      {
         if (     n >= gl->xr.shown[s].num_quads
               || memcmp(&set->quads[i], &gl->xr.shown[s].quads[n],
                  sizeof(set->quads[i])))
            return false;
         n++;
      }
   if (n != gl->xr.shown[s].num_quads)
      return false;
   for (i = 0, n = 0; i < set->num_insets; i++)
      if (set->insets[i].slot == s)
      {
         const video_xr_inset_t *in = &set->insets[i];
         if (     n >= gl->xr.shown[s].num_insets
               || memcmp(in, &gl->xr.shown[s].insets[n], sizeof(*in)))
            return false;
         if (in->screen < RETRO_VIDEO_SCREENS_MAX)
         {
            uint32_t g0 = gl3_xr_preset_gen(gl, in->screen, in->image,
                  in->view[0]);
            uint32_t g1 = (slot->layers == 2 && !in->image
                  && in->view[1] != in->view[0])
               ? gl3_xr_preset_gen(gl, in->screen, false, in->view[1]) : 0;
            if (     g0 != gl->xr.shown[s].preset_gen[in->screen][0]
                  || g1 != gl->xr.shown[s].preset_gen[in->screen][1])
               return false;
         }
         screens |= 1u << in->screen;
         n++;
      }
   /* Nor drawn otherwise: a Filter or Shader changed over a pause */
   return n == gl->xr.shown[s].num_insets
      && !((gl->xr.stock_screens ^ gl->xr.shown[s].stock_screens) & screens)
      && !((gl->xr.nearest ^ gl->xr.shown[s].nearest) & screens);
}

static void gl3_xr_keep(gl3_t *gl, unsigned s)
{
   unsigned i;
   const video_xr_quad_set_t *set = &gl->xr.set;
   const video_xr_slot_t *slot    = &set->slots[s];
   gl->xr.shown[s].info       = *slot;
   gl->xr.shown[s].main_chain = gl->filter_chain;
   memset(gl->xr.shown[s].preset_gen, 0, sizeof(gl->xr.shown[s].preset_gen));
   if (s < RETRO_VIDEO_SCREENS_MAX)
   {
      gl->xr.shown[s].preset_gen[s][0] = gl3_xr_preset_gen(gl, s,
            slot->image, slot->view[0]);
      if (slot->layers == 2 && !slot->image && slot->view[1] != slot->view[0])
         gl->xr.shown[s].preset_gen[s][1] = gl3_xr_preset_gen(gl, s,
               false, slot->view[1]);
   }
   gl->xr.shown[s].num_quads = 0;
   for (i = 0; i < set->num_quads; i++)
      if (set->quads[i].slot == s && gl->xr.shown[s].num_quads < 4)
         gl->xr.shown[s].quads[gl->xr.shown[s].num_quads++] =
            set->quads[i];
   gl->xr.shown[s].num_insets = 0;
   for (i = 0; i < set->num_insets; i++)
      if (set->insets[i].slot == s)
      {
         const video_xr_inset_t *in = &set->insets[i];
         gl->xr.shown[s].insets[gl->xr.shown[s].num_insets++] = *in;
         if (in->screen < RETRO_VIDEO_SCREENS_MAX)
         {
            gl->xr.shown[s].preset_gen[in->screen][0] = gl3_xr_preset_gen(gl,
                  in->screen, in->image, in->view[0]);
            if (     slot->layers == 2 && !in->image
                  && in->view[1] != in->view[0])
               gl->xr.shown[s].preset_gen[in->screen][1] = gl3_xr_preset_gen(
                     gl, in->screen, false, in->view[1]);
         }
      }
   gl->xr.shown[s].stock_screens = gl->xr.stock_screens;
   gl->xr.shown[s].nearest       = gl->xr.nearest;
   gl->xr.shown[s].published     = true;
}

/* Slot s shows nothing from now on: a menu that comes back must not
 * show the last one's image. yield: the tracked eyes take its place,
 * and it shows until they do. */
static void gl3_xr_forget(gl3_t *gl, unsigned s, bool yield)
{
   if (!gl->xr.shown[s].published)
      return;
   if (yield)
      gl_openxr_slot_yield(gl->xr.host, s);
   else
      gl_openxr_slot_forget(gl->xr.host, s);
   memset(&gl->xr.shown[s], 0, sizeof(gl->xr.shown[s]));
}

static gl3_filter_chain_t *gl3_xr_stack_chain(const gl3_t *gl,
      unsigned screen, bool image, bool blank, uintptr_t image_tex,
      int view, gl3_filter_chain_t **chains)
{
   if (blank)
      return NULL;
   if (image)
      return (image_tex && (gl->xr.chained & (1u << screen)))
         ? (gl3_filter_chain_t*)gl->xr.own.image[screen] : NULL;
   if (view >= 0 && !(gl->xr.stock_screens & (1u << screen)))
      return chains[view];
   return NULL;
}

static void gl3_xr_draw_member(gl3_t *gl, const video_views_map_t *map,
      unsigned target_height, const video_views_rect_t *dst, unsigned screen,
      unsigned turn, unsigned blend, float opacity, bool layer, bool blank,
      bool image, bool image_argb, uintptr_t image_tex, int view,
      bool again, bool new_frame, gl3_filter_chain_t *fc)
{
   struct gl3_filter_chain_texture tex;
   struct retro_video_view whole;
   struct gl3_viewport vp;
   const float *mvp;
   bool bottom_up = !image && !blank
      && (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT) != 0;
   bool nearest   = (gl->xr.nearest & (1u << screen)) != 0;
   float opts[4];

   gl3_views_vp(dst, target_height, &vp);
   mvp = gl3_views_turn_mvp(gl, turn, bottom_up);

   if (fc)
   {
      bool replay = !image && !new_frame && gl3_filter_chain_replay_ready(fc);
      if (layer && blend != RETRO_VIDEO_SCREEN_BLEND_NONE
            && !gl->views.member_target.made)
         return;
      if (!again && !replay)
      {
         if (image)
            gl3_views_image_passes(gl, fc, map, screen, &vp);
         else
         {
            tex.image       = gl->views.tex[view];
            tex.dims        = gl->views.tex_dims[view];
            tex.padded_dims = tex.dims;
            tex.origin      = 0;
            tex.format      = gl->views.tex_format[view];
            gl3_filter_chain_set_input_texture(fc, &tex);
            gl3_filter_chain_build_offscreen_passes(fc, &vp);
         }
      }
      if (!layer || blend == RETRO_VIDEO_SCREEN_BLEND_NONE)
      {
         glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
         gl3_filter_chain_set_scissor(fc, &vp);
         if (replay)
            gl3_filter_chain_build_viewport_pass_replay(fc, &vp, mvp);
         else if (again)
            gl3_filter_chain_build_viewport_pass_again(fc, &vp, mvp);
         else
            gl3_filter_chain_build_viewport_pass(fc, &vp, mvp);
         gl3_filter_chain_set_scissor(fc, NULL);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         return;
      }
      {
         struct gl3_viewport mv;
         mv.pos  = 0;
         mv.dims = dst->dims;
         glBindFramebuffer(GL_FRAMEBUFFER, gl->views.member.fbo);
         glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
         glEnable(GL_SCISSOR_TEST);
         glScissor(0, 0, VIDEO_SCALE_W(dst->dims), VIDEO_SCALE_H(dst->dims));
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         glDisable(GL_SCISSOR_TEST);
         gl3_filter_chain_set_scissor(fc, &mv);
         if (replay)
            gl3_filter_chain_build_viewport_pass_replay(fc, &mv, mvp);
         else if (again)
            gl3_filter_chain_build_viewport_pass_again(fc, &mv, mvp);
         else
            gl3_filter_chain_build_viewport_pass(fc, &mv, mvp);
         gl3_filter_chain_set_scissor(fc, NULL);
      }
      tex.image          = gl->views.member.tex;
      tex.dims           = dst->dims;
      tex.padded_dims    = gl->views.member_target.dims;
      tex.origin         = 0;
      tex.format         = GL_RGBA8;
      whole.x            = 0;
      whole.y            = 0;
      whole.width        = VIDEO_SCALE_W(dst->dims);
      whole.height       = VIDEO_SCALE_H(dst->dims);
      whole.screen       = 0;
      whole.eye          = 0;
      whole.aspect_ratio = 0.0f;
      opts[0]            = opacity;
      opts[1]            = (float)blend;
      opts[2]            = (float)(image && image_argb);
      opts[3]            = 0.0f;
      gl3_views_compose_draw(gl, gl->xr.fbo, &tex, &whole, true,
            &vp, &vp, gl->mvp_no_rot.data, false, opts);
      return;
   }

   if (blank)
   {
      tex.image       = gl->white_texture;
      tex.dims        = VIDEO_SCALE_PACK(1, 1);
      tex.padded_dims = tex.dims;
      tex.origin      = 0;
      tex.format      = GL_RGBA8;
   }
   else if (image)
   {
      if (!image_tex)
         return;
      tex.image       = gl_media_pool_resolve(gl->media_pool,
            (GLuint)image_tex);
      tex.dims        = map->image_dims[screen];
      tex.padded_dims = tex.dims;
      tex.origin      = 0;
      tex.format      = GL_RGBA8;
   }
   else
   {
      if (view < 0)
         return;
      tex.image       = gl->views.tex[view];
      tex.dims        = gl->views.tex_dims[view];
      tex.padded_dims = tex.dims;
      tex.origin      = 0;
      tex.format      = gl->views.tex_format[view];
   }
   whole.x            = 0;
   whole.y            = 0;
   whole.width        = VIDEO_SCALE_W(tex.dims);
   whole.height       = VIDEO_SCALE_H(tex.dims);
   whole.screen       = 0;
   whole.eye          = 0;
   whole.aspect_ratio = 0.0f;
   opts[0]            = opacity;
   opts[1]            = (float)blend;
   opts[2]            = blank ? -1.0f : (float)(image && image_argb);
   opts[3]            = blank ? 0.0f : (float)!nearest;
   if (gl->pipelines.views_compose)
      gl3_views_compose_draw(gl, gl->xr.fbo, &tex, &whole, bottom_up,
            &vp, &vp, mvp, !blank && !nearest, opts);
   else if (!layer && gl->pipelines.stock_rect)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
      glDisable(GL_BLEND);
      gl3_stock_rect_draw(gl, &tex, &whole, bottom_up, &vp, &vp,
            mvp, !blank && !nearest);
   }
}

/* Flatten slot s's stack (root, layers in z order, then any OVER insets)
 * directly into the runtime's GL_RGBA8 texture per eye. */
static VIDEO_NOINLINE void gl3_xr_draw_stack(gl3_t *gl, unsigned s,
      const uint32_t *tex, gl3_filter_chain_t **chains,
      const video_frame_info_t *video_info, bool new_frame)
{
   unsigned l, i;
   video_views_rect_t root_dst, cut;
   struct gl3_views_draw d;
   const video_views_map_t *map   = &video_info->views;
   const video_xr_quad_set_t *set = &gl->xr.set;
   const video_xr_slot_t *plan    = &set->slots[s];
   unsigned target_h              = VIDEO_SCALE_H(plan->dims);
   bool root_ok                   = video_xr_rect_px(&plan->rect, plan->dims,
         &root_dst);

   memset(&d, 0, sizeof(d));
   d.video_info    = video_info;
   d.src           = NULL;
   d.mvp           = gl->xr.mvp;
   d.target        = gl->xr.fbo;
   d.target_height = target_h;
   d.bottom_up     = false;

   for (l = 0; l < plan->layers; l++)
   {
      gl3_filter_chain_t *root_fc = gl3_xr_stack_chain(gl, s, plan->image,
            plan->blank, plan->image_tex, plan->view[l], chains);

      glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, tex[l], 0);
      glViewport(0, 0, VIDEO_SCALE_W(plan->dims), target_h);
      glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);

      if (root_ok && !plan->blank)
         gl3_xr_draw_member(gl, map, target_h, &root_dst, s, plan->turn,
               RETRO_VIDEO_SCREEN_BLEND_NONE, 1.0f, false, false, plan->image,
               false, plan->image_tex, plan->view[l],
               l && (plan->image || plan->view[0] == plan->view[l]),
               new_frame, root_fc);

      for (i = 0; i < set->num_insets; i++)
      {
         const video_xr_inset_t *e = &set->insets[i];
         if (e->slot != s || !video_xr_inset_px(e, plan->dims, &cut))
            continue;
         if (e->layer)
         {
            gl3_filter_chain_t *lc = gl3_xr_stack_chain(gl, e->screen,
                  e->image, e->blank, e->image_tex, e->view[l], chains);
            gl3_xr_draw_member(gl, map, target_h, &cut, e->screen, e->turn,
                  e->blend, e->opacity, true, e->blank, e->image,
                  e->image_argb, e->image_tex, e->view[l],
                  l && (e->image || e->view[0] == e->view[l]), new_frame, lc);
            if (     lc && (new_frame || e->image)
                  && (   e->blend == RETRO_VIDEO_SCREEN_BLEND_NONE
                      || gl->views.member_target.made)
                  && (   l + 1 >= plan->layers
                      || (!e->image && e->view[l + 1] != e->view[l])))
               gl3_filter_chain_end_frame(lc);
            continue;
         }
         {
            struct gl3_viewport ivp;
            gl3_filter_chain_t *ic;
            int iv       = e->blank ? -1 : e->view[l];
            bool again   = l && e->view[0] == e->view[l];
            bool ireplay = false;

            gl3_views_vp(&cut, target_h, &ivp);
            if (e->image && !e->blank)
            {
               if (!(ic = (e->image_tex
                           && (gl->xr.chained & (1u << e->screen)))
                        ? (gl3_filter_chain_t*)gl->xr.own.image[e->screen]
                        : NULL))
               {
                  if (e->image_tex)
                     gl3_picture_draw(gl, gl->xr.fbo, e->image_tex,
                           map->image_dims[e->screen], &ivp, &ivp, false,
                           (gl->xr.nearest & (1u << e->screen)) != 0, 0);
                  continue;
               }
               if (!again)
                  gl3_views_image_passes(gl, ic, map, e->screen, &ivp);
               gl3_views_draw_image(gl, &d, e->screen, &cut, &cut, true, ic);
               if (l + 1 >= plan->layers || e->view[l + 1] != e->view[l])
                  gl3_filter_chain_end_frame(ic);
               continue;
            }
            if (!(ic = (iv >= 0) ? chains[iv] : NULL))
            {
               glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
               glEnable(GL_SCISSOR_TEST);
               glScissor(VIDEO_POS_X(ivp.pos), VIDEO_POS_Y(ivp.pos),
                     VIDEO_SCALE_W(ivp.dims), VIDEO_SCALE_H(ivp.dims));
               glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
               glClear(GL_COLOR_BUFFER_BIT);
               glDisable(GL_SCISSOR_TEST);
               continue;
            }
            if (!new_frame)
               ireplay = gl3_filter_chain_replay_ready(ic);
            if (!ireplay && !again)
            {
               struct gl3_filter_chain_texture in;
               in.image       = gl->views.tex[iv];
               in.dims        = gl->views.tex_dims[iv];
               in.padded_dims = in.dims;
               in.origin      = 0;
               in.format      = gl->views.tex_format[iv];
               gl3_filter_chain_set_input_texture(ic, &in);
               gl3_filter_chain_build_offscreen_passes(ic, &ivp);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
            if (ireplay)
               gl3_filter_chain_build_viewport_pass_replay(ic, &ivp,
                     gl->xr.mvp);
            else if (again)
               gl3_filter_chain_build_viewport_pass_again(ic, &ivp,
                     gl->xr.mvp);
            else
               gl3_filter_chain_build_viewport_pass(ic, &ivp, gl->xr.mvp);
            if (     new_frame
                  && (l + 1 >= plan->layers || e->view[l + 1] != e->view[l]))
               gl3_filter_chain_end_frame(ic);
         }
      }
      if (     root_ok && root_fc && (new_frame || plan->image)
            && (   l + 1 >= plan->layers
                || (!plan->image && plan->view[l + 1] != plan->view[l])))
         gl3_filter_chain_end_frame(root_fc);
   }
}

/* Each layer of a screen slot drawn whole into tex by its view's
 * headset chain or the whole frame's: its passes at the image's size; a
 * blank screen's is only cleared, an image screen's drawn from its
 * picture, through its screen's chain when that has one, whose passes
 * run each time it is drawn. Then the slot's insets, each by its view's
 * chain into its rect, from its picture as a slot's, or cleared there.
 * A repeat - a screen moved, resized or not yet shown while no new frame
 * came - replays the last frame's final pass, so feedback and history
 * stay where that frame left them. */
static void gl3_xr_draw_screen(gl3_t *gl, unsigned s, const uint32_t *tex,
      gl3_filter_chain_t **chains, gl3_filter_chain_t *frame_chain,
      const struct gl3_filter_chain_texture *frame_tex,
      const video_frame_info_t *video_info, bool new_frame)
{
   unsigned l, i;
   struct gl3_viewport vp;
   struct gl3_views_draw d;
   video_views_rect_t whole;
   const video_views_map_t *map   = &video_info->views;
   const video_xr_quad_set_t *set = &gl->xr.set;
   const video_xr_slot_t *plan    = &set->slots[s];
   /* An image screen's slot is its screen's */
   gl3_filter_chain_t *image_chain = (plan->image && !plan->blank
         && plan->image_tex && (gl->xr.chained & (1u << s)))
      ? (gl3_filter_chain_t*)gl->xr.own.image[s] : NULL;

   if (plan->stack)
   {
      gl3_xr_draw_stack(gl, s, tex, chains, video_info, new_frame);
      return;
   }

   vp.pos          = 0;
   vp.dims         = plan->dims;
   whole.pos       = 0;
   whole.dims      = plan->dims;
   /* A picture through its chain is drawn as the window's */
   memset(&d, 0, sizeof(d));
   d.video_info    = video_info;
   d.src           = NULL;
   d.mvp           = gl->xr.mvp;
   d.target        = gl->xr.fbo;
   d.target_height = VIDEO_SCALE_H(plan->dims);
   d.bottom_up     = false;
   for (l = 0; l < plan->layers; l++)
   {
      struct gl3_filter_chain_texture in;
      int v                    = plan->view[l];
      gl3_filter_chain_t *chain = (plan->blank || plan->image) ? NULL
         : ((v >= 0) ? chains[v] : frame_chain);
      bool replay              = chain && !new_frame
         && gl3_filter_chain_replay_ready(chain);

      if (v >= 0)
      {
         in.image       = gl->views.tex[v];
         in.dims        = gl->views.tex_dims[v];
         in.padded_dims = in.dims;
         in.origin      = 0;
         in.format      = gl->views.tex_format[v];
      }
      else
         in = *frame_tex;
      if (chain && !replay)
      {
         gl3_filter_chain_set_input_texture(chain, &in);
         gl3_filter_chain_build_offscreen_passes(chain, &vp);
      }
      /* A picture's chain runs each time it is drawn */
      if (image_chain && !l)
         gl3_views_image_passes(gl, image_chain, map, s, &vp);
      /* Every layer is drawn again, so what the texture held goes. */
      glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, tex[l], 0);
      glViewport(0, 0, VIDEO_SCALE_W(plan->dims), VIDEO_SCALE_H(plan->dims));
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      if (replay)
         gl3_filter_chain_build_viewport_pass_replay(chain, &vp, gl->xr.mvp);
      else if (chain)
      {
         gl3_filter_chain_build_viewport_pass(chain, &vp, gl->xr.mvp);
         if (new_frame)
            gl3_filter_chain_end_frame(chain);
      }
      else if (image_chain)
      {
         gl3_views_draw_image(gl, &d, s, &whole, &whole, true, image_chain);
         if (l + 1 >= plan->layers)
            gl3_filter_chain_end_frame(image_chain);
      }
      else if (plan->image && !plan->blank && plan->image_tex)
         gl3_picture_draw(gl, gl->xr.fbo, plan->image_tex,
               map->image_dims[s], &vp, &vp, false,
               (gl->xr.nearest & (1u << s)) != 0, 0);
      for (i = 0; i < set->num_insets; i++)
      {
         video_views_rect_t cut;
         struct gl3_viewport ivp;
         gl3_filter_chain_t *ic;
         const video_xr_inset_t *e = &set->insets[i];
         int iv                    = e->blank ? -1 : e->view[l];
         /* A view in both layers runs its passes once. */
         bool again                = l && e->view[0] == e->view[l];
         bool ireplay              = false;

         if (e->slot != s || !video_xr_inset_px(e, plan->dims, &cut))
            continue;
         gl3_views_vp(&cut, VIDEO_SCALE_H(plan->dims), &ivp);
         if (e->image && !e->blank)
         {
            /* A picture not landed yet leaves the base, as in the
             * window; one through its chain draws solid. */
            if (!(ic = (e->image_tex
                        && (gl->xr.chained & (1u << e->screen)))
                     ? (gl3_filter_chain_t*)gl->xr.own.image[e->screen]
                     : NULL))
            {
               if (e->image_tex)
                  gl3_picture_draw(gl, gl->xr.fbo, e->image_tex,
                        map->image_dims[e->screen], &ivp, &ivp, false,
                        (gl->xr.nearest & (1u << e->screen)) != 0, 0);
               continue;
            }
            if (!again)
               gl3_views_image_passes(gl, ic, map, e->screen, &ivp);
            gl3_views_draw_image(gl, &d, e->screen, &cut, &cut, true, ic);
            if (l + 1 >= plan->layers || e->view[l + 1] != e->view[l])
               gl3_filter_chain_end_frame(ic);
            continue;
         }
         if (!(ic = (iv >= 0) ? chains[iv] : NULL))
         {
            glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
            glEnable(GL_SCISSOR_TEST);
            glScissor(VIDEO_POS_X(ivp.pos), VIDEO_POS_Y(ivp.pos),
                  VIDEO_SCALE_W(ivp.dims), VIDEO_SCALE_H(ivp.dims));
            glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glDisable(GL_SCISSOR_TEST);
            continue;
         }
         if (!new_frame)
            ireplay = gl3_filter_chain_replay_ready(ic);
         if (!ireplay && !again)
         {
            in.image       = gl->views.tex[iv];
            in.dims        = gl->views.tex_dims[iv];
            in.padded_dims = in.dims;
            in.origin      = 0;
            in.format      = gl->views.tex_format[iv];
            gl3_filter_chain_set_input_texture(ic, &in);
            gl3_filter_chain_build_offscreen_passes(ic, &ivp);
         }
         /* Each final pass leaves framebuffer 0 bound. */
         glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
         if (ireplay)
            gl3_filter_chain_build_viewport_pass_replay(ic, &ivp,
                  gl->xr.mvp);
         else if (again)
            gl3_filter_chain_build_viewport_pass_again(ic, &ivp, gl->xr.mvp);
         else
            gl3_filter_chain_build_viewport_pass(ic, &ivp, gl->xr.mvp);
         if (     new_frame
               && (l + 1 >= plan->layers || e->view[l + 1] != e->view[l]))
            gl3_filter_chain_end_frame(ic);
      }
   }
}

/* The UI layer this frame drew, into the menu slot's tex: copied at the
 * slot's size, else drawn scaled; either way its premultiplied colour
 * stays as it is. */
static void gl3_xr_copy_ui(gl3_t *gl, unsigned s, GLuint tex,
      unsigned ui_dims)
{
   unsigned dims = gl->xr.set.slots[s].dims;
   if (dims == ui_dims && gl->views.copy_image)
   {
      glCopyImageSubData(gl->views.ui.tex, GL_TEXTURE_2D, 0, 0, 0, 0,
            tex, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)VIDEO_SCALE_W(dims),
            (GLsizei)VIDEO_SCALE_H(dims), 1);
      return;
   }
   glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, tex, 0);
   glViewport(0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   glDisable(GL_BLEND);
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   gl3_views_quad(gl, gl->pipelines.alpha_blend,
         &gl->pipelines.alpha_blend_loc, gl->views.ui.tex);
}

/* The tracked eyes into the projection slot, a layer each, with no
 * chain: each from its image's origin at its own size, shrunk if it is
 * larger, the right way up, with the poses the core was given; a blank
 * screen's are only cleared. The views it reads were copied out of this
 * frame or an earlier one. */
static bool gl3_xr_draw_projection(gl3_t *gl,
      const video_frame_info_t *video_info)
{
   unsigned e, w, h;
   uint32_t tex[2];
   openxr_projection_t p;
   const unsigned s                  = OPENXR_PROJECTION_SLOT;
   gl_openxr_t *xr                   = gl->xr.host;
   unsigned dims                     = gl_openxr_eye_dims(xr);
   const struct retro_video_view *rv =
      &video_info->views.views[video_info->headset_eye[0]];
   /* View copies keep the frame's orientation. */
   const float *mvp = (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT)
      ? gl->mvp_no_rot.data : gl->mvp_no_rot_yflip.data;
   unsigned reads   = gl3_xr_eye_views(video_info);

   if ((gl->views.copied & reads) != reads)
      return false;
   if (!dims || !gl_openxr_slot_target(xr, s, dims, 2, tex))
      return false;
   if (!gl->xr.samplers[0])
   {
      glGenSamplers(2, gl->xr.samplers);
      for (e = 0; e < 2; e++)
      {
         GLint f = e ? GL_LINEAR : GL_NEAREST;
         glSamplerParameteri(gl->xr.samplers[e], GL_TEXTURE_MIN_FILTER, f);
         glSamplerParameteri(gl->xr.samplers[e], GL_TEXTURE_MAG_FILTER, f);
         glSamplerParameteri(gl->xr.samplers[e], GL_TEXTURE_WRAP_S,
               GL_CLAMP_TO_EDGE);
         glSamplerParameteri(gl->xr.samplers[e], GL_TEXTURE_WRAP_T,
               GL_CLAMP_TO_EDGE);
      }
   }

   w = MIN(rv->width,  VIDEO_SCALE_W(dims));
   h = MIN(rv->height, VIDEO_SCALE_H(dims));
   glDisable(GL_BLEND);
   for (e = 0; e < 2; e++)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
            GL_TEXTURE_2D, tex[e], 0);
      /* Cleared whole: the compositor may read past the rectangle. */
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      if (video_info->views.blank & (1u << video_info->views.views[
               video_info->headset_eye[e]].screen))
         continue;
      glViewport(0, 0, w, h);
      glActiveTexture(GL_TEXTURE0 + 1);
      glBindTexture(GL_TEXTURE_2D,
            gl->views.tex[video_info->headset_eye[e]]);
      glBindSampler(1, gl->xr.samplers[
            (w == rv->width && h == rv->height) ? 0 : 1]);
      /* Opaque: the compositor takes no alpha from the eyes. */
      gl3_draw_textured_quad(gl, gl->pipelines.alpha_blend,
            &gl->pipelines.alpha_blend_loc, mvp, 1.0f);
      glBindSampler(1, 0);
      glBindTexture(GL_TEXTURE_2D, 0);
   }
   gl_openxr_projection(xr, w, h, &p);
   gl_openxr_slot_publish(xr, s, NULL, &p);
   gl->xr.proj_shown = true;
   return true;
}

/* This frame into the headset's slots, after the window drew it: the
 * screens when a core frame arrived or their quads moved, the UI when
 * this frame drew any; a slot the plan leaves out is forgotten. The
 * window's framebuffer, viewport, scissor and blending are as they
 * were. */
static void gl3_xr_draw(gl3_t *gl, const video_frame_info_t *video_info,
      bool new_frame, bool map, bool eyes, gl3_filter_chain_t **chains,
      gl3_filter_chain_t *frame_chain, gl3_filter_chain_t *frame_shrink,
      const struct gl3_filter_chain_texture *frame_tex,
      unsigned frame_dims, unsigned ui_dims)
{
   unsigned s;
   GLint fbo     = 0;
   GLint vp[4]   = { 0, 0, 0, 0 };
   GLboolean scissor, blend;
   gl_openxr_t *xr = gl->xr.host;
   /* Saved and cleared: the window's bits would make the headset's
    * first final pass an "again" */
   unsigned image_drawn = gl->views.image_drawn;

   gl->views.image_drawn = 0;
   /* Screens with a chain of their own draw stock until it is ready */
   gl->xr.stock_screens  = map ? (gl3_xr_stock_screens(gl, video_info)
         | ((video_info->views.own | video_info->views.image)
            & ~gl->xr.chained))
      : (gl3_xr_stock(gl, video_info) ? ~0u : 0);
   gl3_xr_plan(gl, video_info, map, eyes, frame_dims, frame_tex->dims,
         ui_dims);
   if (     frame_shrink
         && video_xr_shrinks(gl->xr.set.slots[0].dims, frame_tex->dims,
            gl->rotation_raw))
      frame_chain = frame_shrink;

   glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fbo);
   glGetIntegerv(GL_VIEWPORT, vp);
   scissor = glIsEnabled(GL_SCISSOR_TEST);
   blend   = glIsEnabled(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   if (!gl->xr.fbo)
      glGenFramebuffers(1, &gl->xr.fbo);

   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
   {
      uint32_t tex[2];
      bool again;
      const video_xr_slot_t *plan = &gl->xr.set.slots[s];
      /* Until this frame is in its image. */
      if (new_frame && s != VIDEO_XR_MENU_SLOT)
         gl->xr.stale |= 1u << s;
      again = !new_frame && (gl->xr.stale & (1u << s));
      if (!plan->dims)
      {
         gl3_xr_forget(gl, s, eyes && map
               && (gl3_xr_eye_screens(video_info) & (1u << s)));
         continue;
      }
      if (gl_openxr_slot_refused(xr, s) == plan->dims)
         continue;
      if (s == VIDEO_XR_MENU_SLOT)
      {
         if (!ui_dims)
            continue;
      }
      else if (     !new_frame && !again && gl->xr.shown[s].published
               && gl3_xr_same(gl, s))
         continue;
      if (!gl_openxr_slot_target(xr, s, plan->dims, plan->layers, tex))
         continue;
      if (s == VIDEO_XR_MENU_SLOT)
         gl3_xr_copy_ui(gl, s, tex[0], ui_dims);
      else
      {
         /* The frames its image missed left its chains where an older
          * one had them: a repeat that shows it runs them again, from
          * the frame kept. */
         gl3_xr_draw_screen(gl, s, tex, chains, frame_chain, frame_tex,
               video_info, new_frame || again);
         gl->xr.stale &= ~(1u << s);
      }
      gl_openxr_slot_publish(xr, s, &gl->xr.set, NULL);
      gl3_xr_keep(gl, s);
   }
   /* A repeat draws the eyes only for a projection not shown yet, with
    * the poses that drew them. The eyes' screen is a quad again: the
    * projection goes once it shows, never before. A repeat may be a
    * video-thread redraw, which names no eyes. */
   if (eyes && (new_frame || !gl->xr.proj_shown))
      gl3_xr_draw_projection(gl, video_info);
   else if (gl->xr.proj_shown && !eyes && !video_info->frame_repeat)
   {
      gl_openxr_slot_forget(xr, OPENXR_PROJECTION_SLOT);
      gl->xr.proj_shown = false;
   }

   /* An attachment held would keep a replaced texture alive. */
   glBindFramebuffer(GL_FRAMEBUFFER, gl->xr.fbo);
   glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, 0, 0);
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)fbo);
   glViewport(vp[0], vp[1], vp[2], vp[3]);
   if (scissor)
      glEnable(GL_SCISSOR_TEST);
   if (blend)
      glEnable(GL_BLEND);
   else
      glDisable(GL_BLEND);
   gl->views.image_drawn = image_drawn;
}

/* While the headset paces the core, the window presents without
 * waiting, and each core frame waits for the headset instead. */
static void gl3_xr_pace_setup(gl3_t *gl, const video_frame_info_t *video_info)
{
   gl_openxr_t *xr = gl->xr.host;
   bool paced      = xr && video_info->headset_interval;
   if (xr)
   {
      gl_openxr_set_pacing(xr, video_info->headset_interval);
      gl_openxr_request_rate(xr, video_info->headset_request_hz);
   }
   if (paced == gl->xr.paced)
      return;
   gl->xr.paced = paced;
   if (gl->ctx_driver->swap_interval)
      gl->ctx_driver->swap_interval(gl->ctx_data,
            paced ? 0 : gl->xr.window_interval);
   gl->present_vsynced = !paced && gl->xr.window_interval != 0;
   RARCH_LOG("[GLCore] Headset pacing %s.\n", paced
         ? "on: the window presents without waiting" : "off");
}

/* A recenter request since the last frame, and where the screens are
 * kept, go to the headset's frame. */
static void gl3_xr_recenter(gl3_t *gl, const video_frame_info_t *video_info)
{
   if (!gl->xr.host)
      return;
   if (     gl->xr.recenter_seen
         && gl->xr.recenter != video_info->headset_recenter)
      gl_openxr_request_recenter(gl->xr.host);
   gl->xr.recenter      = video_info->headset_recenter;
   gl->xr.recenter_seen = true;
   gl_openxr_set_placement(gl->xr.host, video_info->headset_placement);
}

/* Whether the headset shows this frame: a session it can see, its pixel
 * density measured, and no HDR output. */
static bool gl3_xr_ready(gl3_t *gl)
{
   unsigned s;
   gl_openxr_t *xr = gl->xr.host;
   if (     !xr
         || !gl_openxr_should_draw(xr)
         || gl_openxr_pixels_per_radian(xr) <= 0.0f)
      return false;
   if (gl3_views_allowed(gl))
      return true;
   if (     (gl->scrgb.active || gl->video_info.source_hdr10)
         && !gl->xr.hdr_warned)
   {
      RARCH_WARN("[OpenXR] The headset shows nothing while HDR output is on.\n");
      gl->xr.hdr_warned = true;
   }
   /* Nothing, rather than its last frame. */
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      gl3_xr_forget(gl, s, false);
   if (gl->xr.proj_shown)
      gl_openxr_slot_forget(xr, OPENXR_PROJECTION_SLOT);
   gl->xr.proj_shown = false;
   return false;
}

/* Headset output from a context in the window's share group, when the
 * setting is on and the context driver makes one; the window as ever
 * otherwise. The window's context is current. */
static void gl3_xr_start(gl3_t *gl)
{
   settings_t *settings = config_get_ptr();
   if (!settings->bools.video_openxr_enable)
      return;
   if (!(gl->xr.host = gl_openxr_new(gl->ctx_driver, gl->ctx_data)))
      return;
   if (!gl_openxr_start(gl->xr.host))
   {
      gl_openxr_free(gl->xr.host);
      gl->xr.host = NULL;
      return;
   }
   gl_openxr_set_hidden(gl->xr.host, !gl3_views_allowed(gl));
   /* The presets loaded before the host have no headset chains yet. */
   gl3_views_build_chains(gl);
}

/* Before the core's context and the window's: the XR thread stops and
 * its context goes. The window's context is current. */
static void gl3_xr_free(gl3_t *gl)
{
   if (gl->xr.fbo)
      glDeleteFramebuffers(1, &gl->xr.fbo);
   if (gl->xr.samplers[0])
      glDeleteSamplers(2, gl->xr.samplers);
   gl->xr.samplers[0] = gl->xr.samplers[1] = 0;
   gl->xr.fbo         = 0;
   gl->xr.proj_shown  = false;
   gl_openxr_free(gl->xr.host);
   gl->xr.host = NULL;
   memset(gl->xr.shown, 0, sizeof(gl->xr.shown));
}
#endif /* HAVE_GL3_XR */

#if defined(HAVE_MENU) && defined(HAVE_SLANG)
static void gl3_game_preview(void *data, void *chain,
      unsigned video_dims, unsigned pos, unsigned dims)
{
   gl3_t *gl = (gl3_t*)data;
   struct gl3_viewport vp = gl->filter_chain_vp;
   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   vp.pos = VIDEO_POS_PACK(VIDEO_POS_X(pos), VIDEO_SCALE_H(video_dims)
         - VIDEO_POS_Y(pos) - VIDEO_SCALE_H(dims));
   vp.dims = dims;
   gl3_filter_chain_build_viewport_pass_again((gl3_filter_chain_t*)chain, &vp,
         (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT)
         ? gl->mvp->data : gl->mvp_yflip.data);
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   if (gl->ui_blend) glEnable(GL_BLEND);
   if (gl->ui_scissor) glEnable(GL_SCISSOR_TEST);
}
#endif

#if defined(HAVE_MENU) && defined(HAVE_SLANG)
static void gl3_quick_preview(gl3_t *gl, bool enabled)
{
   if (!menu_quick_shader_preview_changed(&gl->preview_path,
            enabled ? "slangp" : NULL))
      return;
   if (gl->preview_chain)
      gl3_filter_chain_free(gl->preview_chain);
   gl->preview_chain = NULL;
   if (!gl->preview_path || video_shader_preview_start(gl->preview_path))
      return;

   gl->preview_chain = gl3_filter_chain_create_from_preset(gl->preview_path,
         gl->video_info.smooth ? GLSLANG_FILTER_CHAIN_LINEAR :
         GLSLANG_FILTER_CHAIN_NEAREST, false, false, false, NULL, NULL);
   if (gl->preview_chain && !video_shader_check_hdr_output(
            gl3_filter_chain_get_preset(gl->preview_chain), 0))
   {
      gl3_filter_chain_free(gl->preview_chain);
      gl->preview_chain = NULL;
   }
   menu_quick_shader_preview_set_active(gl->preview_chain != NULL);
}
#endif

static bool gl3_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count,
      unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   unsigned frame_width = VIDEO_SCALE_W(dims);
   unsigned frame_height = VIDEO_SCALE_H(dims);
   struct gl3_filter_chain_texture texture;
   struct gl3_streamed_texture *streamed   = NULL;
   bool kept                               = false;
#ifdef HAVE_SLANG
   gl3_filter_chain_t *filter_chain        = NULL;
   gl3_filter_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
   gl3_filter_chain_t **setup_chains       = NULL;
   unsigned num_setup_chains               = 0;
   unsigned c;
   bool views                              = false;
   bool views_blend                        = false;
   unsigned views_direct                   = 0;
   bool views_in_place                     = false;
   bool views_held                         = false;
   unsigned views_placed                   = 0;
   unsigned views_images_placed            = 0;
   unsigned views_images_wanted            = 0;
   unsigned views_imaged                   = 0;
   gl3_filter_chain_t *image_chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t image_rects[RETRO_VIDEO_SCREENS_MAX];
   bool views_ui                           = false;
   bool views_ui_menu                      = false;
   bool views_compose_retry                = false;
   unsigned ui_layer_dims                  = 0;
   /* A software frame a preset may draw as views, written once they are
    * known: straight into each view's texture if they need copies */
   const void *views_sw                    = NULL;
#endif
#ifdef HAVE_GL3_XR
   gl3_filter_chain_t *xr_chains[RETRO_VIDEO_VIEWS_MAX];
   gl3_filter_chain_t *xr_frame            = NULL;
   gl3_filter_chain_t *xr_frame_shrink     = NULL;
   bool xr_draw                            = false;
   bool xr_map                             = false;
   bool xr_eyes                            = false;
   unsigned xr_views                       = 0;
   unsigned xr_frame_dims                  = 0;
   unsigned xr_ui_dims                     = 0;
#endif
#if defined(HAVE_SLANG) || defined(HAVE_OVERLAY)
   bool views_per_eye                      = false;
#endif
   /* UI layers drawn in another window, VIDEO_WINDOW_UI_BIT()s */
   unsigned window_ui_away                 = 0;
#ifdef GL3_WINDOWS
   bool window_ui_main                     = false;
#endif
   bool menu_here;
   bool notes_here;
#ifdef HAVE_OVERLAY
   bool overlay_away;
#endif
   gl3_t *gl                               = (gl3_t*)data;
   unsigned width                          = VIDEO_SCALE_W(video_info->dims);
   unsigned height                         = VIDEO_SCALE_H(video_info->dims);
   struct font_params *osd_params          = (struct font_params*)
      &video_info->osd_stat_params;
   const char *stat_text                   = video_info->stat_text;
   bool statistics_show                    = video_info->statistics_show;
#if 0
   bool msg_bgcolor_enable                 = video_info->msg_bgcolor_enable;
#endif
   int bfi_light_frames;
   unsigned i;
   unsigned n;
   unsigned hard_sync_frames               = video_info->hard_sync_frames;
   bool input_driver_nonblock_state        = video_info->input_driver_nonblock_state;
#ifdef HAVE_MENU
   bool menu_is_alive                      = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active                     = video_info->widgets_active;
#endif
   bool hard_sync                          = video_info->hard_sync;
#ifdef HAVE_OVERLAY
   bool overlay_behind_menu                = video_info->overlay_behind_menu;
#endif
   bool movie_frame                        = false;

   if (!gl)
      return false;

#ifdef HAVE_GL_PLANAR
   movie_frame  = gl3_movie_prepare(gl, &frame, &dims);
   frame_width  = VIDEO_SCALE_W(dims);
   frame_height = VIDEO_SCALE_H(dims);
#endif

   /* One a frame without the ring's hand-over left behind */
   if (gl->hw_ring_done_sync)
   {
      glDeleteSync((GLsync)gl->hw_ring_done_sync);
      gl->hw_ring_done_sync = NULL;
   }

   /* Travels with the frame, for set_texture_frame() to read rather
    * than the setting the menu writes */
   gl->frame_menu_linear_filter = video_info->menu_linear_filter;

#ifdef HAVE_GL3_XR
   gl3_xr_recenter(gl, video_info);
   xr_draw = gl3_xr_ready(gl);
   gl3_xr_pace_setup(gl, video_info);
   memset(xr_chains, 0, sizeof(xr_chains));
   /* Views kept across a reinit drew only the frame a repeat shows. */
   if (gl->xr.host)
   {
      if ((frame || movie_frame) && !video_info->frame_repeat)
         gl_openxr_new_frame(gl->xr.host);
      else
         gl_openxr_place_kept(gl->xr.host);
   }
   xr_eyes = xr_draw && gl3_xr_eye_screens(video_info)
      && gl3_xr_projection_ok(gl,
            (frame || movie_frame) && !video_info->frame_repeat,
            frame || movie_frame);
#endif

   /* These travel with the frame, so this thread does not read what the
    * main thread writes: the scRGB encode below and gl3_encode_pq_to_sdr()
    * read the latched copies. */
   gl->scrgb.menu_nits        = video_info->hdr_menu_nits;
   gl->scrgb.paper_white_nits = video_info->hdr_paper_white_nits;
   gl->scrgb.expand_gamut     = video_info->hdr_expand_gamut;
   gl->scrgb.content_hdr_mode = gl->video_info.source_fp16 ? 2 :
      (gl->video_info.source_hdr10 ? 1 : 0);
#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
   gl->media_shader_enabled = video_info->shader_active;
   gl->media_shader_frame = frame_count;
#endif
#ifdef HAVE_SLANG
   if (video_info->shader_active && gl->filter_chain)
   {
      int mode = video_shader_get_hdr_mode(
            gl3_filter_chain_get_preset(gl->filter_chain));
      if (mode >= 0)
         gl->scrgb.content_hdr_mode = (unsigned)mode;
   }
#endif


   /* Whether to read frames back travels with the frame, so this thread
    * does not read the recording state the main thread writes. */
#ifdef HAVE_RECORD_PYROWAVE_GL
   if (video_info->recording_pyrowave_receive) frame = NULL;
#endif
   if (video_info->gpu_recording)
      gl->flags |=  GL3_FLAG_GPU_RECORDING;
   else
      gl->flags &= ~GL3_FLAG_GPU_RECORDING;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
#if defined(HAVE_MENU) && defined(HAVE_SLANG)
   if (!video_driver_thread_wrapper_active())
      gl3_quick_preview(gl, menu_is_alive && video_info->shader_active &&
            !video_info->views.num_views && !gl->scrgb.active &&
            !gl->chain.active && !(gl->flags & GL3_FLAG_HW_RENDER_ENABLE));
#endif
   glBindVertexArray(gl->vao);
#ifdef HAVE_GL_MENU_BLOOM
   /* Before the frame draws into any framebuffer of its own */
   gfx_display_bloom_prepass(gl, video_info->frame_time);
#endif

   if (gl->chain.active)
      gl->chain.shader->use(gl, gl->chain.shader_data, 1, true);

#if TARGET_OS_IPHONE
   /* Apparently the viewport is lost each frame, thanks Apple. */
   gl3_set_viewport(gl, VIDEO_SCALE_PACK(width, height), false, true);
#endif

   /* The cached frame redrawn: already in the streamed texture it was
    * uploaded to. Not under the GLSL chain, whose history is the ring
    * of streamed textures itself. */
   kept = !gl->chain.active
      && !video_info->views.num_views
      && !(gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
      && video_frame_held_is(&gl->frame_held, frame, dims, pitch,
            video_info);
   if (frame && !kept)
      gl->textures_index = (gl->textures_index + 1)
         & (GL_CORE_NUM_TEXTURES - 1);

   /* Render to texture in first pass. */
   if (gl->chain.active && gl->chain.num_fbo_passes != 0)
   {
      gl3_renderchain_recompute_pass_sizes(gl,
            frame_width, frame_height,
            VIDEO_SCALE_W(gl->out_vp_dims), VIDEO_SCALE_H(gl->out_vp_dims));

      gl3_renderchain_start_render(gl);
   }

   streamed = &gl->textures[gl->textures_index];
   if (frame && !kept)
   {
      gl->frame_held.held_src = NULL;
      if (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
      {
         streamed->dims     = dims;
      }
      else
      {
         bool write = true;
#ifdef HAVE_SLANG
         if (     video_info->views.num_views && video_info->shader_active
               && !gl->chain.active
               && gl->filter_chain
               && gl->filter_chain != gl->filter_chain_default)
         {
            views_sw = frame;
            write    = false;
         }
#endif
         gl3_update_cpu_texture(gl, streamed, frame, dims, pitch, write);
         if (write && !gl->chain.active)
            video_frame_held_set(&gl->frame_held, frame, dims, pitch,
                  video_info);
      }
   }

   if (gl->flags & GL3_FLAG_SHOULD_RESIZE)
   {
      if (gl->ctx_driver->set_resize)
         gl->ctx_driver->set_resize(gl->ctx_data, video_info->dims);
      gl->flags            &= ~GL3_FLAG_SHOULD_RESIZE;

      if (gl->chain.active && gl->chain.num_fbo_passes != 0)
      {
         /* On resize, we might have to recreate our FBOs
          * due to "Viewport" scale, and set a new viewport. */

         /* Check if we have to recreate our FBO textures. */
         for (i = 0; i < gl->chain.num_fbo_passes; i++)
         {
            struct video_fbo_rect *fbo_rect = &gl->chain.fbo_rect[i];
            if (fbo_rect)
            {
               unsigned img_width   = VIDEO_SCALE_W(fbo_rect->max_img_dims);
               unsigned img_height  = VIDEO_SCALE_H(fbo_rect->max_img_dims);

               if (     (img_width  > VIDEO_SCALE_W(fbo_rect->dims))
                     || (img_height > VIDEO_SCALE_H(fbo_rect->dims)))
               {
                  /* Check proactively since we might suddenly
                   * get sizes of tex_w width or tex_h height. */
                  unsigned max                    = img_width > img_height ? img_width : img_height;
                  unsigned pow2_size              = next_pow2(max);
                  bool update_feedback            = gl->chain.fbo_feedback && i == gl->chain.fbo_feedback_pass;

                  fbo_rect->dims                  = VIDEO_SCALE_PACK(
                        pow2_size, pow2_size);

                  gl3_recreate_fbo(fbo_rect, gl->chain.fbo[i], &gl->chain.fbo_texture[i]);

                  /* Update feedback texture in-place so we avoid having to
                   * juggle two different fbo_rect structs since they get updated here. */
                  if (update_feedback)
                  {
                     if (gl3_recreate_fbo(fbo_rect, gl->chain.fbo_feedback,
                              &gl->chain.fbo_feedback_texture))
                     {
                        /* Make sure the feedback textures are cleared
                         * so we don't feedback noise. */
                        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                        glClear(GL_COLOR_BUFFER_BIT);
                     }
                  }

                  RARCH_LOG("[GLCore] Recreating FBO texture #%d: %ux%u.\n",
                        i, VIDEO_SCALE_W(fbo_rect->dims),
                        VIDEO_SCALE_H(fbo_rect->dims));
               }
            }
         }

         /* Go back to what we're supposed to do,
          * render to FBO #0. */
         gl3_renderchain_start_render(gl);
      }
      else
         gl3_set_viewport(gl, VIDEO_SCALE_PACK(width, height), false, true);
   }

   /* Can be NULL for frame dupe / NULL render. */
   if (frame && gl->chain.active)
   {
      if (!(gl->flags & GL3_FLAG_HW_RENDER_ENABLE))
         gl3_update_input_size(gl, frame_width, frame_height);
   }

   texture.image            = 0;
   texture.dims             = streamed->dims;
   texture.padded_dims      = 0;
   texture.origin           = 0;
   texture.format           = 0;

   if (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
   {
      texture.image         = gl->hw_render_texture;
      texture.format        = gl->video_info.source_fp16 ? GL_RGBA16F
         : (gl->video_info.source_hdr10 ? GL_RGB10_A2 : GL_RGBA8);
      texture.padded_dims   = gl->hw_render_max_dims;

      if (!VIDEO_SCALE_W(texture.dims))
         VIDEO_SCALE_PUT_W(texture.dims, 1);
      if (!VIDEO_SCALE_H(texture.dims))
         VIDEO_SCALE_PUT_H(texture.dims, 1);

      /* Scissor is global context state, so a core that returns
       * with the test still enabled clips every frontend draw that
       * follows - the filter chain's final pass, the menu and the
       * widgets - to the core's last scissor rectangle. Reset here
       * rather than in the chain.active block below, which the
       * slang filter chain path never enters. */
      glDisable(GL_SCISSOR_TEST);
      /* Without a shared context the core draws in this one */
      if (!(gl->flags & GL3_FLAG_USE_SHARED_CONTEXT))
         gl3_core_write_state_reset();
   }
   else
   {
      texture.image         = streamed->tex;
      texture.format        = gl3_streamed_format(gl);
      texture.padded_dims   = streamed->dims;
   }
#ifdef HAVE_GL_PLANAR
   if (gl->movie_texture)
   {
      texture.image         = gl_media_pool_resolve(gl->media_pool, gl->movie_texture);
      texture.dims          = gl->movie_dims;
      texture.padded_dims   = gl->movie_dims;
      texture.format        = gl3_fp16_is(texture.image) ? GL_RGBA16F : GL_RGBA8;
   }
#endif

#ifdef HAVE_RECORD_PYROWAVE_GL
   if (video_info->recording_pyrowave_receive)
   {
      unsigned receiver_dims = 0;
      unsigned receiver_texture = record_pyrowave_receiver_gl_frame(video_info->recording_gpu, &receiver_dims,
            video_info->recording_gpu_capture && !(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK), video_info);
      if (receiver_texture)
      {
         texture.image = receiver_texture; texture.dims = receiver_dims;
         texture.padded_dims = receiver_dims; texture.format = GL_RGBA32F;
      }
   }
#endif
#ifdef HAVE_GL3_XR
   /* Each view the headset shows has a chain of its own there. */
   if (xr_draw && video_info->views.num_views)
   {
      unsigned s, l;
      xr_map = true;
      gl3_xr_plan(gl, video_info, true, xr_eyes, 0, 0, 0);
      video_xr_placed(&gl->xr.set, &gl->xr.placed, &gl->xr.images_placed);
      gl3_xr_own_take(gl, &video_info->views);
      gl->xr.chained = gl3_vv_xr_chained(&video_info->views, &gl->xr.own,
            !gl3_xr_stock(gl, video_info), video_info->shader_active);
      for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      {
         video_views_rect_t root_cut;
         unsigned root_dims = gl->xr.set.slots[s].dims;
         unsigned root_rot  = gl->xr.set.slots[s].stack
            ? gl->xr.set.slots[s].turn : gl->rotation_raw;
         if (     gl->xr.set.slots[s].stack
               && video_xr_rect_px(&gl->xr.set.slots[s].rect, root_dims,
                  &root_cut))
            root_dims = root_cut.dims;
         for (l = 0; l < gl->xr.set.slots[s].layers; l++)
         {
            int v = gl->xr.set.slots[s].view[l];
            const struct retro_video_view *rv;
            if (v < 0 || gl->xr.set.slots[s].blank)
               continue;
            /* A view larger than its image is shrunk smoothly. */
            rv = &video_info->views.views[v];
            if (!(xr_chains[v] = gl3_xr_chain(gl, video_info, v,
                        video_xr_shrinks(root_dims,
                           VIDEO_SCALE_PACK(rv->width, rv->height),
                           root_rot))))
               xr_map = false;
         }
      }
      for (i = 0; i < gl->xr.set.num_insets; i++)
      {
         video_views_rect_t cut;
         const video_xr_inset_t *in = &gl->xr.set.insets[i];
         if (     in->blank
               || !video_xr_inset_px(in, gl->xr.set.slots[in->slot].dims,
                  &cut))
            continue;
         for (l = 0; l < gl->xr.set.slots[in->slot].layers; l++)
         {
            int v = in->view[l];
            const struct retro_video_view *rv;
            if (v < 0)
               continue;
            rv = &video_info->views.views[v];
            if (!(xr_chains[v] = gl3_xr_chain(gl, video_info, v,
                        video_xr_shrinks(cut.dims,
                           VIDEO_SCALE_PACK(rv->width, rv->height),
                           in->layer ? in->turn : gl->rotation_raw))))
               xr_map = false;
         }
      }
   }
   else
   {
      /* A headset showing no screens holds none of their chains */
      if (xr_draw)
      {
         gl->xr.placed        = 0;
         gl->xr.images_placed = 0;
      }
      gl->xr.chained = 0;
   }
   /* The headset's views and its tracked eyes come from the same
    * copies. */
   if (xr_map)
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (xr_chains[i])
            xr_views |= 1u << i;
   if (xr_eyes)
      xr_views |= gl3_xr_eye_views(video_info);
#endif
#ifdef GL3_WINDOWS
   /* Not from the BFI light dupes */
   if (     (video_info->windows || gl->windows.held.live
            || gl->windows.held.failed || gl->windows.held.closed
            || (gl->windows.held.closed_screens
               && !video_info->windows_suppressed))
         && !(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK))
      gl3_windows_prepare(gl, video_info);
   window_ui_away = gl3_window_ui_prepare(gl, video_info, msg,
         &window_ui_main);
#endif
   menu_here    = !(window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   notes_here   = !(window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS));
#ifdef HAVE_OVERLAY
   overlay_away = (window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY)) ? true : false;
#endif
#ifdef HAVE_SLANG
   if (     gl->views.compose_failed
         && gl->views.compose_output_dims != video_info->dims)
   {
      gl3_views_compose_reset(gl);
      gl3_publish_flags(gl);
   }
pick_views:
   if (video_info->views.stack.count && !gl3_views_blends_ready(gl))
      video_driver_views_without_blends(video_info, video_info->dims);
   views_placed        = gl3_views_placed(video_info);
   views_images_placed = gl3_views_images_placed(video_info);
   /* Retires are never refused here: no failed image chain is held */
   gl3_vv_own_take(gl, &gl->views.own, &gl->views.chains, &video_info->views,
         views_placed, views_images_placed);
   views_compose_retry = false;
   views = gl3_views_setup(gl, video_info, frame, &texture,
         video_info->dims, &views_blend, &views_direct, &views_in_place,
         view_chains, view_rects, &view_picks,
#ifdef HAVE_GL3_XR
         xr_views, xr_draw && xr_map,
#else
         0, false,
#endif
         &views_sw, pitch, &views_held, &views_compose_retry);
   if (views_compose_retry)
      goto pick_views;
   if (views)
   {
      views_imaged = gl3_vv_imaged(&video_info->views_layout,
            &video_info->views,
            views_blend || !video_info->views_layout.offscreen,
            views_blend ? video_info->views_layout.canvas_dims
                        : video_info->dims,
            &view_picks, image_chains, image_rects);
#ifdef GL3_WINDOWS
      views_imaged |= gl3_windows_imaged(gl, video_info, views_imaged,
            image_chains, image_rects);
#endif
   }
   views_images_wanted = (views ? view_picks.images_wanted : 0)
      | gl3_views_windows_images_wanted(gl, video_info);
   gl3_views_own_settle(gl, &video_info->views,
         (views ? view_picks.wanted : 0)
         | gl3_views_windows_wanted(gl, video_info), views_placed,
         views_images_wanted, views_images_placed);
   {
      bool image_built = views && gl3_vv_image_build(gl, &gl->views.own,
            &gl->views.chains, &video_info->views, views_images_wanted,
            false);
#ifdef HAVE_GL3_XR
      /* One a frame, the window's first */
      if (     !image_built && gl->xr.host
            && !gl3_xr_stock(gl, video_info))
         gl3_vv_image_build(gl, &gl->views.own, &gl->xr.own,
               &video_info->views, gl->xr.images_placed
               & video_info->views.image & ~video_info->views.unshaded,
               true);
#else
      (void)image_built;
#endif
   }
   /* Views that would have been copied have theirs written straight
    * in; drawn any other way the frame is written now. */
   if (views_sw && !(views && !views_direct && !views_in_place))
   {
      glBindTexture(GL_TEXTURE_2D, streamed->tex);
      gl3_write_cpu_texture(gl, views_sw, frame_width, frame_height, pitch);
   }
   /* gl->vp is the whole window while views draw. */
   if (views != gl->views.active)
   {
      gl->views.active = views;
      gl3_set_viewport(gl, video_info->dims, false, true);
   }
   /* With no map: whether one would be drawn whole. A repeat before its
    * views were copied keeps the last answer. */
   if (     !views_held
         && !video_views_chains_behind(&gl->views.chains, &video_info->views))
      retro_atomic_store_release_int(&gl->views.fallback,
            (video_info->views.num_views ? !views
             : gl3_views_whole(gl, video_info)) ? 1 : 0);
#endif
#ifdef HAVE_GL3_XR
   /* A view only the headset shows waits for a real frame, rather than
    * one eye drawing from nothing. */
   if (views && xr_map && !(frame || movie_frame))
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (xr_chains[i] && !(gl->views.copied & (1u << i)))
            xr_draw = false;
   /* Without the window's views the headset shows the whole frame, and
    * without the screens' map the eyes are in the whole frame. */
   xr_map  = xr_map && views;
   xr_eyes = xr_eyes && views && xr_map;
   if (xr_draw && !xr_map)
   {
      memset(xr_chains, 0, sizeof(xr_chains));
      if (!(xr_frame = gl3_xr_chain(gl, video_info, -1, false)))
         xr_draw = false;
      /* Whether the frame is larger than its image is known once
       * gl3_xr_draw() plans it, so the shrinking form is set up too. */
      else if (gl3_xr_stock(gl, video_info))
         xr_frame_shrink = gl3_xr_shrink_chain(gl, -1);
   }
   if (xr_draw)
   {
      float aspect = video_driver_get_core_aspect();
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (xr_chains[i])
            gl3_xr_chain_frame(xr_chains[i], video_info, frame_count,
                  (float)video_views_aspect(&video_info->views.views[i]),
                  gl->rotation_raw);
      if (xr_frame)
         gl3_xr_chain_frame(xr_frame, video_info, frame_count, aspect,
               gl->rotation_raw);
      if (xr_frame_shrink)
         gl3_xr_chain_frame(xr_frame_shrink, video_info, frame_count,
               aspect, gl->rotation_raw);
      /* A picture is never turned, and sees its own aspect */
      for (i = 0; xr_map && i < RETRO_VIDEO_SCREENS_MAX; i++)
         if (     (gl->xr.chained & video_info->views.image & (1u << i))
               && (gl->xr.images_placed & (1u << i)))
            gl3_xr_chain_frame((gl3_filter_chain_t*)gl->xr.own.image[i],
                  video_info, frame_count,
                  video_info->views.image_aspect[i], 0);
   }
#endif

   /* No point regenerating mipmaps
    * if there are no new frames. */
   if ((frame || movie_frame) && gl->chain.active && gl->chain.mipmap_active)
   {
      glBindTexture(GL_TEXTURE_2D, texture.image);
      glGenerateMipmap(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, 0);
   }

   if (gl->chain.active)
   {
      video_shader_ctx_params_t params;
      struct video_tex_info feedback_info;

      gl3_update_input_size(gl, frame_width, frame_height);

      /* Have to reset rendering state which libretro core
       * could easily have overridden. */
      if (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
      {
         if (gl->chain.num_fbo_passes == 0)
         {
            glBindFramebuffer(GL_FRAMEBUFFER,
                  gl3_frame_target_fbo(gl, video_info->dims));
            gl3_set_viewport(gl, VIDEO_SCALE_PACK(width, height), false, true);
         }

         glDisable(GL_DEPTH_TEST);
         glDisable(GL_CULL_FACE);
         glDisable(GL_DITHER);
         glDisable(GL_STENCIL_TEST);
         glDisable(GL_BLEND);
         gl3_blend_alpha(gl);
         glBlendEquation(GL_FUNC_ADD);
      }

      gl->chain.tex_info.tex           = texture.image;
      gl->chain.tex_info.input_size[0] = frame_width;
      gl->chain.tex_info.input_size[1] = frame_height;
      gl->chain.tex_info.tex_size[0]   = RARCH_SCALE_BASE * gl->video_info.input_scale;
      gl->chain.tex_info.tex_size[1]   = RARCH_SCALE_BASE * gl->video_info.input_scale;
#ifdef HAVE_GL_PLANAR
      /* The movie's texture is its own size */
      if (gl->movie_texture)
      {
         gl->chain.tex_info.tex_size[0] = frame_width;
         gl->chain.tex_info.tex_size[1] = frame_height;
         GL3_SET_TEXTURE_COORDS(gl->chain.tex_info.coord, 1.0f, 1.0f);
      }
#endif

      feedback_info                    = gl->chain.tex_info;

      if (gl->chain.fbo_feedback)
      {
         const struct video_fbo_rect
            *rect                      = &gl->chain.fbo_rect[gl->chain.fbo_feedback_pass];
         GLfloat xamt                  = (GLfloat)VIDEO_SCALE_W(rect->img_dims)
               / VIDEO_SCALE_W(rect->dims);
         GLfloat yamt                  = (GLfloat)VIDEO_SCALE_H(rect->img_dims)
               / VIDEO_SCALE_H(rect->dims);

         feedback_info.tex             = gl->chain.fbo_feedback_texture;
         feedback_info.input_size[0]   = VIDEO_SCALE_W(rect->img_dims);
         feedback_info.input_size[1]   = VIDEO_SCALE_H(rect->img_dims);
         feedback_info.tex_size[0]     = VIDEO_SCALE_W(rect->dims);
         feedback_info.tex_size[1]     = VIDEO_SCALE_H(rect->dims);

         GL3_SET_TEXTURE_COORDS(feedback_info.coord, xamt, yamt);
      }

      params.vp_dims       = gl->out_vp_dims;
      params.dims          = dims;
      params.tex_dims      = VIDEO_SCALE_PACK(
            RARCH_SCALE_BASE * gl->video_info.input_scale,
            RARCH_SCALE_BASE * gl->video_info.input_scale);
#ifdef HAVE_GL_PLANAR
      if (gl->movie_texture)
         params.tex_dims   = gl->movie_dims;
#endif
      params.out_dims      = gl->vp.dims;
      params.frame_counter = (unsigned int)frame_count;
      params.swap_counter  = (unsigned int)video_info->swap_count;
      params.info          = &gl->chain.tex_info;
      params.prev_info     = gl->chain.prev_info;
      params.feedback_info = &feedback_info;
      params.fbo_info      = NULL;
      params.fbo_info_cnt  = 0;

      /* The preset's first pass draws the frame, whatever the menu or
       * the last frame's passes left bound, as gl2 does. It reads it on
       * unit 0, and slang leaves another one active. */
      gl->chain.shader->use(gl, gl->chain.shader_data, 1, true);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, texture.image);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);

      gl->chain.shader->set_params(&params, gl->chain.shader_data);

      gl->chain.coords.vertices = 4;

      gl->chain.shader->set_coords(gl->chain.shader_data, &gl->chain.coords);
      gl->chain.shader->set_mvp(gl->chain.shader_data, gl->mvp);

      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

      if (gl->chain.num_fbo_passes != 0)
         gl3_renderchain_render(gl, frame_count, &gl->chain.tex_info, &feedback_info);

      memmove(gl->chain.prev_info + 1, gl->chain.prev_info, sizeof(*gl->chain.prev_info) * (gl->chain.num_prev_textures - 1));
      memcpy(&gl->chain.prev_info[0], &gl->chain.tex_info, sizeof(gl->chain.tex_info));

      /* Implement feedback by swapping out FBO/textures
       * for FBO pass #N and feedbacks. */
      if (gl->chain.fbo_feedback)
      {
         GLuint tmp_fbo                 = gl->chain.fbo_feedback;
         GLuint tmp_tex                 = gl->chain.fbo_feedback_texture;
         gl->chain.fbo_feedback         = gl->chain.fbo[gl->chain.fbo_feedback_pass];
         gl->chain.fbo_feedback_texture = gl->chain.fbo_texture[gl->chain.fbo_feedback_pass];
         gl->chain.fbo[gl->chain.fbo_feedback_pass]         = tmp_fbo;
         gl->chain.fbo_texture[gl->chain.fbo_feedback_pass] = tmp_tex;
      }

      glBindTexture(GL_TEXTURE_2D, 0);
   }
#ifdef HAVE_SLANG
   else
   {
      /* Fast toggle shader filter chain logic */
      filter_chain = gl->filter_chain;
#ifdef HAVE_MENU
      if (gl->preview_chain)
         filter_chain = gl->preview_chain;
#endif

      if (!video_info->shader_active && gl->filter_chain != gl->filter_chain_default)
      {
         if (!gl->filter_chain_default)
            gl3_init_default_filter_chain(gl);

         if (gl->filter_chain_default)
            filter_chain = gl->filter_chain_default;
         else
            return false;
      }

      if (!filter_chain && gl->filter_chain_default)
         filter_chain = gl->filter_chain_default;

      /* Every chain call below dereferences this. If the preset failed to
       * build and the default chain is missing too, there is nothing to
       * render through, and continuing faults on the first setter rather
       * than reporting a dead frame. */
      if (!filter_chain)
      {
         RARCH_ERR("[GLCore] No filter chain available for this frame.\n");
         return false;
      }

      setup_chains     = views ? view_chains : &filter_chain;
      num_setup_chains = views ? video_info->views.num_views : 1;

      /* past the views, the image screens' chains */
      for (c = 0; c < num_setup_chains + RETRO_VIDEO_SCREENS_MAX; c++)
      {
         int image              = (int)c - (int)num_setup_chains;
         gl3_filter_chain_t *fc = (image < 0) ? setup_chains[c]
            : (views_imaged & (1u << image)) ? image_chains[image] : NULL;
         if (!fc)
            continue;
         gl3_filter_chain_set_frame_count(fc, frame_count);
         gl3_filter_chain_set_swap_count(fc,
               video_info->swap_count);
#ifdef HAVE_REWIND
         gl3_filter_chain_set_frame_direction(fc, state_manager_frame_is_reversed() ? -1 : 1);
#else
         gl3_filter_chain_set_frame_direction(fc, 1);
#endif
         gl3_filter_chain_set_frame_time_delta(fc, (uint32_t)video_driver_get_frame_time_delta_usec());

         gl3_filter_chain_set_original_fps(fc, video_driver_get_original_fps());
         gl3_filter_chain_set_source_hdr(fc, gl->video_info.source_hdr10 ? 1 : 0);
         gl3_filter_chain_set_passthrough(fc,
               gl->scrgb.active && gl->scrgb.content_hdr_mode != 0);
         gl3_filter_chain_set_hdr_parameters(fc,
               gl->scrgb.active ? (gl->scrgb.pq_out ? 1 : 2) : 0,
               gl->scrgb.active ? gl->scrgb.paper_white_nits : 0.0f,
               gl->scrgb.active ? gl->scrgb.expand_gamut : 0,
               gl->scrgb.active ? video_info->hdr_max_nits : 0.0f);

         {
            uint32_t layout_turn  = views ? video_info->views_layout.turn : 0;
            uint32_t rot;
            /* A view's chain sees that view's display aspect, a
             * picture's its own. */
            float core_aspect     = (image >= 0)
               ? video_info->views.image_aspect[image]
               : views
               ? (float)video_views_aspect(&video_info->views.views[c])
               : video_driver_get_core_aspect();
            float core_aspect_rot = core_aspect;

#ifdef GL3_WINDOWS
            if (views)
               layout_turn = (image >= 0)
                  ? gl3_windows_image_turn(gl, (unsigned)image, layout_turn)
                  : gl3_windows_view_turn(gl, c, layout_turn);
#endif
            rot = (image < 0)
               ? ((gl->rotation_raw + layout_turn) & 3u)
               : (layout_turn & 3u);

            gl3_filter_chain_set_rotation(fc, rot);

            gl3_filter_chain_set_core_aspect(fc, core_aspect);

            /* OriginalAspectRotated: return 1/aspect for 90 and 270 rotated content */
            if (rot == 1 || rot == 3)
               core_aspect_rot    = 1 / core_aspect_rot;
            gl3_filter_chain_set_core_aspect_rot(fc, core_aspect_rot);
         }

         /* Sub-frame info for multiframe shaders (per real content frame).
            Should always be 1 for non-use of subframes*/
         if (!(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK))
         {
           if (     video_info->black_frame_insertion
                 || video_info->input_driver_nonblock_state
                 || video_info->runloop_is_slowmotion
                 || video_info->runloop_is_paused
                 || (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE))
              gl3_filter_chain_set_shader_subframes(
                 fc, 1);
           else
              gl3_filter_chain_set_shader_subframes(
                 fc, video_info->shader_subframes);

           gl3_filter_chain_set_current_shader_subframe(
                 fc, 1);
         }

#ifdef GL3_ROLLING_SCANLINE_SIMULATION
         if (      (video_info->shader_subframes > 1)
               &&  (video_info->scan_subframes)
               &&  !video_info->black_frame_insertion
               &&  !video_info->input_driver_nonblock_state
               &&  !video_info->runloop_is_slowmotion
               &&  !video_info->runloop_is_paused
               &&  (!(gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE)))
            gl3_filter_chain_set_simulate_scanline(
                  fc, true);
         else
            gl3_filter_chain_set_simulate_scanline(
                  fc, false);
#endif /* GL3_ROLLING_SCANLINE_SIMULATION */
      }

      if (views)
         gl3_views_render(gl, video_info, view_chains, &view_picks,
               view_rects, views_blend, video_info->dims, &texture,
               (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
               && (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT),
               views_direct, views_in_place, image_chains, image_rects,
               views_imaged);
      /* The stock chain would copy a frame out of a larger texture
       * first; it is drawn straight from it instead. */
      else if (   filter_chain == gl->filter_chain_default
               && texture.padded_dims != texture.dims
               && gl3_stock_rect_ready(gl, video_info))
      {
         struct retro_video_view whole;
         whole.x            = 0;
         whole.y            = 0;
         whole.width        = VIDEO_SCALE_W(texture.dims);
         whole.height       = VIDEO_SCALE_H(texture.dims);
         whole.screen       = 0;
         whole.eye          = 0;
         whole.aspect_ratio = 0.0f;
         if (!gl->pipelines.stock_rect_frame_seen)
         {
            gl->pipelines.stock_rect_frame_seen = true;
            RARCH_LOG("[GLCore] Frames drawn straight from the core's "
                  "texture.\n");
         }
         glBindFramebuffer(GL_FRAMEBUFFER,
               gl3_frame_target_fbo(gl, video_info->dims));
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         gl3_stock_rect_draw(gl, &texture, &whole,
               (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
               && (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT),
               &gl->filter_chain_vp, &gl->filter_chain_vp,
               (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT)
               ? gl->mvp->data
               : gl->mvp_yflip.data, gl->video_info.smooth);
         glBindFramebuffer(GL_FRAMEBUFFER, 0);
      }
      else
      {
         gl3_filter_chain_set_input_texture(filter_chain, &texture);
         gl3_filter_chain_build_offscreen_passes(filter_chain,
               &gl->filter_chain_vp);

         glBindFramebuffer(GL_FRAMEBUFFER,
               gl3_frame_target_fbo(gl, video_info->dims));
         glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
         glClear(GL_COLOR_BUFFER_BIT);
         gl3_filter_chain_build_viewport_pass(filter_chain,
               &gl->filter_chain_vp,
               (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT)
               ? gl->mvp->data
               : gl->mvp_yflip.data);
#ifdef HAVE_MENU
         if (gl->preview_chain)
         {
            int split = menu_quick_shader_split(video_info->dims,
                  !(video_info->shader_subframes > 1 && video_info->scan_subframes) &&
                  (!gl->pipelines.stock_rect_tried || gl->pipelines.stock_rect));
            int left = VIDEO_POS_X(gl->filter_chain_vp.pos);
            if (split > 0 && split > left && gl3_stock_rect_ready(gl, video_info))
            {
               struct retro_video_view whole = {0};
               struct gl3_viewport cut = gl->filter_chain_vp;
               whole.width = VIDEO_SCALE_W(texture.dims);
               whole.height = VIDEO_SCALE_H(texture.dims);
               cut.dims = VIDEO_SCALE_PACK(split-left,VIDEO_SCALE_H(cut.dims));
               gl3_stock_rect_draw(gl, &texture, &whole, false,
                     &gl->filter_chain_vp, &cut, gl->mvp_yflip.data,
                     gl->video_info.smooth);
            }
         }
#endif
         gl3_filter_chain_end_frame(filter_chain);
      }
   }
#endif /* HAVE_SLANG */

#ifdef HAVE_GL3_XR
   /* The menu and UI set their own before the headset draws. */
   if (xr_draw)
   {
      memcpy(gl->xr.mvp, (gl->flags & GL3_FLAG_HW_RENDER_BOTTOM_LEFT)
            ? gl->mvp->data : gl->mvp_yflip.data, sizeof(gl->xr.mvp));
      xr_frame_dims = views ? gl->vp.dims : gl->filter_chain_vp.dims;
   }
#endif

   /* Under scRGB output, re-assert the frame target before any UI
    * draws: chain internals (history / feedback / original-history
    * copies in end_frame and the GLSL chain, via
    * gl3_framebuffer_copy) restore FBO 0 when they finish, which is
    * correct for them but would send the menu, overlays, widgets and
    * OSD to the raw FP16 backbuffer -- the end-of-frame encode then
    * replaces the backbuffer with the offscreen, losing the UI (black
    * screen with only the core frame's offscreen content). One
    * re-bind at this choke point keeps the everything-in-one-target
    * invariant without chasing every restore site. No-op in SDR. */
   gl->ui_fbo = 0;
   if (gl->scrgb.active)
   {
      gl->ui_fbo = (GLint)gl3_ui_target_fbo(gl, video_info->dims);
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl->ui_fbo);
   }
   else
   {
      /* Convert the PQ frame to SDR now, straight into the backbuffer,
       * so the UI below draws over a displayable image in its own
       * space - no UI layer, no linear composite, nothing else about
       * the SDR path changes. */
      if (gl3_needs_pq_downconvert(gl))
         gl3_encode_pq_to_sdr(gl, width, height);
      /* Record Game Only: read back before any UI is drawn. Under
       * scRGB the image only lands at the final composite. */
      if (video_info->record_game_only)
         gl3_record_readback(gl, false);
   }

#ifdef HAVE_SLANG
   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, gl3_views_allowed(gl));
   ui_layer_dims = views_per_eye ? video_info->views_layout.ui_dims : 0;
#ifdef HAVE_GL3_XR
   if (!ui_layer_dims && xr_draw)
      ui_layer_dims = video_info->dims;
#endif
   /* A failed size stays latched until the layer changes size. */
   if (frame && !ui_layer_dims)
      gl3_vv_target_drop(gl, &gl->views.ui_target, &gl->views.ui);
   views_ui_menu = menu_here
      && (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE);
#ifdef HAVE_GL3_XR
   /* Edit mode moves the menu's quad: it stays up, empty. */
   if (xr_draw && video_info->headset_editing)
      views_ui_menu = true;
#endif
   views_ui = VIDEO_VIEWS_UI_WANTED(ui_layer_dims,
         views_ui_menu, notes_here ? msg : NULL,
         notes_here && statistics_show,
         notes_here && video_info->widgets_visible)
      && gl3_vv_target_ensure(gl, &gl->views.ui_target, &gl->views.ui,
            ui_layer_dims);
#endif

   /* Touch overlays would straddle both eyes, and stay out of the UI
    * layer a headset shows. */
#ifdef HAVE_OVERLAY
   if (     (gl->flags & GL3_FLAG_OVERLAY_ENABLE) && overlay_behind_menu
         && !views_per_eye && !overlay_away)
      gl3_render_overlay(gl, width, height);
#endif

#ifdef HAVE_SLANG
   if (views_ui)
   {
      gl3_views_ui_begin(gl, video_info, ui_layer_dims);
      width  = VIDEO_SCALE_W(ui_layer_dims);
      height = VIDEO_SCALE_H(ui_layer_dims);
   }
#endif

#if defined(HAVE_MENU)
   if (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE)
   {
      if (menu_here)
      {
         bool post_menu;
#ifdef HAVE_SLANG
         gfx_display_t *disp = disp_get_ptr();
         gfx_game_preview_t preview;
         if (!views && !views_ui && filter_chain && filter_chain != gl->filter_chain_default
               && video_info->shader_active)
         {
            preview.draw   = gl3_game_preview;
            preview.driver = gl;
            preview.chain  = filter_chain;
            preview.dims   = gl->filter_chain_vp.dims;
            disp->game_preview = &preview;
         }
#endif
         post_menu = menu_driver_frame_before_texture(menu_is_alive, video_info);
#ifdef HAVE_SLANG
         disp->game_preview = NULL;
#endif
         if (gl->menu_texture)
            gl3_draw_menu_texture(gl, width, height);
         if (post_menu)
            menu_driver_frame_after_texture(video_info);
      }
   }
   else if (statistics_show && notes_here)
   {
      if (osd_params)
         font_driver_render_msg(gl, stat_text, video_info->stat_text_len,
               (const struct font_params*)osd_params, NULL);
   }
#endif

#ifdef HAVE_OVERLAY
   if (     (gl->flags & GL3_FLAG_OVERLAY_ENABLE) && !overlay_behind_menu
         && !views_per_eye && !overlay_away
#ifdef HAVE_SLANG
         && !views_ui
#endif
         )
      gl3_render_overlay(gl, width, height);
#endif

   if (notes_here)
   {
#ifdef HAVE_GFX_WIDGETS
      if (widgets_active)
         gfx_widgets_frame(video_info);
#endif
      if (msg && *msg)
         font_driver_render_msg(gl, msg, strlen(msg), NULL, NULL);
   }

#ifdef HAVE_SLANG
   if (views_ui)
   {
      gl3_views_ui_end(gl, video_info, !views_per_eye);
      width  = VIDEO_SCALE_W(video_info->dims);
      height = VIDEO_SCALE_H(video_info->dims);
#ifdef HAVE_GL3_XR
      xr_ui_dims = ui_layer_dims;
#endif
   }
#ifdef HAVE_OVERLAY
   if (     (gl->flags & GL3_FLAG_OVERLAY_ENABLE) && !overlay_behind_menu
         && !views_per_eye && views_ui && !overlay_away)
      gl3_render_overlay(gl, width, height);
#endif
#endif

#ifdef GL3_WINDOWS
   /* The window UI layers no window of screens drew */
   if (gl->windows.ui_window || window_ui_main)
      gl3_windows_ui(gl, video_info, window_ui_main);
#endif

   /* scRGB output: everything above rendered into the SDR offscreen;
    * encode it into the FP16 backbuffer in one pass (gamma 2.4
    * linearize, gamut handling, paper-white / 80 scaling). Runs before
    * the read-back block so screenshots and recording keep observing
    * the backbuffer as before. */
#ifdef HAVE_SLANG
   if (gl->scrgb.active && gl->scrgb.fbo && gl->pipelines.hdr_scrgb)
   {
      float ubo_data[8];
      bool ui_visible      = false;

      /* Same semantics as the vulkan composite's is_menu_composite:
       * when any UI is composited this frame (menu, overlay, OSD
       * message, statistics, widgets), the SDR content is scaled by
       * Menu HDR Brightness (video_hdr_menu_nits) instead of paper
       * white -- this is the setting that controls menu brightness
       * across the HDR drivers. */
#ifdef HAVE_MENU
      if (gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE)
         ui_visible = true;
#endif
#ifdef HAVE_OVERLAY
      if (gl->flags & GL3_FLAG_OVERLAY_ENABLE)
         ui_visible = true;
#endif
      if ((msg && *msg) || statistics_show)
         ui_visible = true;
      if (video_info->widgets_visible)
         ui_visible = true;

      {
         bool  pq         = (gl->scrgb.content_hdr_mode != 0)
                         && gl->scrgb.ui_fbo != 0;
         float paper_white = gl->scrgb.paper_white_nits;
         float menu_nits   = gl->scrgb.menu_nits;

         /* SDR content keeps the existing single-target behaviour,
          * including scaling the whole frame by Menu HDR Brightness
          * when any UI is up. PQ content carries its own absolute
          * luminance, so paper white does not apply to it and the UI
          * is composited separately at the menu setting instead. */
         ubo_data[0] = pq
               ? paper_white
               : (ui_visible ? menu_nits : paper_white);
         ubo_data[1] = (float)gl->scrgb.expand_gamut;
         /* 0 = SDR -> scRGB, 1 = PQ -> scRGB (2 is the SDR-output
          * fallback, issued from gl3_encode_pq_to_sdr instead). */
         ubo_data[2] = gl->scrgb.content_hdr_mode == 2 ? 3.0f
               : (pq ? 1.0f : 0.0f);
         ubo_data[3] = pq ? menu_nits : 0.0f;
         /* hdr_out: finish in Rec.2020 PQ for an HDR10 backbuffer */
         ubo_data[4] = gl->scrgb.pq_out ? 1.0f : 0.0f;
         ubo_data[5] = 0.0f;
         ubo_data[6] = 0.0f;
         ubo_data[7] = 0.0f;
      }

      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, width, height);
      glDisable(GL_BLEND);
      glDisable(GL_SCISSOR_TEST);
      glUseProgram(gl->pipelines.hdr_scrgb);

      glUniform4fv(gl->pipelines.hdr_scrgb_loc.flat_ubo_fragment, 2, ubo_data);

      /* The cross-compiled pipelines sample the unit matching the
       * SPIR-V binding (shader_gl3.c forces sampler uniform N to
       * texture unit N); uTex is binding 1, the same convention the
       * alpha_blend / font draws use. Binding the offscreen to unit 0
       * left the program sampling whatever unit 1 last held -- the
       * OSD font atlas, hence the upside-down red glyphs. */
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, gl->scrgb.tex);
      /* uUITex is binding 2, hence texture unit 2 (see above). Bound to
       * the content texture when there is no separate UI layer: the
       * shader will not sample it (hdr_params.w == 0), but leaving a
       * stale binding on the unit is what produced the upside-down red
       * glyphs the comment above documents. */
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D,
            ((gl->scrgb.content_hdr_mode != 0)
               && gl->scrgb.ui_tex)
            ? gl->scrgb.ui_tex : gl->scrgb.tex);

      gl3_draw_unit_quad(gl, NULL);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
      glUseProgram(0);
   }
#endif

   if (gl->ctx_driver->update_window_title)
      gl->ctx_driver->update_window_title(gl->ctx_data);

   if (gl->capture)
      gl3_capture_viewport(gl);
   else if (
#ifdef HAVE_RECORD_PYROWAVE_GL
         !video_info->recording_pyrowave &&
#endif
         (!video_info->record_game_only || gl->scrgb.active))
      gl3_record_readback(gl, !video_info->record_game_only);

#ifdef HAVE_RECORD_PYROWAVE_GL
   if (video_info->recording_pyrowave && !video_info->recording_pyrowave_receive)
   {
      unsigned format = gl->scrgb.active ? GL_RGBA16F : GL_RGBA8;
      unsigned mode = gl->scrgb.active ? (gl->scrgb.pq_out ? 1 : 2) : 0;
      bool capture = video_info->recording_gpu_capture
         && (!video_info->frame_repeat || video_info->recording_pyrowave_full_output)
         && !(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK);
#ifdef HAVE_GL3_XR
      if (gl->xr.host) capture = false;
#endif
      retro_atomic_store_release_int(&gl->pyrowave_format, format);
      record_pyrowave_gl_frame(video_info->recording_gpu, format,
            gl->vp.full_dims, gl->vp.pos, gl->vp.dims, mode,
            video_info->recording_gpu_timestamp, video_info->recording_pyrowave_duration, capture);
   }
#endif

#ifdef HAVE_GL3_XR
   if (xr_draw)
      gl3_xr_draw(gl, video_info, frame && !video_info->frame_repeat,
            xr_map, xr_eyes, xr_chains, xr_frame, xr_frame_shrink, &texture,
            xr_frame_dims, xr_ui_dims);
   /* A frame the headset is not drawn. */
   else if (frame && !video_info->frame_repeat)
      gl->xr.stale = (1u << VIDEO_XR_MENU_SLOT) - 1u;
#endif

   gl3_hw_ring_drawn(gl);
   gl->present_wait = 0;
   if (gl->ctx_driver->swap_buffers)
   {
      /* timed: see gl3_get_last_present_wait() */
      retro_perf_tick_t swap_at = cpu_features_get_perf_counter();
      gl->ctx_driver->swap_buffers(gl->ctx_data);
      gl->present_wait = cpu_features_perf_to_usec(
            cpu_features_get_perf_counter() - swap_at);
   }

 /* Emscripten has to do black frame insertion in its main loop */
#ifndef __EMSCRIPTEN__
   /* Disable BFI during fast forward, slow-motion,
    * and pause to prevent flicker. */
   if (
         video_info->black_frame_insertion
         && !video_info->input_driver_nonblock_state
         && !video_info->runloop_is_slowmotion
         && !video_info->runloop_is_paused
         && !(gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE))
   {

      if (video_info->bfi_dark_frames > video_info->black_frame_insertion)
      video_info->bfi_dark_frames = video_info->black_frame_insertion;

      /* BFI now handles variable strobe strength, like on-off-off, vs on-on-off for 180hz.
         This needs to be done with duping frames instead of increased swap intervals for
         a couple reasons. Swap interval caps out at 4 in most all apis as of coding,
         and seems to be flat ignored >1 at least in modern Windows for some older APIs. */
      bfi_light_frames = video_info->black_frame_insertion - video_info->bfi_dark_frames;
      if (bfi_light_frames > 0 && !(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK))
      {
         gl->flags |= GL3_FLAG_FRAME_DUPE_LOCK;

         while (bfi_light_frames > 0)
         {
            if (!(gl3_frame(gl, NULL, 0, frame_count, 0, msg, video_info)))
            {
               gl->flags &= ~GL3_FLAG_FRAME_DUPE_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         gl->flags &= ~GL3_FLAG_FRAME_DUPE_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK))
         {
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);

            if (gl->ctx_driver->swap_buffers)
               gl->ctx_driver->swap_buffers(gl->ctx_data);
         }
      }
   }
#endif

   /* Frame duping for Shader Subframes, don't combine with swap_interval > 1, BFI.
      Also, a major logical use of shader sub-frames will still be shader implemented BFI
      or even rolling scan bfi, so we need to protect the menu/ff/etc from bad flickering
      from improper settings, and unnecessary performance overhead for ff, screenshots etc. */
   if (      (video_info->shader_subframes > 1)
         &&  !video_info->black_frame_insertion
         &&  !video_info->input_driver_nonblock_state
         &&  !video_info->runloop_is_slowmotion
         &&  !video_info->runloop_is_paused
         &&  (!(gl->flags & GL3_FLAG_MENU_TEXTURE_ENABLE))
         &&  (!(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK)))
   {
      gl->flags |= GL3_FLAG_FRAME_DUPE_LOCK;
      for (i = 1; i < video_info->shader_subframes; i++)
      {
#ifdef HAVE_SLANG
         if (!gl->chain.active)
         {
            for (c = 0; c < num_setup_chains; c++)
            {
               if (!setup_chains[c])
                  continue;
               gl3_filter_chain_set_shader_subframes(
                  setup_chains[c], video_info->shader_subframes);
               gl3_filter_chain_set_current_shader_subframe(
                  setup_chains[c], i+1);
            }
         }
#endif

         if (!gl3_frame(gl, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            gl->flags &= ~GL3_FLAG_FRAME_DUPE_LOCK;
            return false;
         }
      }
      gl->flags &= ~GL3_FLAG_FRAME_DUPE_LOCK;
   }

   if (    hard_sync
       && !input_driver_nonblock_state
       )
      gl3_fence_iterate(gl, hard_sync_frames);

#ifdef HAVE_GL3_XR
   if (gl->xr.host)
      gl_openxr_host_poll(gl->xr.host);
   /* In place of the window's vsync: once a core frame, never under
    * fast-forward. */
   if (gl->xr.paced && !(gl->flags & GL3_FLAG_FRAME_DUPE_LOCK))
   {
      if (input_driver_nonblock_state)
         gl_openxr_pace_skip(gl->xr.host);
      else
         gl_openxr_pace_wait(gl->xr.host);
   }
#endif

   glBindVertexArray(0);
   /* Not under the ring: the core's context is current on the main
    * thread, and this one has no business taking it. */
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   return true;
}

static uint32_t gl3_get_flags(void *data)
{
   uint32_t flags = 0;
#ifdef HAVE_SLANG
   gl3_t *gl      = (gl3_t*)data;

   /* Advertise a 10-bit source path only when there is genuinely
    * somewhere to present it: the scRGB FP16 backbuffer. This is what
    * SET_PIXEL_FORMAT tests before accepting HDR10_2101010 from a core,
    * and unlike the D3D and Vulkan drivers - which have an HDR
    * swapchain wherever they have HDR at all - glcore's HDR output
    * exists only on contexts that advertise
    * GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER. Advertising unconditionally would
    * make cores hand PQ frames to an SDR presentation path, which grades
    * badly wrong rather than merely coarse.
    *
    * scrgb.active is cached at init from the context driver's flags;
    * querying the context here instead would recurse, since this
    * function is called from video_context_driver_get_flags(). */
   if (gl && retro_atomic_load_acquire_int(&gl->scrgb.active_published))
      BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);
   if (gl && retro_atomic_load_acquire_int(&gl->views.allowed))
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
#ifdef GL3_WINDOWS
      /* The context can make screens windows of their own */
      if (gl->ctx_driver && video_windows_usable(gl->ctx_driver->windows))
         BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS);
#endif
   }
   if (gl && retro_atomic_load_acquire_int(&gl->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#endif

   BIT32_SET(flags, GFX_CTX_FLAGS_HARD_SYNC);
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_SUBFRAME_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_FAST_TOGGLE_SHADERS);
   /* Under scRGB the image only lands at the final composite */
#ifdef HAVE_SLANG
   if (gl && !retro_atomic_load_acquire_int(&gl->scrgb.active_published))
#endif
      BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);

   return flags;
}

static void gl3_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   gl3_t *gl     = (gl3_t*)data;
   if (gl)
      gl->flags |= (GL3_FLAG_KEEP_ASPECT | GL3_FLAG_SHOULD_RESIZE);
}

static void gl3_apply_state_changes(void *data)
{
   gl3_t *gl     = (gl3_t*)data;
   if (gl)
      gl->flags |= GL3_FLAG_SHOULD_RESIZE;
}

static struct video_shader *gl3_get_current_shader(void *data)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return NULL;
   if (gl->chain.active)
      return gl->chain.shader->get_current_shader(gl->chain.shader_data);
#ifdef HAVE_SLANG
   else
   {
      if (gl->filter_chain)
         return gl3_filter_chain_get_preset(gl->filter_chain);
   }
#endif
   return NULL;
}

/* Called only by the render owner after a managed texture changes. */
static void gl3_media_texture_changed(gl3_t *gl, uintptr_t id, bool uploaded)
{
#if defined(HAVE_GLSL) || defined(HAVE_SLANG)
   if (gl)
   {
#ifdef HAVE_GLSL
      gl3_media_shader_changed(gl->media_legacy_shader, id);
#endif
#ifdef HAVE_SLANG
      if (gl->media_history_texture == id) gl->media_history.copies = 0;
      if (!uploaded && gl->media_borrow_texture == id) gl->media_borrow_texture = 0;
#endif
      if (uploaded || gl->media_last_texture == id)
         gl->media_last_texture = uploaded ? id : 0;
   }
#else
   (void)gl; (void)id; (void)uploaded;
#endif
}

static bool gl3_media_referenced(void *context, GLuint image)
{
   gl3_t *gl=(gl3_t*)context;
#ifdef HAVE_SLANG
   if (gl3_filter_chain_history_references(gl->media_shader_chain,image)) return true;
#endif
#ifdef HAVE_GLSL
   if (gl3_media_shader_references(gl->media_legacy_shader,image)) return true;
#endif
   (void)gl;(void)image;
   return false;
}

static bool gl3_media_retire(void *context, GLuint image)
{
   gl3_t *gl=(gl3_t*)context;
#ifdef HAVE_SLANG
   if (gl3_filter_chain_retire_history(gl->media_shader_chain,image)) return true;
#endif
#ifdef HAVE_GLSL
   if (gl3_media_shader_retire(gl->media_legacy_shader,image)) return true;
#endif
   (void)gl;(void)image;
   return false;
}

/* A texture of @ti: a planar frame converted on the GPU, anything else
 * uploaded as it is */
static void gl3_texture_load(gl3_t *gl, const struct texture_image *ti,
      enum texture_filter_type filter_type, GLuint *id)
{
   *id = 0;
   if (ti->planar)
   {
#ifdef HAVE_GL_PLANAR
      if (gl)
         *id = gl_planar_load_deferred(&gl->planar, ti,
               filter_type != TEXTURE_FILTER_NEAREST
               && filter_type != TEXTURE_FILTER_MIPMAP_NEAREST, true);
      if (*id)
      {
         /* A slang chain samples its source with a mip filter: the one
          * level this is resolved to has to make it complete */
         GLint bound = 0;
         glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
         glBindTexture(GL_TEXTURE_2D, *id);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
         glBindTexture(GL_TEXTURE_2D, (GLuint)bound);
      }
#endif
   }
   else
      video_texture_load_gl3(ti, filter_type, id);
   if (*id)
   {
#ifdef HAVE_OPENGLES
      if (gl)
         gl_media_pool_register(&gl->media_pool, *id, ti->width, ti->height,
               ti->fp16 ? GL_RGBA16F : ti->pix10 ? GL_RGB10_A2 : GL_RGBA8,
               GL_RGBA, ti->fp16 ? GL_HALF_FLOAT
                  : ti->pix10 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE,
               ti->planar || (filter_type != TEXTURE_FILTER_MIPMAP_LINEAR
                  && filter_type != TEXTURE_FILTER_MIPMAP_NEAREST), ti->planar != NULL,
               GL_MEDIA_POOL_SWIZZLE | GL_MEDIA_POOL_UNPACK);
#endif
      gl3_media_texture_changed(gl, *id, true);
   }
}

#ifdef HAVE_THREADS
typedef struct
{
   gl3_t     *gl;
   void      *payload;
   uintptr_t  handle;
} gl3_texture_cmd_t;

static uintptr_t video_texture_load_wrap_gl3_mipmap(void *data)
{
   GLuint id               = 0;
   gl3_texture_cmd_t *cmd  = (gl3_texture_cmd_t*)data;
   gl3_t             *gl   = cmd->gl;
   void              *image = cmd->payload;

   if (gl && gl->ctx_driver->make_current)
      gl->ctx_driver->make_current(false);

   if (image)
      gl3_texture_load(gl, (struct texture_image*)image,
            TEXTURE_FILTER_MIPMAP_LINEAR, &id);
   return (int)id;
}

static uintptr_t video_texture_load_wrap_gl3(void *data)
{
   GLuint id               = 0;
   gl3_texture_cmd_t *cmd  = (gl3_texture_cmd_t*)data;
   gl3_t             *gl   = cmd->gl;
   void              *image = cmd->payload;

   if (gl && gl->ctx_driver->make_current)
      gl->ctx_driver->make_current(false);

   if (image)
      gl3_texture_load(gl, (struct texture_image*)image,
            TEXTURE_FILTER_LINEAR, &id);
   return (int)id;
}

static uintptr_t video_texture_unload_wrap_gl3(void *data)
{
   GLuint  glid;
   gl3_texture_cmd_t *cmd = (gl3_texture_cmd_t*)data;
   gl3_t             *gl  = cmd->gl;
   uintptr_t          id  = (uintptr_t)cmd->payload;

   if (gl && gl->ctx_driver->make_current)
      gl->ctx_driver->make_current(false);

   glid = (GLuint)id;
   gl3_fp16_forget(glid);
#ifdef HAVE_GL_TEXTURE_LEND
   if (gl)
      gl_texture_lend_forget(&gl->lend, glid);
#endif
#ifdef HAVE_GL_PLANAR
   if (gl)
      gl_planar_forget(&gl->planar, glid);
#endif
   gl3_media_texture_changed(gl, id, false);
   if (gl && gl_media_pool_forget(&gl->media_pool,glid,gl3_media_retire,gl)) return 0;
#if defined(HAVE_SLANG)
   if (!gl3_filter_chain_retire_history(gl ? gl->media_shader_chain : NULL, glid))
#endif
#if defined(HAVE_GLSL)
   if (!gl3_media_shader_retire(gl ? gl->media_legacy_shader : NULL, glid))
#endif
      glDeleteTextures(1, &glid);
   return 0;
}
#endif

/* Nearest-filtered menu art (including Home landscapes) is immutable.
 * Sample a single coverage byte as white with alpha. Keep each texture
 * independently unloadable, including a lone reduced-motion still. */
static bool gl3_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   GLuint textures[8] = {0};
   GLint previous, alignment, row_length;
   unsigned i, size;
   uint8_t *packed = NULL;
   if (!data || !ids || filter != TEXTURE_FILTER_NEAREST
         || !(size = gfx_menu_mask_size(images, count)) || (size & 3))
      return false;
   if (!r8 && !(packed = gfx_menu_mask_pack(images, count)))
      return false;

   glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
   glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
   glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glGenTextures(count, textures);
   for (i = 0; i < count && textures[i]; i++)
   {
      glBindTexture(GL_TEXTURE_2D, textures[i]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_RED);
      glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8, size, size);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size, size, GL_RED,
            GL_UNSIGNED_BYTE, r8 ? (const uint8_t*)images[i].pixels
                  : packed + i * size * size);
   }
   glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
   glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
   glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
   free(packed);
   if (glGetError() != GL_NO_ERROR || i != count)
   {
      glDeleteTextures(count, textures);
      return false;
   }
   for (i = 0; i < count; i++)
      ids[i] = textures[i];
   return true;
}

static uintptr_t gl3_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   GLuint id = 0;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl3_texture_cmd_t cmd;
      custom_command_method_t func = video_texture_load_wrap_gl3;

      cmd.gl      = (gl3_t*)video_data;
      cmd.payload = data;

      switch (filter_type)
      {
         case TEXTURE_FILTER_MIPMAP_LINEAR:
         case TEXTURE_FILTER_MIPMAP_NEAREST:
            func = video_texture_load_wrap_gl3_mipmap;
            break;
         default:
            break;
      }
      return video_thread_texture_handle(&cmd, func);
   }
#endif

   gl3_texture_load((gl3_t*)video_data, (struct texture_image*)data,
         filter_type, &id);
   return id;
}

/* Same-size contents into a texture gl3_load_texture made: the
 * immutable storage stays, glTexSubImage2D rewrites level 0. Mip
 * levels are not regenerated; streaming textures are loaded with
 * TEXTURE_FILTER_LINEAR. */
static enum video_texture_update gl3_update_texture_internal(gl3_t *gl,
      uintptr_t id, const struct texture_image *ti)
{
   const void *pixels = ti->pixels;
   int lent           = -1;
   GLuint destination = gl ? gl_media_pool_resolve(gl->media_pool,(GLuint)id) : (GLuint)id;
#ifdef HAVE_GL_PLANAR
   if (gl && ti->planar && gl_planar_update_deferred(&gl->planar,
            (unsigned)id, ti, false))
   {
      gl3_media_texture_changed(gl, id, true);
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   if (gl && !gl3_media_resolve(gl, (GLuint)id))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif

   if (gl)
   {
      destination=gl_media_pool_prepare_ex(&gl->media_pool,(GLuint)id,ti->width,ti->height,
            gl3_media_referenced,gl,GL_MEDIA_POOL_SWIZZLE | GL_MEDIA_POOL_UNPACK
            | (ti->planar ? GL_MEDIA_POOL_MUTABLE_MIPS : 0));
      if (!destination) return VIDEO_TEXTURE_UPDATE_DROPPED;
   }
#if defined(HAVE_SLANG)
   if (gl && !gl3_filter_chain_preserve_history(gl->media_shader_chain, destination))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif
#if defined(HAVE_GLSL)
   if (gl && !gl3_media_shader_preserve(gl->media_legacy_shader, destination))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif
   if (ti->planar)
   {
#ifdef HAVE_GL_PLANAR
      if (gl && gl_planar_update_target(&gl->planar, (unsigned)id, destination, ti))
      {
         gl_media_pool_publish(gl->media_pool, (GLuint)id, destination);
         gl3_media_texture_changed(gl, id, true);
         return VIDEO_TEXTURE_UPDATE_DONE;
      }
#endif
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#ifdef HAVE_GL_TEXTURE_LEND
   /* A lent slot holding the frame: uploaded from its buffer */
   if (gl && gl->lend
         && (lent = gl_texture_lend_bind(gl->lend, (unsigned)id, pixels)) != -1)
   {
      if (lent < 0)
         return VIDEO_TEXTURE_UPDATE_DROPPED;
      pixels = NULL;
   }
#endif
   glBindTexture(GL_TEXTURE_2D, destination);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ti->width, ti->height,
         GL_RGBA,
           ti->fp16  ? GL_HALF_FLOAT
         : ti->pix10 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE,
         pixels);
   glBindTexture(GL_TEXTURE_2D, 0);
#ifdef HAVE_GL_TEXTURE_LEND
   if (lent >= 0)
      gl_texture_lend_unbind(gl->lend, (unsigned)id, lent);
#endif
   if (gl) gl_media_pool_publish(gl->media_pool,(GLuint)id,destination);
   gl3_media_texture_changed(gl, id, true);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

#ifdef HAVE_THREADS
static uintptr_t video_texture_update_wrap_gl3(void *data)
{
   gl3_texture_cmd_t *cmd = (gl3_texture_cmd_t*)data;
   gl3_t             *gl  = cmd->gl;

   if (gl && gl->ctx_driver->make_current)
      gl->ctx_driver->make_current(false);

   return (uintptr_t)gl3_update_texture_internal(gl, cmd->handle,
         (const struct texture_image*)cmd->payload);
}
#endif

static enum video_texture_update gl3_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   if (!id || !ti || (!ti->pixels && !ti->planar))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl3_texture_cmd_t cmd;
      cmd.gl      = (gl3_t*)video_data;
      cmd.payload = (void*)ti;
      cmd.handle  = id;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, video_texture_update_wrap_gl3);
   }
#endif

   return gl3_update_texture_internal((gl3_t*)video_data, id, ti);
}

#ifdef HAVE_GL_TEXTURE_LEND
/* On the context's thread (see texture_lend in video_driver.h) */
static void *gl3_texture_lend(void *data, uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   gl3_t *gl = (gl3_t*)data;
   void *mem = gl ? gl_texture_lend(&gl->lend, (unsigned)id, slot, pitch) : NULL;
   if (mem && out_pitch)
      *out_pitch = pitch;
   return mem;
}

static bool gl3_texture_lend_ready(void *data, uintptr_t id,
      unsigned slot)
{
   gl3_t *gl = (gl3_t*)data;
   return !gl || gl_texture_lend_ready(gl->lend, (unsigned)id, slot);
}
#endif

#ifdef HAVE_GL_FRAME_MEM
/* The threaded wrapper's frame buffers, on the context's thread: a
 * frame pushed from one is uploaded out of it by the GL
 * (gl3_update_cpu_texture). Not for a hardware core, whose frames are
 * its own. */
static void *gl3_frame_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl || (gl->flags & GL3_FLAG_HW_RENDER_ENABLE))
      return NULL;
   /* Where the GL puts a persistent mapping is its own choice */
   *cached      = false;
   *pitch_align = 4;
   return gl_frame_mem_alloc(&gl->frame_mem, size, id);
}

/* The frame lent to the core, unthreaded: frame memory the GL uploads
 * the pushed frame out of (gl3_update_cpu_texture). Not to a core that
 * reads its frame, since the GL may keep a persistent mapping
 * write-combined, nor for a hardware core. */
static bool gl3_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   gl3_t   *gl = (gl3_t*)data;
   unsigned bpp;
   void    *p;
   if (     !gl || !fb || (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
         || gl->video_info.source_10bit
         || (fb->access_flags & RETRO_MEMORY_ACCESS_READ))
      return false;
   bpp = gl->video_info.source_fp16 ? 8 : (gl->video_info.rgb32 ? 4 : 2);
   /* Remade at a new size: the cached frame may name the old ones */
   if (!gl_sw_fb_fits(&gl->sw_fb, fb->width, fb->height, bpp))
      video_driver_cached_frame_retire();
   if (!(p = gl_sw_fb_lend(&gl->frame_mem, &gl->sw_fb,
               fb->width, fb->height, bpp)))
      return false;
   fb->data         = p;
   fb->pitch        = (size_t)fb->width * bpp;
   fb->format       = gl->video_info.source_fp16
      ? RETRO_PIXEL_FORMAT_SCRGB_RGBA16F : (gl->video_info.rgb32
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565);
   fb->memory_flags = 0;
   return true;
}

/* Menu uploads read their own pixel format, independently of the core.
 * The wrapper retires these persistent mappings through the upload fence. */
static void *gl3_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return NULL;
   return gl_frame_mem_alloc(&gl->frame_mem, size, id);
}

static bool gl3_frame_mem_ready(void *data, uintptr_t id)
{
   gl3_t *gl = (gl3_t*)data;
   return !gl || gl_frame_mem_ready(gl->frame_mem, id);
}

static void gl3_frame_mem_free(void *data, uintptr_t id)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl)
      gl_frame_mem_free(gl->frame_mem, id);
}
#endif

static void gl3_unload_texture(void *data, bool threaded,
      uintptr_t id)
{
   GLuint glid;
   if (!id)
      return;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl3_texture_cmd_t cmd;
      custom_command_method_t func = video_texture_unload_wrap_gl3;

      cmd.gl      = (gl3_t*)data;
      cmd.payload = (void*)id;

      video_thread_texture_handle(&cmd, func);
      return;
   }
#endif

   glid = (GLuint)id;
   gl3_fp16_forget(glid);
#ifdef HAVE_GL_TEXTURE_LEND
   if (data)
      gl_texture_lend_forget(&((gl3_t*)data)->lend, glid);
#endif
#ifdef HAVE_GL_PLANAR
   if (data)
      gl_planar_forget(&((gl3_t*)data)->planar, glid);
#endif
   gl3_media_texture_changed((gl3_t*)data, id, false);
   if (data && gl_media_pool_forget(&((gl3_t*)data)->media_pool,glid,gl3_media_retire,data)) return;
#if defined(HAVE_SLANG)
   if (!gl3_filter_chain_retire_history(data ? ((gl3_t*)data)->media_shader_chain : NULL, glid))
#endif
#if defined(HAVE_GLSL)
   if (!gl3_media_shader_retire(data ? ((gl3_t*)data)->media_legacy_shader : NULL, glid))
#endif
      glDeleteTextures(1, &glid);
}

static void gl3_set_video_mode(void *data, unsigned dims,
      bool fullscreen)
{
   gl3_t *gl = (gl3_t*)data;
   if (     !gl->ctx_driver->set_video_mode
         || !gl->ctx_driver->set_video_mode(gl->ctx_data,
            dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}

static void gl3_show_mouse(void *data, bool state)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl && gl->ctx_driver->show_mouse)
      gl->ctx_driver->show_mouse(gl->ctx_data, state);
}

static void gl3_set_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   unsigned base_size   = rgb32 ? sizeof(uint32_t) : sizeof(uint16_t);
   gl3_t *gl            = (gl3_t*)data;
   bool recreate;
#ifdef HAVE_GL_FRAME_MEM
   int fm_slot         = -1;
   size_t offset       = 0;
#endif
   /* What the last frame carried, not what the setting says now: the
    * video thread applies this in thread_update_driver_state(). */
   GLenum menu_filter;

   if (!gl)
      return;

   menu_filter          = gl->frame_menu_linear_filter
      ? GL_LINEAR : GL_NEAREST;

   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);

   /* glTexStorage2D is immutable — the texture object must be
    * recreated whenever dimensions or pixel format change.  For
    * same-size same-format updates we keep the existing texture
    * and just stream new pixel data via glTexSubImage2D. */
   recreate = (gl->menu_texture == 0)
           || (gl->menu_texture_dims   != dims)
           || (gl->menu_texture_rgb32  != rgb32);

   if (recreate)
   {
      if (gl->menu_texture != 0)
         glDeleteTextures(1, &gl->menu_texture);
      glGenTextures(1, &gl->menu_texture);
      glBindTexture(GL_TEXTURE_2D, gl->menu_texture);
      glTexStorage2D(GL_TEXTURE_2D, 1, rgb32
            ? GL_RGBA8 : GL_RGBA4, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));

      gl->menu_texture_dims   = dims;
      gl->menu_texture_rgb32  = rgb32;
   }
   else
      glBindTexture(GL_TEXTURE_2D, gl->menu_texture);

   glPixelStorei(GL_UNPACK_ALIGNMENT, base_size);
   glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#ifdef HAVE_GL_FRAME_MEM
   fm_slot = gl_frame_mem_bind(gl->frame_mem, frame,
         (size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims) * base_size,
         &offset);
   if (fm_slot >= 0)
      frame = (const void*)offset;
#endif
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                   VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), GL_RGBA, rgb32
                   ? GL_UNSIGNED_BYTE
                   : GL_UNSIGNED_SHORT_4_4_4_4, frame);
#ifdef HAVE_GL_FRAME_MEM
   if (fm_slot >= 0)
      gl_frame_mem_unbind(gl->frame_mem, fm_slot);
#endif

   /* Filter/wrap/swizzle are set every call: the linear-filter menu
    * setting can toggle at runtime, and the cost of these calls is
    * negligible compared to the pixel upload above. */
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, menu_filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, menu_filter);

   if (rgb32)
   {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
   }

   glBindTexture(GL_TEXTURE_2D, 0);
   gl->menu_texture_alpha = alpha;
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
}

static void gl3_set_texture_enable(void *data, bool state, bool fullscreen)
{
   gl3_t *gl = (gl3_t*)data;

   if (!gl)
      return;

   if (state)
      gl->flags |=  GL3_FLAG_MENU_TEXTURE_ENABLE;
   else
      gl->flags &= ~GL3_FLAG_MENU_TEXTURE_ENABLE;
   if (fullscreen)
      gl->flags |=  GL3_FLAG_MENU_TEXTURE_FULLSCREEN;
   else
      gl->flags &= ~GL3_FLAG_MENU_TEXTURE_FULLSCREEN;
}

/* Whether the threaded wrapper's hardware ring will drive this driver:
 * decided at init, when the wrapper is already up, from the core's
 * context type and the driver name. */
static bool gl3_hw_ring_expected(void)
{
#ifdef HAVE_THREADS
   return video_driver_thread_wrapper_active() && video_thread_hw_allowed();
#else
   return false;
#endif
}

/* Whether the core's context belongs to the main thread: it does once
 * the wrapper's ring has taken it (the flag), and it will as soon as
 * the ring is set up (expected, from init on). Every place this
 * thread would take that context for itself asks this, and only this.
 * Asking only the flag let a bind during init - the stock shader's
 * load is one - take the context here after the ring was decided but
 * before it was set up, and the main thread's own bind then failed:
 * a core with no current context, and no GL function resolved. */
static bool gl3_core_context_is_mains(gl3_t *gl)
{
   /* Both bits are set on the video thread inside blocking command
    * handlers (init, ring bring-up) while the main thread is parked
    * in the wrapper's send-and-wait, and read here from the frame
    * path. The live-settings consultation this replaces read
    * settings->arrays.video_driver every frame from the video
    * thread with the main thread running free. */
   return (gl->flags & (GL3_FLAG_HW_RING | GL3_FLAG_HW_RING_EXPECTED)) != 0;
}


/* --- the threaded wrapper's hardware ring ------------------------------ */

/* ARB_sync names the hardware ring uses; the PowerPC macOS headers
 * have none of them. */
#ifndef GL_SYNC_GPU_COMMANDS_COMPLETE
#define GL_SYNC_GPU_COMMANDS_COMPLETE     0x9117
#endif
#ifndef GL_SYNC_FLUSH_COMMANDS_BIT
#define GL_SYNC_FLUSH_COMMANDS_BIT        0x00000001
#endif
#ifndef GL_TIMEOUT_IGNORED
#define GL_TIMEOUT_IGNORED                0xFFFFFFFFFFFFFFFFull
#endif
#ifndef GL_TIMEOUT_EXPIRED
#define GL_TIMEOUT_EXPIRED                0x911B
#endif

/* The core's context, current on the caller - the main thread. From
 * here on the frame never takes it back. */
static bool gl3_hw_ring_context_new(void *data, void **ctx)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl || !ctx || !gl->ctx_driver || !gl->ctx_driver->bind_hw_render)
      return false;
   /* Asked now, with the context up: a driver that could not make the
    * shared context says so only once it has tried. One context for
    * both threads: the ring binds it on whichever thread holds its
    * token, so nothing is bound here. */
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && gl->ctx_driver->get_flags
         && BIT32_GET(gl->ctx_driver->get_flags(gl->ctx_data),
               GFX_CTX_FLAGS_NO_SHARED_CONTEXT))
   {
      gl->flags &= ~GL3_FLAG_USE_SHARED_CONTEXT;
      RARCH_LOG("[GLCore] No shared context on \"%s\": the core shares this driver's.\n",
            gl->ctx_driver->ident);
   }
   if (!(gl->flags & GL3_FLAG_USE_SHARED_CONTEXT))
   {
      if (     !gl->ctx_driver->get_flags
            || !BIT32_GET(gl->ctx_driver->get_flags(gl->ctx_data),
                  GFX_CTX_FLAGS_NO_SHARED_CONTEXT))
         return false;
   }
   else
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
   gl->flags |= GL3_FLAG_HW_RING;
   *ctx = gl;
   return true;
}

/* Called on the thread that holds the core's context - the main
 * thread - before the driver is freed. The context is given up here,
 * where it is current; the driver's own bind would make the video
 * thread's context current here instead. Without the hook the context
 * driver's teardown copes with a still-current context, which GLX and
 * WGL define. */
static void gl3_hw_ring_context_free(void *data, void *ctx)
{
   gl3_t *gl = (gl3_t*)data;
   (void)ctx;
   if (!gl)
      return;
   gl->flags &= ~GL3_FLAG_HW_RING;
   if (gl->ctx_driver && gl->ctx_driver->release_current)
      gl->ctx_driver->release_current(gl->ctx_data);
}

static uintptr_t gl3_hw_ring_framebuffer(void *data, unsigned slot)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl || slot >= 3)
      return 0;
   return gl->hw_ring_fbo[slot];
}

/* Main thread, the core's context: a fence after the core's rendering
 * into the slot, flushed so the other thread's wait can see it. */
static bool gl3_hw_ring_capture(void *data, unsigned slot,
      const void *source, unsigned format)
{
   gl3_t *gl = (gl3_t*)data;
   (void)source; (void)format;
   if (!gl || slot >= 3)
      return false;
   {
      /* A sync the video thread never took belongs to a frame it
       * dropped; deleting it does not disturb a wait already placed. */
      void *old;
      GL_HW_RING_SYNC_SWAP(&gl->hw_ring_sync[slot],
            (void*)glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0), old);
      glFlush();
      if (old)
         glDeleteSync((GLsync)old);
   }
   return true;
}

/* Video thread: wait the core's fence on the server, and read the
 * slot's texture as the frame's HW-render texture. */
static bool gl3_hw_ring_present_slot(void *data, unsigned slot)
{
   gl3_t *gl = (gl3_t*)data;
   void *sync;
   if (!gl || slot >= 3 || !gl->hw_ring_texture[slot])
      return false;
   GL_HW_RING_SYNC_SWAP(&gl->hw_ring_sync[slot], NULL, sync);
   if (sync)
   {
      glWaitSync((GLsync)sync, 0, GL_TIMEOUT_IGNORED);
      glDeleteSync((GLsync)sync);
   }
   gl->hw_render_texture = gl->hw_ring_texture[slot];
   return true;
}

typedef struct { void *sync; } gl3_ring_fence_t;

static bool gl3_hw_ring_fence_new(void *data, void **fence)
{
   gl3_ring_fence_t *f;
   (void)data;
   if (!fence || !(f = (gl3_ring_fence_t*)calloc(1, sizeof(*f))))
      return false;
   *fence = f;
   return true;
}

static void gl3_hw_ring_fence_free(void *data, void *fence)
{
   gl3_ring_fence_t *f = (gl3_ring_fence_t*)fence;
   (void)data;
   if (!f)
      return;
   if (f->sync)
      glDeleteSync((GLsync)f->sync);
   free(f);
}

static void gl3_hw_ring_fence_signal(void *data, void *fence)
{
   gl3_t *gl           = (gl3_t*)data;
   gl3_ring_fence_t *f = (gl3_ring_fence_t*)fence;
   if (!f)
      return;
   if (f->sync)
      glDeleteSync((GLsync)f->sync);
   if (gl && gl->hw_ring_done_sync)
   {
      f->sync               = gl->hw_ring_done_sync;
      gl->hw_ring_done_sync = NULL;
   }
   else
      f->sync = (void*)glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   glFlush();
}

static bool gl3_hw_ring_fence_wait(void *data, void *fence, unsigned timeout_us)
{
   gl3_ring_fence_t *f = (gl3_ring_fence_t*)fence;
   (void)data;
   if (!f || !f->sync)
      return true;
   if (glClientWaitSync((GLsync)f->sync, GL_SYNC_FLUSH_COMMANDS_BIT,
            timeout_us == HW_RING_WAIT_FOREVER
               ? GL_TIMEOUT_IGNORED : (GLuint64)timeout_us * 1000) == GL_TIMEOUT_EXPIRED)
      return false;
   /* Not deleted here: the video thread made it and may still be in
    * the swap that follows it. It goes when the cell is signalled again */
   return true;
}

static uintptr_t gl3_get_current_framebuffer(void *data)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl && (gl->flags & GL3_FLAG_HW_RENDER_ENABLE))
      return gl->hw_render_fbo;
   return 0;
}

static retro_proc_address_t gl3_get_proc_address(
      void *data, const char *sym)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl && gl->ctx_driver->get_proc_address)
      return gl->ctx_driver->get_proc_address(sym);
   return NULL;
}

#ifdef HAVE_RECORD_PYROWAVE_GL
static void gl3_pyrowave_bind(void *data, bool enter)
{
   gl3_t *gl = (gl3_t*)data;
   if ((gl->flags & GL3_FLAG_USE_SHARED_CONTEXT) && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, !enter);
}
#endif

#if defined(HAVE_RECORD_PYROWAVE_GL) || defined(HAVE_GL_PLANAR)
#define GL3_GET_DEVICE
/* The context, for the encoder that shares it, and the movie frames
 * taken; with neither there is no device. Without the encoder the
 * device names no API, so nothing that would draw with it takes it. */
static bool gl3_get_device(void *data, video_device_info_t *info)
{
   gl3_t *gl       = (gl3_t*)data;
   unsigned format = 0;
   if (!gl || !info)
      return false;
   memset(info, 0, sizeof(*info));
#ifdef HAVE_RECORD_PYROWAVE_GL
   if (gl->ctx_driver->get_proc_address
         && (format = (unsigned)retro_atomic_load_acquire_int(
               &gl->pyrowave_format)))
   {
      info->api                 = VIDEO_DEVICE_OPENGL;
      info->device              = gl;
      info->get_gl_proc_address = gl->ctx_driver->get_proc_address;
      info->bind_gl_context     = gl3_pyrowave_bind;
      info->output_format       = format;
      info->output_bit_depth    = format == GL_RGBA8 ? 8 : 16;
   }
#endif
#ifdef HAVE_GL_PLANAR
   if (GL_PLANAR_OK(&gl->planar))
      info->import_formats     |= IMAGE_PIXFMT_I420;
#endif
#ifdef HAVE_GL_NVDEC
   if (gl->nvdec.available)
   {
      info->api = VIDEO_DEVICE_OPENGL; info->device = gl;
      info->decode_backends |= 1u << VIDEO_HW_DECODE_NVDEC;
      info->import_formats |= IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16;
   }
#endif
   return format || info->import_formats;
}
#endif

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT3_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#endif
#ifndef GL_COMPRESSED_RGBA_S3TC_DXT5_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
#define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#endif
#ifndef GL_COMPRESSED_RED_RGTC1
#define GL_COMPRESSED_RED_RGTC1 0x8DBB
#endif
#ifndef GL_COMPRESSED_RG_RGTC2
#define GL_COMPRESSED_RG_RGTC2 0x8DBD
#endif

static GLenum gl3_gpu_format(enum texture_gpu_format fmt)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1: return GL_COMPRESSED_RGBA_S3TC_DXT1_EXT;
      case TEXTURE_GPU_FORMAT_BC2: return GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
      case TEXTURE_GPU_FORMAT_BC3: return GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
      case TEXTURE_GPU_FORMAT_BC7: return GL_COMPRESSED_RGBA_BPTC_UNORM;
      case TEXTURE_GPU_FORMAT_BC4: return GL_COMPRESSED_RED_RGTC1;
      case TEXTURE_GPU_FORMAT_BC5: return GL_COMPRESSED_RG_RGTC2;
      default:                     break;
   }
   return 0;
}

static bool gl3_supports_texture_format(void *data,
      enum texture_gpu_format fmt)
{
   (void)data;
   switch (fmt)
   {
      /* RGB10_A2 with UNSIGNED_INT_2_10_10_10_REV is core in GL 3.0
       * and GLES 3.0, and load and update both take it. */
      case TEXTURE_GPU_FORMAT_RGB10A2:
         return true;
      /* RGBA16F from half floats is core in GL 3.0 and GLES 3.0. */
      case TEXTURE_GPU_FORMAT_RGBA16F:
         return true;
      /* Converted by a draw (gl_planar_load) */
#if !defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)
      /* gl_planar_plane can upload padded rows in one call. GLES2's
       * row-at-a-time fallback is cheaper with packed decoder output. */
      case TEXTURE_GPU_FORMAT_YUV420_STRIDED:
#endif
      case TEXTURE_GPU_FORMAT_YUV420:
#ifdef HAVE_GL_PLANAR
         return data && GL_PLANAR_OK(&((const gl3_t*)data)->planar);
#else
         return false;
#endif
      /* The linear program shows such a texture as linear scRGB while
       * the backbuffer is scRGB; in SDR there is no linear light. */
      case TEXTURE_GPU_FORMAT_SCRGB:
         /* Only where the menu's layer is FP16: an 8-bit one would clip
          * the highlights the tone-mapped path rolls off */
         return data && retro_atomic_load_acquire_int(
               &((const gl3_t*)data)->scrgb.texture_scrgb_published) != 0;
      case TEXTURE_GPU_FORMAT_BC1:
      case TEXTURE_GPU_FORMAT_BC2:
      case TEXTURE_GPU_FORMAT_BC3:
      case TEXTURE_GPU_FORMAT_BC7:
      case TEXTURE_GPU_FORMAT_BC4:
      case TEXTURE_GPU_FORMAT_BC5:
         return data && (((const gl3_t*)data)->texture_bc_formats
               & (1u << fmt));
      default:
         break;
   }
   return false;
}

static uintptr_t gl3_upload_texture_compressed(gl3_t *gl,
      const struct texture_compressed *tc,
      enum texture_filter_type filter_type)
{
   GLuint   id   = 0;
   GLenum   ifmt;
   unsigned i;
   GLint    minf;
   GLint    magf;
   bool     nearest;

   if (!tc || tc->num_mips == 0)
      return 0;
   ifmt = gl3_gpu_format(tc->format);
   if (!ifmt)
      return 0;

   nearest = (filter_type == TEXTURE_FILTER_NEAREST
           || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST);
   magf    = nearest ? GL_NEAREST : GL_LINEAR;
   if (tc->num_mips > 1)
      minf = nearest ? GL_NEAREST_MIPMAP_NEAREST : GL_LINEAR_MIPMAP_LINEAR;
   else
      minf = magf;

   glGenTextures(1, &id);
   glBindTexture(GL_TEXTURE_2D, id);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

   for (i = 0; i < tc->num_mips; i++)
      glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)i, ifmt,
            (GLsizei)tc->mips[i].width, (GLsizei)tc->mips[i].height, 0,
            (GLsizei)tc->mips[i].size, tc->mips[i].data);

#ifdef GL_TEXTURE_MAX_LEVEL
   /* Not defined by GLES2 / Orbis (PS4) GL headers; only meaningful when
    * the file actually carries a mip chain. */
   if (tc->num_mips > 1)
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL,
            (GLint)(tc->num_mips - 1));
#endif
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minf);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magf);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   glBindTexture(GL_TEXTURE_2D, 0);

   gl3_media_texture_changed(gl, id, true);
   return (uintptr_t)id;
}


#ifdef HAVE_THREADS
typedef struct
{
   gl3_t                           *gl;
   const struct texture_compressed *tc;
   enum texture_filter_type         filter;
} gl3_texture_compressed_cmd_t;

static uintptr_t video_texture_load_wrap_gl3_compressed(void *data)
{
   gl3_texture_compressed_cmd_t *cmd = (gl3_texture_compressed_cmd_t*)data;
   gl3_t                        *gl  = cmd->gl;
   if (gl && gl->ctx_driver->make_current)
      gl->ctx_driver->make_current(false);
   return gl3_upload_texture_compressed(gl, cmd->tc, cmd->filter);
}
#endif

static uintptr_t gl3_load_texture_compressed(void *video_data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
#ifdef HAVE_THREADS
   if (threaded)
   {
      gl3_texture_compressed_cmd_t cmd;
      cmd.gl     = (gl3_t*)video_data;
      cmd.tc     = tc;
      cmd.filter = filter_type;
      return video_thread_texture_handle(&cmd,
            video_texture_load_wrap_gl3_compressed);
   }
#else
   (void)video_data;
   (void)threaded;
#endif
   return gl3_upload_texture_compressed((gl3_t*)video_data, tc, filter_type);
}

/* When the most recent swap reached the display, as the window
 * system's context reports it: the gl driver passes this on to the
 * threaded presenter, and this one gave it nothing, so with glcore the
 * presenter laid its vblanks from its own clock on every platform. */
static retro_time_t gl3_get_last_present_time(void *data)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl && gl->ctx_driver && gl->ctx_driver->last_present_time)
      return gl->ctx_driver->last_present_time(gl->ctx_data);
   return 0;
}

/* How long the frame's swap took. With a swap interval set the swap
 * waits for the vertical blank and returns when the frame is out, so
 * that time is waiting, not drawing, and the frame is shown. */
static retro_time_t gl3_get_last_present_wait(void *data, bool *shown)
{
   gl3_t *gl = (gl3_t*)data;
   *shown    = false;
   if (!gl || !gl->present_vsynced)
      return 0;
   *shown    = true;
   return gl->present_wait;
}
#ifdef HAVE_SLANG
static void gl3_set_view_count(void *data, unsigned count)
{
   unsigned had;
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return;
   if (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
      gl->ctx_driver->bind_hw_render(gl->ctx_data, false);
   had                    = gl->views.chains.count;
   gl->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   gl3_views_free_chains(gl, gl->views.chains.count, false);
   gl3_views_free_copies(gl, gl->views.chains.count);
   /* The threaded wrapper applies a shrink with the main thread running */
   if (gl->views.chains.count > had)
      gl3_views_build_chains(gl);
   if (     (gl->flags & GL3_FLAG_USE_SHARED_CONTEXT)
         && !gl3_core_context_is_mains(gl))
      gl->ctx_driver->bind_hw_render(gl->ctx_data, true);
}

static bool gl3_grow_view_count(void *data, unsigned count)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   gl->views.chains.count        = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   gl->views.chains.preset_waits = *gl->views.preset != '\0';
   if (gl->views.chains.preset_waits)
      video_driver_views_load_want();
   return true;
}
#endif

/* The streamed textures are made at each frame's size already; a new
 * format makes them again at the next frame. */
static bool gl3_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   unsigned i;
   gl3_t *gl = (gl3_t*)data;

   (void)input_scale;
   if (     !gl
         || (gl->flags & GL3_FLAG_HW_RENDER_ENABLE)
         || gl->video_info.source_10bit || gl->video_info.source_fp16)
      return false;
   if (gl->video_info.rgb32 != rgb32)
   {
      gl->video_info.rgb32 = rgb32;
      for (i = 0; i < GL_CORE_NUM_TEXTURES; i++)
         gl->textures[i].dims = 0;
      gl->frame_held.held_src = NULL;
   }
   return true;
}

#ifdef HAVE_GL3_XR
static float gl3_get_headset_refresh(void *data, float *rates, unsigned cap,
      unsigned *count)
{
   gl3_t *gl = (gl3_t*)data;
   *count    = 0;
   if (!gl || !gl->xr.host || !gl_openxr_alive(gl->xr.host))
      return 0.0f;
   *count = gl_openxr_refresh_rates(gl->xr.host, rates, cap);
   return gl_openxr_refresh_rate(gl->xr.host);
}

/* Tracked content is drawn from the map by the headset's host. */
static bool gl3_set_vr_content_info(void *data,
      const video_vr_content_info_t *info)
{
   gl3_t *gl = (gl3_t*)data;
   (void)info;
   return gl && gl->xr.host;
}

/* The XR thread stops before the core destroys its context. */
static void gl3_hw_context_destroying(void *data)
{
   gl3_t *gl = (gl3_t*)data;
   if (gl)
      gl_openxr_stop_thread(gl->xr.host);
}
#endif

#ifdef HAVE_GL_NVDEC
static enum video_texture_update gl3_import_texture(void *data, uintptr_t *id,
      const video_frame_import_t *frame, enum texture_filter_type filter)
{
   gl3_t *gl = (gl3_t*)data;
   GLuint destination;
   GLint previous;
   bool made = false, fp16;
   unsigned width, height;
   if (gl && id && frame && VIDEO_FRAME_IMPORT_IS_CPU(frame))
   {
      struct texture_image image;
      enum video_texture_update result;
      memset(&image, 0, sizeof(image));
      image.width = VIDEO_SCALE_W(frame->dims); image.height = VIDEO_SCALE_H(frame->dims);
      image.planar = &frame->planar;
      if (*id) result = gl3_update_texture_internal(gl, *id, &image);
      else
      {
         GLuint texture = 0;
         gl3_texture_load(gl, &image, filter, &texture);
         *id = texture;
         result = texture ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
      }
      if (result == VIDEO_TEXTURE_UPDATE_DONE && frame->abandon)
         frame->abandon(frame->owner, frame->done, frame->done_value);
      return result;
   }
   if (!gl || !id || !frame || !gl->nvdec.decoder
         || (frame->pixfmt != IMAGE_PIXFMT_YUV8_FP16 && frame->pixfmt != IMAGE_PIXFMT_YUV10_FP16))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   width = VIDEO_SCALE_W(frame->dims); height = VIDEO_SCALE_H(frame->dims);
   fp16 = frame->output_pixfmt == IMAGE_PIXFMT_FP16;
   if (!width || !height || (frame->output_pixfmt && !fp16 && frame->output_pixfmt != IMAGE_PIXFMT_8888))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!*id)
   {
      GLuint texture = 0;
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
      glGenTextures(1, &texture); glBindTexture(GL_TEXTURE_2D, texture);
      glTexImage2D(GL_TEXTURE_2D, 0, fp16 ? GL_RGBA16F : GL_RGBA8, width, height,
            0, GL_RGBA, fp16 ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, NULL);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
            filter == TEXTURE_FILTER_NEAREST ? GL_NEAREST : GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER,
            filter == TEXTURE_FILTER_NEAREST ? GL_NEAREST : GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      glBindTexture(GL_TEXTURE_2D, previous);
      if (!texture || glGetError() != GL_NO_ERROR)
      { if (texture) glDeleteTextures(1, &texture); return VIDEO_TEXTURE_UPDATE_REFUSED; }
      *id = texture; made = true;
   }
   destination = gl_media_pool_prepare_ex(&gl->media_pool, (GLuint)*id, width, height,
         gl3_media_referenced, gl, GL_MEDIA_POOL_SWIZZLE | GL_MEDIA_POOL_UNPACK | GL_MEDIA_POOL_MUTABLE_MIPS);
   if (!destination) return VIDEO_TEXTURE_UPDATE_DROPPED;
#if defined(HAVE_SLANG)
   if (!gl3_filter_chain_preserve_history(gl->media_shader_chain, destination)) return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif
#if defined(HAVE_GLSL)
   if (!gl3_media_shader_preserve(gl->media_legacy_shader, destination)) return VIDEO_TEXTURE_UPDATE_REFUSED;
#endif
   if (fp16 && !gl3_fp16_reserve()) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!gl_nvdec_convert(&gl->nvdec, &gl->planar, frame, destination, true))
   {
      if (made)
      {
         GLuint texture = (GLuint)*id;
         if (!gl_media_pool_forget(&gl->media_pool, texture, gl3_media_retire, gl))
            glDeleteTextures(1, &texture);
         *id = 0;
      }
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   if (fp16)
   {
      unsigned i;
      for (i = 0; i < gl3_fp16_count; i++) if (gl3_fp16_tex[i] == destination) break;
      if (i == gl3_fp16_count)
      {
         gl3_fp16_remember(destination);
      }
   }
   gl_media_pool_publish(gl->media_pool, (GLuint)*id, destination);
   gl3_media_texture_changed(gl, *id, true);
   return VIDEO_TEXTURE_UPDATE_DONE;
}
#endif

/* On the wrapper's thread, of the frames it has drawn */
static bool gl3_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   gl3_t *gl = (gl3_t*)data;
   if (     !gl || !(gl->flags & GL3_FLAG_GPU_RECORDING)
         || !VIDEO_SCALE_W(gl->vp.dims) || !VIDEO_SCALE_H(gl->vp.dims))
      return false;
   /* glReadPixels returns the bottom row first, in either format. */
   *bottom_up = true;
   gl3_record_start(gl);
   return gl_record_newest(&gl->record, gl->vp.dims, buffer, bgrx);
}

static const video_poke_interface_t gl3_poke_interface = {
   gl3_get_flags,
   gl3_load_texture,
   gl3_unload_texture,
   gl3_set_video_mode,
   NULL, /* refresh_rate - handled by display server */
   NULL, /* set_filtering */
   NULL, /* video_output_size - handled by display server */
   NULL, /* video_output_prev - handled by display server */
   NULL, /* video_output_next - handled by display server */
   gl3_get_current_framebuffer,
   gl3_get_proc_address,
   gl3_set_aspect_ratio,
   gl3_apply_state_changes,
   gl3_set_texture_frame,
   gl3_set_texture_enable,
   font_driver_render_msg,
   gl3_show_mouse,
   NULL, /* grab_mouse_toggle */
   gl3_get_current_shader,
#ifdef HAVE_GL_FRAME_MEM
   gl3_get_current_software_framebuffer,
#else
   NULL, /* get_current_software_framebuffer */
#endif
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   gl3_supports_texture_format,
   gl3_load_texture_compressed,
   NULL, /* present_last */
   gl3_get_last_present_time,
   NULL, /* hw_ring_install: Vulkan-shaped */
   gl3_hw_ring_fence_new,
   gl3_hw_ring_fence_free,
   gl3_hw_ring_fence_signal,
   gl3_hw_ring_fence_wait,
   gl3_hw_ring_capture,
   gl3_hw_ring_present_slot,
   gl3_hw_ring_context_new,
   gl3_hw_ring_context_free,
   gl3_hw_ring_framebuffer,
   gl3_update_texture,
   NULL, /* get_swap_interval_cap */
#ifdef HAVE_GL_TEXTURE_LEND
   gl3_texture_lend,
   gl3_texture_lend_ready,
#else
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
#endif
   gl3_get_last_present_wait,
#ifdef HAVE_SLANG
   gl3_set_view_count,
#else
   NULL, /* set_view_count */
#endif
#ifdef HAVE_GL3_XR
   gl3_hw_context_destroying,
   gl3_get_headset_refresh,
#else
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
#endif
   gl3_set_frame_format,
#ifdef HAVE_GL_FRAME_MEM
   gl3_frame_mem_alloc,
   gl3_frame_mem_ready,
   gl3_frame_mem_free,
#else
   NULL, /* frame_mem_alloc */
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
#ifdef GL3_GET_DEVICE
   gl3_get_device,
#else
   NULL, /* get_device */
#endif
#ifdef HAVE_GL_NVDEC
   gl3_import_texture,
#else
   NULL, /* import_texture */
#endif
   NULL, /* get_last_present_sync */
   gl3_record_read,
#ifdef HAVE_GL_PLANAR
   gl3_import_movie_frame,
#else
   NULL, /* import_movie_frame */
#endif
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_GL_FRAME_MEM
   gl3_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0,    /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   NULL, /* driver_pacing_set */
   NULL, /* driver_pacing_wait */
   NULL, /* driver_pacing_mark */
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   NULL, /* present_immediate */
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
#ifdef GL_CAPTURE_LATER
   gl3_read_viewport_begin,
#else
   NULL, /* read_viewport_begin */
#endif
   gl3_load_menu_masks,
   NULL, /* record_acquire */
#ifdef HAVE_SLANG
   gl3_grow_view_count,
#else
   NULL, /* grow_view_count */
#endif
   true  /* shader_off_posts */
};

static void gl3_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   (void)data;
   *iface = &gl3_poke_interface;
}

#ifdef HAVE_GFX_WIDGETS
static bool gl3_gfx_widgets_enabled(void *data) { return true; }
#endif

static unsigned gl3_wrap_type_to_enum(enum gfx_wrap_type type)
{
   switch (type)
   {
      case RARCH_WRAP_BORDER:
#ifdef HAVE_OPENGLES3
         /* GLES does not support CLAMP_TO_BORDER until GLES 3.2.
          * It is a deprecated feature in general. */
         return GL_CLAMP_TO_EDGE;
#else
         return GL_CLAMP_TO_BORDER;
#endif
      case RARCH_WRAP_EDGE:
         return GL_CLAMP_TO_EDGE;
      case RARCH_WRAP_REPEAT:
         return GL_REPEAT;
      case RARCH_WRAP_MIRRORED_REPEAT:
         return GL_MIRRORED_REPEAT;
      default:
         break;
   }

   return 0;
}

static bool gl3_has_windowed(void *data)
{
   gl3_t *gl        = (gl3_t*)data;
   if (gl && gl->ctx_driver)
      return gl->ctx_driver->has_windowed;
   return false;
}

static bool gl3_focus(void *data)
{
   gl3_t *gl        = (gl3_t*)data;
   if (gl && gl->ctx_driver && gl->ctx_driver->has_focus)
      return gl->ctx_driver->has_focus(gl->ctx_data);
   return true;
}

static font_renderer_t gl3_raster_font = {
   gl3_raster_font_init,
   gl3_raster_font_free,
   gl3_raster_font_render_msg,
   "glcore",
   gl3_raster_font_get_glyph,
   gl3_raster_font_bind_block,
   gl3_raster_font_flush_block,
   gl3_raster_font_get_message_width,
   gl3_raster_font_get_line_metrics
};

video_driver_t video_gl3 = {
   gl3_init,
   gl3_frame,
   gl3_set_nonblock_state,
   gl3_alive,
   gl3_focus,
   gl3_suppress_screensaver,
   gl3_has_windowed,
   gl3_set_shader,
   gl3_free,
   "glcore",
   gl3_set_viewport_wrapper,
   gl3_set_rotation,
   gl3_viewport_info,
   gl3_read_viewport,
#ifdef HAVE_OVERLAY
   gl3_get_overlay_interface,
#endif
   gl3_get_poke_interface,
   gl3_wrap_type_to_enum,
#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
   gl3_shader_load_begin,
   gl3_shader_load_step,
#else
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#endif
#ifdef HAVE_GFX_WIDGETS
   gl3_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   gl3_read_viewport_hdr,
   &gl3_raster_font,
#ifdef HAVE_OPENXR
#ifdef HAVE_GL3_XR
   gl3_set_vr_content_info,
#else
   NULL, /* set_vr_content_info */
#endif
#endif
   gl3_read_viewport_bgrx,
   true, /* max_geometry_in_place */
   true, /* views_images */
#ifdef HAVE_SLANG
   1u << RARCH_SHADER_SLANG, /* screen_presets */
#else
   0,   /* screen_presets */
#endif
   0,   /* unpadded_tail_alignment */
#if (defined(HAVE_SLANG) || defined(HAVE_GLSL)) && defined(HAVE_THREADS)
   true, /* shader_loads_away, when its context driver can */
#else
   false, /* shader_loads_away */
#endif
   true /* source_10bit_sdr */
};

#ifdef HAVE_GL_MENU_BLOOM
static unsigned gfx_display_gl3_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return 0;
   if ((dims = gl_menu_bloom_begin(&gl->menu_bloom, dims, gl->ui_fbo, true,
#ifdef HAVE_OPENGLES
         true,
#else
         false,
#endif
         defer)))
      return dims;
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   return 0;
}

static void gfx_display_gl3_bloom_end(void *data, unsigned dims, bool defer)
{
   gl3_t *gl = (gl3_t*)data;
   gl_menu_bloom_end(gl->menu_bloom, dims, defer);
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
}

static void gfx_display_gl3_bloom_composite(void *data, unsigned dims)
{
   gl3_t *gl = (gl3_t*)data;
   gl_menu_bloom_composite(gl->menu_bloom, dims);
}
#endif

#ifdef HAVE_GL_MENU_BLUR
static bool gfx_display_gl3_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   bool blurred;
   gl3_t *gl = (gl3_t*)data;
   if (!gl)
      return false;
   blurred = gl_menu_blur(&gl->menu_bloom, video_dims, gl->ui_fbo,
         x, y, dims, alpha, dim, true,
#ifdef HAVE_OPENGLES
         true
#else
         false
#endif
         );
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   if (gl->ui_scissor)
      glEnable(GL_SCISSOR_TEST);
   return blurred;
}
#endif

#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
#include "../common/hdr_viewer_colour.h"
#endif

#ifdef HAVE_SLANG

static bool gfx_display_gl3_media_slang_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   gl3_t *gl = (gl3_t*)data;
   gl3_filter_chain_t *chain;
   struct gl3_filter_chain_texture texture;
   struct gl3_viewport vp;
   static const float mvp[16] = {
      2,0,0,0, 0,-2,0,0, 0,0,-1,0, -1,1,0,1
   };
   struct video_shader *live, *preset;
   GLint format;
   GLuint resolved;
   unsigned i;
   (void)video_dims;
   if (!gl || !gl->media_shader_enabled || !gl->filter_chain
         || !*gl->views.preset || (gl->media_shader_tried && !gl->media_shader_chain)
         || !image || !VIDEO_SCALE_W(source_dims) || !VIDEO_SCALE_H(source_dims))
      return false;
   if (!gl->media_shader_tried && video_driver_views_load_want())
   {
      gl->media_shader_used   = true;
      gl->media_shader_wanted = true;
      return false;
   }
   resolved = gl3_media_resolve_into(gl, (GLuint)image, gl->ui_fbo);
   if (!resolved) return false; /* no free RGB version: retain direct drawing */
   gl->media_shader_used = true;
   if (     !(chain = gl3_media_chain(gl, NULL))
         || (     gl->scrgb.active && gl3_fp16_is((GLuint)image)
               && !gl3_filter_chain_converts_viewer(chain)))
   {
      glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl->ui_fbo);
      glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
            VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
      return false;
   }
   live = gl3_filter_chain_get_preset(gl->filter_chain);
   preset = gl3_filter_chain_get_preset(chain);
   if (live && preset && live->num_parameters == preset->num_parameters)
      for (i = 0; i < live->num_parameters; i++)
         video_shader_param_set(&preset->parameters[i],
               video_shader_param_get(&live->parameters[i]));
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, resolved);
#ifndef HAVE_OPENGLES
   if (gl->media_borrow_texture != image)
   {
      GLint mip_width = 0;
      glGetTexLevelParameteriv(GL_TEXTURE_2D, 0,
            GL_TEXTURE_INTERNAL_FORMAT, &gl->media_borrow_format);
      glGetTexLevelParameteriv(GL_TEXTURE_2D, 1, GL_TEXTURE_WIDTH, &mip_width);
      gl->media_borrow_single_level = mip_width == 0;
      gl->media_borrow_texture = image;
   }
   format = gl->media_borrow_format;
#else
   format = GL_RGBA8;
#endif
   texture.image = resolved;
   texture.dims = source_dims;
   texture.padded_dims = source_dims;
   texture.origin = 0;
   texture.format = (GLenum)format;
   vp.pos = pos;
   vp.dims = dims;
   glDisable(GL_BLEND);
   glDisable(GL_SCISSOR_TEST);
   gl3_filter_chain_set_frame_count(chain, gl->media_shader_frame);
   gl3_filter_chain_set_frame_direction(chain, 1);
   gl3_filter_chain_set_frame_time_delta(chain,
         (uint32_t)video_driver_get_frame_time_delta_usec());
   gl3_filter_chain_set_original_fps(chain, video_driver_get_original_fps());
   gl3_filter_chain_set_shader_subframes(chain, 1);
   gl3_filter_chain_set_current_shader_subframe(chain, 1);
   gl3_filter_chain_set_rotation(chain, 0);
   gl3_filter_chain_set_core_aspect(chain,
         (float)VIDEO_SCALE_W(source_dims) / VIDEO_SCALE_H(source_dims));
   gl3_filter_chain_set_core_aspect_rot(chain,
         (float)VIDEO_SCALE_W(source_dims) / VIDEO_SCALE_H(source_dims));
   {
      float rows[12];
      hdr_viewer_colour_rows(rows, gl->scrgb.active && format == GL_RGBA16F,
            gl->scrgb.menu_nits, gl->scrgb.expand_gamut);
      gl3_filter_chain_set_viewer_colour(chain, rows);
   }
   gl->media_history.managed = gl->media_last_texture == image;
   gl->media_history_texture = image;
#ifndef HAVE_OPENGLES
   gl3_filter_chain_set_history_borrow(chain, gl->media_borrow_single_level
         && (format == GL_RGBA8 || format == GL_RGBA16F));
#else
   {
      gl_media_pool_t *pool = gl_media_pool_find(gl->media_pool, (GLuint)image);
      gl3_filter_chain_set_history_borrow(chain, pool && pool->eligible
            && (pool->format == GL_RGBA8 || pool->format == GL_RGBA16F));
   }
#endif
   gl3_filter_chain_set_input_texture_history(chain, &texture, &gl->media_history);
   gl3_filter_chain_build_offscreen_passes(chain, &vp);
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl->ui_fbo);
   gl3_filter_chain_build_viewport_pass(chain, &vp, mvp);
   gl3_filter_chain_end_frame(chain);
   {
      gl_media_pool_t *pool=gl_media_pool_find(gl->media_pool,(GLuint)image);
      if (pool)
      {
         GLint filter[4];
         gl3_filter_chain_source_sampler(chain,filter);
         gl_media_pool_sync_sampler(pool,filter);
      }
   }
   glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)gl->ui_fbo);
   glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos),
         VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
   if (gl->ui_blend) glEnable(GL_BLEND);
   if (gl->ui_scissor) glEnable(GL_SCISSOR_TEST);
   return true;
}
#endif

#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
static bool gfx_display_gl3_media_shader_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
#ifdef HAVE_GLSL
   gl3_t *gl = (gl3_t*)data;
   float rows[12];
   gl_media_keep_t keep;
   gl_media_pool_t *pool;
   bool hdr = gl && gl->scrgb.active && gl3_fp16_is((GLuint)image);
   if (!gl)
      return false;
   pool         = gl_media_pool_find(gl->media_pool, (GLuint)image);
   keep.filter  = pool ? pool->filter : NULL;
   keep.target  = gl->ui_fbo;
   keep.vp_pos  = gl->vp.pos;
   keep.vp_dims = gl->vp.dims;
   keep.blend   = gl->ui_blend;
   keep.scissor = gl->ui_scissor;
   if (hdr) hdr_viewer_colour_rows(rows, true, gl->scrgb.menu_nits,
         gl->scrgb.expand_gamut);
#ifdef HAVE_GL_PLANAR
   if (gl && gl->media_shader_enabled && gl->chain.active
         && gl->chain.shader == &gl_glsl_backend)
   {
      struct gl_planar_sample sample;
      /* what has been converted already is there to read */
      if (     gl_planar_pending(&gl->planar, (unsigned)image, NULL, NULL)
            && gl_glsl_media_planar_pays(gl->chain.shader_data, source_dims, dims)
            && gl_planar_sample_info(&gl->planar, (unsigned)image, &sample)
            && gl_glsl_set_media_planar(gl->chain.shader_data, &sample, false))
      {
         bool drawn = gl3_media_shader_draw(&gl->media_legacy_shader, gl,
               gl->chain.shader, gl->chain.shader_data, image, source_dims, pos,
               dims, gl->media_shader_frame, NULL, false, &keep);
         gl_glsl_set_media_planar(gl->chain.shader_data, NULL, false);
         if (drawn) return true;
      }
   }
#endif
   if (gl && gl->chain.active && gl->chain.shader)
      return gl->media_shader_enabled && gl->chain.shader_data
         && gl->chain.shader->num_shaders(gl->chain.shader_data) && gl3_media_shader_draw(
            &gl->media_legacy_shader, gl, gl->chain.shader, gl->chain.shader_data,
            gl3_media_resolve_into(gl, (GLuint)image, gl->ui_fbo), source_dims, pos, dims,
            gl->media_shader_frame, hdr ? rows : NULL,
            gl->media_last_texture == image, &keep);
#endif
#ifdef HAVE_SLANG
   return gfx_display_gl3_media_slang_draw(data, image, source_dims,
         video_dims, pos, dims);
#else
   (void)video_dims;
   return false;
#endif
}
#endif

#ifdef HAVE_SLANG
static enum video_texture_update gfx_display_gl3_music_upload(void *data,
      uintptr_t texture, unsigned row, const void *pixels)
{
   gl3_t *gl = (gl3_t*)data;
   if (!gl || !pixels || !texture || row >= 256 || !gl->pipelines.music_mesh) return VIDEO_TEXTURE_UPDATE_REFUSED;
   glActiveTexture(GL_TEXTURE0); glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
   glBindTexture(GL_TEXTURE_2D, (GLuint)texture);
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, row, 484, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
   glBindTexture(GL_TEXTURE_2D, 0);
   return VIDEO_TEXTURE_UPDATE_DONE;
}
#endif

gfx_display_ctx_driver_t gfx_display_ctx_gl3 = {
   gfx_display_gl3_draw,
   gfx_display_gl3_draw_pipeline,
   gfx_display_gl3_blend_begin,
   gfx_display_gl3_blend_end,
   gfx_display_gl3_get_default_mvp,
   gfx_display_gl3_get_default_vertices,
   gfx_display_gl3_get_default_tex_coords,
   &gl3_raster_font,
   GFX_VIDEO_DRIVER_OPENGL_CORE,
   "glcore",
   false,
   true,
   gfx_display_gl3_scissor_begin,
   gfx_display_gl3_scissor_end,
#ifdef HAVE_SLANG
   gfx_display_gl3_mesh_draw,
#else
   NULL,
#endif
#ifdef HAVE_GL_MENU_BLOOM
   gfx_display_gl3_bloom_begin,
   gfx_display_gl3_bloom_end,
   gfx_display_gl3_bloom_composite,
#else
   NULL, NULL, NULL,
#endif
#if defined(HAVE_SHADERPIPELINE) && (defined(HAVE_SLANG) || defined(HAVE_GLSL))
   gfx_display_gl3_effect_install,
#else
   NULL,
#endif
#if defined(HAVE_SLANG) || defined(HAVE_GLSL)
   gfx_display_gl3_media_shader_draw,
#else
   NULL,
#endif
#ifdef HAVE_GL_MENU_BLUR
   gfx_display_gl3_blur_rect,
#else
   NULL,
#endif
#ifdef HAVE_SLANG
   gfx_display_gl3_music_upload,
#else
   NULL,
#endif
};
