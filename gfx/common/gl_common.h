/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  copyright (c) 2011-2021 - Daniel De Matteis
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

#ifndef __GL_COMMON_H
#define __GL_COMMON_H

unsigned gl_local_memory_mb(void);

void gl_clear(void);

void gl_enable(unsigned cap);

void gl_disable(unsigned cap);

void gl_finish(void);

void gl_flush(void);

#if defined(HAVE_SHADERPIPELINE) && !defined(HAVE_PSGL) \
      && (defined(HAVE_GLSL) || defined(HAVE_CG) || defined(HAVE_OPENGL_CORE))
#define HAVE_GL_MENU_BLOOM
#include <boolean.h>
typedef struct gl_menu_bloom gl_menu_bloom_t;
/* @target: the framebuffer the menu is drawn into, bound again after; -1
 * where the driver cannot name it, and GL is asked. What the driver knows
 * it does not ask GL for, as GL's own thread would have to catch up to
 * answer. The viewport is the driver's to set after bloom_end, after a
 * bloom_begin that returns 0 and after gl_menu_blur; the scissor test is
 * left off. */
unsigned gl_menu_bloom_begin(gl_menu_bloom_t **bloom,
      unsigned dims, int target, bool core, bool es, bool defer);
void gl_menu_bloom_end(gl_menu_bloom_t *bloom, unsigned dims, bool defer);
void gl_menu_bloom_composite(gl_menu_bloom_t *bloom, unsigned dims);
void gl_menu_bloom_free(gl_menu_bloom_t **bloom);
/* The menu's backdrop blur over the bound framebuffer, as
 * gfx_display_ctx_driver_t's blur_rect; false where the context cannot
 * blit (GLES 2) or the images cannot be made */
#if !defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)
#define HAVE_GL_MENU_BLUR
bool gl_menu_blur(gl_menu_bloom_t **bloom, unsigned video_dims, int target,
      int x, int y, unsigned dims, float alpha, float dim,
      bool core, bool es);
#endif
#endif

/* Upload memory mapped for good: GL 4.4 or ARB_buffer_storage on the
 * desktop, GLES 3.0 with EXT_buffer_storage (checked at run time).
 * Texture lending additionally requires GLES 3.1 level queries. */
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE)) \
      && !defined(HAVE_OPENGLES) && !defined(HAVE_PSGL)
#define HAVE_GL_FRAME_MEM
#define HAVE_GL_TEXTURE_LEND
#elif defined(HAVE_OPENGLES3) && !defined(HAVE_OPENGLES2) \
      && !defined(HAVE_PSGL)
#define HAVE_GL_FRAME_MEM
#define HAVE_GL_TEXTURE_LEND
#endif

#ifdef HAVE_GL_FRAME_MEM
#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#endif

#ifdef HAVE_GL_TEXTURE_LEND

/* A streamed texture's upload memory, lent (video_poke_interface_t
 * texture_lend): two pixel unpack buffers per texture, mapped for good,
 * each with the fence of the last upload from it. One list per driver
 * instance, used on the thread that owns its context. */
typedef struct gl_texture_lend gl_texture_lend_t;

/* Slot @slot of texture @tex's upload memory when its rows are @pitch
 * bytes apart; NULL, with nothing lent, otherwise */
void *gl_texture_lend(gl_texture_lend_t **list, unsigned tex,
      unsigned slot, size_t pitch);

/* Whether lent slot @slot may be written: its last upload has run */
bool gl_texture_lend_ready(gl_texture_lend_t *list, unsigned tex,
      unsigned slot);

/* For an upload of @pixels into @tex: when they are a lent slot, binds
 * its buffer as the unpack source and returns the slot, which the
 * upload then reads at offset 0 and gl_texture_lend_unbind() fences.
 * -1 when they are not lent, -2 when they are but the slot's last
 * upload has not run: written early, the frame is dropped. */
int gl_texture_lend_bind(gl_texture_lend_t *list, unsigned tex,
      const void *pixels);
void gl_texture_lend_unbind(gl_texture_lend_t *list, unsigned tex,
      int slot);

/* With the texture, or with every texture */
void gl_texture_lend_forget(gl_texture_lend_t **list, unsigned tex);
void gl_texture_lend_free(gl_texture_lend_t **list);
#endif

#ifdef HAVE_GL_FRAME_MEM
/* The threaded wrapper's frame buffers (video_poke_interface_t
 * frame_mem_alloc): pixel unpack buffers mapped for good, each with
 * the fence of the last upload from it. Made on first use; used on the
 * thread that owns the context. */
typedef struct gl_frame_mem gl_frame_mem_t;

/* Vertices of the draws of a frame, one after the other in a buffer
 * mapped for good: no draw makes, renames or copies a buffer of its own.
 * Made on first use, for the thread and the context that draw. */
typedef struct gl_vertex_ring gl_vertex_ring_t;

/* Writes the three arrays @src, of @len bytes, where the GPU reads them
 * from and binds that buffer: they start at @at in it. False, with
 * nothing bound, where the driver maps no buffers for good, where it is
 * still reading what would be written over - it never waits - or where
 * they are too many; the draw brings a buffer of its own then. */
bool gl_vertex_ring_put(gl_vertex_ring_t **ring, const void *const *src,
      const size_t *len, size_t *at);
void gl_vertex_ring_free(gl_vertex_ring_t **ring);

void *gl_frame_mem_alloc(gl_frame_mem_t **fm, size_t size, uintptr_t *id);
bool gl_frame_mem_ready(gl_frame_mem_t *fm, uintptr_t id);
/* GL keeps a buffer a queued upload reads until the upload has run */
void gl_frame_mem_free(gl_frame_mem_t *fm, uintptr_t id);

/* For an upload reading @extent bytes from @pixels: when they lie in a
 * frame buffer, binds it as the unpack source, sets *offset to where
 * they start in it and returns its slot, which
 * gl_frame_mem_unbind() fences; -1, with the unpack buffer unbound,
 * otherwise */
int gl_frame_mem_bind(gl_frame_mem_t *fm, const void *pixels,
      size_t extent, size_t *offset);
void gl_frame_mem_unbind(gl_frame_mem_t *fm, int slot);
void gl_frame_mem_destroy(gl_frame_mem_t **fm);

/* The software framebuffer lent to a core (get_current_software_framebuffer):
 * three frame buffers at the frame's size and tight pitch, one never
 * the buffer the last frame was pushed from, which the cached frame
 * names, nor one an upload still reads */
#define GL_SW_FB_SLOTS 3
typedef struct gl_sw_fb
{
   void     *mapped[GL_SW_FB_SLOTS];
   uintptr_t id[GL_SW_FB_SLOTS];
   uintptr_t last;   /* the frame buffer the last frame came from */
   unsigned  dims;   /* VIDEO_SCALE_PACK'd size they were made for */
   unsigned  bpp;
   unsigned  next;
   bool      failed; /* none could be made at this size */
} gl_sw_fb_t;

/* Whether the buffers are already made for @width x @height at @bpp:
 * when not, a lend makes them anew and the caller retires the cached
 * frame first */
bool gl_sw_fb_fits(const gl_sw_fb_t *sw, unsigned width, unsigned height,
      unsigned bpp);
/* A buffer to lend, never waited for; NULL when none is free */
void *gl_sw_fb_lend(gl_frame_mem_t **fm, gl_sw_fb_t *sw,
      unsigned width, unsigned height, unsigned bpp);
/* The upload of a frame pushed from frame buffer slot @slot
 * (gl_frame_mem_bind), or -1 */
void gl_sw_fb_pushed(gl_sw_fb_t *sw, int slot);
void gl_sw_fb_free(gl_frame_mem_t *fm, gl_sw_fb_t *sw);
#endif

#if defined(__APPLE__) && !defined(HAVE_OPENGLES)
#include <AvailabilityMacros.h>
#endif

/* Planar frames (TEXTURE_GPU_FORMAT_YUV420) converted by a draw into an
 * RGBA texture. Not where framebuffer names carry a suffix (PSGL, a
 * macOS SDK before 10.12) or there are no shaders. */
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE)) \
      && !defined(HAVE_PSGL) && !defined(HAVE_OPENGLES1) \
      && !(defined(__MACH__) && !defined(HAVE_OPENGLES) \
         && defined(MAC_OS_X_VERSION_MAX_ALLOWED) \
         && (MAC_OS_X_VERSION_MAX_ALLOWED < 101200))
#include <stdint.h>
#include <boolean.h>
#include <formats/image.h>
#include <formats/video_color.h>

#define HAVE_GL_PLANAR
#if defined(_WIN32) && !defined(__WINRT__) && !defined(HAVE_OPENGLES) \
      && (defined(HAVE_D3D11) || defined(HAVE_D3D12)) \
      && (defined(HAVE_RMP4) || defined(HAVE_RWEBM))
#define HAVE_GL_NVDEC
#endif

typedef struct gl_planar_tex gl_planar_tex_t;

/* One per driver instance, zeroed with it; used on the thread that
 * owns its context. */
typedef struct
{
   gl_planar_tex_t *list;
   unsigned prog;
   unsigned vbo;
   unsigned vao;
   int loc[6];       /* uY, uC0, uC1, uSize, uCoef, uHdr */
   unsigned draw_prog, draw_vbo, draw_vao;
   int draw_loc[8];
   uint8_t flags;    /* GL_PLANAR_* */
   bool draw_failed; /* context-owner only; does not change upload capabilities */
} gl_planar_t;

#define GL_PLANAR_CORE   (1 << 0) /* R8/RG8, a VAO, GLSL 1.40 or 3.00 es */
#define GL_PLANAR_FAILED (1 << 1) /* no program: refused from now on */

/* Whether planar frames are taken; read on any thread, so it is the
 * one flag and no GL call */
#define GL_PLANAR_OK(p) (!((p)->flags & GL_PLANAR_FAILED))

/* A texture of @ti's planar frame converted, sampled @linear or
 * nearest: its name, 0 when it could not be made. @core as the context
 * is. */
unsigned gl_planar_load(gl_planar_t *p, const struct texture_image *ti,
      bool linear, bool core);

/* Convert a borrowed packed-YUV GPU texture into caller-owned RGB storage.
 * Names and commands belong to the current context; the caller owns fencing. */
bool gl_planar_convert_packed(gl_planar_t *p, unsigned source, unsigned target,
      unsigned fbo, unsigned width, unsigned height, unsigned pixfmt,
      unsigned yuv, const video_color_metadata_t *color, bool fp16, bool core);

/* The next frame into a texture gl_planar_load made; false when @tex
 * is not one or the frame does not fit it */
bool gl_planar_update(gl_planar_t *p, unsigned tex,
      const struct texture_image *ti);

/* Convert into compatible caller-owned RGB storage without changing @tex's
 * public identity or duplicating the uploaded planes. */
bool gl_planar_update_target(gl_planar_t *p, unsigned tex, unsigned target,
      const struct texture_image *ti);

/* Context-owner snapshot: GL names and coefficients, never CPU pixels. */
struct gl_planar_sample
{
   float size[4], coef[8];
   unsigned planes[3];
   bool rg;
};
bool gl_planar_sample_info(gl_planar_t *p, unsigned tex,
      struct gl_planar_sample *sample);

/* Viewer uploads keep the planes and defer RGB storage/conversion until an
 * RGB-only consumer asks for resolve. The context owner makes every call.
 * @ask: an update leaves all as it was. Else nothing is asked of GL, which
 * its own thread would have to catch up to answer: textures on units 0 to
 * 2 and the unpack buffer are unbound, unit 2 is active, and rows are
 * unpacked four bytes aligned and packed tight. */
unsigned gl_planar_load_deferred(gl_planar_t *p, const struct texture_image *ti,
      bool linear, bool core);
bool gl_planar_update_deferred(gl_planar_t *p, unsigned tex,
      const struct texture_image *ti, bool ask);
/* A renderer reserves unreferenced RGB storage before converting a pending
 * upload, then publishes that version. Plane updates never overwrite RGB
 * held by history; ordinary draws keep reading the resident planes. */
bool gl_planar_pending(gl_planar_t *p, unsigned tex,
      unsigned *width, unsigned *height);
unsigned gl_planar_prepare_rgb(gl_planar_t *p, unsigned tex);
/* @into: -1, and all is left as it was. Else GL is asked nothing: that
 * framebuffer is bound after, unit 0 is active, no program, vertex array,
 * buffer or texture on units 0 to 2 is bound, blending and the scissor,
 * depth, stencil and cull tests are off, and the viewport is the image's. */
bool gl_planar_resolve_target(gl_planar_t *p, unsigned tex, unsigned target,
      int into);
/* Standalone resolve for an owner with exclusive access to the base RGB. */
unsigned gl_planar_resolve(gl_planar_t *p, unsigned tex);
/* A four-vertex strip, uniform tint, arbitrary MVP and source UVs. Returns
 * false for non-planar sources so the existing draw can run.
 * @vao: the vertex array the caller draws with in a core context. Nothing
 * is asked of GL then, and no buffer, no program and no texture on units
 * 0 to 2 is left bound; unit 2 is active. NULL: all is left as it was. */
bool gl_planar_render(gl_planar_t *p, unsigned tex, const float *vertex,
      const float *uv, const float *colour, const float *mvp,
      const unsigned *vao);

/* Before @tex is deleted: its planes and framebuffer go. Any texture. */
void gl_planar_forget(gl_planar_t *p, unsigned tex);

/* With the context: everything */
void gl_planar_free(gl_planar_t *p);
#endif

#endif
