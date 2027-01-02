/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

/* OpenGL 1.x driver.
 *
 * Minimum version : OpenGL 1.1 (1997)
 *
 * We are targeting a minimum of OpenGL 1.1 and the Microsoft
 * "GDI Generic" * software GL implementation.
 * Any additional features added for later 1.x versions should only be
 * enabled if they are detected at runtime. */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <encodings/utf.h>
#include <retro_miscellaneous.h>
#include "../common/hdr_readback.h"
#include "../common/record_ring.h"
#include "../common/video_mvp.h"
#include <formats/image.h>
#include <string/stdstring.h>
#include <retro_math.h>
#include <gfx/video_frame.h>
#include <gfx/scaler/pixconv.h>
#include <memalign.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <retro_environment.h>
#include <retro_inline.h>

#if defined(__APPLE__)
#include <OpenGL/gl.h>
#include <OpenGL/glext.h>
#else
#if defined(_WIN32) && !defined(_XBOX)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#ifdef VITA
#include <vitaGL.h>
#else
#include <GL/gl.h>
#include <GL/glext.h>
#endif
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include <retro_endianness.h>

#include "../font_driver.h"
#include "../video_driver.h"
#include "../gfx_instrument.h"
#include "../video_frame_held.h"
#ifndef VITA
#include "../common/gl_hdr_readback.h"
#endif

#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"

#if defined(_WIN32) && !defined(_XBOX)
#include "../common/win32_common.h"
#endif

#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

#ifdef VITA
#include <defines/psp_defines.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#define GL_RGBA8                    GL_RGBA
#define GL_RGB8                     GL_RGB
#define GL_BGRA_EXT                 GL_RGBA /* Currently unsupported in vitaGL */
#define GL_CLAMP                    GL_CLAMP_TO_EDGE
#endif

#ifndef GL_BGR_EXT
#define GL_BGR_EXT 0x80E0
#endif
#ifndef GL_RGB10_A2
#define GL_RGB10_A2                       0x8059
#endif
#ifndef GL_UNSIGNED_INT_2_10_10_10_REV
#define GL_UNSIGNED_INT_2_10_10_10_REV    0x8368
#endif
#ifndef GL_UNSIGNED_SHORT_5_6_5
#define GL_UNSIGNED_SHORT_5_6_5           0x8363
#endif

#define RARCH_GL1_INTERNAL_FORMAT32 GL_RGBA8
#define RARCH_GL1_TEXTURE_TYPE32    GL_BGRA_EXT
#define RARCH_GL1_FORMAT32          GL_UNSIGNED_BYTE

enum gl1_flags
{
   GL1_FLAG_FULLSCREEN              = (1 << 0),
   GL1_FLAG_MENU_SIZE_CHANGED       = (1 << 1),
   GL1_FLAG_RGB32                   = (1 << 2),
   GL1_FLAG_SUPPORTS_BGRA           = (1 << 3),
   GL1_FLAG_KEEP_ASPECT             = (1 << 4),
   GL1_FLAG_SHOULD_RESIZE           = (1 << 5),
   GL1_FLAG_MENU_TEXTURE_ENABLE     = (1 << 6),
   GL1_FLAG_MENU_TEXTURE_FULLSCREEN = (1 << 7),
   GL1_FLAG_SMOOTH                  = (1 << 8),
   GL1_FLAG_MENU_SMOOTH             = (1 << 9),
   GL1_FLAG_OVERLAY_ENABLE          = (1 << 10),
   GL1_FLAG_OVERLAY_FULLSCREEN      = (1 << 11),
   GL1_FLAG_FRAME_DUPE_LOCK         = (1 << 12),
   /* GL_UNSIGNED_SHORT_4_4_4_4 is core in GL 1.2; on strict 1.1
    * implementations it is provided by GL_EXT_packed_pixels.  When
    * neither is available, the menu path falls back to expanding
    * RGUI's RGBA4444 framebuffer to BGRA8888 on the CPU. */
   GL1_FLAG_SUPPORTS_PACKED_PIXELS  = (1 << 13),
   /* GL_UNSIGNED_SHORT_5_6_5 is GL 1.2 core only; GL_EXT_packed_pixels
    * does not have it.  Without it RGB565 core frames are expanded to
    * BGRA8888 on the CPU. */
   GL1_FLAG_SUPPORTS_RGB565         = (1 << 14),
   /* overlay_tex holds the overlay pack's names (load_textures) */
   GL1_FLAG_OVERLAY_BORROWED        = (1 << 15),
   /* The last presented image carries frontend layers: a duped frame
    * without any is presented once more to take them off */
   GL1_FLAG_UI_PRESENTED            = (1 << 16)
};

/* Layout of the pixels handed to gl1_draw_tex. */
enum gl1_src_fmt
{
   GL1_SRC_XRGB8888 = 0,
   GL1_SRC_RGBA4444,
   GL1_SRC_RGB565
};

/* Self-contained GL entry-point typedefs for the scRGB encode; no
 * dependency on platform glext PFN typedefs (VITA's vitaGL headers do
 * not carry them). APIENTRY matters on 32-bit Windows (stdcall). */
#ifndef APIENTRY
#define APIENTRY
#endif

#ifndef GL_PIXEL_PACK_BUFFER
#define GL_PIXEL_PACK_BUFFER 0x88EB
#endif
#ifndef GL_STREAM_READ
#define GL_STREAM_READ 0x88E1
#endif
#ifndef GL_READ_ONLY
#define GL_READ_ONLY 0x88B8
#endif
#ifndef GL_SYNC_GPU_COMMANDS_COMPLETE
#define GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117
#define GL_SYNC_FLUSH_COMMANDS_BIT    0x00000001
#define GL_TIMEOUT_EXPIRED            0x911B
#define GL_WAIT_FAILED                0x911D
#endif
#ifndef GL_UNSIGNED_INT_8_8_8_8_REV
#define GL_UNSIGNED_INT_8_8_8_8_REV 0x8367
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif

/* Pixel buffers and fences, of GL 2.1 and 3.2, for a screenshot that is
 * not waited for */
typedef void   (APIENTRY *gl1_glGenBuffers_t)(GLsizei n, GLuint *ids);
typedef void   (APIENTRY *gl1_glDeleteBuffers_t)(GLsizei n, const GLuint *ids);
typedef void   (APIENTRY *gl1_glBindBuffer_t)(GLenum target, GLuint id);
typedef void   (APIENTRY *gl1_glBufferData_t)(GLenum target, ptrdiff_t len, const void *data, GLenum usage);
typedef void  *(APIENTRY *gl1_glMapBuffer_t)(GLenum target, GLenum access);
typedef GLboolean (APIENTRY *gl1_glUnmapBuffer_t)(GLenum target);
typedef void  *(APIENTRY *gl1_glFenceSync_t)(GLenum condition, GLbitfield flags);
typedef GLenum (APIENTRY *gl1_glClientWaitSync_t)(void *sync, GLbitfield flags, uint64_t timeout);
typedef void   (APIENTRY *gl1_glDeleteSync_t)(void *sync);

typedef struct
{
   gl1_glGenBuffers_t     GenBuffers;
   gl1_glDeleteBuffers_t  DeleteBuffers;
   gl1_glBindBuffer_t     BindBuffer;
   gl1_glBufferData_t     BufferData;
   gl1_glMapBuffer_t      MapBuffer;
   gl1_glUnmapBuffer_t    UnmapBuffer;
   gl1_glFenceSync_t      FenceSync;
   gl1_glClientWaitSync_t ClientWaitSync;
   gl1_glDeleteSync_t     DeleteSync;
} gl1_later_t;

/* A screenshot under way (read_viewport_begin), as gl_capture.h has it for
 * gl and glcore */
typedef struct
{
   gl1_later_t gl;
   uint8_t *rows;
   void *sync;
   GLuint pbo;
   unsigned dims;
   /* scRGB, half floats: the output's, and not the SDR frame behind it */
   bool hdr;
   bool failed;
} gl1_screenshot_t;

typedef GLuint (APIENTRY *gl1_scrgb_glCreateShader_t)(GLenum type);
typedef void   (APIENTRY *gl1_scrgb_glShaderSource_t)(GLuint shader, GLsizei count, const char **string, const GLint *length);
typedef void   (APIENTRY *gl1_scrgb_glCompileShader_t)(GLuint shader);
typedef void   (APIENTRY *gl1_scrgb_glGetShaderiv_t)(GLuint shader, GLenum pname, GLint *params);
typedef GLuint (APIENTRY *gl1_scrgb_glCreateProgram_t)(void);
typedef void   (APIENTRY *gl1_scrgb_glAttachShader_t)(GLuint program, GLuint shader);
typedef void   (APIENTRY *gl1_scrgb_glLinkProgram_t)(GLuint program);
typedef void   (APIENTRY *gl1_scrgb_glGetProgramiv_t)(GLuint program, GLenum pname, GLint *params);
typedef void   (APIENTRY *gl1_scrgb_glDeleteShader_t)(GLuint shader);
typedef void   (APIENTRY *gl1_scrgb_glDeleteProgram_t)(GLuint program);
typedef void   (APIENTRY *gl1_scrgb_glUseProgram_t)(GLuint program);
typedef GLint  (APIENTRY *gl1_scrgb_glGetUniformLocation_t)(GLuint program, const char *name);
typedef void   (APIENTRY *gl1_scrgb_glUniform1i_t)(GLint location, GLint v0);
typedef void   (APIENTRY *gl1_scrgb_glUniform1f_t)(GLint location, GLfloat v0);
typedef void   (APIENTRY *gl1_scrgb_glGenFramebuffers_t)(GLsizei n, GLuint *framebuffers);
typedef void   (APIENTRY *gl1_scrgb_glBindFramebuffer_t)(GLenum target, GLuint framebuffer);
typedef void   (APIENTRY *gl1_scrgb_glFramebufferTexture2D_t)(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level);
typedef GLenum (APIENTRY *gl1_scrgb_glCheckFramebufferStatus_t)(GLenum target);
typedef void   (APIENTRY *gl1_scrgb_glDeleteFramebuffers_t)(GLsizei n, const GLuint *framebuffers);
typedef void   (APIENTRY *gl1_scrgb_glActiveTexture_t)(GLenum texture);

#ifndef GL_FRAGMENT_SHADER
#define GL_FRAGMENT_SHADER      0x8B30
#endif
#ifndef GL_VERTEX_SHADER
#define GL_VERTEX_SHADER        0x8B31
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS       0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS          0x8B82
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER          0x8D40
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0    0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_RGBA8
#define GL_RGBA8                0x8058
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE        0x812F
#endif

#ifndef VITA
/* Views, from textures of their own each frame's view is written into */
#define GL1_VIEWS
#endif

#ifdef GL1_VIEWS
typedef void (APIENTRY *gl1_glBlendFuncSeparate_t)(GLenum sfactor_rgb,
      GLenum dfactor_rgb, GLenum sfactor_alpha, GLenum dfactor_alpha);

/* A render target views draw into: a texture and its framebuffer */
struct gl1_views_fbo
{
   GLuint fbo;
   GLuint tex;
};
#endif

#ifdef HAVE_THREADS
typedef struct gl1_menu_mem
{
   struct gl1_menu_mem *next;
   void *pixels;
   size_t size;
} gl1_menu_mem_t;
#endif

typedef struct gl1
{
   struct video_viewport vp;
   struct video_coords coords;
   math_matrix_4x4 mvp_rotated, mvp_no_rot;
   const math_matrix_4x4 *mvp;

   void *ctx_data;
   const gfx_ctx_driver_t *ctx_driver;
   struct video_tex_info tex_info;
   uint8_t *readback_buffer_screenshot;
   unsigned readback_dims;
#ifndef VITA
   /* The pending readback goes into this one's own buffer instead */
   gl1_screenshot_t *screenshot;
   /* Or is the scRGB output's, into its buffer as RGB48 with this set. The
    * frame reads it: after its swap the back buffer is undefined. */
   hdr_readback_light_t *readback_light;
   /* All set, or none where the GL has them not */
   gl1_later_t later;
   /* A GPU recording's frames, read into buffers before their swap */
   struct
   {
      record_ring_t ring;
      struct
      {
         void *sync;
         GLuint pbo;
         unsigned pbo_dims;
         unsigned dims;       /* what is visible of vp_dims */
         unsigned vp_dims;
      } slot[RECORD_RING_SLOTS];
      bool active;
   } record;
#endif
   GLuint *overlay_tex;
   float *overlay_vertex_coord;
   float *overlay_tex_coord;
   float *overlay_color_coord;
   const float *vertex_ptr;
   const float *white_color_ptr;
   unsigned char *menu_frame;
   const unsigned char *menu_source;
#ifdef HAVE_THREADS
   gl1_menu_mem_t *menu_mem;
#endif
   /* Where a frame the GL does not take as it is, is converted; made
    * for the first of them */
   unsigned char *video_buf;
   size_t video_buf_cap;
   unsigned char *menu_video_buf;
   size_t menu_frame_cap;
   /* Staging for the CPU BGRA->RGBA swizzle in gl1_draw_tex when the
    * GL lacks GL_EXT_bgra, kept across frames and grown on demand
    * rather than malloc'd and freed per upload. */
   uint8_t *swizzle_buf;
   size_t   swizzle_cap;
   /* Size (VIDEO_SCALE_PACK) and internal format each texture's
    * storage was last specified with.  Frames update it in place with
    * glTexSubImage2D and only respecify when either changes. */
   unsigned tex_store_dims;
   unsigned tex_store_fmt;
   unsigned menu_tex_store_dims;
   unsigned menu_tex_store_fmt;
#ifdef VITA
   /* Vita's GL needs 3-component vertices; this is the expansion
    * scratch for the menu quad and font draws, grown on demand and
    * kept for the driver's lifetime instead of a leaked static that
    * was reallocated on every draw call. */
   float   *vertices3;
   unsigned vertices3_cap;
#endif

   int version_major;
   int version_minor;
   /* The last frame's size, the screen's, and the menu frame's, each
    * in VIDEO_SCALE_PACK's layout. */
   unsigned frame_dims;
   unsigned frame_pitch;
   /* The frame gl1->tex holds, for its redraws */
   video_frame_held_t frame_held;
   unsigned screen_dims;
   unsigned menu_dims;
   unsigned menu_pitch;
   unsigned frame_bits;
   unsigned menu_bits;
   unsigned out_vp_dims;
   unsigned tex_index; /* For use with PREV. */
   unsigned textures;
   unsigned rotation;
   unsigned overlays;

   GLuint tex;
   GLuint menu_tex;
   GLuint texture[GFX_MAX_TEXTURES];

   uint32_t flags;

   /* scRGB (FP16) default framebuffer support (Windows/WGL HDR).
    * The gl1 driver rides the same context-level pixel-format and
    * menu plumbing as gl/glcore; the encode itself needs GLSL and
    * FBO entry points, resolved at runtime via the context's
    * get_proc_address. Any machine driving Windows Advanced Color
    * has them; a true GL 1.x-only context cannot reach HDR output
    * and falls back to direct (dim) rendering with a warning. */
   struct
   {
      gl1_scrgb_glCreateShader_t          CreateShader;
      gl1_scrgb_glShaderSource_t          ShaderSource;
      gl1_scrgb_glCompileShader_t         CompileShader;
      gl1_scrgb_glGetShaderiv_t           GetShaderiv;
      gl1_scrgb_glCreateProgram_t         CreateProgram;
      gl1_scrgb_glAttachShader_t          AttachShader;
      gl1_scrgb_glLinkProgram_t           LinkProgram;
      gl1_scrgb_glGetProgramiv_t          GetProgramiv;
      gl1_scrgb_glDeleteShader_t          DeleteShader;
      gl1_scrgb_glDeleteProgram_t         DeleteProgram;
      gl1_scrgb_glUseProgram_t            UseProgram;
      gl1_scrgb_glGetUniformLocation_t    GetUniformLocation;
      gl1_scrgb_glUniform1i_t             Uniform1i;
      gl1_scrgb_glUniform1f_t             Uniform1f;
      gl1_scrgb_glGenFramebuffers_t       GenFramebuffers;
      gl1_scrgb_glBindFramebuffer_t       BindFramebuffer;
      gl1_scrgb_glFramebufferTexture2D_t  FramebufferTexture2D;
      gl1_scrgb_glCheckFramebufferStatus_t CheckFramebufferStatus;
      gl1_scrgb_glDeleteFramebuffers_t    DeleteFramebuffers;
      GLuint fbo;
      GLuint tex;
      /* Separate layer for the SDR UI when the content is PQ: one
       * encode cannot treat some pixels as Rec.2020 PQ and others as
       * gamma. Mirrors the gl/glcore drivers. */
      GLuint ui_fbo;
      GLuint ui_tex;
      GLuint program;
      GLint  loc_tex;
      GLint  loc_nits;
      GLint  loc_expand;
      GLint  loc_ui_tex;
      GLint  loc_mode;
      GLint  loc_ui_nits;
      gl1_scrgb_glActiveTexture_t ActiveTexture;
      unsigned dims;
      bool   active;
      /* The HDR settings this frame carried (video_frame_info_t), so the
       * thread that draws never reads what the menu writes */
      float    menu_nits;
      float    paper_white_nits;
      unsigned expand_gamut;
   } scrgb;

   /* Captured from video_info_t at init: whether the source frames are
    * packed 2-10-10-10, and whether they are additionally PQ-encoded
    * Rec.2020 (HDR10). Decides the upload format and, for PQ, which of
    * the two reconciliation paths runs (GPU composite under scRGB, CPU
    * tonemap otherwise). */
   bool source_10bit;
   bool source_hdr10;
   /* What the last frame said the menu filter should be:
    * set_texture_frame() is applied by the video thread in
    * thread_update_driver_state(), and reading the setting there races
    * the menu writing it. */
   bool frame_menu_linear_filter;
   /* The pending readback is a GPU recording's (read_viewport_bgrx) */
   bool readback_record;
#ifdef GL1_VIEWS
   /* Views, each drawn from a texture of its own its view of a frame is
    * written straight into, with the size and format its storage was
    * made for. Anaglyph and interlaced blend a canvas of both eyes, and
    * the UI is drawn once into a layer placed in each eye: those need
    * framebuffer objects, and the blend GLSL, where the GL has them. */
   struct
   {
      video_views_chains_t      chains;
      GLuint                    tex[RETRO_VIDEO_VIEWS_MAX];
      unsigned                  tex_store_dims[RETRO_VIDEO_VIEWS_MAX];
      unsigned                  tex_store_fmt[RETRO_VIDEO_VIEWS_MAX];
      struct gl1_views_fbo      canvas;
      struct gl1_views_fbo      ui;
      video_views_target_t      canvas_target;
      video_views_target_t      ui_target;
      video_views_ui_dims_t     saved;
      gl1_glBlendFuncSeparate_t BlendFuncSeparate;
      GLuint                    blend_prog;
      GLint                     loc_mode;
      GLint                     loc_height;
      /* The vertex alpha views are drawn at, gl1_views_alpha's */
      GLfloat                   alpha;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map is drawn whole: the last frame's, or with
       * none whether one would be. */
      retro_atomic_int_t        allowed;
      retro_atomic_int_t        fallback;
      bool                      tried;
      bool                      fbo;
      bool                      active;
      bool                      ui_pass;
      bool                      direct_seen;
   } views;
#endif
   /* The texture has a frame */
   bool frame_drawn;
} gl1_t;

#ifdef VITA
/* Expand 2-component vertices into the driver's 3-component scratch
 * (z = 0) for Vita's GL; returns NULL if the scratch cannot grow. */
static float *gl1_vertices3(gl1_t *gl1, const float *vertex, unsigned n)
{
   unsigned i;
   if (n > gl1->vertices3_cap)
   {
      float *grown = (float*)realloc(gl1->vertices3,
            sizeof(float) * 3 * (size_t)n);
      if (!grown)
         return NULL;
      gl1->vertices3     = grown;
      gl1->vertices3_cap = n;
   }
   for (i = 0; i < n; i++)
   {
      gl1->vertices3[i * 3 + 0] = vertex[i * 2 + 0];
      gl1->vertices3[i * 3 + 1] = vertex[i * 2 + 1];
      gl1->vertices3[i * 3 + 2] = 0.0f;
   }
   return gl1->vertices3;
}
#endif


/* The packed 2-10-10-10 upload needs GL 1.2 packed pixel types, BGRA
 * ordering and the scRGB composite to be worth anything, so the native
 * path is exactly the intersection of the three; everything outside it
 * (true GL 1.1, Vita, missing BGRA) goes through the CPU. */
static bool gl1_source_10bit_native(gl1_t *gl1)
{
   return (gl1->source_10bit || gl1->source_hdr10)
       &&  gl1->scrgb.active
       && (gl1->flags & GL1_FLAG_SUPPORTS_BGRA);
}

#ifndef VITA
/* Defined with the scRGB helpers ahead of gl1_frame; called from
 * gl1_init above them. */
static void gl1_later_resolve(gl1_t *gl1, const char *extensions);
static bool gl1_scrgb_init_program(gl1_t *gl1);
#endif

/* TODO: Move viewport side effects to the caller: it's a source of bugs. */

#define GL1_RASTER_FONT_EMIT(c, vx, vy) \
   font_vertex[     2 * (6 * i + c) + 0]       = (x + (delta_x + off_x + vx * width) * scale) * inv_win_width; \
   font_vertex[     2 * (6 * i + c) + 1]       = (y + (delta_y - off_y - vy * height) * scale) * inv_win_height; \
   font_tex_coords[ 2 * (6 * i + c) + 0]       = (tex_x + vx * width) * inv_tex_size_x; \
   font_tex_coords[ 2 * (6 * i + c) + 1]       = (tex_y + vy * height) * inv_tex_size_y

#define IS_POT(x) (((x) & (x - 1)) == 0)

#define GET_POT(x) (IS_POT((x)) ? (x) : next_pow2((x)))

#define MAX_MSG_LEN_CHUNK 64

typedef struct
{
   gl1_t *gl;
   /* The texels each upload is converted into, grown to the largest
    * one asked for and kept: the whole texture for a respecify, made
    * before the texture takes a grown atlas's size */
   uint8_t *scratch;
   size_t scratch_size;
   GLuint tex;
   unsigned tex_dims;            /* VIDEO_SCALE_PACK, the atlas texture */
   bool respecify;               /* First draw or atlas growth */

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
} gl1_raster_t;

static const GLfloat gl1_menu_vertexes[8]    = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const GLfloat gl1_menu_tex_coords[8]  = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

/* Used for the last pass when rendering to the back buffer. */
static const GLfloat gl1_vertexes_flipped[8] = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

static const GLfloat gl1_vertexes[8]         = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const GLfloat gl1_tex_coords[8]       = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const GLfloat gl1_white_color[16]     = {
   1, 1, 1, 1,
   1, 1, 1, 1,
   1, 1, 1, 1,
   1, 1, 1, 1,
};

/**
 * FORWARD DECLARATIONS
 */
static void gl1_set_viewport(gl1_t *gl1,
      unsigned dims,
      bool force_full, bool allow_rotate);

/**
 * DISPLAY DRIVER
 */

static const float *gfx_display_gl1_get_default_vertices(void)
{
   return &gl1_menu_vertexes[0];
}

static const float *gfx_display_gl1_get_default_tex_coords(void)
{
   return &gl1_menu_tex_coords[0];
}

static void *gfx_display_gl1_get_default_mvp(void *data)
{
   gl1_t *gl1 = (gl1_t*)data;

   if (!gl1)
      return NULL;

   return &gl1->mvp_no_rot;
}

/* Straight alpha. Into the transparent UI layer, alpha accumulates as
 * coverage, so the layer composites as the UI drawn directly would. */
static void gl1_blend_alpha(const gl1_t *gl1)
{
#ifdef GL1_VIEWS
   if (gl1 && gl1->views.ui_pass)
   {
      gl1->views.BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      return;
   }
#endif
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

static void gfx_display_gl1_blend_begin(void *data)
{
   glEnable(GL_BLEND);
   gl1_blend_alpha((const gl1_t*)data);
}

static void gfx_display_gl1_blend_end(void *data)
{
   glDisable(GL_BLEND);
}

static void gfx_display_gl1_draw(gfx_display_ctx_draw_t *draw,
      void *data,
      unsigned video_dims)
{
   const GLfloat *mvp_matrix;
   video_coords_t     coords;
   gl1_t             *gl1          = (gl1_t*)data;

   if (!gl1 || !draw)
      return;

   /* Default the absent streams into a local copy rather than back
    * into the caller's struct; see gfx_display_gl2_draw(). */
   coords                          = *draw->coords;

   if (!coords.vertex)
      coords.vertex                = &gl1_menu_vertexes[0];
   if (!coords.tex_coord)
      coords.tex_coord             = &gl1_menu_tex_coords[0];
   if (!coords.lut_tex_coord)
      coords.lut_tex_coord         = &gl1_menu_tex_coords[0];

   glViewport(VIDEO_POS_X(draw->pos), VIDEO_POS_Y(draw->pos), VIDEO_SCALE_W(draw->dims), VIDEO_SCALE_H(draw->dims));

   /* No texture: the fixed function draws the vertex colours */
   if (draw->texture)
   {
      glEnable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, (GLuint)draw->texture);
   }
   else
      glDisable(GL_TEXTURE_2D);

   mvp_matrix = draw->matrix_data ? (const GLfloat*)draw->matrix_data
      : (const GLfloat*)&gl1->mvp_no_rot;

   glMatrixMode(GL_PROJECTION);
   glPushMatrix();
   glLoadMatrixf(mvp_matrix);

   glMatrixMode(GL_MODELVIEW);
   glPushMatrix();
   glLoadIdentity();

   glEnableClientState(GL_COLOR_ARRAY);
   glEnableClientState(GL_VERTEX_ARRAY);
   glEnableClientState(GL_TEXTURE_COORD_ARRAY);

#ifdef VITA
   glVertexPointer(3, GL_FLOAT, 0,
         gl1_vertices3(gl1, coords.vertex, coords.vertices));
#else
   glVertexPointer(2, GL_FLOAT, 0, coords.vertex);
#endif

   glColorPointer(4, GL_FLOAT, 0, coords.color);
   glTexCoordPointer(2, GL_FLOAT, 0, coords.tex_coord);

   /* Menu draws use a triangle-strip layout. */
   glDrawArrays(GL_TRIANGLE_STRIP, 0, coords.vertices);

   glDisableClientState(GL_COLOR_ARRAY);
   glDisableClientState(GL_TEXTURE_COORD_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);

   if (!draw->texture)
      glEnable(GL_TEXTURE_2D);

   glMatrixMode(GL_MODELVIEW);
   glPopMatrix();
   glMatrixMode(GL_PROJECTION);
   glPopMatrix();

   gl1->coords.color = gl1->white_color_ptr;
}

static void gfx_display_gl1_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   glScissor(x, video_height - y - height, width, height);
   glEnable(GL_SCISSOR_TEST);
}

static void gfx_display_gl1_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   glScissor(0, 0, video_width, video_height);
   glDisable(GL_SCISSOR_TEST);
}

/**
 * FONT DRIVER
 */

static void gl1_raster_font_free(void *data,
      bool is_threaded)
{
   gl1_raster_t *font = (gl1_raster_t*)data;
   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (is_threaded)
      if (
               font->gl
            && font->gl->ctx_driver
            && font->gl->ctx_driver->make_current)
         font->gl->ctx_driver->make_current(true);

   glDeleteTextures(1, &font->tex);

   free(font->scratch);
   free(font);
}

/* Grows the font's upload scratch to @size bytes; false, with it as
 * it was, when that cannot be had */
static bool gl1_raster_font_scratch(gl1_raster_t *font, size_t size)
{
   uint8_t *buf;
   if (size <= font->scratch_size)
      return true;
   if (!(buf = (uint8_t*)malloc(size)))
      return false;
   free(font->scratch);
   font->scratch      = buf;
   font->scratch_size = size;
   return true;
}

/* Desktop GL 2 supports non-power-of-two textures. With fixed-function
 * modulation GL_ALPHA preserves the vertex RGB and scales its alpha,
 * so the A8 atlas can be uploaded directly at its native size. */
static INLINE bool gl1_raster_font_direct(const gl1_raster_t *font)
{
#ifdef VITA
   (void)font;
   return false;
#else
   return font->gl->version_major >= 2;
#endif
}

static unsigned gl1_raster_font_tex_dims(const gl1_raster_t *font)
{
   if (gl1_raster_font_direct(font))
      return VIDEO_SCALE_PACK(font->atlas->width, font->atlas->height);
   return VIDEO_SCALE_PACK(next_pow2(font->atlas->width),
         next_pow2(font->atlas->height));
}

/* Upload the whole atlas on first draw or growth, otherwise just
 * the dirty region. Older contexts and Vita use padded LUMINANCE_ALPHA. */
static bool gl1_raster_font_upload_atlas(gl1_raster_t *font,
      unsigned xy0, unsigned xy1, bool respecify)
{
   unsigned x, y, x0, y0, x1, y1, xe;
   unsigned tex_w     = VIDEO_SCALE_W(font->tex_dims);
   unsigned tex_h     = VIDEO_SCALE_H(font->tex_dims);
   unsigned aw        = font->atlas->width;
   unsigned ah        = font->atlas->height;
   GLint  gl_internal = GL_LUMINANCE_ALPHA;
   GLenum gl_format   = GL_LUMINANCE_ALPHA;
   uint8_t *tmp, *dst;

   if (respecify)
   {
      x0 = 0;
      y0 = 0;
      x1 = tex_w;
      y1 = tex_h;
   }
   else
   {
      x0 = VIDEO_SCALE_W(xy0);
      y0 = VIDEO_SCALE_H(xy0);
      x1 = VIDEO_SCALE_W(xy1);
      y1 = VIDEO_SCALE_H(xy1);
      if (x1 <= x0 || y1 <= y0 || x1 > aw || y1 > ah)
         return true;
   }

#ifndef VITA
   if (gl1_raster_font_direct(font))
   {
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, respecify ? 0 : (GLint)aw);
      if (respecify)
         glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, aw, ah, 0,
               GL_ALPHA, GL_UNSIGNED_BYTE, font->atlas->buffer);
      else
      {
         glTexSubImage2D(GL_TEXTURE_2D, 0, x0, y0, x1 - x0, y1 - y0,
               GL_ALPHA, GL_UNSIGNED_BYTE,
               font->atlas->buffer + (size_t)y0 * aw + x0);
         glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      }
      return true;
   }
#endif

   if (!respecify)
   {
      /* Four texels make eight bytes under any unpack alignment. */
      x0 &= ~3u;
      x1  = (x1 + 3) & ~3u;
      /* Within the texture: an atlas it has not yet followed is larger
       * than it */
      if (x1 > tex_w)
         x1 = tex_w;
      if (y1 > tex_h)
         y1 = tex_h;
      if (x1 <= x0 || y1 <= y0)
         return true;
   }

   if (!gl1_raster_font_scratch(font, (size_t)(x1 - x0) * (y1 - y0) * 2))
      return false;
   tmp = font->scratch;

   dst = tmp;
   for (y = y0; y < y1; y++)
   {
      xe = (y < ah) ? (x1 < aw ? x1 : aw) : x0;
      if (xe > x0)
      {
         const uint8_t *src = font->atlas->buffer + (size_t)y * aw + x0;
         for (x = x0; x < xe; x++)
         {
            *dst++ = 0xff;
            *dst++ = *src++;
         }
      }
      memset(dst, 0, (size_t)(x1 - xe) * 2);
      dst += (size_t)(x1 - xe) * 2;
   }

   /* The temp buffer is a tightly packed GL_LUMINANCE_ALPHA image.
    * Force the pixel-unpack state to match that before uploading.
    * Without this, the upload inherits whatever state the GL context
    * happens to be in at the time of the first font init.
    * In practice on Windows/NVIDIA, GL_UNPACK_ROW_LENGTH can come up
    * non-zero from the WGL/driver setup, which makes glTexImage2D
    * read source rows at the wrong stride. The texture ends up with
    * glyphs shifted into wrong slots — visually the title and sidebar
    * fonts (the first ones uploaded) render as horizontal stripe
    * patterns instead of letters, while later fonts that re-upload
    * after gl1_draw_tex has reset state happen to come out correct.
    *
    * gl3 follows the same pattern in gl3_raster_font_upload_atlas. */
#ifndef VITA
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif

   if (respecify)
      glTexImage2D(GL_TEXTURE_2D, 0, gl_internal,
            tex_w, tex_h,
            0, gl_format, GL_UNSIGNED_BYTE, tmp);
   else
      glTexSubImage2D(GL_TEXTURE_2D, 0, (GLint)x0, (GLint)y0,
            (GLsizei)(x1 - x0), (GLsizei)(y1 - y0),
            gl_format, GL_UNSIGNED_BYTE, tmp);

   return true;
}

static void *gl1_raster_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   gl1_raster_t   *font  = (gl1_raster_t*)calloc(1, sizeof(*font));

   if (!font)
      return NULL;

   font->gl = (gl1_t*)data;

   if (!font_renderer_create_with_preload(
            &font->font_driver,
            &font->font_data, font_path, font_size, FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   if (is_threaded)
      if (
               font->gl
            && font->gl->ctx_driver
            && font->gl->ctx_driver->make_current)
         font->gl->ctx_driver->make_current(false);

   glGenTextures(1, &font->tex);
   glBindTexture(GL_TEXTURE_2D, font->tex);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

   font->atlas      = font->font_driver->get_atlas(font->font_data);
   font->tex_dims   = gl1_raster_font_tex_dims(font);
   /* The atlas may grow, up to the largest texture there is */
   {
      GLint max_tex = 0;
      glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
      if (max_tex > 0)
         font->atlas->max_dims = VIDEO_SCALE_PACK(
               (unsigned)max_tex, (unsigned)max_tex);
   }

   /* Include glyphs requested during layout in the first upload. */
   font->respecify = true;

   glEnable(GL_TEXTURE_2D);
   glBindTexture(GL_TEXTURE_2D, font->gl->texture[font->gl->tex_index]);

   return font;
}

static int gl1_raster_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   gl1_raster_t *font = (gl1_raster_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

static void gl1_raster_font_draw_vertices(
      gl1_t *gl,
      gl1_raster_t *font,
      const video_coords_t *coords)
{
   if (font->respecify)
   {
      if (!gl1_raster_font_upload_atlas(font, 0, 0, true))
         return;
      font->respecify      = false;
      font->atlas->dirty   = false;
   }
   else if (font->atlas->dirty)
   {
      /* Kept dirty, all of it, while a region cannot be sent */
      bool sent = true;
      unsigned r, xy0, xy1;
      for (r = 0; r < font_atlas_dirty_rects(font->atlas); r++)
      {
         font_atlas_dirty_rect(font->atlas, r, &xy0, &xy1);
         if (!gl1_raster_font_upload_atlas(font, xy0, xy1, false))
            sent = false;
      }
      font->atlas->dirty   = !sent;
   }

   glMatrixMode(GL_PROJECTION);
   glPushMatrix();
   glLoadMatrixf(gl->mvp->data);

   glMatrixMode(GL_MODELVIEW);
   glPushMatrix();
   glLoadIdentity();

   glEnableClientState(GL_COLOR_ARRAY);
   glEnableClientState(GL_VERTEX_ARRAY);
   glEnableClientState(GL_TEXTURE_COORD_ARRAY);

#ifdef VITA
   glVertexPointer(3, GL_FLOAT, 0,
         gl1_vertices3(gl, coords->vertex, coords->vertices));
#else
   glVertexPointer(2, GL_FLOAT, 0, coords->vertex);
#endif

   glColorPointer(4, GL_FLOAT, 0, coords->color);
   glTexCoordPointer(2, GL_FLOAT, 0, coords->tex_coord);

   glDrawArrays(GL_TRIANGLES, 0, coords->vertices);

   glDisableClientState(GL_COLOR_ARRAY);
   glDisableClientState(GL_TEXTURE_COORD_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);

   glMatrixMode(GL_MODELVIEW);
   glPopMatrix();
   glMatrixMode(GL_PROJECTION);
   glPopMatrix();
}

#define GL1_RASTER_FONT_FLUSH() \
   do \
   { \
      coords.tex_coord     = font_tex_coords; \
      coords.vertex        = font_vertex; \
      coords.color         = font_color; \
      coords.vertices      = i * 6; \
      coords.lut_tex_coord = NULL; \
      if (font->block) \
         video_coord_array_append(&font->block->carr, &coords, coords.vertices); \
      else \
         gl1_raster_font_draw_vertices(gl, font, &coords); \
      i = 0; \
   } while (0)

static void gl1_raster_font_render_message(gl1_t *gl,
      gl1_raster_t *font, const char *msg, size_t msg_len,
      GLfloat scale, const GLfloat color[4], GLfloat pos_x, GLfloat pos_y,
      float inv_tex_size_x,
      float inv_tex_size_y,
      float win_width,
      float inv_win_height,
      unsigned text_align)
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
   float inv_win_width                    = 1.0f / win_width;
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
      GL1_RASTER_FONT_EMIT(0, 0, 1); /* Bottom-left */ \
      GL1_RASTER_FONT_EMIT(1, 1, 1); /* Bottom-right */ \
      GL1_RASTER_FONT_EMIT(2, 0, 0); /* Top-left */ \
      GL1_RASTER_FONT_EMIT(3, 1, 0); /* Top-right */ \
      GL1_RASTER_FONT_EMIT(4, 0, 0); /* Top-left */ \
      GL1_RASTER_FONT_EMIT(5, 1, 1); /* Bottom-right */ \
      memcpy(&font_color[4 * 6 * i], color_block, sizeof(color_block)); \
      if (++i == MAX_MSG_LEN_CHUNK) \
         GL1_RASTER_FONT_FLUSH(); \
   } while (0)
#define FONT_LAYOUT_LINE_END() \
   do \
   { \
      if (i) \
         GL1_RASTER_FONT_FLUSH(); \
   } while (0)
#include "../font_layout.h"
}

#undef GL1_RASTER_FONT_FLUSH

static void gl1_raster_font_setup_viewport(
      gl1_t *gl,
      unsigned dims,
      gl1_raster_t *font, bool full_screen)
{
   gl1_set_viewport(gl, dims, full_screen, false);
   glEnable(GL_BLEND);
   gl1_blend_alpha(gl);
   glEnable(GL_TEXTURE_2D);
   glBindTexture(GL_TEXTURE_2D, font->tex);
}

/* Asked for before anything is laid out: the atlas may have grown,
 * and the texture coordinates are taken from the texture's size.
 * Reserve any conversion buffer before adopting the new size. */
static void gl1_raster_font_follow_atlas(gl1_raster_t *font)
{
   unsigned tex_dims;
   font->atlas = font->font_driver->get_atlas(font->font_data);
   tex_dims    = gl1_raster_font_tex_dims(font);
   if (tex_dims != font->tex_dims)
   {
      if (     !gl1_raster_font_direct(font)
            && !gl1_raster_font_scratch(font, (size_t)VIDEO_SCALE_W(tex_dims)
                  * VIDEO_SCALE_H(tex_dims) * 2))
         return;
      font->tex_dims  = tex_dims;
      font->respecify = true;
   }
}

static void gl1_raster_font_render_msg(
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
   gl1_raster_t               *font = (gl1_raster_t*)data;
   gl1_t *gl                        = (gl1_t*)userdata;

   if (!font || !msg || !*msg || !gl)
      return;

   gl1_raster_font_follow_atlas(font);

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
   color[0]    = rp.color[0];
   color[1]    = rp.color[1];
   color[2]    = rp.color[2];
   color[3]    = rp.color[3];
   /* If alpha is 0.0f, turn it into default 1.0f */
   if (color[3] <= 0.0f)
      color[3] = 1.0f;


   if (font->block)
      font->block->fullscreen = full_screen;

   {
      /* The font viewport must cover the full window, so prefer
       * screen_dims (set by the context driver). Fall back to
       * frame_dims if the context driver hasn't reported a screen
       * size yet. */
      unsigned dims           = gl->screen_dims
            ? gl->screen_dims : gl->frame_dims;
      float inv_tex_size_x    = 1.0f / VIDEO_SCALE_W(font->tex_dims);
      float inv_tex_size_y    = 1.0f / VIDEO_SCALE_H(font->tex_dims);
      float win_width;
      float inv_win_height;
      /* setup_viewport may change gl->vp, so capture inv_win_width/height
       * AFTER it runs — otherwise the vertex math uses one viewport while
       * the actual glViewport is another, producing stretched/squished
       * text. The block path defers setup_viewport to flush time and uses
       * gl->vp as-is. */
      if (!font->block)
         gl1_raster_font_setup_viewport(gl, dims, font, full_screen);
      win_width               = VIDEO_SCALE_W(gl->vp.dims) / rp.x_scale;
      inv_win_height          = 1.0f / VIDEO_SCALE_H(gl->vp.dims);

      if (msg && *msg
            && font->font_data  && font->font_driver)
      {
         if (drop_x || drop_y)
         {
            GLfloat color_dark[4];

            color_dark[0] = color[0] * drop_mod;
            color_dark[1] = color[1] * drop_mod;
            color_dark[2] = color[2] * drop_mod;
            color_dark[3] = color[3] * drop_alpha;

            gl1_raster_font_render_message(gl, font, msg, msg_len, scale,
                  color_dark,
                  x + scale * drop_x / win_width,
                  y + scale * drop_y / VIDEO_SCALE_H(gl->vp.dims),
                  inv_tex_size_x,
                  inv_tex_size_y,
                  win_width,
                  inv_win_height,
                  text_align);
         }

         gl1_raster_font_render_message(gl, font, msg, msg_len, scale,
               color,
               x, y,
               inv_tex_size_x,
               inv_tex_size_y,
               win_width,
               inv_win_height,
               text_align);
      }

      if (!font->block)
      {
         /* Restore viewport */
         glEnable(GL_TEXTURE_2D);
         glBindTexture(GL_TEXTURE_2D, gl->texture[gl->tex_index]);

         glDisable(GL_BLEND);
         gl1_set_viewport(gl, dims, false, true);
      }
   }
}

static const struct font_glyph *gl1_raster_font_get_glyph(
      void *data, uint32_t code)
{
   gl1_raster_t *font = (gl1_raster_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static void gl1_raster_font_flush_block(unsigned dims, void *data)
{
   gl1_raster_t          *font       = (gl1_raster_t*)data;
   video_font_raster_block_t *block  = font ? font->block : NULL;
   gl1_t *gl                         = font ? font->gl    : NULL;

   if (!font || !block || !block->carr.coords.vertices || !gl)
      return;

   gl1_raster_font_setup_viewport(gl, dims, font, block->fullscreen);
   gl1_raster_font_draw_vertices(gl, font, (video_coords_t*)&block->carr.coords);

   /* Restore viewport */
   glEnable(GL_TEXTURE_2D);
   glBindTexture(GL_TEXTURE_2D, gl->texture[gl->tex_index]);

   glDisable(GL_BLEND);
   gl1_set_viewport(gl, dims, block->fullscreen, true);
}

static void gl1_raster_font_bind_block(void *data, void *userdata)
{
   gl1_raster_t                *font = (gl1_raster_t*)data;
   video_font_raster_block_t *block = (video_font_raster_block_t*)userdata;

   if (font)
      font->block = block;
}

static bool gl1_raster_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   gl1_raster_t *font = (gl1_raster_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

/*
 * VIDEO DRIVER
 */

#ifdef HAVE_OVERLAY
static void gl1_render_overlay(gl1_t *gl,
      unsigned width,
      unsigned height)
{
   int i;

   /* Fullscreen overlays must be drawn into the actual window
    * viewport, so prefer screen_width/height (set by the context
    * driver). Fall back to the passed-in width/height if the
    * context driver hasn't reported a screen size yet. */
   if (VIDEO_SCALE_W(gl->screen_dims))
      width  = VIDEO_SCALE_W(gl->screen_dims);
   if (VIDEO_SCALE_H(gl->screen_dims))
      height = VIDEO_SCALE_H(gl->screen_dims);

   glEnable(GL_BLEND);

   if (gl->flags & GL1_FLAG_OVERLAY_FULLSCREEN)
      glViewport(0, 0, width, height);

   gl->coords.vertex    = gl->overlay_vertex_coord;
   gl->coords.tex_coord = gl->overlay_tex_coord;
   gl->coords.color     = gl->overlay_color_coord;
   gl->coords.vertices  = 4 * gl->overlays;

   /* Fixed-function pipeline draws need the projection set, the
    * modelview reset to identity and the client arrays bound to the
    * overlay coord buffers. Previously this function only assigned
    * pointers to gl->coords (which is just a struct field, not GL
    * state) and pushed PROJECTION without popping it — so glDrawArrays
    * ran with whatever client array state happened to be active and
    * nothing rendered. Match the pattern used in
    * gfx_display_gl1_draw and gl1_raster_font_draw_vertices. */
   glMatrixMode(GL_PROJECTION);
   glPushMatrix();
   glLoadMatrixf(gl->mvp_no_rot.data);

   glMatrixMode(GL_MODELVIEW);
   glPushMatrix();
   glLoadIdentity();

   glEnable(GL_TEXTURE_2D);
   glEnableClientState(GL_VERTEX_ARRAY);
   glEnableClientState(GL_TEXTURE_COORD_ARRAY);
   glEnableClientState(GL_COLOR_ARRAY);

   glVertexPointer(2, GL_FLOAT, 0, gl->overlay_vertex_coord);
   glTexCoordPointer(2, GL_FLOAT, 0, gl->overlay_tex_coord);
   glColorPointer(4, GL_FLOAT, 0, gl->overlay_color_coord);

   for (i = 0; i < (int)gl->overlays; i++)
   {
      glBindTexture(GL_TEXTURE_2D, gl->overlay_tex[i]);
      glDrawArrays(GL_TRIANGLE_STRIP, 4 * i, 4);
   }

   glDisableClientState(GL_COLOR_ARRAY);
   glDisableClientState(GL_TEXTURE_COORD_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);

   glMatrixMode(GL_MODELVIEW);
   glPopMatrix();
   glMatrixMode(GL_PROJECTION);
   glPopMatrix();

   glDisable(GL_BLEND);
   gl->coords.vertex    = gl->vertex_ptr;
   gl->coords.tex_coord = gl->tex_info.coord;
   gl->coords.color     = gl->white_color_ptr;
   gl->coords.vertices  = 4;
   if (gl->flags & GL1_FLAG_OVERLAY_FULLSCREEN)
      glViewport(VIDEO_POS_X(gl->vp.pos), VIDEO_POS_Y(gl->vp.pos), VIDEO_SCALE_W(gl->vp.dims), VIDEO_SCALE_H(gl->vp.dims));
}

static void gl1_free_overlay(gl1_t *gl)
{
   if (gl->overlay_tex && !(gl->flags & GL1_FLAG_OVERLAY_BORROWED))
      glDeleteTextures(gl->overlays, gl->overlay_tex);
   gl->flags &= ~GL1_FLAG_OVERLAY_BORROWED;

   /* The three coordinate arrays are views into the overlay_tex block. */
   free(gl->overlay_tex);
   gl->overlay_tex          = NULL;
   gl->overlay_vertex_coord = NULL;
   gl->overlay_tex_coord    = NULL;
   gl->overlay_color_coord  = NULL;
   gl->overlays             = 0;
}

static void gl1_overlay_vertex_geom(void *data,
      unsigned image,
      float x, float y,
      float w, float h)
{
   GLfloat *vertex = NULL;
   gl1_t *gl        = (gl1_t*)data;

   if (!gl || !gl->overlay_vertex_coord)
      return;

   if (image >= gl->overlays)
   {
      RARCH_ERR("[GL1] Invalid overlay id: %u.\n", image);
      return;
   }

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

static void gl1_overlay_tex_geom(void *data,
      unsigned image,
      GLfloat x, GLfloat y,
      GLfloat w, GLfloat h)
{
   GLfloat *tex = NULL;
   gl1_t *gl     = (gl1_t*)data;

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
#endif

#ifdef GL1_VIEWS
static void gl1_views_publish(gl1_t *gl1);
static void gl1_views_init(gl1_t *gl1);
static bool gl1_views_whole(const gl1_t *gl1, unsigned stereo, bool ui);
#endif

/* Exact-token search over the driver-owned GL_EXTENSIONS string,
 * borrowed for the lookups at init instead of split into a list. */
static bool gl1_extension_listed(const char *exts, const char *name)
{
   size_t name_len = strlen(name);
   const char *pos = exts;
   if (!pos)
      return false;
   while ((pos = strstr(pos, name)))
   {
      if (     (pos == exts || pos[-1] == ' ')
            && (pos[name_len] == ' ' || pos[name_len] == '\0'))
         return true;
      pos += name_len;
   }
   return false;
}

/* The unit projection is independent of viewport dimensions. */
static void gl1_update_rotation(gl1_t *gl1)
{
   float cosine, sine;
   video_mvp_quarter_turn(gl1->rotation / 90, &cosine, &sine);
   video_mvp_affine(gl1->mvp_rotated.data, gl1->mvp_no_rot.data,
         cosine, -sine, sine, cosine, 0, 0, 0);
   gl1->mvp = &gl1->mvp_rotated;
}

static void *gl1_init(const video_info_t *video)
{
   unsigned full_x, full_y;
#ifdef VITA
   static bool vgl_inited               = false;
#endif
   void *ctx_data                       = NULL;
   const gfx_ctx_driver_t *ctx_driver   = NULL;
   unsigned mode_dims                  = 0;
   unsigned win_dims                    = 0;
   unsigned temp_dims = 0;
   settings_t *settings                 = config_get_ptr();
   bool video_smooth                    = settings->bools.video_smooth;
   const char *video_context_driver     = settings->arrays.video_context_driver;
   const char *vendor                   = NULL;
   const char *renderer                 = NULL;
   const char *version                  = NULL;
   const char *extensions               = NULL;
   int interval                         = 0;
   struct retro_hw_render_callback *hwr = NULL;
   gl1_t *gl1                           = (gl1_t*)calloc(1, sizeof(*gl1));

   if (!gl1)
      return NULL;

   video_mvp_unit(gl1->mvp_no_rot.data, 0);
   gl1_update_rotation(gl1);
   gl1->frame_dims                      = video->dims;

   if (video->rgb32)
   {
      gl1->frame_bits                   = 32;
      gl1->frame_pitch                  = VIDEO_SCALE_W(video->dims) * 4;
      gl1->flags                       |= GL1_FLAG_RGB32;
   }
   else
   {
      gl1->frame_bits                   = 16;
      gl1->frame_pitch                  = VIDEO_SCALE_W(video->dims) * 2;
   }

   ctx_driver = video_context_driver_init_first(gl1,
         video_context_driver,
         GFX_CTX_OPENGL_API, 1, 1, false, &ctx_data);

   if (!ctx_driver)
      goto error;

   if (ctx_data)
      gl1->ctx_data = ctx_data;

   gl1->ctx_driver  = ctx_driver;

   video_context_driver_set((const gfx_ctx_driver_t*)ctx_driver);

   RARCH_LOG("[GL1] Found GL1 context: \"%s\".\n", ctx_driver->ident);

   if (gl1->ctx_driver->get_video_size)
      gl1->ctx_driver->get_video_size(gl1->ctx_data,
               &mode_dims);

#if defined(__APPLE__) && !TARGET_OS_IPHONE
   /* This is a hack for now to work around a very annoying
    * issue that currently eludes us. */
   if (     !gl1->ctx_driver->set_video_mode
         || !gl1->ctx_driver->set_video_mode(gl1->ctx_data,
            win_dims, video->fullscreen))
      goto error;
#endif

   full_x      = VIDEO_SCALE_W(mode_dims);
   full_y      = VIDEO_SCALE_H(mode_dims);
   mode_dims  = 0;
#ifdef VITA
   if (!vgl_inited)
   {
      vglInitExtended(0x1400000, full_x, full_y, RAM_THRESHOLD, SCE_GXM_MULTISAMPLE_4X);
      vglUseVram(GL_TRUE);
      vgl_inited = true;
   }
#endif
   /* Clear out potential error flags in case we use cached context. */
   glGetError();

   if (string_is_equal(ctx_driver->ident, "null"))
      goto error;

   RARCH_LOG("[GL1] Detecting screen resolution: %ux%u.\n", full_x, full_y);
   win_dims        = video->dims;

   /* Neither axis set is the whole word clear */
   if (video->fullscreen && (win_dims == 0))
      win_dims     = VIDEO_SCALE_PACK(full_x, full_y);

   mode_dims       = win_dims;

   interval        = video->swap_interval;

   if (ctx_driver->swap_interval)
   {
      bool adaptive_vsync_enabled = video_driver_test_all_flags(
            GFX_CTX_FLAGS_ADAPTIVE_VSYNC) && video->adaptive_vsync;
      if (adaptive_vsync_enabled && interval == 1)
         interval                 = -1;
      ctx_driver->swap_interval(gl1->ctx_data, interval);
   }

   if (     !gl1->ctx_driver->set_video_mode
         || !gl1->ctx_driver->set_video_mode(gl1->ctx_data,
            win_dims, video->fullscreen))
      goto error;

   if (video->fullscreen)
      gl1->flags |= GL1_FLAG_FULLSCREEN;

   mode_dims     = 0;

   if (gl1->ctx_driver->get_video_size)
      gl1->ctx_driver->get_video_size(gl1->ctx_data,
               &mode_dims);

   temp_dims     = mode_dims;

   /* Get real known video size, which might have been altered by context. */

   /* One axis alone is not a size, so both have to be set */
   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
      video_driver_set_output_dims(temp_dims);
   else
      temp_dims = video_driver_get_output_dims();
   gl1->vp.full_dims   = temp_dims;

   RARCH_LOG("[GL1] Using resolution %ux%u.\n",
         VIDEO_SCALE_W(temp_dims), VIDEO_SCALE_H(temp_dims));

   vendor   = (const char*)glGetString(GL_VENDOR);
   renderer = (const char*)glGetString(GL_RENDERER);
   version  = (const char*)glGetString(GL_VERSION);
   extensions = (const char*)glGetString(GL_EXTENSIONS);

   if (version && *version)
   {
      char *end           = NULL;
      gl1->version_major  = (int)strtol(version, &end, 10);
      if (end && *end == '.')
         gl1->version_minor = (int)strtol(end + 1, NULL, 10);
   }

#ifndef VITA
   {
      gfx_ctx_flags_t ctx_flags;
      ctx_flags.flags = 0;
      video_context_driver_get_flags(&ctx_flags);
      if (BIT32_GET(ctx_flags.flags, GFX_CTX_FLAGS_SCRGB_FRAMEBUFFER))
      {
         if (gl1_scrgb_init_program(gl1))
         {
            gl1->scrgb.active = true;
            RARCH_LOG("[GL1] scRGB backbuffer active; SDR content will be encoded for HDR output.\n");
         }
         else
            RARCH_WARN("[GL1] scRGB backbuffer present but GLSL/FBO entry points are unavailable; output will be dim (paper-white mapped).\n");
      }
   }
#endif

#ifndef VITA
   gl1_later_resolve(gl1, extensions);
#endif

   gl1->source_10bit = video->source_10bit;
   gl1->source_hdr10 = video->source_hdr10;
   /* A wrong combination here is silent - the image is merely graded
    * oddly - so state it once, as the other GL drivers do. */
   RARCH_LOG("[GL1] Source is %s (%s), output %s.\n",
         video->source_hdr10 ? "HDR10 PQ Rec.2020"
                             : (video->source_10bit ? "10-bit SDR" : "SDR"),
         video->rgb32 ? "32-bit" : "16-bit",
         gl1->scrgb.active ? "scRGB" : "SDR");

   RARCH_LOG("[GL1] Vendor: %s, Renderer: %s.\n", vendor, renderer);
   RARCH_LOG("[GL1] Version: %s.\n", version);
   RARCH_LOG("[GL1] Extensions: %s.\n", extensions);

   if (gl1->ctx_driver->input_driver)
   {
      const char *joypad_name = settings->arrays.input_joypad_driver;
      gl1->ctx_driver->input_driver(
            gl1->ctx_data, joypad_name);
   }


   if (video_smooth)
      gl1->flags     |= GL1_FLAG_SMOOTH;
   if (gl1_extension_listed(extensions, "GL_EXT_bgra"))
      gl1->flags     |= GL1_FLAG_SUPPORTS_BGRA;

   /* GL_UNSIGNED_SHORT_4_4_4_4 became core in GL 1.2 (1998); strict
    * 1.1 implementations may still expose it via GL_EXT_packed_pixels.
    * If neither is present we fall back to CPU expansion in the menu
    * path.  Skip on Vita: vitaGL is a fixed-function wrapper and we
    * have not verified packed-pixel upload paths there. */
#ifndef VITA
   if (     gl1->version_major  >  1
         || (gl1->version_major == 1 && gl1->version_minor >= 2)
         || gl1_extension_listed(extensions, "GL_EXT_packed_pixels"))
      gl1->flags     |= GL1_FLAG_SUPPORTS_PACKED_PIXELS;
   if (     gl1->version_major  >  1
         || (gl1->version_major == 1 && gl1->version_minor >= 2))
      gl1->flags     |= GL1_FLAG_SUPPORTS_RGB565;
#endif

   glDisable(GL_BLEND);
   glDisable(GL_DEPTH_TEST);
   glDisable(GL_CULL_FACE);
   glDisable(GL_STENCIL_TEST);
   glDisable(GL_SCISSOR_TEST);
#ifndef VITA
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
#endif
   glGenTextures(1, &gl1->tex);
   glGenTextures(1, &gl1->menu_tex);

   hwr = video_driver_get_hw_context();

   memcpy(gl1->tex_info.coord, gl1_tex_coords, sizeof(gl1->tex_info.coord));
   gl1->vertex_ptr            = hwr->bottom_left_origin
                              ? gl1_vertexes
                              : gl1_vertexes_flipped;
   gl1->textures              = 4;
   gl1->white_color_ptr       = gl1_white_color;
   gl1->coords.vertex         = gl1->vertex_ptr;
   gl1->coords.tex_coord      = gl1->tex_info.coord;
   gl1->coords.color          = gl1->white_color_ptr;
   gl1->coords.lut_tex_coord  = gl1_tex_coords;
   gl1->coords.vertices       = 4;

   /* With threaded video, what is asked for before the first frame is
    * drawn (a screenshot) gets the viewport from here. */
   if (video->force_aspect)
      gl1->flags             |= GL1_FLAG_KEEP_ASPECT;
   gl1_set_viewport(gl1, gl1->vp.full_dims, false, true);

#ifdef GL1_VIEWS
   gl1_views_publish(gl1);
   /* Read before the first frame */
   if (settings->uints.video_stereo_mode != VIDEO_STEREO_MODE_2D)
      gl1_views_init(gl1);
   retro_atomic_store_release_int(&gl1->views.fallback,
         gl1_views_whole(gl1, settings->uints.video_stereo_mode, false)
         ? 1 : 0);
#endif
   return gl1;

error:
   video_context_driver_free();
   if (gl1)
   {
      free(gl1);
   }
   return NULL;
}

/* The unit projection is independent of viewport dimensions. */

static void gl1_set_viewport(gl1_t *gl1,
      unsigned dims,
      bool force_full, bool allow_rotate)
{
   gl1->vp.full_dims   = dims;
   video_driver_update_viewport(&gl1->vp, force_full,
         (gl1->flags & GL1_FLAG_KEEP_ASPECT) ? true : false, false);

   glViewport(VIDEO_POS_X(gl1->vp.pos), VIDEO_POS_Y(gl1->vp.pos), VIDEO_SCALE_W(gl1->vp.dims), VIDEO_SCALE_H(gl1->vp.dims));
   gl1->mvp = allow_rotate ? &gl1->mvp_rotated : &gl1->mvp_no_rot;

   /* Set last backbuffer viewport. */
   if (!force_full)
   {
      gl1->out_vp_dims   = gl1->vp.dims;
   }
}

/* CPU PQ Rec.2020 -> SDR gamma Rec.709 tonemap of packed A2R10G10B10
 * rows into the BGRA8888 staging buffer. LUT-driven: 1024-entry ST.2084
 * EOTF (exact per 10-bit code) and a 4096-entry gamma 1/2.4 encode; the
 * only per-pixel float work is the 3x3 rotation and the Reinhard-style
 * peak normalization, matching the shader fallback in the gl driver. */
static void gl1_tonemap_pq_rows(gl1_t *gl1, const void *frame,
      unsigned width, unsigned height, unsigned pitch, unsigned pot_width)
{
   static float   lut_pq[1024];
   static uint8_t lut_gamma[4096];
   static bool    luts_ready = false;
   static bool    warned     = false;
   settings_t *settings      = config_get_ptr();
   float paper_white         = settings
         ? gl1->scrgb.paper_white_nits : 200.0f;
   unsigned x, y;

   if (paper_white < 1.0f)
      paper_white = 1.0f;

   if (!warned)
   {
      warned = true;
      RARCH_WARN("[GL1] Core supplied HDR10 PQ but there is no scRGB path; tonemapping to SDR on the CPU. Turn on HDR output, or set the core to a 24-bit colour format.\n");
   }

   if (!luts_ready)
   {
      int i;
      for (i = 0; i < 1024; i++)
      {
         /* ST.2084 EOTF, in nits. */
         double e = (double)i / 1023.0;
         double p = pow(e, 1.0 / 78.84375);
         double n = p - 0.8359375;
         double d = 18.8515625 - 18.6875 * p;
         if (n < 0.0)
            n = 0.0;
         lut_pq[i] = (float)(pow(n / d, 1.0 / 0.1593017578) * 10000.0);
      }
      for (i = 0; i < 4096; i++)
         lut_gamma[i] = (uint8_t)(pow((double)i / 4095.0, 1.0 / 2.4)
               * 255.0 + 0.5);
      luts_ready = true;
   }

   for (y = 0; y < height; y++)
   {
      const uint32_t *src = (const uint32_t*)
            ((const uint8_t*)frame + (size_t)pitch * y);
      uint8_t        *dst = gl1->video_buf + (size_t)pot_width * 4 * y;

      for (x = 0; x < width; x++)
      {
         uint32_t w = src[x];
         float r20  = lut_pq[(w >> 20) & 0x3FF];
         float g20  = lut_pq[(w >> 10) & 0x3FF];
         float b20  = lut_pq[ w        & 0x3FF];
         /* Rec.2020 -> Rec.709 (row form), then normalize to paper
          * white and roll the overshoot off. */
         float r = ( 1.6604910f * r20 - 0.5876411f * g20 - 0.0728499f * b20) / paper_white;
         float gc= (-0.1245505f * r20 + 1.1328999f * g20 - 0.0083494f * b20) / paper_white;
         float b = (-0.0181508f * r20 - 0.1005789f * g20 + 1.1187297f * b20) / paper_white;
         float pk = r;
         if (gc > pk) pk = gc;
         if (b  > pk) pk = b;
         if (pk > 1.0f)
         {
            r  /= pk;
            gc /= pk;
            b  /= pk;
         }
         if (r  < 0.0f) r  = 0.0f;
         if (gc < 0.0f) gc = 0.0f;
         if (b  < 0.0f) b  = 0.0f;
         /* BGRA8888 byte order, matching the ordinary 32bpp source
          * convention this buffer is uploaded (or CPU-swizzled) as. */
         dst[4 * x + 0] = lut_gamma[(int)(b  * 4095.0f + 0.5f)];
         dst[4 * x + 1] = lut_gamma[(int)(gc * 4095.0f + 0.5f)];
         dst[4 * x + 2] = lut_gamma[(int)(r  * 4095.0f + 0.5f)];
         dst[4 * x + 3] = 0xFF;
      }
   }
}

/* The texture's storage size and format, as last specified: the
 * core's, the menu's or a view's */
static void gl1_tex_store(gl1_t *gl1, GLuint tex, unsigned **dims,
      unsigned **fmt)
{
#ifdef GL1_VIEWS
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (tex && tex == gl1->views.tex[i])
      {
         *dims = &gl1->views.tex_store_dims[i];
         *fmt  = &gl1->views.tex_store_fmt[i];
         return;
      }
#endif
   *dims = (tex == gl1->tex) ? &gl1->tex_store_dims : &gl1->menu_tex_store_dims;
   *fmt  = (tex == gl1->tex) ? &gl1->tex_store_fmt  : &gl1->menu_tex_store_fmt;
}

/* 'frame_to_copy' holds width x height pixels of 'src_fmt' with rows
 * 'src_row' pixels apart.  Callers pass the core or menu frame itself
 * wherever the GL can take its layout, so no staging copy is made;
 * the Vita build has no GL_UNPACK_ROW_LENGTH and always passes a
 * pot_width-strided staging buffer. @frame_tex: the core's frame or a
 * view of it, else the menu's; without @draw it is uploaded only. */
static void gl1_draw_tex(gl1_t *gl1, int pot_width, int pot_height,
      int width, int height, GLuint tex, const void *frame_to_copy,
      unsigned src_row, enum gl1_src_fmt src_fmt, bool frame_tex,
      bool draw)
{
   bool   fb_4444         = (src_fmt == GL1_SRC_RGBA4444);
   bool   fb_565          = (src_fmt == GL1_SRC_RGB565);
   uint8_t *frame         = NULL;
   uint8_t *frame_rgba    = NULL;
   /* When fb_4444 is true the source is RGUI's 16bpp framebuffer in
    * RGBA4444 layout (uint16_t with R in bits 15..12, A in 3..0) and
    * is uploaded directly via GL_UNSIGNED_SHORT_4_4_4_4 — the channel
    * order matches GL_RGBA exactly, so no swizzle/expansion is needed.
    * Otherwise the source is BGRA8888 (or its byte-swapped equivalent
    * on big-endian builds) and we use the original 32bpp upload path,
    * which falls back to a CPU swizzle to RGBA8888 when the GL
    * implementation lacks GL_EXT_bgra. */
   GLint  internalFormat  = fb_4444 ? GL_RGBA : GL_RGB8;
   bool   supports_native = (gl1->flags & GL1_FLAG_SUPPORTS_BGRA) ? true : false;
   /* Core frames only (never the menu texture): packed 2-10-10-10
    * words upload as GL_BGRA + UNSIGNED_INT_2_10_10_10_REV, which
    * reads A from bits 31:30 and R from 29:20 - the A2R10G10B10
    * layout of both 10-bit frontend formats - so like the gl driver
    * (and unlike glcore) no swizzle is needed. GL 1.2, and the native
    * predicate already requires BGRA, so the CPU-swizzle fallback
    * below can never see these words (it would corrupt them). */
   bool   src_10bit       = frame_tex
                         && gl1_source_10bit_native(gl1);
   GLenum format          = fb_4444
                              ? GL_RGBA
                              : fb_565
                              ? GL_RGB
                              : (supports_native ? GL_BGRA_EXT : GL_RGBA);
#ifdef MSB_FIRST
   GLenum type            = fb_4444
                              ? GL_UNSIGNED_SHORT_4_4_4_4
                              : fb_565
                              ? GL_UNSIGNED_SHORT_5_6_5
                              : (supports_native ? GL_UNSIGNED_INT_8_8_8_8_REV : GL_UNSIGNED_BYTE);
#else
   GLenum type            = fb_4444
                              ? GL_UNSIGNED_SHORT_4_4_4_4
                              : fb_565
                              ? GL_UNSIGNED_SHORT_5_6_5
                              : GL_UNSIGNED_BYTE;
#endif
   float vertices[]       = {
      -1.0f, -1.0f, 0.0f,
      -1.0f,  1.0f, 0.0f,
       1.0f, -1.0f, 0.0f,
       1.0f,  1.0f, 0.0f,
   };

   float colors[]         = {
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f,
      1.0f, 1.0f, 1.0f, 1.0f
   };

   float norm_width       = (1.0f / (float)pot_width) * (float)width;
   float norm_height      = (1.0f / (float)pot_height) * (float)height;

   float texcoords[]      = {
      0.0f, 0.0f,
      0.0f, 0.0f,
      0.0f, 0.0f,
      0.0f, 0.0f
   };

   texcoords[1] = texcoords[5] = norm_height;
   texcoords[4] = texcoords[6] = norm_width;

   glDisable(GL_DEPTH_TEST);
   glDisable(GL_CULL_FACE);
   glDisable(GL_STENCIL_TEST);
   glDisable(GL_SCISSOR_TEST);
   glEnable(GL_TEXTURE_2D);

   /* Multi-texture not part of GL 1.1 */
   /*glActiveTexture(GL_TEXTURE0);*/

#ifndef VITA
   glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
#endif
   glBindTexture(GL_TEXTURE_2D, tex);

   frame = (uint8_t*)frame_to_copy;

   /* The BGRA-fallback swizzle below only applies to the 32bpp upload
    * path; the 16bpp paths' layouts are taken by the GL as they are.
    * It writes the frame tightly packed, except on Vita, which uploads
    * whole pot-sized buffers. */
   if (frame && !fb_4444 && !fb_565 && !supports_native && !src_10bit)
   {
#ifdef VITA
      int    rows = pot_height;
      int    cols = pot_width;
#else
      int    rows = height;
      int    cols = width;
#endif
      size_t need = (size_t)cols * (size_t)rows * 4;
      if (need > gl1->swizzle_cap)
      {
         uint8_t *grown = (uint8_t*)realloc(gl1->swizzle_buf, need);
         if (grown)
         {
            gl1->swizzle_buf = grown;
            gl1->swizzle_cap = need;
         }
      }
      if (need <= gl1->swizzle_cap)
         frame_rgba = gl1->swizzle_buf;
      if (frame_rgba)
      {
         int x, y;
         for (y = 0; y < rows; y++)
         {
            const uint8_t *src = frame + (size_t)y * src_row * 4;
            uint8_t       *dst = frame_rgba + (size_t)y * cols * 4;
            for (x = 0; x < cols; x++)
            {
               int index      = x * 4;
#ifdef MSB_FIRST
               dst[index + 2] = src[index + 3];
               dst[index + 1] = src[index + 2];
               dst[index + 0] = src[index + 1];
               dst[index + 3] = src[index + 0];
#else
               dst[index + 2] = src[index + 0];
               dst[index + 1] = src[index + 1];
               dst[index + 0] = src[index + 2];
               dst[index + 3] = src[index + 3];
#endif
            }
         }
         frame   = frame_rgba;
         src_row = (unsigned)cols;
      }
   }

   if (src_10bit)
   {
      internalFormat = GL_RGB10_A2;
      format         = GL_BGRA_EXT;
      type           = GL_UNSIGNED_INT_2_10_10_10_REV;
   }
   /* No source draws the texture again as it stands */
#ifdef VITA
   if (frame)
      glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, pot_width, pot_height, 0, format, type, frame);
#else
   if (frame)
   {
      unsigned dims        = VIDEO_SCALE_PACK(pot_width, pot_height);
      unsigned *store_dims;
      unsigned *store_fmt;
      gl1_tex_store(gl1, tex, &store_dims, &store_fmt);

      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
      if (*store_dims != dims || *store_fmt != (unsigned)internalFormat)
      {
         /* Storage is (re)specified cleared: the texels past the frame
          * are what linear filtering blends in at its right and bottom
          * edges, and a NULL upload leaves them undefined. */
         size_t bpp = (fb_4444 || fb_565) ? 2 : 4;
         void *zero = calloc((size_t)pot_width * (size_t)pot_height, bpp);
         glTexImage2D(GL_TEXTURE_2D, 0, internalFormat,
               pot_width, pot_height, 0, format, type, zero);
         free(zero);
         *store_dims = dims;
         *store_fmt  = (unsigned)internalFormat;
      }

      glPixelStorei(GL_UNPACK_ROW_LENGTH, (GLint)src_row);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
            format, type, frame);
      /* Restore the default so later uploads (font atlas and the
       * rest of the frame path) don't inherit this stride. */
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   }
#endif

   if (frame_tex)
   {
      if (gl1->flags & GL1_FLAG_SMOOTH)
      {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      }
      else
      {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      }
   }
   else if (tex == gl1->menu_tex)
   {
      if (gl1->flags & GL1_FLAG_MENU_SMOOTH)
      {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      }
      else
      {
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      }
   }

   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

   if (!draw)
      return;

   glMatrixMode(GL_PROJECTION);
   glPushMatrix();
   glLoadIdentity();

   glMatrixMode(GL_MODELVIEW);
   glPushMatrix();
   glLoadIdentity();

   if (gl1->rotation && tex == gl1->tex)
      glRotatef(gl1->rotation, 0.0f, 0.0f, 1.0f);

   glEnableClientState(GL_COLOR_ARRAY);
   glEnableClientState(GL_VERTEX_ARRAY);
   glEnableClientState(GL_TEXTURE_COORD_ARRAY);

   glColorPointer(4, GL_FLOAT, 0, colors);
   glVertexPointer(3, GL_FLOAT, 0, vertices);
   glTexCoordPointer(2, GL_FLOAT, 0, texcoords);

   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

   glDisableClientState(GL_TEXTURE_COORD_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);
   glDisableClientState(GL_COLOR_ARRAY);

   glMatrixMode(GL_MODELVIEW);
   glPopMatrix();
   glMatrixMode(GL_PROJECTION);
   glPopMatrix();
}

static void gl1_readback(gl1_t *gl1,
      unsigned alignment, unsigned fmt, unsigned type,
      unsigned video_width, unsigned video_height,
      void *src)
{
#ifndef VITA
   /* Under scRGB, read the pre-encode SDR offscreen -- roundtrip-free
    * SDR capture, same as the gl/glcore drivers. */
   bool offscreen = gl1->scrgb.active && gl1->scrgb.fbo
         && !(gl1->source_hdr10 && gl1_source_10bit_native(gl1))
         && !(gl1->screenshot && gl1->screenshot->hdr);
   glPixelStorei(GL_PACK_ALIGNMENT, alignment);
   glPixelStorei(GL_PACK_ROW_LENGTH, 0);
   if (offscreen)
   {
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->scrgb.fbo);
      glReadBuffer(GL_COLOR_ATTACHMENT0);
   }
   else
      glReadBuffer(GL_BACK);
#endif

   glReadPixels(
         (VIDEO_POS_X(gl1->vp.pos) > 0) ? VIDEO_POS_X(gl1->vp.pos) : 0,
         (VIDEO_POS_Y(gl1->vp.pos) > 0) ? VIDEO_POS_Y(gl1->vp.pos) : 0,
         (VIDEO_SCALE_W(gl1->vp.dims)  > video_width)  ? video_width  : VIDEO_SCALE_W(gl1->vp.dims),
         (VIDEO_SCALE_H(gl1->vp.dims) > video_height) ? video_height : VIDEO_SCALE_H(gl1->vp.dims),
         (GLenum)fmt, (GLenum)type, (GLvoid*)src);

#ifndef VITA
   if (offscreen)
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
#endif
}

#ifndef VITA
static void gl1_record_free(gl1_t *gl1)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (gl1->record.slot[i].sync)
         gl1->later.DeleteSync(gl1->record.slot[i].sync);
      if (gl1->record.slot[i].pbo)
         gl1->later.DeleteBuffers(1, &gl1->record.slot[i].pbo);
   }
   memset(&gl1->record, 0, sizeof(gl1->record));
}

static bool gl1_record_supported(const gl1_t *gl1)
{
   return gl1->later.FenceSync && (gl1->flags & GL1_FLAG_SUPPORTS_BGRA);
}

/* The back buffer, before its swap */
static void gl1_record_take(gl1_t *gl1,
      unsigned video_width, unsigned video_height)
{
   int slot;
   unsigned i, dims;
   unsigned made = 0;
   unsigned w    = MIN(VIDEO_SCALE_W(gl1->vp.dims), video_width);
   unsigned h    = MIN(VIDEO_SCALE_H(gl1->vp.dims), video_height);
   if (!w || !h)
      return;
   if (!gl1->record.active)
   {
      record_ring_reset(&gl1->record.ring);
      gl1->record.active = true;
   }
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (gl1->record.slot[i].pbo)
         made |= 1u << i;
   if ((slot = record_ring_slot(&gl1->record.ring, 0, made)) < 0)
      return;
   dims = VIDEO_SCALE_PACK(w, h);
   if (!gl1->record.slot[slot].pbo)
      gl1->later.GenBuffers(1, &gl1->record.slot[slot].pbo);
   gl1->later.BindBuffer(GL_PIXEL_PACK_BUFFER, gl1->record.slot[slot].pbo);
   if (gl1->record.slot[slot].pbo_dims != dims)
      gl1->later.BufferData(GL_PIXEL_PACK_BUFFER, (ptrdiff_t)w * h * 4,
            NULL, GL_STREAM_READ);
   gl1_readback(gl1, 4, GL_BGRA_EXT, GL_UNSIGNED_INT_8_8_8_8_REV,
         video_width, video_height, NULL);
   gl1->later.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   if (gl1->record.slot[slot].sync)
      gl1->later.DeleteSync(gl1->record.slot[slot].sync);
   gl1->record.slot[slot].sync     =
      gl1->later.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   gl1->record.slot[slot].pbo_dims = dims;
   gl1->record.slot[slot].dims     = dims;
   gl1->record.slot[slot].vp_dims  = gl1->vp.dims;
   record_ring_shown(&gl1->record.ring, slot);
}

static bool gl1_record_there(gl1_t *gl1, int slot, bool block)
{
   GLenum status;
   if (!gl1->record.slot[slot].sync)
      return true;
   /* A tenth of a second at the most: it is asked again */
   status = gl1->later.ClientWaitSync(gl1->record.slot[slot].sync,
         GL_SYNC_FLUSH_COMMANDS_BIT, block ? 100000000 : 0);
   if (status == GL_TIMEOUT_EXPIRED)
      return false;
   gl1->later.DeleteSync(gl1->record.slot[slot].sync);
   gl1->record.slot[slot].sync = NULL;
   return true;
}

/* Bottom row first, as BGR24 or with @bgrx as B,G,R,X */
static bool gl1_record_copy(gl1_t *gl1, int slot, uint8_t *buffer,
      bool bgrx)
{
   const uint8_t *rows;
   unsigned width  = VIDEO_SCALE_W(gl1->vp.dims);
   unsigned height = VIDEO_SCALE_H(gl1->vp.dims);
   unsigned w      = VIDEO_SCALE_W(gl1->record.slot[slot].dims);
   unsigned h      = VIDEO_SCALE_H(gl1->record.slot[slot].dims);
   if (gl1->record.slot[slot].vp_dims != gl1->vp.dims)
      return false;
   gl1->later.BindBuffer(GL_PIXEL_PACK_BUFFER, gl1->record.slot[slot].pbo);
   if ((rows = (const uint8_t*)gl1->later.MapBuffer(GL_PIXEL_PACK_BUFFER,
               GL_READ_ONLY)))
   {
      if (bgrx)
         video_frame_copy_to_bgrx(buffer, width, height, rows,
               (size_t)w * 4, w, h, false);
      else
      {
         if (w < width || h < height)
            memset(buffer, 0, (size_t)width * height * 3);
         conv_argb8888_bgr24(buffer, rows, (int)w, (int)h,
               (int)width * 3, (int)w * 4);
      }
      gl1->later.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
   }
   gl1->later.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   return rows != NULL;
}
#endif

/* The caller lends its buffer for the duration of the cached redraw. */
static void gl1_screenshot_readback(gl1_t *gl1,
      unsigned video_width, unsigned video_height)
{
   uint8_t *dst = gl1->readback_buffer_screenshot;
   unsigned width = VIDEO_SCALE_W(gl1->readback_dims);
   unsigned height = VIDEO_SCALE_H(gl1->readback_dims);
   unsigned w = width > video_width ? video_width : width;
   unsigned h = height > video_height ? video_height : height;
   bool bgrx = gl1->readback_record;

   /* A resize during replay must not enlarge the caller's buffer. */
   if (gl1->vp.dims != gl1->readback_dims || !w || !h)
      return;

#ifndef VITA
   if (gl1->readback_light)
   {
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
      glPixelStorei(GL_PACK_ALIGNMENT, 4);
      glPixelStorei(GL_PACK_ROW_LENGTH, 0);
      glReadBuffer(GL_BACK);
      gl_hdr_readback(gl1->ctx_driver, gl1->version_major, (uint16_t*)dst,
            (VIDEO_POS_X(gl1->vp.pos) > 0) ? VIDEO_POS_X(gl1->vp.pos) : 0,
            (VIDEO_POS_Y(gl1->vp.pos) > 0) ? VIDEO_POS_Y(gl1->vp.pos) : 0,
            w, h, gl1->readback_light);
      gl1->readback_dims              = VIDEO_SCALE_PACK(w, h);
      gl1->readback_buffer_screenshot = NULL;
      return;
   }
   if (gl1->screenshot)
   {
      gl1_screenshot_t *shot = gl1->screenshot;
      shot->dims             = VIDEO_SCALE_PACK(w, h);
      shot->gl.GenBuffers(1, &shot->pbo);
      shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
      shot->gl.BufferData(GL_PIXEL_PACK_BUFFER,
            (ptrdiff_t)w * h * (shot->hdr ? 8 : 4), NULL, GL_STREAM_READ);
      if (shot->hdr)
         gl1_readback(gl1, 4, GL_RGBA, GL_HALF_FLOAT,
               video_width, video_height, NULL);
      else
         gl1_readback(gl1, 4, GL_BGRA_EXT, GL_UNSIGNED_INT_8_8_8_8_REV,
               video_width, video_height, NULL);
      shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      shot->sync = shot->gl.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      gl1->readback_buffer_screenshot = NULL;
      return;
   }
   /* BGR24 rows are tightly packed, including odd widths. A clipped
    * recording still needs the full viewport stride and black padding. */
   if ((gl1->flags & GL1_FLAG_SUPPORTS_BGRA)
         && (!bgrx || (w == width && h == height)))
      gl1_readback(gl1, bgrx ? 4 : 1, bgrx ? GL_BGRA_EXT : GL_BGR_EXT,
            GL_UNSIGNED_BYTE, video_width, video_height, dst);
   else
#endif
   {
      uint8_t *rgba = (uint8_t*)malloc((size_t)w * h * 4);
      if (!rgba)
         return;
      gl1_readback(gl1, 4, GL_RGBA,
#ifdef MSB_FIRST
            GL_UNSIGNED_INT_8_8_8_8_REV,
#else
            GL_UNSIGNED_BYTE,
#endif
            video_width, video_height, rgba);
      if (bgrx)
         video_frame_copy_to_bgrx(dst, width, height, rgba, w * 4, w, h, true);
      else
         video_frame_convert_rgba_to_bgr(rgba, dst, w * 4, w * 3, w, h);
      free(rgba);
   }
   gl1->readback_buffer_screenshot = NULL;
}

#ifndef VITA
/* Same GLSL 1.20 encode as the gl driver, but using the built-in
 * compatibility attributes (gl_Vertex / gl_MultiTexCoord0) so the
 * quad can be submitted with plain immediate mode -- no generic
 * attribute state to manage in a fixed-function driver. */
/* String arrays for the same C90 509-character literal limit reason
 * as the gl driver. */
static const char *gl1_scrgb_vert_src[] = {
   "varying vec2 vTex;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0);\n"
   "   vTex = gl_MultiTexCoord0.xy;\n"
   "}\n"
};

static const char *gl1_scrgb_frag_src[] = {
   "uniform sampler2D uTex;\n"
   "uniform sampler2D uUITex;\n"
   "uniform float uNits;\n"
   "uniform float uExpand;\n"
   /* 0 = SDR -> scRGB, 1 = PQ -> scRGB. */
   "uniform float uMode;\n"
   /* <= 0 disables the separate UI composite. */
   "uniform float uUINits;\n"
   "varying vec2 vTex;\n"
   "const mat3 k709to2020 = mat3(\n"
   "   0.6274040, 0.0690970, 0.0163916,\n"
   "   0.3292820, 0.9195400, 0.0880132,\n"
   "   0.0433136, 0.0113612, 0.8955950);\n"
   "const mat3 kExpanded709to2020 = mat3(\n"
   "   0.6274040, 0.0457456, -0.00121055,\n"
   "   0.3292820, 0.9417770,  0.0176041,\n"
   "   0.0433136, 0.0124772,  0.9836070);\n",
   "const mat3 kP3to2020 = mat3(\n"
   "   0.753833,  0.045744, -0.001210,\n"
   "   0.198597,  0.941777,  0.017602,\n"
   "   0.047570,  0.012479,  0.983609);\n"
   "const mat3 k2020to709 = mat3(\n"
   "    1.6604910, -0.1245505, -0.0181508,\n"
   "   -0.5876411,  1.1328999, -0.1005789,\n"
   "   -0.0728499, -0.0083494,  1.1187297);\n",
   /* ST.2084 (PQ) -> normalized linear. */
   "vec3 pqToLinear(vec3 e)\n"
   "{\n"
   "   vec3 p = pow(abs(e), vec3(1.0 / 78.84375));\n"
   "   vec3 n = max(p - 0.8359375, vec3(0.0));\n"
   "   vec3 d = 18.8515625 - 18.6875 * p;\n"
   "   return pow(abs(n / d), vec3(1.0 / 0.1593017578));\n"
   "}\n",
   /* The old main() body verbatim: SDR gamma 2.4 -> linear scRGB. */
   "vec3 sdrToScrgb(vec3 c, float nits)\n"
   "{\n"
   "   vec3 lin = pow(abs(c), vec3(2.4));\n"
   "   if (uExpand < 0.5)\n"
   "      lin = k709to2020 * lin;\n"
   "   else if (uExpand < 1.5)\n"
   "      lin = kExpanded709to2020 * lin;\n"
   "   else if (uExpand < 2.5)\n"
   "      lin = kP3to2020 * lin;\n"
   "   lin = max(lin, vec3(0.0));\n"
   "   lin = k2020to709 * lin;\n"
   "   return lin * (nits / 80.0);\n"
   "}\n",
   /* Rotations are matrix * vector: this file stores its matrices
    * column-major for that order, unlike hdr_common.glsl (row-major,
    * vector * matrix). Copying idioms between the files transposes
    * the rotation, which reads as a strong red cast. */
   "void main()\n"
   "{\n"
   "   vec4 src = texture2D(uTex, vTex);\n"
   "   vec3 lin;\n"
   "   if (uMode > 0.5)\n"
   /*    HDR10 PQ Rec.2020 at absolute luminance; 10000/80 = 125. */
   "      lin = (k2020to709 * pqToLinear(src.rgb)) * 125.0;\n"
   "   else\n"
   "      lin = sdrToScrgb(src.rgb, uNits);\n"
   /* SDR UI over PQ content, in linear light at its own brightness;
    * the layer is premultiplied (transparent clear + src-alpha), so
    * un-premultiply around the transfer function. */
   "   if (uUINits > 0.0)\n"
   "   {\n"
   "      vec4 ui = texture2D(uUITex, vTex);\n"
   "      if (ui.a > 0.0)\n"
   "      {\n"
   "         vec3 uil = sdrToScrgb(ui.rgb / ui.a, uUINits) * ui.a;\n"
   "         lin      = uil + lin * (1.0 - ui.a);\n"
   "      }\n"
   "   }\n"
   "   gl_FragColor = vec4(lin, src.a);\n"
   "}\n"
};

/* A context may give an address for what it does not have, so its version
 * or extensions have to name it too */
static void gl1_later_resolve(gl1_t *gl1, const char *extensions)
{
   gl1_later_t gl;
   const gfx_ctx_driver_t *ctx = gl1->ctx_driver;
   unsigned version            = gl1->version_major * 10 + gl1->version_minor;
   if (     !ctx || !ctx->get_proc_address
         || (version < 32 && !gl1_extension_listed(extensions, "GL_ARB_sync"))
         || (version < 21 && !gl1_extension_listed(extensions,
               "GL_ARB_pixel_buffer_object")))
      return;
   if (     (gl.GenBuffers     = (gl1_glGenBuffers_t)
               ctx->get_proc_address("glGenBuffers"))
         && (gl.DeleteBuffers  = (gl1_glDeleteBuffers_t)
               ctx->get_proc_address("glDeleteBuffers"))
         && (gl.BindBuffer     = (gl1_glBindBuffer_t)
               ctx->get_proc_address("glBindBuffer"))
         && (gl.BufferData     = (gl1_glBufferData_t)
               ctx->get_proc_address("glBufferData"))
         && (gl.MapBuffer      = (gl1_glMapBuffer_t)
               ctx->get_proc_address("glMapBuffer"))
         && (gl.UnmapBuffer    = (gl1_glUnmapBuffer_t)
               ctx->get_proc_address("glUnmapBuffer"))
         && (gl.FenceSync      = (gl1_glFenceSync_t)
               ctx->get_proc_address("glFenceSync"))
         && (gl.ClientWaitSync = (gl1_glClientWaitSync_t)
               ctx->get_proc_address("glClientWaitSync"))
         && (gl.DeleteSync     = (gl1_glDeleteSync_t)
               ctx->get_proc_address("glDeleteSync")))
      gl1->later = gl;
}

static bool gl1_scrgb_resolve(gl1_t *gl1)
{
   const gfx_ctx_driver_t *ctx = gl1->ctx_driver;
   if (!ctx || !ctx->get_proc_address)
      return false;
#define GL1_SCRGB_RESOLVE(field, name, type) \
   if (!(gl1->scrgb.field = (type)ctx->get_proc_address(name))) \
      return false
   GL1_SCRGB_RESOLVE(CreateShader,           "glCreateShader",           gl1_scrgb_glCreateShader_t);
   GL1_SCRGB_RESOLVE(ShaderSource,           "glShaderSource",           gl1_scrgb_glShaderSource_t);
   GL1_SCRGB_RESOLVE(CompileShader,          "glCompileShader",          gl1_scrgb_glCompileShader_t);
   GL1_SCRGB_RESOLVE(GetShaderiv,            "glGetShaderiv",            gl1_scrgb_glGetShaderiv_t);
   GL1_SCRGB_RESOLVE(CreateProgram,          "glCreateProgram",          gl1_scrgb_glCreateProgram_t);
   GL1_SCRGB_RESOLVE(AttachShader,           "glAttachShader",           gl1_scrgb_glAttachShader_t);
   GL1_SCRGB_RESOLVE(LinkProgram,            "glLinkProgram",            gl1_scrgb_glLinkProgram_t);
   GL1_SCRGB_RESOLVE(GetProgramiv,           "glGetProgramiv",           gl1_scrgb_glGetProgramiv_t);
   GL1_SCRGB_RESOLVE(DeleteShader,           "glDeleteShader",           gl1_scrgb_glDeleteShader_t);
   GL1_SCRGB_RESOLVE(DeleteProgram,          "glDeleteProgram",          gl1_scrgb_glDeleteProgram_t);
   GL1_SCRGB_RESOLVE(UseProgram,             "glUseProgram",             gl1_scrgb_glUseProgram_t);
   GL1_SCRGB_RESOLVE(GetUniformLocation,     "glGetUniformLocation",     gl1_scrgb_glGetUniformLocation_t);
   GL1_SCRGB_RESOLVE(Uniform1i,              "glUniform1i",              gl1_scrgb_glUniform1i_t);
   GL1_SCRGB_RESOLVE(Uniform1f,              "glUniform1f",              gl1_scrgb_glUniform1f_t);
   GL1_SCRGB_RESOLVE(GenFramebuffers,        "glGenFramebuffers",        gl1_scrgb_glGenFramebuffers_t);
   GL1_SCRGB_RESOLVE(BindFramebuffer,        "glBindFramebuffer",        gl1_scrgb_glBindFramebuffer_t);
   GL1_SCRGB_RESOLVE(FramebufferTexture2D,   "glFramebufferTexture2D",   gl1_scrgb_glFramebufferTexture2D_t);
   GL1_SCRGB_RESOLVE(CheckFramebufferStatus, "glCheckFramebufferStatus", gl1_scrgb_glCheckFramebufferStatus_t);
   GL1_SCRGB_RESOLVE(DeleteFramebuffers,     "glDeleteFramebuffers",     gl1_scrgb_glDeleteFramebuffers_t);
   GL1_SCRGB_RESOLVE(ActiveTexture,          "glActiveTexture",          gl1_scrgb_glActiveTexture_t);
#undef GL1_SCRGB_RESOLVE
   return true;
}

static GLuint gl1_scrgb_compile_stage(gl1_t *gl1, GLenum stage,
      const char **src, GLsizei count)
{
   GLint status = 0;
   GLuint sh;
   if (!(sh = gl1->scrgb.CreateShader(stage)))
      return 0;
   gl1->scrgb.ShaderSource(sh, count, src, NULL);
   gl1->scrgb.CompileShader(sh);
   gl1->scrgb.GetShaderiv(sh, GL_COMPILE_STATUS, &status);
   if (!status)
   {
      gl1->scrgb.DeleteShader(sh);
      return 0;
   }
   return sh;
}

static bool gl1_scrgb_init_program(gl1_t *gl1)
{
   GLint status = 0;
   GLuint vs, fs, prog;

   if (!gl1_scrgb_resolve(gl1))
      return false;

   if (!(vs = gl1_scrgb_compile_stage(gl1, GL_VERTEX_SHADER,
               gl1_scrgb_vert_src,
               (GLsizei)ARRAY_SIZE(gl1_scrgb_vert_src))))
      return false;
   if (!(fs = gl1_scrgb_compile_stage(gl1, GL_FRAGMENT_SHADER,
               gl1_scrgb_frag_src,
               (GLsizei)ARRAY_SIZE(gl1_scrgb_frag_src))))
   {
      gl1->scrgb.DeleteShader(vs);
      return false;
   }
   prog = gl1->scrgb.CreateProgram();
   gl1->scrgb.AttachShader(prog, vs);
   gl1->scrgb.AttachShader(prog, fs);
   gl1->scrgb.LinkProgram(prog);
   gl1->scrgb.DeleteShader(vs);
   gl1->scrgb.DeleteShader(fs);
   gl1->scrgb.GetProgramiv(prog, GL_LINK_STATUS, &status);
   if (!status)
   {
      gl1->scrgb.DeleteProgram(prog);
      return false;
   }
   gl1->scrgb.program     = prog;
   gl1->scrgb.loc_tex     = gl1->scrgb.GetUniformLocation(prog, "uTex");
   gl1->scrgb.loc_nits    = gl1->scrgb.GetUniformLocation(prog, "uNits");
   gl1->scrgb.loc_expand  = gl1->scrgb.GetUniformLocation(prog, "uExpand");
   gl1->scrgb.loc_ui_tex  = gl1->scrgb.GetUniformLocation(prog, "uUITex");
   gl1->scrgb.loc_mode    = gl1->scrgb.GetUniformLocation(prog, "uMode");
   gl1->scrgb.loc_ui_nits = gl1->scrgb.GetUniformLocation(prog, "uUINits");
   return true;
}

static GLuint gl1_frame_target_fbo(gl1_t *gl1, unsigned dims)
{
   if (!gl1->scrgb.active)
      return 0;

   if (!gl1->scrgb.fbo || gl1->scrgb.dims != dims)
   {
      unsigned width  = VIDEO_SCALE_W(dims);
      unsigned height = VIDEO_SCALE_H(dims);
      if (gl1->scrgb.fbo)
         gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.fbo);
      if (gl1->scrgb.tex)
         glDeleteTextures(1, &gl1->scrgb.tex);
      glGenTextures(1, &gl1->scrgb.tex);
      glBindTexture(GL_TEXTURE_2D, gl1->scrgb.tex);
      /* PQ content needs 10 bits between blit and encode; 8-bit PQ
       * bands in the darks. Native predicate implies GL 1.2+. */
      if (gl1_source_10bit_native(gl1) && gl1->source_hdr10)
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB10_A2,
               width, height, 0, GL_BGRA_EXT,
               GL_UNSIGNED_INT_2_10_10_10_REV, NULL);
      else
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
               width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      gl1->scrgb.GenFramebuffers(1, &gl1->scrgb.fbo);
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->scrgb.fbo);
      gl1->scrgb.FramebufferTexture2D(GL_FRAMEBUFFER,
            GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl1->scrgb.tex, 0);
      if (gl1->scrgb.CheckFramebufferStatus(GL_FRAMEBUFFER)
            != GL_FRAMEBUFFER_COMPLETE)
      {
         RARCH_ERR("[GL1] scRGB offscreen FBO incomplete; falling back to direct rendering.\n");
         gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
         gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.fbo);
         glDeleteTextures(1, &gl1->scrgb.tex);
         gl1->scrgb.fbo    = 0;
         gl1->scrgb.tex    = 0;
         gl1->scrgb.active = false;
         return 0;
      }
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
      gl1->scrgb.dims   = dims;

      /* UI layer, sized and lifetimed with the content offscreen;
       * only the PQ composite needs it. */
      if (gl1->scrgb.ui_fbo)
      {
         gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.ui_fbo);
         gl1->scrgb.ui_fbo = 0;
      }
      if (gl1->scrgb.ui_tex)
      {
         glDeleteTextures(1, &gl1->scrgb.ui_tex);
         gl1->scrgb.ui_tex = 0;
      }
      if (gl1->source_hdr10 && gl1_source_10bit_native(gl1))
      {
         glGenTextures(1, &gl1->scrgb.ui_tex);
         glBindTexture(GL_TEXTURE_2D, gl1->scrgb.ui_tex);
         glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8,
               width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
         glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
         gl1->scrgb.GenFramebuffers(1, &gl1->scrgb.ui_fbo);
         gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->scrgb.ui_fbo);
         gl1->scrgb.FramebufferTexture2D(GL_FRAMEBUFFER,
               GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl1->scrgb.ui_tex, 0);
         if (gl1->scrgb.CheckFramebufferStatus(GL_FRAMEBUFFER)
               != GL_FRAMEBUFFER_COMPLETE)
         {
            RARCH_ERR("[GL1] scRGB UI layer FBO incomplete; UI will be composited with the frame.\n");
            gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.ui_fbo);
            glDeleteTextures(1, &gl1->scrgb.ui_tex);
            gl1->scrgb.ui_fbo = 0;
            gl1->scrgb.ui_tex = 0;
         }
         gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
      }
   }
   return gl1->scrgb.fbo;
}
#endif /* !VITA */

#ifdef GL1_VIEWS
/* What a frame's placement draws read: the target's height, its rows
 * counting from its bottom */
struct gl1_views_draw
{
   const video_frame_info_t *video_info;
   unsigned target_height;
};

static void gl1_views_draw_direct(gl1_t *gl1,
      const struct gl1_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static void gl1_views_alpha(gl1_t *gl1, unsigned alpha);
static void gl1_views_fill(gl1_t *gl1, const struct gl1_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha);
static bool gl1_views_target_make(gl1_t *gl1, struct gl1_views_fbo *t,
      unsigned dims);
static bool gl1_views_target_retire(gl1_t *gl1, struct gl1_views_fbo *t);

/* The views compositor, with these calls bound in. gl1 takes no preset:
 * every view is drawn straight from its texture, its chain the driver
 * itself. */
#define VV_FN(name)                     gl1_vv_##name
#define VV_DRV                          gl1_t
#define VV_CHAIN                        gl1_t
#define VV_CREATE_STOCK(drv, n)         ((void*)(drv))
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct gl1_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     gl1_views_draw_direct(p, d, v, r, c)
#define VV_PASS(p, d, f, r, c, a)       ((void)0)
#define VV_ALPHA(p, d, a)               gl1_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             gl1_views_fill(p, d, c, a)
#define VV_TARGET                       struct gl1_views_fbo
#define VV_TARGET_MAKE(drv, t, dims)    gl1_views_target_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        gl1_views_target_retire(drv, t)
#include "../video_views_draw.h"

/* Not under scRGB, whose offscreen the whole frame goes into */
static bool gl1_views_allowed(const gl1_t *gl1)
{
   return !gl1->scrgb.active;
}

static void gl1_views_publish(gl1_t *gl1)
{
   bool allowed = gl1_views_allowed(gl1);
   retro_atomic_store_release_int(&gl1->views.allowed,
         allowed ? 1 : 0);
   video_driver_views_publish_caps(allowed ? VIDEO_VIEWS_CAP_ROTATION : 0);
}

/* Anaglyph and interlaced, the canvas's halves blended into the window:
 * Dubois least-squares red/cyan matrices, or even rows from the left
 * half and odd from the right, counted from the top. */
static const char *gl1_views_blend_vert_src[] = {
   "varying vec2 vTex;\n"
   "void main()\n"
   "{\n"
   "   gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0);\n"
   "   vTex = gl_MultiTexCoord0.xy;\n"
   "}\n"
};
static const char *gl1_views_blend_frag_src[] = {
   "uniform sampler2D uTex;\n"
   "uniform float uMode;\n"
   "uniform float uHeight;\n"
   "varying vec2 vTex;\n"
   "void main()\n"
   "{\n"
   "   vec2 uv = vec2(vTex.x * 0.5, vTex.y);\n"
   "   if (uMode > 0.5)\n"
   "   {\n"
   "      float row = floor((1.0 - vTex.y) * uHeight);\n"
   "      uv.x += 0.5 * mod(row, 2.0);\n"
   "      gl_FragColor = vec4(texture2D(uTex, uv).rgb, 1.0);\n"
   "      return;\n"
   "   }\n",
   "   {\n"
   "      vec3 l = texture2D(uTex, uv).rgb;\n"
   "      vec3 r = texture2D(uTex, uv + vec2(0.5, 0.0)).rgb;\n"
   "      vec3 c = vec3(\n"
   "            dot(l, vec3( 0.456100,  0.500484,  0.176381))\n"
   "          + dot(r, vec3(-0.0434706, -0.0879388, -0.00155529)),\n"
   "            dot(l, vec3(-0.0400822, -0.0378246, -0.0157589))\n"
   "          + dot(r, vec3( 0.378476,   0.73364,   -0.0184503)),\n"
   "            dot(l, vec3(-0.0152161, -0.0205971, -0.00546856))\n"
   "          + dot(r, vec3(-0.0721527, -0.112961,   1.2264)));\n"
   "      gl_FragColor = vec4(clamp(c, 0.0, 1.0), 1.0);\n"
   "   }\n"
   "}\n"
};

/* The framebuffer objects, blending and program the canvas and the UI
 * layer take, found on first use or in a stereo mode: most sessions
 * never draw views */
static void gl1_views_init(gl1_t *gl1)
{
   GLint status = 0;
   GLuint vs, fs, prog;

   gl1->views.tried = true;
   if (     !gl1_scrgb_resolve(gl1)
         || !(gl1->views.BlendFuncSeparate = (gl1_glBlendFuncSeparate_t)
            gl1->ctx_driver->get_proc_address("glBlendFuncSeparate")))
   {
      RARCH_LOG("[GL1] Views drawn without the canvas and UI layer: the "
            "GL has no framebuffer objects.\n");
      return;
   }
   gl1->views.fbo = true;
   if (!(vs = gl1_scrgb_compile_stage(gl1, GL_VERTEX_SHADER,
               gl1_views_blend_vert_src,
               (GLsizei)ARRAY_SIZE(gl1_views_blend_vert_src))))
      return;
   if (!(fs = gl1_scrgb_compile_stage(gl1, GL_FRAGMENT_SHADER,
               gl1_views_blend_frag_src,
               (GLsizei)ARRAY_SIZE(gl1_views_blend_frag_src))))
   {
      gl1->scrgb.DeleteShader(vs);
      return;
   }
   prog = gl1->scrgb.CreateProgram();
   gl1->scrgb.AttachShader(prog, vs);
   gl1->scrgb.AttachShader(prog, fs);
   gl1->scrgb.LinkProgram(prog);
   gl1->scrgb.DeleteShader(vs);
   gl1->scrgb.DeleteShader(fs);
   gl1->scrgb.GetProgramiv(prog, GL_LINK_STATUS, &status);
   if (!status)
   {
      gl1->scrgb.DeleteProgram(prog);
      return;
   }
   gl1->views.blend_prog = prog;
   gl1->views.loc_mode   = gl1->scrgb.GetUniformLocation(prog, "uMode");
   gl1->views.loc_height = gl1->scrgb.GetUniformLocation(prog, "uHeight");
   gl1->scrgb.UseProgram(prog);
   gl1->scrgb.Uniform1i(gl1->scrgb.GetUniformLocation(prog, "uTex"), 0);
   gl1->scrgb.UseProgram(0);
}

static bool gl1_views_target_retire(gl1_t *gl1, struct gl1_views_fbo *t)
{
   if (t->fbo)
      gl1->scrgb.DeleteFramebuffers(1, &t->fbo);
   if (t->tex)
      glDeleteTextures(1, &t->tex);
   t->fbo = 0;
   t->tex = 0;
   return true;
}

/* A render target of RGBA8 sized dims */
static bool gl1_views_target_make(gl1_t *gl1, struct gl1_views_fbo *t,
      unsigned dims)
{
   bool ok;
   if (!gl1->views.fbo)
      return false;
   glGenTextures(1, &t->tex);
   glBindTexture(GL_TEXTURE_2D, t->tex);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, VIDEO_SCALE_W(dims),
         VIDEO_SCALE_H(dims), 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
   gl1->scrgb.GenFramebuffers(1, &t->fbo);
   gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
   gl1->scrgb.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
         GL_TEXTURE_2D, t->tex, 0);
   ok = gl1->scrgb.CheckFramebufferStatus(GL_FRAMEBUFFER)
      == GL_FRAMEBUFFER_COMPLETE;
   gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
   if (ok)
      return true;
   RARCH_WARN("[GL1] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   gl1_views_target_retire(gl1, t);
   return false;
}

static void gl1_views_release(gl1_t *gl1)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (gl1->views.tex[i])
         glDeleteTextures(1, &gl1->views.tex[i]);
      gl1->views.tex[i]            = 0;
      gl1->views.tex_store_dims[i] = 0;
   }
   if (gl1->views.fbo)
   {
      gl1_vv_target_drop(gl1, &gl1->views.canvas_target, &gl1->views.canvas);
      gl1_vv_target_drop(gl1, &gl1->views.ui_target, &gl1->views.ui);
   }
   if (gl1->views.blend_prog)
      gl1->scrgb.DeleteProgram(gl1->views.blend_prog);
   gl1->views.blend_prog = 0;
}

/* @tex over the whole viewport at vertex alpha @alpha, or with no @tex
 * black: s and t to @s1 and @t1, with @flip its first row at the top,
 * as a frame's is uploaded, else at the bottom, as a framebuffer's is
 * drawn. @rotation: quarter turns CCW. */
static void gl1_views_quad(gl1_t *gl1, GLuint tex, float s1, float t1,
      bool flip, unsigned rotation, float alpha)
{
   unsigned i;
   static const float vertices[] = {
      -1.0f, -1.0f, 0.0f,
      -1.0f,  1.0f, 0.0f,
       1.0f, -1.0f, 0.0f,
       1.0f,  1.0f, 0.0f,
   };
   float colors[16];
   float texcoords[8];
   for (i = 0; i < 16; i++)
      colors[i] = ((i & 3) == 3) ? alpha : (tex ? 1.0f : 0.0f);
   texcoords[0] = 0.0f;
   texcoords[1] = flip ? t1 : 0.0f;
   texcoords[2] = 0.0f;
   texcoords[3] = flip ? 0.0f : t1;
   texcoords[4] = s1;
   texcoords[5] = flip ? t1 : 0.0f;
   texcoords[6] = s1;
   texcoords[7] = flip ? 0.0f : t1;

   glDisable(GL_DEPTH_TEST);
   glDisable(GL_CULL_FACE);
   glDisable(GL_STENCIL_TEST);
   if (tex)
   {
      glEnable(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, tex);
   }
   else
      glDisable(GL_TEXTURE_2D);

   glMatrixMode(GL_PROJECTION);
   glPushMatrix();
   glLoadIdentity();
   glMatrixMode(GL_MODELVIEW);
   glPushMatrix();
   glLoadIdentity();
   if (rotation & 3u)
      glRotatef((float)((rotation & 3u) * 90u), 0.0f, 0.0f, 1.0f);

   glEnableClientState(GL_COLOR_ARRAY);
   glEnableClientState(GL_VERTEX_ARRAY);
   glEnableClientState(GL_TEXTURE_COORD_ARRAY);
   glColorPointer(4, GL_FLOAT, 0, colors);
   glVertexPointer(3, GL_FLOAT, 0, vertices);
   glTexCoordPointer(2, GL_FLOAT, 0, texcoords);
   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
   glDisableClientState(GL_TEXTURE_COORD_ARRAY);
   glDisableClientState(GL_VERTEX_ARRAY);
   glDisableClientState(GL_COLOR_ARRAY);
   if (!tex)
      glEnable(GL_TEXTURE_2D);

   glMatrixMode(GL_MODELVIEW);
   glPopMatrix();
   glMatrixMode(GL_PROJECTION);
   glPopMatrix();
}

/* A top-left rectangle of a target @height high, as GL's bottom-left
 * x, y, width, height */
static void gl1_views_gl_rect(const video_views_rect_t *r, unsigned height,
      GLint *out)
{
   out[0] = VIDEO_POS_X(r->pos);
   out[1] = (GLint)height - VIDEO_POS_Y(r->pos)
      - (GLint)VIDEO_SCALE_H(r->dims);
   out[2] = VIDEO_SCALE_W(r->dims);
   out[3] = VIDEO_SCALE_H(r->dims);
}

/* View @view over @dst, cut to @cut, from its texture */
static void gl1_views_draw_direct(gl1_t *gl1,
      const struct gl1_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   GLint vp[4], sc[4];
   const struct retro_video_view *v = &d->video_info->views.views[view];
   unsigned pot_w = GET_POT(v->width);
   unsigned pot_h = GET_POT(v->height);
   if (!gl1->views.tex[view])
      return;
   gl1_views_gl_rect(dst, d->target_height, vp);
   gl1_views_gl_rect(cut, d->target_height, sc);
   glViewport(vp[0], vp[1], vp[2], vp[3]);
   glEnable(GL_SCISSOR_TEST);
   glScissor(sc[0], sc[1], sc[2], sc[3]);
   gl1_views_quad(gl1, gl1->views.tex[view], (float)v->width / pot_w,
         (float)v->height / pot_h, true,
         ((gl1->rotation / 90u) + d->video_info->views_layout.turn) & 3u,
         gl1->views.alpha);
   glDisable(GL_SCISSOR_TEST);
}

/* The views drawn after at @alpha: vertex alpha, blended as the
 * overlay is; at 255 not blended */
static void gl1_views_alpha(gl1_t *gl1, unsigned alpha)
{
   gl1->views.alpha = (GLfloat)alpha / 255.0f;
   if (alpha < 255)
   {
      glEnable(GL_BLEND);
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   }
   else
      glDisable(GL_BLEND);
}

/* @cut black at @alpha, for a blank inset: cleared to the views' clear
 * colour when solid, else an untextured quad under gl1_views_alpha's
 * blend */
static void gl1_views_fill(gl1_t *gl1, const struct gl1_views_draw *d,
      const video_views_rect_t *cut, unsigned alpha)
{
   GLint sc[4];
   gl1_views_gl_rect(cut, d->target_height, sc);
   glEnable(GL_SCISSOR_TEST);
   glScissor(sc[0], sc[1], sc[2], sc[3]);
   if (alpha >= 255)
      glClear(GL_COLOR_BUFFER_BIT);
   else
   {
      glViewport(sc[0], sc[1], sc[2], sc[3]);
      gl1_views_quad(gl1, 0, 1.0f, 1.0f, false, 0, gl1->views.alpha);
   }
   glDisable(GL_SCISSOR_TEST);
}

/* Without a map, whether one would be drawn whole: under scRGB, and
 * once the GL is known to lack them, in anaglyph or interlaced without
 * the canvas's blend and with @ui in each eye without the layer */
static bool gl1_views_whole(const gl1_t *gl1, unsigned stereo, bool ui)
{
   return !gl1_views_allowed(gl1)
      || (   gl1->views.tried
          && (   (   !gl1->views.blend_prog
                  && (   stereo == VIDEO_STEREO_MODE_ANAGLYPH
                      || stereo == VIDEO_STEREO_MODE_INTERLACED))
              || (!gl1->views.fbo && ui)));
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes, in *blend
 * whether into the canvas, and in *fallback whether a map, sent or
 * not, is drawn whole. Drawn whole when the stereo mode or the UI
 * would need a canvas or layer the GL can't make. */
static bool gl1_views_setup(gl1_t *gl1, video_frame_info_t *video_info,
      const void *frame, const char *msg, bool *blend, bool *fallback,
      gl1_t **chains, video_views_rect_t *rects, video_views_picks_t *picks)
{
   bool views, per_eye, ui, whole;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen  = video_info->views.num_views && layout->offscreen;
   unsigned stereo = video_info->views_settings.stereo_mode;

   if (     (video_info->views.num_views || stereo != VIDEO_STEREO_MODE_2D)
         && !gl1->views.tried)
      gl1_views_init(gl1);
   *blend = offscreen && gl1->views.blend_prog
      && gl1_vv_target_ensure(gl1, &gl1->views.canvas_target,
            &gl1->views.canvas, layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. */
   if (frame && !offscreen && gl1->views.fbo)
      gl1_vv_target_drop(gl1, &gl1->views.canvas_target,
            &gl1->views.canvas);
   per_eye = video_views_ui_per_eye(&video_info->views, layout,
         gl1_views_allowed(gl1));
   ui = VIDEO_VIEWS_UI_WANTED(per_eye,
         (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE), msg,
         video_info->statistics_show,
         video_info->widgets_visible);
   views = video_info->views.num_views
      && gl1_views_allowed(gl1)
      && (!offscreen || *blend)
      && (!ui || gl1->views.fbo)
      && video_views_fit_frame(&video_info->views, gl1->frame_dims)
      && gl1_vv_pick_chains(gl1, &gl1->views.chains, &video_info->views,
            layout, true, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend = views && *blend;
   /* Without a map, what one would get */
   ui = VIDEO_VIEWS_UI_WANTED(
            stereo == VIDEO_STEREO_MODE_SBS_HALF
         || stereo == VIDEO_STEREO_MODE_SBS_FULL
         || stereo == VIDEO_STEREO_MODE_TOP_BOTTOM,
         (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE), msg,
         video_info->statistics_show,
         video_info->widgets_visible);
   whole  = gl1_views_whole(gl1, stereo, ui);
   *fallback = video_info->views.num_views ? !views : whole;
   if (views && !gl1->views.direct_seen)
   {
      gl1->views.direct_seen = true;
      RARCH_LOG("[GL1] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Each drawn view of the frame's pixels at @frame, @src_row texels a
 * row, written straight into its texture: no copy */
static void gl1_views_write(gl1_t *gl1, const video_frame_info_t *video_info,
      gl1_t *const *chains, const void *frame, unsigned src_row,
      enum gl1_src_fmt src_fmt)
{
   unsigned i;
   size_t bpp = (src_fmt == GL1_SRC_RGB565) ? 2 : 4;
   for (i = 0; i < video_info->views.num_views; i++)
   {
      const struct retro_video_view *v = &video_info->views.views[i];
      if (!chains[i])
         continue;
      if (!gl1->views.tex[i])
         glGenTextures(1, &gl1->views.tex[i]);
      gl1_draw_tex(gl1, GET_POT(v->width), GET_POT(v->height),
            v->width, v->height, gl1->views.tex[i],
            (const uint8_t*)frame + ((size_t)v->y * src_row + v->x) * bpp,
            src_row, src_fmt, true, false);
   }
}

/* Draws the views into the window, or with @blend into the canvas,
 * whose halves one pass then blends into the window */
static void gl1_views_render(gl1_t *gl1, const video_frame_info_t *video_info,
      gl1_t **chains, const video_views_picks_t *picks, bool blend)
{
   struct gl1_views_draw d;
   const video_views_layout_t *layout = &video_info->views_layout;
   unsigned dims                      = blend ? layout->canvas_dims
      : video_info->dims;

   if (blend)
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->views.canvas.fbo);
   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_BLEND);
   gl1->views.alpha = 1.0f;
   glViewport(0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   glClearColor(0.0f, 0.0f, 0.0f, blend ? 0.0f : 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);

   d.video_info    = video_info;
   d.target_height = VIDEO_SCALE_H(dims);
   gl1_vv_draw_placements(gl1, &d, layout, chains,
         blend || !layout->offscreen, dims, picks, picks->stocked);

   if (blend)
   {
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, VIDEO_SCALE_W(video_info->dims),
            VIDEO_SCALE_H(video_info->dims));
      glBindTexture(GL_TEXTURE_2D, gl1->views.canvas.tex);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      gl1->scrgb.UseProgram(gl1->views.blend_prog);
      if (gl1->views.loc_mode >= 0)
         gl1->scrgb.Uniform1f(gl1->views.loc_mode,
               (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
               ? 1.0f : 0.0f);
      if (gl1->views.loc_height >= 0)
         gl1->scrgb.Uniform1f(gl1->views.loc_height,
               (float)VIDEO_SCALE_H(layout->canvas_dims));
      gl1_views_quad(gl1, gl1->views.canvas.tex, 1.0f, 1.0f, false, 0,
            1.0f);
      gl1->scrgb.UseProgram(0);
   }
   glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
   glEnable(GL_BLEND);
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   glViewport(VIDEO_POS_X(gl1->vp.pos), VIDEO_POS_Y(gl1->vp.pos),
         VIDEO_SCALE_W(gl1->vp.dims), VIDEO_SCALE_H(gl1->vp.dims));
}

/* Moves UI drawing into the UI layer, laid out at one eye's size */
static void gl1_views_ui_begin(gl1_t *gl1, video_frame_info_t *video_info)
{
   unsigned ui_dims = video_info->views_layout.ui_dims;
   gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->views.ui.fbo);
   glDisable(GL_SCISSOR_TEST);
   glViewport(0, 0, VIDEO_SCALE_W(ui_dims), VIDEO_SCALE_H(ui_dims));
   glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   /* Menus and widgets size from video_info->dims, fonts from the
    * viewport and vp.full_dims. */
   video_views_ui_enter(&gl1->views.saved, &video_info->dims,
         &gl1->vp.full_dims, ui_dims);
   gl1_set_viewport(gl1, ui_dims, true, false);
   gl1->views.ui_pass = true;
   glEnable(GL_BLEND);
   gl1_blend_alpha(gl1);
}

/* Back onto the window, and the UI layer into each eye's area. It was
 * drawn over transparent black, so its colour is premultiplied. */
static void gl1_views_ui_end(gl1_t *gl1, video_frame_info_t *video_info)
{
   unsigned a;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled. */
   GLint filter = (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? GL_NEAREST : GL_LINEAR;

   gl1->views.ui_pass = false;
   video_views_ui_leave(&gl1->views.saved, &video_info->dims,
         &gl1->vp.full_dims);
   gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
   glDisable(GL_SCISSOR_TEST);
   glEnable(GL_BLEND);
   glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
   glBindTexture(GL_TEXTURE_2D, gl1->views.ui.tex);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
   for (a = 0; a < layout->num_areas; a++)
   {
      GLint vp[4];
      gl1_views_gl_rect(&layout->areas[a], VIDEO_SCALE_H(video_info->dims),
            vp);
      glViewport(vp[0], vp[1], vp[2], vp[3]);
      gl1_views_quad(gl1, gl1->views.ui.tex, 1.0f, 1.0f, false, 0,
            1.0f);
   }
   glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
   gl1_set_viewport(gl1, video_info->dims, gl1->views.active, true);
}

static void gl1_set_view_count(void *data, unsigned count)
{
   unsigned i;
   gl1_t *gl1 = (gl1_t*)data;
   if (!gl1)
      return;
   gl1->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = gl1->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      gl1->views.chains.stock[i] = NULL;
}
#endif

/* The conversion buffer, of @size bytes at least; NULL without */
static unsigned char *gl1_video_buf(gl1_t *gl1, size_t size)
{
   if (size > gl1->video_buf_cap)
   {
      free(gl1->video_buf);
      gl1->video_buf     = (unsigned char*)malloc(size);
      gl1->video_buf_cap = gl1->video_buf ? size : 0;
   }
   return gl1->video_buf;
}

static bool gl1_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   unsigned frame_width = VIDEO_SCALE_W(dims);
   unsigned frame_height = VIDEO_SCALE_H(dims);
   const void *frame_to_copy        = NULL;
   unsigned src_row                 = 0;
   enum gl1_src_fmt src_fmt         = GL1_SRC_XRGB8888;
   unsigned mode_dims              = 0;
   unsigned width                   = VIDEO_SCALE_W(video_info->dims);
   unsigned height                  = VIDEO_SCALE_H(video_info->dims);
   bool draw                        = true;
   bool do_swap                     = false;
   bool read_early                  = false;
#ifndef VITA
   bool record_now                  = false;
#endif
   bool kept                        = false;
   gl1_t *gl1                       = (gl1_t*)data;
   unsigned bits                    = gl1->frame_bits;
   unsigned pot_width               = 0;
   unsigned pot_height              = 0;
   unsigned video_dims              = video_info->dims;
   unsigned video_width             = VIDEO_SCALE_W(video_dims);
   unsigned video_height            = VIDEO_SCALE_H(video_dims);
   int bfi_light_frames;
   unsigned n;
#ifdef HAVE_MENU
   bool menu_is_alive               = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;

#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active              = video_info->widgets_active;
#endif
   bool hard_sync                   = video_info->hard_sync;
   bool ui_now                      = (msg && *msg)
         || video_info->statistics_show
         || (gl1->flags & (GL1_FLAG_MENU_TEXTURE_ENABLE
                         | GL1_FLAG_OVERLAY_ENABLE))
         || video_info->widgets_visible;
   struct font_params *osd_params   = (struct font_params*)
      &video_info->osd_stat_params;
   bool overlay_behind_menu         = video_info->overlay_behind_menu;
   bool views_per_eye               = false;
#ifdef GL1_VIEWS
   gl1_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
   bool views                       = false;
   bool views_blend                 = false;
   bool views_fallback              = false;
   bool views_ui                    = false;
#endif

   /* These travel with the frame, so this thread does not read what the
    * main thread writes: the scRGB encode below and gl1_tonemap_pq_rows()
    * read the latched copies. */
   gl1->scrgb.menu_nits             = video_info->hdr_menu_nits;
   gl1->scrgb.paper_white_nits      = video_info->hdr_paper_white_nits;
   gl1->scrgb.expand_gamut          = video_info->hdr_expand_gamut;

   /* gl1 fixed-function has no programmable pipeline, so the
    * animated XMB backgrounds (Ribbon / Snow / Bokeh / etc.) can't
    * run -- force that off so XMB falls back to the static gradient. */
   video_info->menu_shader_pipeline = 0;

   /* Travels with the frame, for set_texture_frame() to read rather
    * than the setting the menu writes */
   gl1->frame_menu_linear_filter    = video_info->menu_linear_filter;

   if (gl1->flags & GL1_FLAG_SHOULD_RESIZE)
   {
      gl1->flags       &= ~GL1_FLAG_SHOULD_RESIZE;

      if (gl1->ctx_driver->set_resize)
         gl1->ctx_driver->set_resize(gl1->ctx_data, video_info->dims);

      gl1_set_viewport(gl1,
            video_info->dims,
#ifdef GL1_VIEWS
            gl1->views.active,
#else
            false,
#endif
            true);
   }

#ifndef VITA
   /* scRGB: route the whole frame (core blit, menu, overlays, OSD,
    * widgets) into the SDR offscreen; the encode at end of frame
    * writes the FP16 backbuffer. Nothing else in this driver binds
    * FBOs, so this single bind holds for the entire frame. */
   if (gl1->scrgb.active)
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER,
            gl1_frame_target_fbo(gl1, video_dims));
#endif

   if (     !frame
         || (frame == RETRO_HW_FRAME_BUFFER_VALID)
         || (
            (frame_width  == 4)
         && (frame_height == 4)
         && (frame_width < width && frame_height < height))
      )
      draw = false;

   do_swap = frame || draw;

   /* A worker replay has no source pixels. Keep the geometry and
    * pitch of the texture actually uploaded by the video thread. */
   if (draw && frame_width > 4 && frame_height > 4)
   {
      /* The cached frame redrawn: its texture still holds it */
      kept = gl1->frame_dims == dims && gl1->frame_pitch == pitch
#ifdef GL1_VIEWS
         && !video_info->views.num_views
#endif
         && video_frame_held_is(&gl1->frame_held, frame, dims, pitch,
               video_info);
      gl1->frame_dims  = dims;
      gl1->frame_pitch = pitch;
      gl1->frame_drawn = true;
   }

   width         = VIDEO_SCALE_W(gl1->frame_dims);
   height        = VIDEO_SCALE_H(gl1->frame_dims);
   pitch         = gl1->frame_pitch;

   pot_width     = GET_POT(width);
   pot_height    = GET_POT(height);

   if (!kept && draw && gl1->frame_drawn)
   {
      bool pq = bits == 32 && gl1->source_hdr10
         && !gl1_source_10bit_native(gl1);

#ifndef VITA
      /* Uploaded from the core's own buffer at its pitch. */
      if (bits == 32 && !pq && !(pitch & 3))
      {
         frame_to_copy = frame;
         src_row       = pitch >> 2;
      }
      else
#endif
      if (     bits == 16 && (gl1->flags & GL1_FLAG_SUPPORTS_RGB565)
            && !(pitch & 1))
      {
         frame_to_copy = frame;
         src_row       = pitch >> 1;
         src_fmt       = GL1_SRC_RGB565;
      }
      else
      {
         frame_to_copy = gl1_video_buf(gl1,
               (size_t)pot_width * pot_height * 4);
         src_row       = pot_width;
      }

      if (!frame_to_copy || frame_to_copy == frame)
         ;
      else if (pq)
         /* PQ frames with no way to composite them on the GPU (no
          * scRGB backbuffer, or a context too old for the 10-bit
          * upload): tonemap on the CPU into ordinary BGRA8888 during
          * the staging copy. Everything downstream is then plain SDR,
          * with no GL requirement at all - this is what keeps HDR10
          * acceptance safe on this driver's actual population, which
          * includes GL 1.1 software rasterizers. */
         gl1_tonemap_pq_rows(gl1, frame, width, height, pitch, pot_width);
      else if (bits == 32)
      {
         int y;
         /* copy lines into top-left portion of larger (power-of-two) buffer */
         for (y = 0; y < (int)height; y++)
            memcpy(gl1->video_buf + ((pot_width * (bits / 8)) * y),
                  (const unsigned char*)frame + (pitch * y),
                  width * (bits / 8));
      }
      else if (bits == 16)
         conv_rgb565_argb8888(gl1->video_buf, frame, width, height,
               pot_width * sizeof(unsigned), pitch);
   }

   if (gl1->frame_dims != VIDEO_SCALE_PACK(width, height))
   {
      gl1->frame_dims   = VIDEO_SCALE_PACK(width, height);
   }

   if (gl1->ctx_driver->get_video_size)
      gl1->ctx_driver->get_video_size(gl1->ctx_data,
               &mode_dims);

   gl1->screen_dims            = mode_dims;

#ifdef GL1_VIEWS
   views = gl1_views_setup(gl1, video_info, frame, msg, &views_blend,
         &views_fallback, view_chains, view_rects, &view_picks);
   /* gl1->vp is the whole window while views draw. */
   if (views != gl1->views.active)
   {
      gl1->views.active = views;
      gl1_set_viewport(gl1, video_info->dims, views, true);
   }
   if (!video_views_chains_behind(&gl1->views.chains, &video_info->views))
      retro_atomic_store_release_int(&gl1->views.fallback,
            views_fallback ? 1 : 0);
   gl1_views_publish(gl1);
#endif

   if (draw)
   {
      glEnable(GL_BLEND);
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

#ifdef GL1_VIEWS
      /* Each view written straight into its own texture, the frame
       * itself not at all */
      if (views && frame_to_copy)
      {
         gl1_views_write(gl1, video_info, view_chains, frame_to_copy,
               src_row, src_fmt);
         gl1->frame_held.held_src = NULL;
         gl1_views_render(gl1, video_info, view_chains, &view_picks,
               views_blend);
      }
      else
#endif
      if (frame_to_copy || kept)
      {
         gl1_draw_tex(gl1, pot_width, pot_height,
               width, height, gl1->tex, frame_to_copy, src_row, src_fmt,
               true, true);
         /* An HDR10 frame may be tonemapped by settings the menu
          * changes */
         video_frame_held_set(&gl1->frame_held,
               gl1->source_hdr10 ? NULL : frame, dims, pitch, video_info);
      }
   }
#ifdef GL1_VIEWS
   else if (!frame && views && gl1->readback_buffer_screenshot)
      gl1_views_render(gl1, video_info, view_chains, &view_picks, views_blend);
#endif
   /* The back buffer after a swap is undefined. A threaded readback
    * needs the retained texture even without frontend layers, but
    * reading it alone should not present another frame. */
   else if (!frame
         && (gl1->readback_buffer_screenshot || ui_now
            || (gl1->flags & GL1_FLAG_UI_PRESENTED))
#ifdef GL1_VIEWS
         && !views
#endif
         )
   {
      glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
      if (gl1->frame_drawn)
      {
         glEnable(GL_BLEND);
         glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
         gl1_draw_tex(gl1, pot_width, pot_height,
               width, height, gl1->tex, NULL, 0, src_fmt, true, true);
      }
      do_swap = ui_now || (gl1->flags & GL1_FLAG_UI_PRESENTED);
   }

#ifndef VITA
   record_now = video_info->gpu_recording && gl1_record_supported(gl1)
      && !gl1->readback_buffer_screenshot;
   if (!video_info->gpu_recording && gl1->record.active)
      gl1_record_free(gl1);
   /* As below, for a frame that is shown */
   if (record_now && do_swap && video_info->record_game_only
         && !gl1->scrgb.active)
   {
      gl1_record_take(gl1, video_width, video_height);
      record_now = false;
   }
#endif

   /* Record Game Only: a recording's readback takes the core's image
    * before anything is drawn over it. Under scRGB the image only
    * lands at the final composite. */
   if (     gl1->readback_buffer_screenshot
         && gl1->readback_record
         && video_info->record_game_only
#ifndef VITA
         && !gl1->scrgb.active
#endif
      )
   {
      gl1_screenshot_readback(gl1, video_width, video_height);
      read_early = true;
   }

#ifndef VITA
   /* PQ content: everything below (menu, overlays, OSD, widgets) is
    * SDR and goes into its own layer, cleared to transparent here;
    * the encode composites it over the decoded content at Menu HDR
    * Brightness. Runs on dupe frames too - the content offscreen
    * keeps the last frame, the UI layer must not. */
   if (     gl1->source_hdr10
         && gl1_source_10bit_native(gl1)
         && gl1->scrgb.ui_fbo)
   {
      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, gl1->scrgb.ui_fbo);
      glDisable(GL_SCISSOR_TEST);
      glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }
#endif

#ifdef GL1_VIEWS
   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, gl1_views_allowed(gl1));
   /* A real frame without it frees the UI layer. */
   if (frame && !views_per_eye && gl1->views.fbo)
      gl1_vv_target_drop(gl1, &gl1->views.ui_target, &gl1->views.ui);
   /* Drawn and composited only when there is UI; overlays are hidden. */
   views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye,
         (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE), msg,
         video_info->statistics_show,
         video_info->widgets_visible)
      && gl1_vv_target_ensure(gl1, &gl1->views.ui_target,
            &gl1->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
      gl1_views_ui_begin(gl1, video_info);
#endif

#ifdef HAVE_MENU
   if (     gl1->menu_source && menu_is_alive
         && (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE))
   {
      bool fb_4444;

      frame_to_copy = NULL;
      width         = VIDEO_SCALE_W(gl1->menu_dims);
      height        = VIDEO_SCALE_H(gl1->menu_dims);
      pitch         = gl1->menu_pitch;
      bits          = gl1->menu_bits;

      /* Decide upload path now that menu_bits has been latched.
       * Fast path: keep RGUI's native 16bpp RGBA4444 layout end-to-end
       * and let GL consume it via GL_UNSIGNED_SHORT_4_4_4_4.  Fallback
       * expands to 32bpp on the CPU and uploads as BGRA8888 (or RGBA8888
       * on implementations without GL_EXT_bgra). */
      fb_4444 = (bits == 16)
             && (gl1->flags & GL1_FLAG_SUPPORTS_PACKED_PIXELS)
             && !(pitch & 1);

      pot_width     = GET_POT(width);
      pot_height    = GET_POT(height);

      do_swap       = true;

      if (gl1->flags & GL1_FLAG_MENU_SIZE_CHANGED)
      {
         gl1->flags &= ~GL1_FLAG_MENU_SIZE_CHANGED;

         if (gl1->menu_video_buf)
            free(gl1->menu_video_buf);
         gl1->menu_video_buf = NULL;
      }

      if (!fb_4444 && !gl1->menu_video_buf)
         gl1->menu_video_buf = (unsigned char*)
            malloc((size_t)pot_width * (size_t)pot_height * 4);

      if (bits == 16 && (fb_4444 || gl1->menu_video_buf))
      {
         if (fb_4444)
         {
            /* RGUI's framebuffer is RGBA4444 (host-endian uint16_t with
             * R in bits 15..12, G 11..8, B 7..4, A 3..0), which is what
             * GL_UNSIGNED_SHORT_4_4_4_4 reads on LE and BE hosts alike,
             * so it is uploaded from RGUI's buffer at its pitch. */
            frame_to_copy = gl1->menu_source;
            src_row       = pitch >> 1;
         }
         else
         {
            /* Fallback expansion to 32bpp for GL <1.2 without
             * GL_EXT_packed_pixels (and for the Vita build).  This
             * preserves the original behaviour. */
            conv_rgba4444_argb8888(gl1->menu_video_buf,
                  gl1->menu_source, width, height,
                  pot_width * sizeof(unsigned), pitch);
            frame_to_copy = gl1->menu_video_buf;
            src_row       = pot_width;
         }

         if (gl1->flags & GL1_FLAG_MENU_TEXTURE_FULLSCREEN)
         {
            /* The UI layer's size while views draw it per eye */
            glViewport(0, 0, VIDEO_SCALE_W(video_info->dims),
                  VIDEO_SCALE_H(video_info->dims));
            gl1_draw_tex(gl1, pot_width, pot_height,
                  width, height, gl1->menu_tex, frame_to_copy, src_row,
                  fb_4444 ? GL1_SRC_RGBA4444 : GL1_SRC_XRGB8888,
                  false, true);
            glViewport(VIDEO_POS_X(gl1->vp.pos), VIDEO_POS_Y(gl1->vp.pos), VIDEO_SCALE_W(gl1->vp.dims), VIDEO_SCALE_H(gl1->vp.dims));
         }
         else
         {
#ifdef GL1_VIEWS
            /* gl1->vp is the whole window while views draw, so fit the
             * menu to this pass's target here. */
            if (gl1->views.active)
            {
               struct video_viewport vp;
               vp.pos       = 0;
               vp.dims      = 0;
               vp.full_dims = video_info->dims;
               video_driver_update_viewport(&vp, false,
                     (gl1->flags & GL1_FLAG_KEEP_ASPECT) ? true : false,
                     false);
               glViewport(VIDEO_POS_X(vp.pos), VIDEO_POS_Y(vp.pos),
                     VIDEO_SCALE_W(vp.dims), VIDEO_SCALE_H(vp.dims));
            }
#endif
            gl1_draw_tex(gl1, pot_width, pot_height,
                  width, height, gl1->menu_tex, frame_to_copy, src_row,
                  fb_4444 ? GL1_SRC_RGBA4444 : GL1_SRC_XRGB8888,
                  false, true);
#ifdef GL1_VIEWS
            if (gl1->views.active)
               glViewport(VIDEO_POS_X(gl1->vp.pos), VIDEO_POS_Y(gl1->vp.pos),
                     VIDEO_SCALE_W(gl1->vp.dims), VIDEO_SCALE_H(gl1->vp.dims));
#endif
         }
      }
   }

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   if (     (gl1->flags & GL1_FLAG_OVERLAY_ENABLE) && overlay_behind_menu
         && !views_per_eye)
      gl1_render_overlay(gl1, video_width, video_height);
#endif

   if (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE)
   {
#ifdef VITA
      GLboolean enabled;
#endif
      do_swap = true;
#ifdef VITA
      glUseProgram(0);
      enabled = glIsEnabled(GL_DEPTH_TEST);
      if (enabled)
         glDisable(GL_DEPTH_TEST);
#endif
      menu_driver_frame(menu_is_alive, video_info);
#ifdef VITA
      if (enabled)
         glEnable(GL_DEPTH_TEST);
#endif
   }
   else
#endif
      if (video_info->statistics_show)
      {
         if (osd_params)
            font_driver_render_msg(gl1, video_info->stat_text, video_info->stat_text_len,
                  osd_params, NULL);
      }

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
      gfx_widgets_frame(video_info);
#endif

#ifdef HAVE_OVERLAY
   if (     (gl1->flags & GL1_FLAG_OVERLAY_ENABLE) && !overlay_behind_menu
         && !views_per_eye)
      gl1_render_overlay(gl1, video_width, video_height);
#endif

   if (msg)
      font_driver_render_msg(gl1, msg, strlen(msg), NULL, NULL);

#ifdef GL1_VIEWS
   if (views_ui)
      gl1_views_ui_end(gl1, video_info);
#endif

   if (gl1->ctx_driver->update_window_title)
      gl1->ctx_driver->update_window_title(
            gl1->ctx_data);

   /* Screenshots. */
#ifndef VITA
   /* scRGB: encode the SDR offscreen into the FP16 backbuffer.
    * Menu HDR Brightness semantics match the other HDR paths:
    * menu_nits when any UI is composited this frame, paper white
    * otherwise; both read live per frame. */
   if (gl1->scrgb.active && gl1->scrgb.fbo && gl1->scrgb.program)
   {
      float nits           = 200.0f;
      bool ui_visible      = false;
      bool pq              = gl1->source_hdr10
                          && gl1_source_10bit_native(gl1)
                          && gl1->scrgb.ui_fbo != 0;

#ifdef HAVE_MENU
      if (gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE)
         ui_visible = true;
#endif
#ifdef HAVE_OVERLAY
      if (gl1->flags & GL1_FLAG_OVERLAY_ENABLE)
         ui_visible = true;
#endif
      if ((msg && *msg) || video_info->statistics_show)
         ui_visible = true;
      if (video_info->widgets_visible)
         ui_visible = true;

      /* PQ content carries its own absolute luminance - paper white
       * does not apply to it - and its UI is composited separately at
       * the menu setting; SDR content keeps the existing whole-frame
       * behaviour. */
      nits = (!pq && ui_visible)
            ? gl1->scrgb.menu_nits
            : gl1->scrgb.paper_white_nits;

      gl1->scrgb.BindFramebuffer(GL_FRAMEBUFFER, 0);
      glViewport(0, 0, video_width, video_height);
      glDisable(GL_BLEND);
      glDisable(GL_DEPTH_TEST);
      gl1->scrgb.UseProgram(gl1->scrgb.program);
      if (gl1->scrgb.loc_tex >= 0)
         gl1->scrgb.Uniform1i(gl1->scrgb.loc_tex, 0);
      if (gl1->scrgb.loc_ui_tex >= 0)
         gl1->scrgb.Uniform1i(gl1->scrgb.loc_ui_tex, 1);
      if (gl1->scrgb.loc_nits >= 0)
         gl1->scrgb.Uniform1f(gl1->scrgb.loc_nits, nits);
      if (gl1->scrgb.loc_expand >= 0)
         gl1->scrgb.Uniform1f(gl1->scrgb.loc_expand,
               (float)gl1->scrgb.expand_gamut);
      if (gl1->scrgb.loc_mode >= 0)
         gl1->scrgb.Uniform1f(gl1->scrgb.loc_mode, pq ? 1.0f : 0.0f);
      if (gl1->scrgb.loc_ui_nits >= 0)
         gl1->scrgb.Uniform1f(gl1->scrgb.loc_ui_nits,
               pq ? gl1->scrgb.menu_nits : 0.0f);

      /* Unit 1 must hold something valid even when the shader will not
       * sample it. ActiveTexture is guaranteed resolved here: the
       * program only exists if the full resolve succeeded. */
      gl1->scrgb.ActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D,
            pq ? gl1->scrgb.ui_tex : gl1->scrgb.tex);
      gl1->scrgb.ActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, gl1->scrgb.tex);

      glBegin(GL_QUADS);
      glTexCoord2f(0.0f, 0.0f); glVertex2f(-1.0f, -1.0f);
      glTexCoord2f(1.0f, 0.0f); glVertex2f( 1.0f, -1.0f);
      glTexCoord2f(1.0f, 1.0f); glVertex2f( 1.0f,  1.0f);
      glTexCoord2f(0.0f, 1.0f); glVertex2f(-1.0f,  1.0f);
      glEnd();

      gl1->scrgb.UseProgram(0);
      gl1->scrgb.ActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, 0);
      gl1->scrgb.ActiveTexture(GL_TEXTURE0);

      /* Restore the aspect-correct viewport the composite just
       * clobbered. glViewport is context state, not per-FBO, and
       * gl1_frame only establishes it under GL1_FLAG_SHOULD_RESIZE --
       * so without this the next frame blits into the offscreen with
       * the full window viewport still latched and the image is
       * stretched to fill, ignoring the aspect ratio. Same convention
       * as the fullscreen menu-texture branch above. */
      glViewport(VIDEO_POS_X(gl1->vp.pos), VIDEO_POS_Y(gl1->vp.pos), VIDEO_SCALE_W(gl1->vp.dims), VIDEO_SCALE_H(gl1->vp.dims));
   }
#endif

   if (gl1->readback_buffer_screenshot && !read_early)
      gl1_screenshot_readback(gl1, video_width, video_height);
#ifndef VITA
   if (record_now && do_swap)
      gl1_record_take(gl1, video_width, video_height);
#endif

   if (do_swap)
   {
      if (gl1->ctx_driver->swap_buffers)
         gl1->ctx_driver->swap_buffers(gl1->ctx_data);
      if (ui_now)
         gl1->flags |=  GL1_FLAG_UI_PRESENTED;
      else
         gl1->flags &= ~GL1_FLAG_UI_PRESENTED;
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
         && !(gl1->flags & GL1_FLAG_MENU_TEXTURE_ENABLE))
   {

      if (video_info->bfi_dark_frames > video_info->black_frame_insertion)
      video_info->bfi_dark_frames = video_info->black_frame_insertion;

      /* BFI now handles variable strobe strength, like on-off-off, vs on-on-off for 180hz.
         This needs to be done with duping frames instead of increased swap intervals for
         a couple reasons. Swap interval caps out at 4 in most all apis as of coding,
         and seems to be flat ignored >1 at least in modern Windows for some older APIs. */
      bfi_light_frames = video_info->black_frame_insertion - video_info->bfi_dark_frames;
      if (bfi_light_frames > 0 && !(gl1->flags & GL1_FLAG_FRAME_DUPE_LOCK))
      {
         gl1->flags |= GL1_FLAG_FRAME_DUPE_LOCK;

         while (bfi_light_frames > 0)
         {
            if (!(gl1_frame(gl1, frame, 0, frame_count, 0, msg, video_info)))
            {
               gl1->flags &= ~GL1_FLAG_FRAME_DUPE_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         gl1->flags &= ~GL1_FLAG_FRAME_DUPE_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(gl1->flags & GL1_FLAG_FRAME_DUPE_LOCK))
         {
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);

            if (gl1->ctx_driver->swap_buffers)
               gl1->ctx_driver->swap_buffers(gl1->ctx_data);
         }
      }
   }
#endif


   /* check if we are fast forwarding or in menu,
      if we are ignore hard sync */
   if (      hard_sync
         && !video_info->input_driver_nonblock_state

      )
   {
      glClear(GL_COLOR_BUFFER_BIT);
      glFinish();
   }

   if (draw)
   {
      glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
      glClear(GL_COLOR_BUFFER_BIT);
   }
   return true;
}

static void gl1_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   int interval                = 0;
   gl1_t             *gl1      = (gl1_t*)data;

   if (!gl1)
      return;

   if (!state)
      interval = swap_interval;

   if (gl1->ctx_driver->swap_interval)
   {
      if (adaptive_vsync_enabled && interval == 1)
         interval = -1;
      gl1->ctx_driver->swap_interval(gl1->ctx_data, interval);
   }
}

static bool gl1_alive(void *data)
{
   unsigned temp_dims  = VIDEO_SCALE_PACK(0,
         0);
   bool quit            = false;
   bool resize          = false;
   bool ret             = false;
   gl1_t *gl1           = (gl1_t*)data;

   /* Read from local bookkeeping rather than video_st: this runs on
    * the video thread, and gl1->vp.full_* is this driver's own state,
    * written at every set_size call site in this driver. */
   temp_dims  = gl1->vp.full_dims;

   gl1->ctx_driver->check_window(gl1->ctx_data,
            &quit, &resize, &temp_dims);

   if (resize)
      gl1->flags        |= GL1_FLAG_SHOULD_RESIZE;

   ret = !quit;

   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
   {
      video_driver_set_output_dims(temp_dims);
      gl1->vp.full_dims   = temp_dims;
   }

   return ret;
}

static bool gl1_focus(void *data)
{
   gl1_t *gl        = (gl1_t*)data;
   if (gl && gl->ctx_driver && gl->ctx_driver->has_focus)
      return gl->ctx_driver->has_focus(gl->ctx_data);
   return true;
}

static bool gl1_suppress_screensaver(void *data, bool enable) { return false; }

/* Context-owner menu storage. The wrapper writes only retired slots; the
 * current source stays retained for every redraw until another is published. */
#ifdef HAVE_THREADS
static gl1_menu_mem_t *gl1_menu_mem_find(gl1_t *gl1,
      const void *pixels)
{
   gl1_menu_mem_t *m;
   for (m = gl1->menu_mem; m; m = m->next)
      if (m->pixels == pixels)
         return m;
   return NULL;
}

static void *gl1_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   gl1_t *gl1 = (gl1_t*)data;
   gl1_menu_mem_t *m;
   unsigned count = 0;
   if (!id)
      return NULL;
   *id = 0;
   if (!gl1 || !size)
      return NULL;
   /* The wrapper owns a fixed number of outstanding menu allocations. */
   for (m = gl1->menu_mem; m; m = m->next)
      if (++count == VIDEO_THREAD_MENU_MEM)
         return NULL;
   if (!(m = (gl1_menu_mem_t*)malloc(sizeof(*m))))
      return NULL;
   if (!(m->pixels = memalign_alloc(64, size)))
   {
      free(m);
      return NULL;
   }
   m->size = size;
   m->next = gl1->menu_mem;
   gl1->menu_mem = m;
   *id = (uintptr_t)m;
   return m->pixels;
}

static bool gl1_menu_mem_ready(void *data, uintptr_t id)
{
   gl1_t *gl1 = (gl1_t*)data;
   gl1_menu_mem_t *m;
   if (!gl1)
      return true;
   for (m = gl1->menu_mem; m; m = m->next)
      if ((uintptr_t)m == id)
         return gl1->menu_source != m->pixels;
   return true;
}

static void gl1_menu_mem_free(void *data, uintptr_t id)
{
   gl1_t *gl1 = (gl1_t*)data;
   gl1_menu_mem_t **at, *m;
   if (!gl1)
      return;
   for (at = &gl1->menu_mem; *at; at = &(*at)->next)
      if ((uintptr_t)*at == id)
      {
         m = *at;
         *at = m->next;
         if (gl1->menu_source == m->pixels)
            gl1->menu_source = NULL;
         memalign_free(m->pixels);
         free(m);
         return;
      }
}

#endif

static void gl1_free(void *data)
{
   gl1_t *gl1 = (gl1_t*)data;

   if (!gl1)
      return;

#ifdef GL1_VIEWS
   gl1_views_release(gl1);
#endif
#ifndef VITA
   gl1_record_free(gl1);
   if (gl1->scrgb.program && gl1->scrgb.DeleteProgram)
      gl1->scrgb.DeleteProgram(gl1->scrgb.program);
   if (gl1->scrgb.fbo && gl1->scrgb.DeleteFramebuffers)
      gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.fbo);
   if (gl1->scrgb.tex)
      glDeleteTextures(1, &gl1->scrgb.tex);
   if (gl1->scrgb.ui_fbo && gl1->scrgb.DeleteFramebuffers)
      gl1->scrgb.DeleteFramebuffers(1, &gl1->scrgb.ui_fbo);
   if (gl1->scrgb.ui_tex)
      glDeleteTextures(1, &gl1->scrgb.ui_tex);
   gl1->scrgb.program = 0;
   gl1->scrgb.fbo     = 0;
   gl1->scrgb.tex     = 0;
   gl1->scrgb.ui_fbo  = 0;
   gl1->scrgb.ui_tex  = 0;
   gl1->scrgb.active  = false;
#endif

   if (gl1->menu_frame)
      free(gl1->menu_frame);
   gl1->menu_frame = NULL;
   gl1->menu_source = NULL;
#ifdef HAVE_THREADS
   while (gl1->menu_mem)
      gl1_menu_mem_free(gl1, (uintptr_t)gl1->menu_mem);
#endif

   if (gl1->video_buf)
      free(gl1->video_buf);
   gl1->video_buf = NULL;
   gl1->video_buf_cap = 0;

   if (gl1->menu_video_buf)
      free(gl1->menu_video_buf);
   gl1->menu_video_buf = NULL;

   free(gl1->swizzle_buf);
   gl1->swizzle_buf = NULL;
   gl1->swizzle_cap = 0;
#ifdef VITA
   free(gl1->vertices3);
   gl1->vertices3     = NULL;
   gl1->vertices3_cap = 0;
#endif

   if (gl1->tex)
   {
      glDeleteTextures(1, &gl1->tex);
      gl1->tex = 0;
   }

   if (gl1->menu_tex)
   {
      glDeleteTextures(1, &gl1->menu_tex);
      gl1->menu_tex = 0;
   }

#ifdef HAVE_OVERLAY
   gl1_free_overlay(gl1);
#endif


   if (gl1->ctx_driver && gl1->ctx_driver->destroy)
      gl1->ctx_driver->destroy(gl1->ctx_data);
   video_context_driver_free();
   free(gl1);
}

static bool gl1_set_shader(void *data,
      enum rarch_shader_type type, const char *path) { return false; }

static void gl1_set_rotation(void *data,
      unsigned rotation)
{
   gl1_t *gl1 = (gl1_t*)data;

   if (!gl1)
      return;

   gl1->rotation = 90 * rotation;
   gl1_update_rotation(gl1);
}

static void gl1_viewport_info(void *data, struct video_viewport *vp)
{
   unsigned top_y, top_dist;
   gl1_t *gl1      = (gl1_t*)data;

   /* gl1->vp carries full_width/full_height (written at every
    * set_size call site), so the struct copy populates them
    * directly without a video_driver_get_output_dims round-trip. */
   *vp             = gl1->vp;

   /* Adjust as GL viewport is bottom-up. */
   top_y           = VIDEO_POS_Y(vp->pos) + VIDEO_SCALE_H(vp->dims);
   top_dist        = VIDEO_SCALE_H(vp->full_dims) - top_y;
   VIDEO_POS_PUT_Y(vp->pos, top_dist);
}

/* bgrx: write bottom-up 32-bit BGRX (read_viewport_bgrx) instead of
 * bottom-up BGR24. */
static bool gl1_read_viewport_internal(gl1_t *gl1, uint8_t *buffer,
      bool is_idle, bool bgrx)
{
   bool done;
   if (!buffer || gl1->readback_buffer_screenshot)
      return false;
#ifndef VITA
   if (gl1->record.active && !gl1->screenshot)
   {
      record_ring_t *ring = &gl1->record.ring;
      int slot            = record_ring_next(ring);
      if (     slot < 0
            || !gl1_record_there(gl1, slot,
                  ring->behind >= RECORD_RING_FULL))
         return false;
      done = gl1_record_copy(gl1, slot, buffer, bgrx);
      record_ring_read(ring, slot);
      return done;
   }
#endif

   gl1->readback_dims = gl1->vp.dims;
   gl1->readback_buffer_screenshot = buffer;
   gl1->readback_record = bgrx;
   if (is_idle)
      gl1_screenshot_readback(gl1, VIDEO_SCALE_W(gl1->vp.full_dims),
            VIDEO_SCALE_H(gl1->vp.full_dims));
   else
      video_driver_cached_frame();
   done = !gl1->readback_buffer_screenshot;
   gl1->readback_buffer_screenshot = NULL;
   gl1->readback_record = false;
   return done;
}

static bool gl1_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   gl1_t *gl1 = (gl1_t*)data;
   if (!gl1)
      return false;
   return gl1_read_viewport_internal(gl1, buffer, is_idle, false);
}

static bool gl1_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   gl1_t *gl1 = (gl1_t*)data;
   if (!gl1)
      return false;
   /* glReadPixels returns the bottom row first. */
   *bottom_up = true;
   return gl1_read_viewport_internal(gl1, buffer, is_idle, true);
}

#ifndef VITA
static bool gl1_screenshot_poll(void *handle, bool block)
{
   gl1_screenshot_t *shot = (gl1_screenshot_t*)handle;
   GLenum status;
   if (shot->rows || shot->failed)
      return true;
   /* A tenth of a second at a time: it is asked again */
   status = shot->gl.ClientWaitSync(shot->sync, GL_SYNC_FLUSH_COMMANDS_BIT,
         block ? 100000000 : 0);
   if (status == GL_TIMEOUT_EXPIRED)
      return false;
   if (status != GL_WAIT_FAILED)
   {
      shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
      shot->rows = (uint8_t*)shot->gl.MapBuffer(GL_PIXEL_PACK_BUFFER,
            GL_READ_ONLY);
      shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   }
   shot->failed = !shot->rows;
   return true;
}

static const void *gl1_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   gl1_screenshot_t *shot = (gl1_screenshot_t*)handle;
   ptrdiff_t stride       = (ptrdiff_t)VIDEO_SCALE_W(shot->dims) * 4;
   if (!shot->rows)
      return NULL;
   /* GL's first row is the lowest */
   *pitch = -stride;
   return shot->rows + (VIDEO_SCALE_H(shot->dims) - 1) * stride;
}

static bool gl1_screenshot_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   gl1_screenshot_t *shot     = (gl1_screenshot_t*)handle;
   hdr_readback_light_t light = {0};
   unsigned w                 = VIDEO_SCALE_W(shot->dims);
   unsigned h                 = VIDEO_SCALE_H(shot->dims);
   if (!shot->rows)
      return false;
   hdr_readback_half_rect(rgb, shot->rows, (size_t)w * 8, w, h, true, &light);
   hdr_readback_meta_scrgb(meta, &light, w, h);
   return true;
}

static void gl1_screenshot_release(void *handle)
{
   gl1_screenshot_t *shot = (gl1_screenshot_t*)handle;
   if (shot->sync)
      shot->gl.DeleteSync(shot->sync);
   if (shot->pbo)
   {
      if (shot->rows)
      {
         shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, shot->pbo);
         shot->gl.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
         shot->gl.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      }
      shot->gl.DeleteBuffers(1, &shot->pbo);
   }
   free(shot);
}

static bool gl1_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   gl1_t *gl1 = (gl1_t*)data;
   gl1_screenshot_t *shot;
   if (     !gl1 || !gl1->later.FenceSync || gl1->readback_buffer_screenshot
         || !(gl1->flags & GL1_FLAG_SUPPORTS_BGRA))
      return false;
   /* What read_viewport_hdr has */
   hdr = hdr && gl1->scrgb.active;
   if (hdr && gl1->version_major < 3)
      return false;
   if (!(shot = (gl1_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;
   shot->gl        = gl1->later;
   shot->hdr       = hdr;
   gl1->screenshot = shot;
   /* Only that a readback is wanted: it is never written to */
   gl1_read_viewport_internal(gl1, (uint8_t*)shot, false, false);
   gl1->screenshot = NULL;
   if (!shot->sync)
   {
      gl1_screenshot_release(shot);
      return false;
   }
   rb->handle       = shot;
   rb->poll         = gl1_screenshot_poll;
   rb->wait         = hdr ? NULL : gl1_screenshot_wait;
   rb->wait_hdr     = hdr ? gl1_screenshot_wait_hdr : NULL;
   rb->release      = gl1_screenshot_release;
   rb->dims         = shot->dims;
   rb->holds_driver = true;
   return true;
}
#endif

static void gl1_set_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   unsigned pitch            = VIDEO_SCALE_W(dims) * (rgb32 ? 4 : 2);
   gl1_t              *gl1   = (gl1_t*)data;
   size_t required;
   bool borrowed             = false;
#ifdef HAVE_THREADS
   gl1_menu_mem_t *loan;
#endif
   /* What the last frame carried, not what the setting says now: the
    * video thread applies this in thread_update_driver_state(). */
   bool menu_linear_filter;

   if (!gl1 || !frame || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims) || !pitch)
      return;

   menu_linear_filter        = gl1->frame_menu_linear_filter;

   if (menu_linear_filter)
      gl1->flags            |=  GL1_FLAG_MENU_SMOOTH;
   else
      gl1->flags            &= ~GL1_FLAG_MENU_SMOOTH;

   if ((size_t)pitch > (size_t)-1 / VIDEO_SCALE_H(dims))
      return;
   required = (size_t)pitch * (size_t)VIDEO_SCALE_H(dims);
#ifdef HAVE_THREADS
   loan = gl1_menu_mem_find(gl1, frame);
   if (loan && loan->size < required)
      return;
   borrowed = loan != NULL;
#endif

   if (!borrowed && required > gl1->menu_frame_cap)
   {
      /* FIXME? We have to assume the pitch has no
       * extra padding in it because that will
       * mess up the POT calculation when we don't
       * know how many bpp there are. */
      unsigned char *tmp = (unsigned char*)realloc(
            gl1->menu_frame, required);
      if (!tmp)
         return;                        /* keep previous frame intact */
      gl1->menu_frame     = tmp;
      gl1->menu_frame_cap = required;
   }

   /* Only set MENU_SIZE_CHANGED when the dimensions the downstream
    * frame path cares about actually change; otherwise the POT-sized
    * menu_video_buf would get reallocated on every single frame. */
   if (     gl1->menu_dims  != dims
         || gl1->menu_pitch  != pitch)
      gl1->flags |= GL1_FLAG_MENU_SIZE_CHANGED;

   if (!borrowed)
      memcpy(gl1->menu_frame, frame, required);
   gl1->menu_source = borrowed ? (const unsigned char*)frame : gl1->menu_frame;
   gl1->menu_dims   = dims;
   gl1->menu_pitch  = pitch;
   gl1->menu_bits   = rgb32 ? 32 : 16;
}

static void gl1_set_video_mode(void *data, unsigned dims,
      bool fullscreen)
{
   gl1_t               *gl = (gl1_t*)data;
   if (     !gl->ctx_driver->set_video_mode
         || !gl->ctx_driver->set_video_mode(gl->ctx_data,
            dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}

static unsigned gl1_wrap_type_to_enum(enum gfx_wrap_type type)
{
   /* Mirrored not actually supported */
   if (type == RARCH_WRAP_REPEAT || type == RARCH_WRAP_MIRRORED_REPEAT)
      return GL_REPEAT;
   return GL_CLAMP;
}

static void gl1_load_texture_data(
      GLuint id,
      enum gfx_wrap_type wrap_type,
      enum texture_filter_type filter_type,
      unsigned alignment,
      unsigned width, unsigned height,
      const void *frame, unsigned base_size)
{
   GLint filter;
   bool use_rgba    = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA);
   bool rgb32       = (base_size == (sizeof(uint32_t)));
   GLenum wrap      = gl1_wrap_type_to_enum(wrap_type);

   glBindTexture(GL_TEXTURE_2D, id);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);

   /* GL1.x does not have mipmapping support. */
   switch (filter_type)
   {
      case TEXTURE_FILTER_MIPMAP_NEAREST:
      case TEXTURE_FILTER_NEAREST:
         filter = GL_NEAREST;
         break;
      case TEXTURE_FILTER_MIPMAP_LINEAR:
      case TEXTURE_FILTER_LINEAR:
      default:
         filter = GL_LINEAR;
         break;
   }

   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
#ifndef VITA
   glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif

   glTexImage2D(GL_TEXTURE_2D,
         0,
         (use_rgba || !rgb32)
         ? GL_RGBA
         : RARCH_GL1_INTERNAL_FORMAT32,
         width,
         height,
         0,
         (use_rgba || !rgb32)
         ? GL_RGBA
         : RARCH_GL1_TEXTURE_TYPE32,
#ifdef MSB_FIRST
         GL_UNSIGNED_INT_8_8_8_8_REV,
#else
         rgb32
         ? RARCH_GL1_FORMAT32
         : GL_UNSIGNED_BYTE,
#endif
         frame);
}

static void video_texture_load_gl1(
      struct texture_image *ti,
      enum texture_filter_type filter_type,
      uintptr_t *idptr)
{
   GLuint id;
   unsigned width     = 0;
   unsigned height    = 0;
   const void *pixels = NULL;

   /* Generate the OpenGL texture object */
   glGenTextures(1, &id);
   *idptr             = id;

   if (ti)
   {
      width           = ti->width;
      height          = ti->height;
      pixels          = ti->pixels;
   }

   gl1_load_texture_data(
         id,
         RARCH_WRAP_EDGE,
         filter_type,
         4 /* TODO/FIXME - dehardcode */,
         width,
         height,
         pixels,
         sizeof(uint32_t) /* TODO/FIXME - dehardcode */
         );
}

#ifdef HAVE_THREADS
typedef struct
{
   gl1_t     *gl;
   void      *payload;
} gl1_texture_cmd_t;

static uintptr_t video_texture_load_wrap_gl1(void *data)
{
   uintptr_t id             = 0;
   gl1_texture_cmd_t *cmd   = (gl1_texture_cmd_t*)data;
   gl1_t             *gl1   = cmd->gl;
   void              *image = cmd->payload;

   if (gl1 && gl1->ctx_driver->make_current)
      gl1->ctx_driver->make_current(false);

   if (image)
      video_texture_load_gl1((struct texture_image*)image,
            TEXTURE_FILTER_NEAREST, &id);
   return (int)id;
}

static uintptr_t video_texture_unload_wrap_gl1(void *data)
{
   GLuint  glid;
   gl1_texture_cmd_t *cmd = (gl1_texture_cmd_t*)data;
   gl1_t             *gl1 = cmd->gl;
   uintptr_t          id  = (uintptr_t)cmd->payload;

   if (gl1 && gl1->ctx_driver->make_current)
      gl1->ctx_driver->make_current(false);

   glid = (GLuint)id;
   glDeleteTextures(1, &glid);
   return 0;
}
#endif

static uintptr_t gl1_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   uintptr_t id = 0;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl1_texture_cmd_t cmd;
      custom_command_method_t func = video_texture_load_wrap_gl1;

      cmd.gl      = (gl1_t*)video_data;
      cmd.payload = data;

      return video_thread_texture_handle(&cmd, func);
   }
#endif

   video_texture_load_gl1((struct texture_image*)data, filter_type, &id);
   return id;
}

/* Same-size, same-order contents into a texture video_texture_load_gl1
 * made: the storage stays, glTexSubImage2D rewrites it in the format
 * the load chose from the driver's RGBA flag. */
static void gl1_update_texture_internal(uintptr_t id,
      const struct texture_image *ti)
{
   bool use_rgba = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA);
   glBindTexture(GL_TEXTURE_2D, (GLuint)id);
#ifndef VITA
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
   glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ti->width, ti->height,
         use_rgba ? GL_RGBA : RARCH_GL1_TEXTURE_TYPE32,
#ifdef MSB_FIRST
         GL_UNSIGNED_INT_8_8_8_8_REV,
#else
         RARCH_GL1_FORMAT32,
#endif
         ti->pixels);
}

#ifdef HAVE_THREADS
typedef struct
{
   gl1_t *gl;
   const struct texture_image *ti;
   uintptr_t id;
} gl1_update_cmd_t;

static uintptr_t video_texture_update_wrap_gl1(void *data)
{
   gl1_update_cmd_t *cmd = (gl1_update_cmd_t*)data;
   gl1_t            *gl1 = cmd->gl;

   if (gl1 && gl1->ctx_driver->make_current)
      gl1->ctx_driver->make_current(false);

   gl1_update_texture_internal(cmd->id, cmd->ti);
   return 1;
}
#endif

static enum video_texture_update gl1_update_texture(void *video_data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   /* The textures hold 8 bits a channel and nothing wider */
   if (!id || !ti || !ti->pixels || ti->pix10 || ti->fp16)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl1_update_cmd_t cmd;
      cmd.gl = (gl1_t*)video_data;
      cmd.ti = ti;
      cmd.id = id;
      video_thread_texture_handle(&cmd, video_texture_update_wrap_gl1);
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
#endif

   gl1_update_texture_internal(id, ti);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static void gl1_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   gl1_t *gl1     = (gl1_t*)data;
   if (gl1)
      gl1->flags |= (GL1_FLAG_KEEP_ASPECT | GL1_FLAG_SHOULD_RESIZE);
}

static void gl1_unload_texture(void *data,
      bool threaded, uintptr_t id)
{
   GLuint glid;
   if (!id)
      return;

#ifdef HAVE_THREADS
   if (threaded)
   {
      gl1_texture_cmd_t cmd;
      custom_command_method_t func = video_texture_unload_wrap_gl1;

      cmd.gl      = (gl1_t*)data;
      cmd.payload = (void*)id;

      video_thread_texture_handle(&cmd, func);
      return;
   }
#endif

   glid = (GLuint)id;
   glDeleteTextures(1, &glid);
}

static void gl1_set_texture_enable(void *data, bool state, bool full_screen)
{
   gl1_t *gl1       = (gl1_t*)data;

   if (!gl1)
      return;

   if (state)
      gl1->flags   |=  GL1_FLAG_MENU_TEXTURE_ENABLE;
   else
      gl1->flags   &= ~GL1_FLAG_MENU_TEXTURE_ENABLE;
   if (full_screen)
      gl1->flags   |=  GL1_FLAG_MENU_TEXTURE_FULLSCREEN;
   else
      gl1->flags   &= ~GL1_FLAG_MENU_TEXTURE_FULLSCREEN;
}

static uint32_t gl1_get_flags(void *data)
{
   uint32_t flags = 0;
#ifndef VITA
   gl1_t *gl1     = (gl1_t*)data;

   /* Advertise a 10-bit source path only when the native upload and
    * the scRGB composite genuinely exist - this is what the frontend's
    * XRGB2101010 down-convert decision consults at frame time. HDR10
    * acceptance is decided separately by ident and stays valid off
    * this path because of the CPU tonemap. NULL-safe: the frontend
    * clears the poke at teardown, and a freed instance must not claim
    * capabilities. */
   if (gl1 && gl1->scrgb.active
         && (gl1->flags & GL1_FLAG_SUPPORTS_BGRA))
      BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);
#endif

   BIT32_SET(flags, GFX_CTX_FLAGS_HARD_SYNC);
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
#ifdef VITA
   BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);
#else
   /* Under scRGB the image only lands at the final composite */
   if (gl1 && !gl1->scrgb.active)
      BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);
#endif
#ifdef GL1_VIEWS
   if (gl1 && retro_atomic_load_acquire_int(&gl1->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (gl1 && retro_atomic_load_acquire_int(&gl1->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#endif

   return flags;
}

/* On the wrapper's thread, which has the newest frame that is there */
static bool gl1_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   gl1_t *gl1 = (gl1_t*)data;
   if (!gl1)
      return false;
   *bottom_up = true;
#ifndef VITA
   if (gl1_record_supported(gl1))
   {
      int i;
      int slot            = -1;
      record_ring_t *ring = &gl1->record.ring;
      if (!gl1->record.active)
         return false;
      ring->shown         = false;
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         if (     ring->reads[i]
               && (  slot < 0
                  || (int)(ring->order[i] - ring->order[slot]) > 0)
               && gl1_record_there(gl1, i, false))
            slot = i;
      if (slot < 0)
         return false;
      record_ring_skip(ring, slot);
      return gl1_record_copy(gl1, slot, buffer, bgrx);
   }
#endif
   /* An older GL waits for its own, but not the main thread */
   return gl1_read_viewport_internal(gl1, buffer, false, bgrx);
}

static const video_poke_interface_t gl1_poke_interface = {
   gl1_get_flags,
   gl1_load_texture,
   gl1_unload_texture,
   gl1_set_video_mode,
   NULL, /* refresh_rate - handled by display server */
   NULL, /* set_filtering */
   NULL, /* video_output_size - handled by display server */
   NULL, /* video_output_prev - handled by display server */
   NULL, /* video_output_next - handled by display server */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   gl1_set_aspect_ratio,
   NULL, /* apply_state_changes */
   gl1_set_texture_frame,
   gl1_set_texture_enable,
   font_driver_render_msg,
   NULL, /* show_mouse */
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   NULL, /* supports_texture_format */
   NULL, /* load_texture_compressed */
   NULL, /* present_last */
   NULL, /* get_last_present_time */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   gl1_update_texture,
   NULL, /* get_swap_interval_cap */
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
#ifdef GL1_VIEWS
   gl1_set_view_count,
#else
   NULL, /* set_view_count */
#endif
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   gl1_menu_mem_ready,
   gl1_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   gl1_record_read,
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   gl1_menu_mem_alloc,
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
#ifndef VITA
   gl1_read_viewport_begin,
#else
   NULL, /* read_viewport_begin */
#endif
   NULL, /* load_menu_masks */
   NULL, /* record_acquire */
   NULL, /* grow_view_count */
   false, /* shader_off_posts */
   true  /* views_grow_posts */
};

static void gl1_get_poke_interface(void *data,
      const video_poke_interface_t **iface) { *iface = &gl1_poke_interface; }
#ifdef HAVE_GFX_WIDGETS
static bool gl1_widgets_enabled(void *data) { return true; }
#endif

static void gl1_set_viewport_wrapper(void *data, unsigned dims,
      bool force_full, bool allow_rotate)
{
   gl1_t *gl1 = (gl1_t*)data;
   gl1_set_viewport(gl1, dims, force_full, allow_rotate);
}

#ifdef HAVE_OVERLAY
static unsigned gl1_get_alignment(unsigned pitch)
{
   if (pitch & 1)
      return 1;
   if (pitch & 2)
      return 2;
   if (pitch & 4)
      return 4;
   return 8;
}

/* A page's names and geometry; @textures are the overlay pack's, or
 * NULL for names of the driver's own */
static bool gl1_overlay_alloc(gl1_t *gl, unsigned num_images,
      const uintptr_t *textures)
{
   size_t o_vertex, o_tex, o_color;
   size_t i;
   int j;

   gl1_free_overlay(gl);
   /* The texture names and the vertex, texture and colour coordinate
    * arrays of all overlay images come out of one zeroed block, each
    * region starting on a 64-byte boundary; overlay_tex owns it. */
   o_vertex = ((num_images * sizeof(GLuint)) + 63) & ~(size_t)63;
   o_tex    = o_vertex + ((2 * 4 * num_images * sizeof(GLfloat) + 63) & ~(size_t)63);
   o_color  = o_tex    + ((2 * 4 * num_images * sizeof(GLfloat) + 63) & ~(size_t)63);
   gl->overlay_tex = (GLuint*)
      calloc(1, o_color + 4 * 4 * num_images * sizeof(GLfloat));

   if (!gl->overlay_tex)
      return false;

   gl->overlay_vertex_coord = (GLfloat*)((uint8_t*)gl->overlay_tex + o_vertex);
   gl->overlay_tex_coord    = (GLfloat*)((uint8_t*)gl->overlay_tex + o_tex);
   gl->overlay_color_coord  = (GLfloat*)((uint8_t*)gl->overlay_tex + o_color);

   gl->overlays             = num_images;
   if (textures)
   {
      for (i = 0; i < num_images; i++)
         gl->overlay_tex[i] = (GLuint)textures[i];
      gl->flags |= GL1_FLAG_OVERLAY_BORROWED;
   }
   else
      glGenTextures(num_images, gl->overlay_tex);

   for (i = 0; i < num_images; i++)
   {
      /* Default. Stretch to whole screen. */
      gl1_overlay_tex_geom(gl, (unsigned)i, 0, 0, 1, 1);
      gl1_overlay_vertex_geom(gl, (unsigned)i, 0, 0, 1, 1);

      for (j = 0; j < 16; j++)
         gl->overlay_color_coord[16 * i + j] = 1.0f;
   }

   return true;
}

static bool gl1_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   size_t i;
   gl1_t *gl = (gl1_t*)data;
   const struct texture_image *images =
      (const struct texture_image*)image_data;

   if (!gl || !gl1_overlay_alloc(gl, num_images, NULL))
      return false;

   for (i = 0; i < num_images; i++)
   {
      unsigned alignment = gl1_get_alignment(images[i].width
            * sizeof(uint32_t));

      gl1_load_texture_data(gl->overlay_tex[i],
            RARCH_WRAP_EDGE, TEXTURE_FILTER_LINEAR,
            alignment,
            images[i].width, images[i].height, images[i].pixels,
            sizeof(uint32_t));
   }

   return true;
}

/* A page of the pack's textures: gl1_load_texture's names, uploaded
 * once for every page */
static bool gl1_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   gl1_t *gl = (gl1_t*)data;
   if (!gl)
      return false;
   return gl1_overlay_alloc(gl, num_textures, textures);
}

static void gl1_overlay_enable(void *data, bool state)
{
   gl1_t *gl     = (gl1_t*)data;

   if (!gl)
      return;

   if (state)
      gl->flags |=  GL1_FLAG_OVERLAY_ENABLE;
   else
      gl->flags &= ~GL1_FLAG_OVERLAY_ENABLE;

   if ((gl->flags & GL1_FLAG_FULLSCREEN) && gl->ctx_driver->show_mouse)
      gl->ctx_driver->show_mouse(gl->ctx_data, state);
}

static void gl1_overlay_full_screen(void *data, bool enable)
{
   gl1_t *gl = (gl1_t*)data;

   if (gl)
   {
      if (enable)
         gl->flags |=  GL1_FLAG_OVERLAY_FULLSCREEN;
      else
         gl->flags &= ~GL1_FLAG_OVERLAY_FULLSCREEN;
   }
}

static void gl1_overlay_set_alpha(void *data, unsigned image, float mod)
{
   GLfloat *color = NULL;
   gl1_t *gl      = (gl1_t*)data;
   /* As the geometry setters: no page loaded is a NULL array, and an
    * index off the end of the page is the neighbouring block. */
   if (!gl || !gl->overlay_color_coord || image >= gl->overlays)
      return;

   color          = (GLfloat*)&gl->overlay_color_coord[image * 16];

   color[ 0 + 3]  = mod;
   color[ 4 + 3]  = mod;
   color[ 8 + 3]  = mod;
   color[12 + 3]  = mod;
}

static const video_overlay_interface_t gl1_overlay_interface = {
   gl1_overlay_enable,
   gl1_overlay_load,
   gl1_overlay_load_textures,
   gl1_overlay_tex_geom,
   gl1_overlay_vertex_geom,
   gl1_overlay_full_screen,
   gl1_overlay_set_alpha,
};

static void gl1_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   *iface = &gl1_overlay_interface;
}

#endif

static bool gl1_has_windowed(void *data)
{
   gl1_t *gl        = (gl1_t*)data;
   if (gl && gl->ctx_driver)
      return gl->ctx_driver->has_windowed;
   return false;
}

/* Native (no tone-map) HDR read-back of the encoded FP16 scRGB
 * backbuffer, in batches; GL rows arrive bottom-up matching
 * the 48-bit buffer convention. Metadata matches the shared scRGB
 * tagging. */
static bool gl1_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
#ifdef VITA
   return false;
#else
   gl1_t *gl1 = (gl1_t*)data;
   hdr_readback_light_t light = {0};
   bool done;

   if (!gl1 || !(gl1->scrgb.active))
      return false;
   if (!buffer)
      return true;
   if (gl1->readback_light)
      return false;

   gl1->readback_light = &light;
   done = gl1_read_viewport_internal(gl1, (uint8_t*)buffer, is_idle, false);
   gl1->readback_light = NULL;
   if (!done)
      return false;

   if (out_meta)
      hdr_readback_meta_scrgb(out_meta, &light,
            VIDEO_SCALE_W(gl1->readback_dims),
            VIDEO_SCALE_H(gl1->readback_dims));
   return true;
#endif /* VITA */
}

static font_renderer_t gl1_raster_font = {
   gl1_raster_font_init,
   gl1_raster_font_free,
   gl1_raster_font_render_msg,
   "gl1",
   gl1_raster_font_get_glyph,
   gl1_raster_font_bind_block,
   gl1_raster_font_flush_block,
   gl1_raster_font_get_message_width,
   gl1_raster_font_get_line_metrics
};

video_driver_t video_gl1 = {
   gl1_init,
   gl1_frame,
   gl1_set_nonblock_state,
   gl1_alive,
   gl1_focus,
   gl1_suppress_screensaver,
   gl1_has_windowed,
   gl1_set_shader,
   gl1_free,
   "gl1",
   gl1_set_viewport_wrapper,
   gl1_set_rotation,
   gl1_viewport_info,
   gl1_read_viewport,
#ifdef HAVE_OVERLAY
   gl1_get_overlay_interface,
#endif
   gl1_get_poke_interface,
   gl1_wrap_type_to_enum,
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   gl1_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   gl1_read_viewport_hdr,
   &gl1_raster_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   gl1_read_viewport_bgrx
};

gfx_display_ctx_driver_t gfx_display_ctx_gl1 = {
   gfx_display_gl1_draw,
   NULL, /* draw_pipeline */
   gfx_display_gl1_blend_begin,
   gfx_display_gl1_blend_end,
   gfx_display_gl1_get_default_mvp,
   gfx_display_gl1_get_default_vertices,
   gfx_display_gl1_get_default_tex_coords,
   &gl1_raster_font,
   GFX_VIDEO_DRIVER_OPENGL1,
   "gl1",
   false,
   true,
   gfx_display_gl1_scissor_begin,
   gfx_display_gl1_scissor_end,
   NULL /* music_upload_row */,
};

