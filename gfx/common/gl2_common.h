/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  copyright (c) 2011-2017 - Daniel De Matteis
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

#ifndef __GL2_COMMON_H
#define __GL2_COMMON_H

#include <boolean.h>
#include <string.h>
#include <libretro.h>
#include <retro_common_api.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <gfx/math/matrix_types.h>
#include <gfx/scaler/scaler.h>
#include <glsym/glsym.h>
#include <formats/image.h>
#include <retro_atomic.h>

#include "../video_driver.h"
#include "../video_frame_held.h"
#include "gl_record.h"
#include "gl_common.h"
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_GLSL)
#include "../drivers_shader/shader_glsl.h"
#endif
/* The menu effects: made from GLSL, or from Cg where the build has no
 * GLSL or an effect's GLSL will not build */
#if defined(HAVE_SHADERPIPELINE) && defined(HAVE_CG) && !defined(HAVE_OPENGLES)
#define GL2_EFFECT_CG
#include "../drivers_shader/shader_gl_cg.h"
#endif
#if defined(HAVE_SHADERPIPELINE) && (defined(HAVE_GLSL) || defined(GL2_EFFECT_CG))
#define GL2_EFFECTS
#endif

/* A software core's frames sampled where it writes them, on KMS */
#if defined(HAVE_KMS) && defined(HAVE_EGL) && !defined(HAVE_PSGL)
#define GL2_KMS_FRAMES
#include "egl_gbm_frames.h"
#endif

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

RETRO_BEGIN_DECLS

typedef struct gl2 gl2_t;

/* How many of each view's copies a preset can read: the newest and
 * up to seven before it */
#define GL2_VIEWS_HISTORY 8
/* A view's copies, earlier frames and feedback by its index; an image
 * screen's drawn through a chain after the views' */
#define GL2_VIEWS_SLOTS (RETRO_VIDEO_VIEWS_MAX + RETRO_VIDEO_SCREENS_MAX)

/* A render target views draw into: a texture and its framebuffer */
struct gl2_views_fbo
{
   GLuint fbo;
   GLuint tex;
   bool   low_bpc;
};

/* A program views draw with, and where its uniforms are */
struct gl2_views_prog
{
   GLuint prog;
   GLint  loc_mvp;
   GLint  loc_uv;
   GLint  loc_clamp;
   GLint  loc_height;
   GLint  loc_tex_size;
   GLint  loc_compose;
};

/* A window of screens' own: the context's record, which stays put
 * until its destroy, and what the views draw into it with */
struct gl2_window
{
   video_window_native_t native;
   /* Anaglyph and interlaced draw both eyes into it first */
   struct gl2_views_fbo  canvas;
   video_views_target_t  canvas_target;
   unsigned              compose_failed_dims;
   bool                  compose_failed;
   bool                  compose_failed_stock;
};

enum gl2_flags
{
   GL2_FLAG_TEXTURE_MIPMAP         = (1 <<  0),
   GL2_FLAG_SHOULD_RESIZE          = (1 <<  1),
   GL2_FLAG_HAVE_MIPMAP            = (1 <<  2),
   GL2_FLAG_QUITTING               = (1 <<  3),
   GL2_FLAG_FULLSCREEN             = (1 <<  4),
   GL2_FLAG_KEEP_ASPECT            = (1 <<  5),
   GL2_FLAG_HAVE_FBO               = (1 <<  6),
   GL2_FLAG_HW_RENDER_USE          = (1 <<  7),
   GL2_FLAG_FBO_INITED             = (1 <<  8),
   GL2_FLAG_FBO_FEEDBACK_ENABLE    = (1 <<  9),
   GL2_FLAG_HW_RENDER_FBO_INIT     = (1 << 10),
   GL2_FLAG_SHARED_CONTEXT_USE     = (1 << 11),
   GL2_FLAG_CORE_CONTEXT_IN_USE    = (1 << 12),
   GL2_FLAG_HAVE_SYNC              = (1 << 13),
   GL2_FLAG_HAVE_UNPACK_ROW_LENGTH = (1 << 14),
   GL2_FLAG_HAVE_ES2_COMPAT        = (1 << 15),
   GL2_FLAG_PBO_READBACK_ENABLE    = (1 << 16),
   GL2_FLAG_OVERLAY_ENABLE         = (1 << 17),
   GL2_FLAG_OVERLAY_FULLSCREEN     = (1 << 18),
   GL2_FLAG_MENU_TEXTURE_ENABLE    = (1 << 19),
   GL2_FLAG_MENU_TEXTURE_FULLSCREEN= (1 << 20),
   GL2_FLAG_NONE                   = (1 << 21),
   GL2_FLAG_FRAME_DUPE_LOCK        = (1 << 22),
   GL2_FLAG_ICON_STORAGE           = (1 << 23),
   /* Latched at init: the wrapper was active and the driver
    * configuration allowed a hw ring when this context came up.
    * core_context_is_mains() reads this instead of consulting the
    * live settings from the frame path (the video thread, with the
    * main thread running free). */
   GL2_FLAG_HW_RING_EXPECTED = (1 << 27),
   /* overlay_tex names belong to the overlay pack (load_textures):
    * not deleted with the page. */
   GL2_FLAG_OVERLAY_BORROWED       = (1 << 28),
   /* GPU recording is on: taken from the frame the frontend hands over,
    * so this thread never reads the recording state the main thread
    * writes (video_frame_info_t::gpu_recording). */
   GL2_FLAG_GPU_RECORDING          = (1 << 24),
   /* What the last frame said context scaling should be:
    * set_aspect_ratio() runs on the video thread under the threaded
    * wrapper, and reading the setting there races the menu writing it. */
   GL2_FLAG_CTX_SCALING            = (1 << 25),
   /* What the last frame said the menu filter should be:
    * set_texture_frame() is applied by the video thread in
    * thread_update_driver_state(), and reading the setting there races
    * the menu writing it. */
   GL2_FLAG_MENU_LINEAR_FILTER     = (1 << 26),
   /* How the passes' textures were last made, by init or set_shader:
    * a frame past the textures makes them again on the video thread,
    * and reading the settings there races the menu writing them. */
   GL2_FLAG_FBO_SMOOTH             = (1 << 29),
   GL2_FLAG_FBO_SRGB_DISABLE       = (1 << 30)
};

#ifdef GL2_EFFECTS
struct gl2_effect
{
#ifdef HAVE_GLSL
   gl_glsl_effect_t glsl;
#endif
#ifdef GL2_EFFECT_CG
   gl_cg_effect_t cg;
#endif
   unsigned flags;
   bool is_cg;
};
#endif

struct gl2
{
   struct gl_media_shader *media_shader;
   struct gl_media_pool *media_pool;
   unsigned media_pool_capabilities;
   /* 1 << TEXTURE_GPU_FORMAT_BCn for each one uploadable as-is */
   uint16_t texture_bc_formats;
   uintptr_t media_last_texture;
   uint64_t media_shader_frame;
   bool media_shader_enabled;
   /* gfx_display meshes kept on the GPU, by mesh id: vertices, and
    * indices where the mesh has them. GL retires a deleted buffer once
    * nothing in flight reads it, so the one drawn longest ago simply
    * gives way when all are taken. */
   struct
   {
      GLuint vbo;
      GLuint ibo;
      uint64_t last_draw;
      uint32_t id;
   } meshes[8];
   uint64_t mesh_draws;
   struct
   {
      GLuint vbo;
      void *fence;
      unsigned capacity;
      bool busy;
   } mesh_stream[3];
#ifdef GL2_EFFECTS
   /* The menu effects' programs, as installed: GLSL, or Cg when cg */
   struct gl2_effect effects[16];
   unsigned effect_count;
#endif
#ifdef HAVE_GL_MENU_BLOOM
   gl_menu_bloom_t *menu_bloom;
#endif
   /* Put back after a draw with states of its own, without asking GL:
    * the framebuffer the UI is drawn into, -1 where only GL knows, and
    * whether the menu has blending and the scissor test on */
   GLint ui_fbo;
   bool ui_blend;
   bool ui_scissor;
   GLint max_texture_size; /* GL_MAX_TEXTURE_SIZE; 0 until asked */
   const shader_backend_t *shader;
   void *shader_data;
#if defined(HAVE_MENU) && defined(HAVE_GLSL)
   char *preview_path;
   bool preview_active;
#endif
   void *renderchain_data;
   void *ctx_data;
   const gfx_ctx_driver_t *ctx_driver;
#ifdef HAVE_THREADS
   /* The context presets are built in on a task's thread, made for the
    * first of them */
   gfx_ctx_shared_context_t load_ctx;
   bool load_ctx_ready;
   bool load_ctx_refused;
#endif
   void *empty_buf;
   void *conv_buffer;
   struct gl_capture *capture;
   const float *vertex_ptr;
   const float *white_color_ptr;
   float *overlay_vertex_coord;
   float *overlay_tex_coord;
   float *overlay_color_coord;

   int version_major;
   int version_minor;

   GLuint tex_mag_filter;
   GLuint tex_min_filter;
   GLuint fbo_feedback;
   GLuint fbo_feedback_texture;
   GLuint pbo;
   GLuint *overlay_tex;
   GLuint menu_texture;
   /* Sampled by a quad drawn with no texture: solid colour */
   GLuint white_texture;
   /* Copy of the last presented backbuffer, taken with
    * glCopyTexSubImage2D before the swap of a frame() that asked for it
    * (retain_output), plus the group that frame put on screen for
    * present_last() to replay. GL 1.1 / GLES2, so every context. */
   GLuint retained_texture;
   /* In VIDEO_SCALE_PACK's layout. */
   unsigned retained_dims;
   unsigned retained_light;
   unsigned retained_dark;
   GLuint texture[GFX_MAX_TEXTURES];
   GLuint hw_render_fbo[GFX_MAX_TEXTURES];
   /* The threaded wrapper's hardware ring: the fence the core's thread
    * placed after rendering into each slot's texture, for the frame on
    * this thread to wait before reading it. Sync objects are shared
    * between the two contexts (GL_HW_RING_SYNC_SWAP). */
   GL_HW_RING_SYNC_T hw_ring_sync[3];
   void *hw_ring_done_sync; /* taken ahead of the swap */
   gl_record_t record;

   uint32_t flags;
   /* The threaded wrapper's hardware ring is driving this driver: set
    * and cleared on the core's thread, read on the video thread. Kept
    * apart from flags, whose bits the video thread moves: a bit the
    * core's thread moved in the same word could be lost either way. */
   retro_atomic_int_t hw_ring;

   /* In VIDEO_SCALE_PACK's layout. */
   unsigned video_dims;

   unsigned tex_index; /* For use with PREV. */
   /* The software frame texture[tex_index] holds, for its redraws */
   video_frame_held_t frame_held;
   unsigned textures;
   unsigned fbo_feedback_pass;
   unsigned rotation;
   /* The viewport the last frame went out at, and the streaming
    * texture's size, both in VIDEO_SCALE_PACK's layout. */
   unsigned out_vp_dims;
   unsigned tex_dims;
   unsigned base_size; /* 2 or 4 */
   unsigned overlays;
   unsigned last_width[GFX_MAX_TEXTURES];
   unsigned last_height[GFX_MAX_TEXTURES];

   float menu_texture_alpha;

   GLenum internal_fmt;
   GLenum texture_type; /* RGB565 or ARGB */
   GLenum texture_fmt;
   GLenum wrap_mode;

   struct video_viewport vp;                          /* int alignment */
   math_matrix_4x4 mvp_rotated, mvp_no_rot;
   const math_matrix_4x4 *mvp;
   struct video_coords coords;                        /* ptr alignment */
   struct scaler_ctx scaler;
   video_info_t video_info;
   struct video_tex_info tex_info;                    /* unsigned int alignment */
   struct video_tex_info prev_info[GFX_MAX_TEXTURES]; /* unsigned alignment */
   struct video_fbo_rect fbo_rect[GFX_MAX_SHADERS];   /* unsigned alignment */

#ifdef HAVE_GL_TEXTURE_LEND
   gl_texture_lend_t *lend;
#endif
#ifdef HAVE_GL_FRAME_MEM
   gl_frame_mem_t *frame_mem;
   gl_sw_fb_t sw_fb;
#endif
#ifdef GL2_KMS_FRAMES
   egl_gbm_frames_t *kms_frames;
   /* Could not be made: frames are uploaded */
   bool kms_frames_off;
#endif
#ifdef HAVE_GL_PLANAR
   gl_planar_t planar;
#ifdef HAVE_GL_NVDEC
   struct gl_nvdec *nvdec;
#endif
   /* A movie frame shown in the core frame's place: converted from
    * the media core's planes, drawn until a core frame comes */
   GLuint movie_texture;
   unsigned movie_dims;
   bool movie_pending;  /* a frame imported since the last draw */
#endif
   /* At init: textures take half floats (TEXTURE_GPU_FORMAT_RGBA16F) */
   bool fp16_textures;
   /* At init: planar frames can be drawn into a texture
    * (GL2_FLAG_HAVE_FBO). Read by the main thread with threaded video,
    * where flags is not read. */
   bool planar_target;
   /* At init: ARB_sync is there (GL2_FLAG_HAVE_SYNC). Read by the
    * ring's capture on the core's thread, where flags is not read. */
   bool hw_ring_have_sync;
   /* scRGB (FP16) default framebuffer support (Windows/WGL HDR):
    * everything renders into this SDR offscreen and one GLSL 1.20
    * pass encodes it into the FP16 backbuffer at end of frame.
    * All zero / inactive on SDR contexts. */
   struct
   {
      GLuint fbo;
      GLuint tex;
      GLuint program;
      GLint  loc_tex;
      GLint  loc_nits;
      GLint  loc_expand;
      unsigned dims;
      /* Separate layer for the SDR UI when the content is PQ: one
       * encode cannot treat some pixels as Rec.2020 PQ and others as
       * gamma. Mirrors the glcore driver's ui_fbo/ui_tex. */
      GLuint   ui_fbo;
      GLuint   ui_tex;
      GLint    loc_ui_tex;
      GLint    loc_mode;
      GLint    loc_ui_nits;
      GLint    loc_out_pq;
      /* Draws a half-float texture, linear scRGB, into the SDR layer
       * as the encode's inverse (gl2_linear_program) */
      GLuint   lin_program;
      GLint    lin_loc_mvp;
      GLint    lin_loc_tex;
      GLint    lin_loc_params;
      bool     lin_tried;
      bool   active;
      /* At init: the SDR layer can be RGBA16F, so a linear texture
       * keeps what is above menu white (TEXTURE_GPU_FORMAT_SCRGB) */
      bool     fp16_ok;
      /* The layer the UI draws into is RGBA16F */
      bool     tex_fp16;
      /* The layers were last made for an RGBA16F UI layer */
      bool     fp16_made;
      /* The backbuffer is 10-bit Rec.2020 PQ, not FP16 scRGB */
      bool   pq_out;
      /* The HDR settings this frame carried (video_frame_info_t), so the
       * thread that draws never reads what the menu writes */
      float    menu_nits;
      float    paper_white_nits;
      unsigned expand_gamut;
   } scrgb;

   /* Views, drawn straight from the frame as the stock shader draws
    * it, or with a preset through its passes, one view after another.
    * A view's chain is the driver itself, or its screen's own file's
    * instance. The canvas holds both eyes for anaglyph and interlaced,
    * the UI layer the UI drawn once for both eyes. */
   struct
   {
      video_views_chains_t  chains;
      /* The main preset's instance, for the main thread: shader_data is
       * a screen's own while a view is drawn through it */
      void                 *main_shader_data;
      /* Screens' own presets: built and not yet taken, and each slot's */
      video_views_own_t     own;
      struct gl2_views_fbo  canvas;
      struct gl2_views_fbo  stack_canvas;
      struct gl2_views_fbo  member;
      struct gl2_views_fbo  ui;
      video_views_target_t  canvas_target;
      video_views_target_t  stack_target;
      video_views_target_t  member_target;
      video_views_target_t  ui_target;
      video_views_ui_dims_t saved;
      struct gl2_views_prog rect;
      struct gl2_views_prog compose;
      struct gl2_views_prog layer;
      struct gl2_views_prog anaglyph;
      struct gl2_views_prog interlaced;
      /* With a preset each view is drawn from a copy of its own, the
       * last few kept for a preset that reads earlier frames: head is
       * the newest, prev what the preset reads as earlier ones. */
      GLuint                tex[GL2_VIEWS_SLOTS][GL2_VIEWS_HISTORY];
      unsigned              tex_dims[GL2_VIEWS_SLOTS][GL2_VIEWS_HISTORY];
      /* Made for a software frame's view written straight in, as the
       * frame's textures are, not for a copy drawn into it */
      bool                  tex_written[GL2_VIEWS_SLOTS][GL2_VIEWS_HISTORY];
      /* Its min filter and wrap as last set, wrap in the high half; 0
       * none yet */
      unsigned              tex_params[GL2_VIEWS_SLOTS][GL2_VIEWS_HISTORY];
      unsigned              head[GL2_VIEWS_SLOTS];
      /* An image screen's picture is copied only for a preset reading
       * earlier ones, when new: the one its newest copy holds, by count
       * and texture (each run-ahead instance counts its own) */
      uint8_t               image_copied[RETRO_VIDEO_SCREENS_MAX];
      GLuint                image_copied_tex[RETRO_VIDEO_SCREENS_MAX];
      /* A picture read where it lies: its min filter and wrap as that
       * last set them, as tex_params, on the picture image_params_gen
       * and image_params_tex name; 0 once another draw set its filter */
      unsigned              image_params[RETRO_VIDEO_SCREENS_MAX];
      uint8_t               image_params_gen[RETRO_VIDEO_SCREENS_MAX];
      GLuint                image_params_tex[RETRO_VIDEO_SCREENS_MAX];
      /* A bit a view: written straight in this frame, which the screens'
       * own windows then draw as they are */
      unsigned              written;
      struct video_tex_info prev[GL2_VIEWS_SLOTS][GL2_VIEWS_HISTORY];
      /* What a feedback pass drew for each view the frame before */
      struct gl2_views_fbo  feedback[GL2_VIEWS_SLOTS];
      unsigned              feedback_dims[GL2_VIEWS_SLOTS];
      /* The chain each was made for, as chain_serial counts it */
      unsigned              feedback_chain[GL2_VIEWS_SLOTS];
      /* The chain being drawn: 0 the main preset's, else its own
       * instance's serial, the last of which own_serial holds */
      unsigned              chain_serial;
      unsigned              own_serial;
      unsigned              compose_output_dims;
      /* For the view being drawn: its earlier frames and feedback */
      const struct video_tex_info *prev_cur;
      struct video_tex_info feedback_cur;
      GLuint                copy_fbo;
      GLuint                vbo;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map, sent or not, is drawn whole. */
      retro_atomic_int_t    allowed;
      retro_atomic_int_t    fallback;
      /* A shader preset is loaded */
      bool                  preset;
      bool                  preset_seen;
      bool                  tried;
      bool                  failed;
      bool                  active;
      /* Drawing into the UI layer */
      bool                  ui_pass;
      bool                  direct_seen;
      bool                  written_seen;
      bool                  in_place_seen;
      bool                  own_in_place_seen;
      /* This view: the preset reads the frame where it lies, or an
       * image's picture, in this texture, not a copy; 0 for a copy */
      GLuint                in_place_tex;
      /* Some copy or feedback target is held */
      bool                  copies;
      /* gl2_views_alpha's constant blend is active */
      bool                  alpha_blend;
      bool                  compose_failed;
      bool                  backbuffer_low_bpc;
      /* Each view's prev is filled */
      bool                  prev_live[GL2_VIEWS_SLOTS];
   } views;

#ifdef HAVE_VIDEO_WINDOWS
   /* The screens' own windows, by window id; [0] is the main window
    * and stays unused */
   struct
   {
      struct gl2_window     win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t  held;
      /* gl2_frame()'s, for the preset's passes in them */
      unsigned              frame_count;
      /* The UI layers drawn in another window, in one image, only
       * while they cannot be drawn on that window's back buffer */
      struct gl2_views_fbo  ui;
      video_views_target_t  ui_target;
      /* This frame: the window the UI is still to go in, 0 for none */
      unsigned              ui_window;
      /* This frame: the layers drawn straight on ui_window's back
       * buffer, 0 when the image goes there; their size and message */
      unsigned              ui_direct;
      unsigned              ui_dims;
      const char           *ui_msg;
      /* Each window's last picks: the views wanting own chains, and
       * the image screens wanting chains */
      unsigned              wanted[RETRO_VIDEO_VIEWS_MAX];
      unsigned              images_wanted[RETRO_VIDEO_VIEWS_MAX];
      /* Logged once: a window drew a view straight from the frame */
      bool                  direct_seen;
   } windows;
#endif

#if defined(HAVE_OPENXR) && defined(ANDROID) && defined(HAVE_OPENGLES3)
   /* The framebuffer the headset's tracked eyes are drawn through. */
   GLuint xr_fbo;
#endif
#if defined(HAVE_OPENXR_GL) && !defined(ANDROID)
   /* Desktop headset output, while its host runs; gl2.c's own. */
   struct gl2_desktop_xr *desktop_xr;
#endif
};

bool gl2_load_luts(
      const void *shader_data,
      GLuint *textures_lut);

RETRO_END_DECLS

#endif
