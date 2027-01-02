/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Libretro team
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

#include <stdlib.h>
#include <string.h>
#include <formats/image_narrow.h>

#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <formats/image_yuv_blit.h>
#include <streams/image_texture_file.h>
#ifdef HAVE_RBMP
#include <formats/rbmp.h>
#endif

#include "gfx_surface.h"
#include "gfx_menu_mask.h"
#include "gfx_instrument.h"
#include "../tasks/tasks_internal.h"
#if !defined(GFX_SURFACE_ONLY) || defined(GFX_SURFACE_WITH_PLAYER)
#include "video_defines.h"
#include "../configuration.h"
#endif

/* Every piece builds by default. The samples build the one they need:
 * define GFX_SURFACE_ONLY and GFX_SURFACE_WITH_SURFACE or
 * GFX_SURFACE_WITH_PLAYER. */

#if !defined(GFX_SURFACE_ONLY) || defined(GFX_SURFACE_WITH_SURFACE)
/* Counts the textures surfaces have let go: see gfx_surface_retired() */
static retro_atomic_int_t gfx_surface_retire_count;

/* What the decode is told to answer to: the surface, and which of
 * its submits asked */
typedef struct
{
   gfx_surface_t *s;
   uint32_t gen;
} gfx_surface_decode_t;
#endif

#if !defined(GFX_SURFACE_ONLY) || defined(GFX_SURFACE_WITH_SURFACE)
/* Slots start on a cache line so a producer's row loops and the
 * driver's memcpy into staging run on aligned memory. */
#define GFX_SURFACE_SLOT_ALIGN 64

#define GFX_SURFACE_FMT_NONE 0xff

/* A surface's texture unloaded; *@handle is 0 after */
static void gfx_surface_unload(uintptr_t *handle)
{
   video_driver_texture_unload(handle);
   retro_atomic_fetch_add_int(&gfx_surface_retire_count, 1);
}

unsigned gfx_surface_retired(void)
{
   return (unsigned)retro_atomic_load_acquire_int(&gfx_surface_retire_count);
}

gfx_surface_t *gfx_surface_new(unsigned dims,
      unsigned num_slots, uint32_t pixfmt, enum texture_filter_type filter,
      gfx_surface_release_t release, void *user)
{
   gfx_surface_t *s;
   uint8_t *base;
   size_t frame_len, i;
   bool planar = (pixfmt & (IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12)) != 0;

   /* Bounded at four bytes a pixel for every format: the widest
    * single-plane one short of FP32, and what a planar frame is
    * converted into. */
   if (     !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || !num_slots || num_slots > GFX_SURFACE_MAX_SLOTS
         || !pixfmt || (pixfmt & (pixfmt - 1))
         || (pixfmt > IMAGE_PIXFMT_GX_RGBA8 && !planar)
         || (size_t)VIDEO_SCALE_W(dims) > ((SIZE_MAX / 4
               - GFX_SURFACE_SLOT_ALIGN) / 4) / VIDEO_SCALE_H(dims))
      return NULL;

   frame_len = (IMAGE_PIXFMT_FRAME_SIZE(pixfmt, (size_t)VIDEO_SCALE_W(dims),
            (size_t)VIDEO_SCALE_H(dims))
         + GFX_SURFACE_SLOT_ALIGN - 1) & ~(size_t)(GFX_SURFACE_SLOT_ALIGN - 1);
   if (frame_len > (SIZE_MAX / 2 - sizeof(*s) - GFX_SURFACE_SLOT_ALIGN)
         / num_slots)
      return NULL;

   if (!(s = (gfx_surface_t*)calloc(1, sizeof(*s)
         + GFX_SURFACE_SLOT_ALIGN + frame_len * num_slots)))
      return NULL;

   base = (uint8_t*)(s + 1);
   base = (uint8_t*)(((uintptr_t)base + GFX_SURFACE_SLOT_ALIGN - 1)
         & ~(uintptr_t)(GFX_SURFACE_SLOT_ALIGN - 1));
   for (i = 0; i < num_slots; i++)
   {
      s->slots[i]     = (uint32_t*)(base + i * frame_len);
      s->own_slots[i] = s->slots[i];
      s->pitch[i]     = (size_t)VIDEO_SCALE_W(dims) * IMAGE_PIXFMT_BPP(pixfmt);
   }

   s->release    = release;
   s->user       = user;
   s->dims       = dims;
   s->num_slots  = num_slots;
   s->pixfmt     = pixfmt;
   s->filter     = filter;
   s->fmt        = GFX_SURFACE_FMT_NONE;
   s->can_update = video_driver_texture_can_update() ? 1 : 0;
   GFX_INSTR_INC(GFX_INSTR_SURFACE_NEW);
   GFX_INSTR_ADD(GFX_INSTR_SURFACE_BYTES,
         (int)(frame_len * num_slots));
   return s;
}

bool gfx_surface_query_requirements(unsigned width,
      gfx_surface_requirements_t *req)
{
   if (!req)
      return false;
   req->rgba       = (video_driver_get_disp_flags() & VIDEO_FLAG_USE_RGBA)
         ? true : false;
   /* 8888 is always sampled; the wider formats are what the driver
    * says its texture interface takes. The preference is the widest
    * of them, since a producer with a wider source loses nothing by
    * decoding into it and everything by being narrowed twice.
    *
    * FP16 is listed where the driver keeps half floats
    * (TEXTURE_GPU_FORMAT_RGBA16F) and shows them as linear scRGB
    * (TEXTURE_GPU_FORMAT_SCRGB), which it does only while the output
    * is HDR: anywhere else the composite treats a texture as SDR, and
    * a linear texel would be encoded a second time. */
   req->formats    = IMAGE_PIXFMT_8888;
   /* The texture path's own answer, not whether the context presents
    * 10-bit core frames (GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE): the two
    * are set by different code and need not agree. */
   if (video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGB10A2))
      req->formats |= IMAGE_PIXFMT_2101010;
   if (     video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F)
         && video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_SCRGB))
      req->formats |= IMAGE_PIXFMT_FP16;
   /* 8-bit 4:2:0 planes the driver converts itself: a planar
    * producer hands those over unconverted (gfx_surface_submit_planes) */
   if (video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_YUV420))
      req->formats |= IMAGE_PIXFMT_I420 | IMAGE_PIXFMT_NV12;
   if (req->formats & IMAGE_PIXFMT_FP16)
      req->preferred = IMAGE_PIXFMT_FP16;
   else if (req->formats & IMAGE_PIXFMT_2101010)
      req->preferred = IMAGE_PIXFMT_2101010;
   else
      req->preferred = IMAGE_PIXFMT_8888;
   if ((size_t)width > ((size_t)-1) / IMAGE_PIXFMT_BPP(req->preferred))
      return false;
   req->can_update = video_driver_texture_can_update();
   req->planar_strided = (req->formats & IMAGE_PIXFMT_I420)
      && video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_YUV420_STRIDED);
   /* Ordinary uploads use packed rows. Streaming lends negotiate
    * each slot's pitch separately. */
   req->pitch      = (size_t)width * IMAGE_PIXFMT_BPP(req->preferred);
   req->align      = 4;
   return true;
}

bool gfx_surface_wants_rgba(void)
{
   gfx_surface_requirements_t req;
   if (!gfx_surface_query_requirements(0, &req))
      return false;
   return req.rgba;
}

bool gfx_surface_supports_compressed(enum texture_gpu_format fmt)
{
   return video_driver_supports_texture_format(fmt);
}

gfx_surface_t *gfx_surface_new_static(unsigned dims,
      enum texture_filter_type filter)
{
   gfx_surface_t *s;

   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return NULL;
   if (!(s = (gfx_surface_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->dims       = dims;
   s->num_slots  = 0;
   s->filter     = filter;
   s->fmt        = GFX_SURFACE_FMT_NONE;
   s->can_update = video_driver_texture_can_update() ? 1 : 0;
   GFX_INSTR_INC(GFX_INSTR_SURFACE_NEW);
   return s;
}

gfx_surface_t *gfx_surface_new_still(enum texture_filter_type filter)
{
   gfx_surface_t *s;
   if (!(s = (gfx_surface_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->filter     = filter;
   s->fmt        = GFX_SURFACE_FMT_NONE;
   s->can_update = video_driver_texture_can_update() ? 1 : 0;
   GFX_INSTR_INC(GFX_INSTR_SURFACE_NEW);
   return s;
}

gfx_surface_t *gfx_surface_new_import(unsigned dims,
      enum texture_filter_type filter, gfx_surface_release_t release,
      void *user)
{
   gfx_surface_t *s;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return NULL;
   if (!(s = (gfx_surface_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->dims     = dims;
   s->filter   = filter;
   s->fmt      = GFX_SURFACE_FMT_NONE;
   s->release  = release;
   s->user     = user;
   s->imported = 1;
   GFX_INSTR_INC(GFX_INSTR_SURFACE_NEW);
   return s;
}

/* Borrowed BMP pixels live until the last upload completes. */
static void gfx_surface_destroy(gfx_surface_t *s)
{
#ifdef HAVE_RBMP
   rbmp_free(s->bmp);
#endif
   free(s->rgb);
   free(s);
}

/* A decoded image a still was given, pixels and descriptor */
static void gfx_surface_image_free(void *payload)
{
   struct texture_image *img = (struct texture_image*)payload;
   image_texture_free(img);
   free(img);
}

#ifdef HAVE_RPNG
static bool gfx_surface_upload_png(gfx_surface_t *s,
      struct texture_image *img, size_t bytes);
#endif

#ifdef HAVE_RBMP
static void gfx_surface_return_bmp(void *payload)
{
   gfx_surface_t *s = (gfx_surface_t*)payload;
   rbmp_recycle_output(s->bmp, s->img.pixels, s->bmp_bytes);
   s->img.pixels = NULL;
}

static bool gfx_surface_upload_bmp(gfx_surface_t *s,
      struct texture_image *img, size_t bytes)
{
   s->bmp_bytes = bytes;
   s->img.pixels = img->pixels;
   if (gfx_surface_submit_image_borrowed(s, img, s, gfx_surface_return_bmp))
      return true;
   gfx_surface_return_bmp(s);
   return false;
}
#endif

static void gfx_surface_discard_pending(gfx_surface_t *s)
{
   struct texture_image *img = s->next_img;
   if (!img)
      return;
   s->next_img = NULL;
   if (img != &s->frame.pending.img)
   {
      gfx_surface_image_free(img);
      return;
   }
#ifdef HAVE_RBMP
   if (s->pending_type == IMAGE_TYPE_BMP)
   {
      rbmp_recycle_output(s->bmp, img->pixels, s->frame.pending.bytes);
      img->pixels = NULL;
      return;
   }
#endif
#ifdef HAVE_RPNG
   if (s->pending_type == IMAGE_TYPE_PNG && s->png_pool)
   {
      /* A newer reply superseded this one before it reached the driver. */
      size_t active = s->png_pool->output_bytes;
      s->png_pool->output_bytes = s->frame.pending.bytes;
      rpng_pool_recycle_output(s->png_pool, img->pixels);
      s->png_pool->output_bytes = active;
      img->pixels = NULL;
      return;
   }
#endif
   image_texture_free(img);
}

static void gfx_surface_queue_still(gfx_surface_t *s,
      const struct texture_image *img, enum image_type_enum type, size_t bytes)
{
   gfx_surface_discard_pending(s);
   s->frame.pending.img = *img;
   s->pending_type = type;
#if defined(HAVE_RPNG) || defined(HAVE_RBMP)
   s->frame.pending.bytes = bytes;
#else
   (void)bytes;
#endif
   s->next_img = &s->frame.pending.img;
}

/* Whether a 2101010 frame has to be narrowed for the driver up. */
static bool gfx_surface_must_narrow(uint32_t pixfmt)
{
   return pixfmt == IMAGE_PIXFMT_2101010
      && !video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGB10A2);
}

/* Replacement loads consume packed rows, even after a padded lend. */
static void gfx_surface_pack(gfx_surface_t *s)
{
   size_t row = (size_t)s->img.width * (s->img.fp16 ? 8 : 4);
   unsigned y;
   const uint8_t *src;
   uint8_t *dst;
   if (!s->num_slots || s->img.planar || s->img_pitch <= row)
      return;
   src = (const uint8_t*)s->img.pixels;
   dst = (uint8_t*)s->own_slots[s->inflight_slot];
   for (y = 0; y < s->img.height; y++)
      memcpy(dst + (size_t)y * row, src + (size_t)y * s->img_pitch, row);
   s->img.pixels = s->own_slots[s->inflight_slot];
   s->img_pitch = row;
}

/* s->img for an upload of @pixels in @pixfmt, and the texture key it
 * makes: the layout bit above the channel order, which is all an
 * in-place update has to agree with. A 2101010 frame the driver cannot
 * sample is narrowed into packed slot storage in the order @rgba names
 * (in place for packed rows). Only slots are the surface's to rewrite.
 * False for anything
 * else that cannot reach the GPU as it is: the submit fails rather
 * than upload one layout as another. */
static bool gfx_surface_prepare(gfx_surface_t *s, const void *pixels,
      uint32_t pixfmt, bool rgba, bool is_slot, uint8_t *fmt)
{
   unsigned i;
   s->img_pitch = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(pixfmt);
   if (is_slot)
      for (i = 0; i < s->num_slots; i++)
         if (pixels == s->slots[i])
            s->img_pitch = s->pitch[i];
   s->img.pixels        = (uint32_t*)pixels;
   s->img.width         = VIDEO_SCALE_W(s->dims);
   s->img.height        = VIDEO_SCALE_H(s->dims);
   s->img.supports_rgba = rgba;
   s->img.compressed    = NULL;
   s->img.planar        = NULL;
   s->img.fp16          = false;
   switch (pixfmt)
   {
      case IMAGE_PIXFMT_8888:
         s->img.pix10   = false;
         break;
      case IMAGE_PIXFMT_FP16:
         /* Half floats have no narrower form here: the driver takes
          * them as they are or the submit fails. */
         if (!video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_RGBA16F))
            return false;
         s->img.pix10   = false;
         s->img.fp16    = true;
         *fmt = 4;
         return true;
      case IMAGE_PIXFMT_2101010:
         s->img.pix10   = true;
         if (gfx_surface_must_narrow(pixfmt))
         {
            size_t row = (size_t)s->img.width * sizeof(uint32_t);
            if (!is_slot)
               return false;
            if (s->img_pitch > row)
            {
               const uint8_t *src = (const uint8_t*)s->img.pixels;
               uint32_t *dst = (uint32_t*)s->own_slots[s->inflight_slot];
               unsigned y;
               /* The replacement needs packed rows. Narrow straight into
                * its owned buffer instead of packing raw 10-bit pixels
                * there and reading them a second time for conversion. */
               for (y = 0; y < s->img.height; y++)
                  image_texture_narrow_10bit_row(dst + (size_t)y * s->img.width,
                        (const uint32_t*)(src + (size_t)y * s->img_pitch),
                        s->img.width, rgba);
               s->img.pixels = dst;
               s->img_pitch = row;
               s->img.pix10 = false;
            }
            else
               image_texture_narrow_10bit(&s->img);
         }
         break;
      default:
         return false;
   }
   *fmt = (uint8_t)((s->img.pix10 ? 2 : 0) | (rgba ? 1 : 0));
   return true;
}

/* The synchronous upload of s->img: a replacement texture when there
 * is none yet, the format changed, or the driver has no in-place path,
 * else an update. Direct video runs the driver here; under the wrapper
 * this is the fallback when the post was refused, and the driver
 * marshals each call itself. */
/* Every slot back on the surface's own memory, before the texture
 * that owns the lent memory is replaced or unloaded. */
static bool gfx_surface_lend_ready(gfx_surface_t *s, unsigned dslot);

static void gfx_surface_unlend(gfx_surface_t *s, bool preserve)
{
   unsigned i;
   if (!s->lent)
      return;
   for (i = 0; i < s->num_slots; i++)
   {
      size_t row = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(s->pixfmt);
      if (preserve && s->slots[i] != s->own_slots[i]
            && !(s->writing & (1u << i))
            && !(i == s->inflight_slot && s->img.pixels == s->own_slots[i]
               && s->img_pitch == row))
      {
         unsigned y;
         unsigned dslot = s->num_slots == 1 ? s->lent_cur : i;
         if ((!(s->lend_refresh & (1u << dslot))
                  || gfx_surface_lend_ready(s, dslot))
               && s->slots[i] != s->own_slots[i])
            for (y = 0; y < VIDEO_SCALE_H(s->dims); y++)
               memcpy((uint8_t*)s->own_slots[i] + (size_t)y * row,
                     (const uint8_t*)s->slots[i] + (size_t)y * s->pitch[i], row);
      }
      s->slots[i] = s->own_slots[i];
      s->pitch[i] = row;
   }
   s->lent_spare  = NULL;
   s->lent        = 0;
   s->lend_refresh = 0;
   s->lent_cur    = 0;
   s->lend_rec[0] = 0;
   s->lend_rec[1] = 0;
}

/* Whether lent driver slot @dslot may be written: the wrapper's record
 * says under threaded video, the driver under direct */
static bool gfx_surface_lend_ready(gfx_surface_t *s, unsigned dslot)
{
   if (s->lend_refresh & (1u << dslot))
   {
      void *mem;
      size_t row = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(s->pixfmt);
      size_t pitch = row;
#ifdef HAVE_THREADS
      if (s->lend_rec[dslot])
      {
         if (!video_thread_lend_get((int)s->lend_rec[dslot] - 1, &mem, &pitch))
            return false;
      }
      else
#endif
      {
         if (!video_driver_texture_lend_ready(s->handle, dslot))
            return false;
         mem = video_driver_texture_lend(s->handle, dslot, row,
               s->padded ? &pitch : NULL);
      }
      if (!mem || pitch < row || (!s->padded && pitch != row))
      {
         if (s->num_slots == 1)
            gfx_surface_unlend(s, false);
         else
         {
            s->slots[dslot] = s->own_slots[dslot];
            s->pitch[dslot] = row;
            s->lent &= (uint8_t)~(1u << dslot);
            s->lend_refresh &= (uint8_t)~(1u << dslot);
            s->lend_rec[dslot] = 0;
         }
         return true;
      }
      if (s->num_slots > 1 || dslot == s->lent_cur)
      {
         unsigned slot = s->num_slots == 1 ? 0 : dslot;
         s->slots[slot] = (uint32_t*)mem;
         s->pitch[slot] = pitch;
      }
      else
      {
         s->lent_spare = (uint32_t*)mem;
         s->lent_spare_pitch = pitch;
      }
      return true;
   }
#ifdef HAVE_THREADS
   if (s->lend_rec[dslot])
      return video_thread_lend_ready((int)s->lend_rec[dslot] - 1);
#endif
   return video_driver_texture_lend_ready(s->handle, dslot);
}

/* After a direct submit of @slot: the texture streams, so the next
 * frame for the slot can be written where the driver uploads it from,
 * and the copy into that memory goes away. A pitch-aware producer can
 * take padded rows; other producers require packed rows. A surface
 * of two slots or more borrows the driver slot of the same number: its
 * producer alternates them, so one is written while the other's copy
 * runs. A surface of one slot borrows both driver slots at once, and
 * the writability check alternates them for it; a single buffer would
 * have each frame wait on the last one's copy. */
static void gfx_surface_lend(gfx_surface_t *s, unsigned slot)
{
   size_t pitch, actual, spare_pitch;
   void *mem, *spare;
   if (     slot >= s->num_slots || (s->lent & (1u << slot))
         || !s->handle || !s->can_update
         /* the driver's upload memory is laid out as one plane */
         || GFX_SURFACE_IS_PLANAR(s))
      return;
   pitch = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(s->pixfmt);
   actual = spare_pitch = pitch;
   if (s->num_slots >= 2)
   {
      if ((mem = video_driver_texture_lend(s->handle, slot, pitch,
                  s->padded ? &actual : NULL)))
      {
         s->slots[slot] = (uint32_t*)mem;
         s->pitch[slot] = actual;
         s->lent       |= 1u << slot;
         if (video_driver_texture_lend_needs_refresh())
            s->lend_refresh |= (uint8_t)(1u << slot);
      }
      return;
   }
   if (     (mem = video_driver_texture_lend(s->handle, 0, pitch,
                  s->padded ? &actual : NULL))
         && (spare = video_driver_texture_lend(s->handle, 1, pitch,
                  s->padded ? &spare_pitch : NULL)))
   {
      s->slots[0]   = (uint32_t*)mem;
      s->pitch[0]   = actual;
      s->lent_spare_pitch = spare_pitch;
      s->lent_spare = (uint32_t*)spare;
      s->lent       = 3;
      s->lent_cur   = 0;
      s->lend_refresh = video_driver_texture_lend_needs_refresh() ? 3 : 0;
   }
}

static enum gfx_surface_submit_result gfx_surface_upload_sync(
      gfx_surface_t *s, uint8_t fmt)
{
   uintptr_t new_handle = 0;

   if (     s->handle && s->fmt == fmt && s->can_update
         && s->texture_filter == s->filter
         && s->filter != TEXTURE_FILTER_MIPMAP_LINEAR
         && s->filter != TEXTURE_FILTER_MIPMAP_NEAREST)
   {
      enum video_texture_update u = video_driver_texture_update(
            s->handle, &s->img);
      if (u == VIDEO_TEXTURE_UPDATE_DONE)
         return GFX_SURFACE_SUBMIT_DONE;
      /* A still has no next frame to make up for a dropped one: it
       * loads instead. */
      if (u == VIDEO_TEXTURE_UPDATE_DROPPED)
      {
         if (s->num_slots)
            return GFX_SURFACE_SUBMIT_DROPPED;
      }
      else
         s->can_update = 0;
   }

   /* A producer still writing lent memory of the texture about to be
    * replaced keeps that texture alive (see gfx_surface_slot_begin); a
    * second replacement before it comes back is refused rather than
    * tracked, and this frame goes. */
   if (s->lent && s->writing && s->retired_handle)
      return GFX_SURFACE_SUBMIT_FAILED;
   gfx_surface_pack(s);
   if (!video_driver_texture_load(&s->img, s->filter, &new_handle)
         || !new_handle)
      return GFX_SURFACE_SUBMIT_FAILED;
   /* The new texture has read the frame, wherever it lay; the memory
    * lent from the old one goes with it - once nothing writes it. */
   if (s->lent && s->writing && s->handle)
   {
      s->retired_handle = s->handle;
      s->handle         = 0;
   }
   gfx_surface_unlend(s, true);
   if (s->handle)
      gfx_surface_unload(&s->handle);
   s->handle = new_handle;
   s->texture_filter = s->filter;
   s->fmt    = fmt;
   return GFX_SURFACE_SUBMIT_DONE;
}

#ifdef HAVE_THREADS
/* Main thread: what the video thread lent after the update of @slot,
 * taken as gfx_surface_lend takes a direct lend - the same-numbered
 * driver slot for a surface of two, both for a surface of one */
static void gfx_surface_lend_adopt(gfx_surface_t *s, unsigned slot)
{
   const video_thread_async_load_t *n = &s->node;
   if (s->num_slots >= 2)
   {
      if (slot < 2 && n->lent_mem[slot] && n->lent_idx[slot] >= 0)
      {
         s->slots[slot]       = (uint32_t*)n->lent_mem[slot];
         s->pitch[slot]       = n->lent_pitch[slot];
         s->lent             |= (uint8_t)(1u << slot);
         s->lend_refresh     |= (uint8_t)(n->lend_refresh & (1u << slot));
         s->lend_rec[slot]    = (uint8_t)(n->lent_idx[slot] + 1);
      }
      return;
   }
   if (     n->lent_mem[0] && n->lent_mem[1]
         && n->lent_idx[0] >= 0 && n->lent_idx[1] >= 0)
   {
      s->slots[0]    = (uint32_t*)n->lent_mem[0];
      s->pitch[0]    = n->lent_pitch[0];
      s->lent_spare_pitch = n->lent_pitch[1];
      s->lent_spare  = (uint32_t*)n->lent_mem[1];
      s->lent        = 3;
      s->lent_cur    = 0;
      s->lend_refresh = n->lend_refresh;
      s->lend_rec[0] = (uint8_t)(n->lent_idx[0] + 1);
      s->lend_rec[1] = (uint8_t)(n->lent_idx[1] + 1);
   }
}

/* Main thread, from video_thread_async_poll(): the video thread is
 * done with the slot. A load brought a texture (0: nothing, the
 * previous one stays and the format is forgotten so the next submit
 * loads again); an update brought the handle back (0: the driver
 * refused, so from now on this surface loads replacements). The
 * payload remains until any still retry settles. */
static void gfx_surface_done(void *user, uintptr_t handle)
{
   gfx_surface_t *s = (gfx_surface_t*)user;
   unsigned slot    = s->inflight_slot;

   s->inflight      = 0;
   s->dropped       = 0;

   if (s->node.kind == VIDEO_THREAD_ASYNC_IMPORT)
   {
      /* Refused or dropped alike: the frame was not taken */
      if (handle && s->node.made)
         s->handle = handle;
      if (!handle || s->node.dropped)
      {
         GFX_INSTR_INC(GFX_INSTR_SUBMIT_DROPPED);
         s->dropped = 1;
      }
   }
   else if (s->node.kind == VIDEO_THREAD_ASYNC_LOAD
         || s->node.kind == VIDEO_THREAD_ASYNC_MASK
         || s->node.kind == VIDEO_THREAD_ASYNC_COVERAGE)
   {
      /* A compressed payload was only lent to the upload */
      s->img.compressed = NULL;
      if (handle)
      {
         /* The new texture has read the frame, wherever it lay; the
          * memory lent from the old one goes with it - once nothing
          * writes it (see gfx_surface_upload_sync) */
         if (s->lent && s->writing && s->handle)
         {
            s->retired_handle = s->handle;
            s->handle         = 0;
         }
         gfx_surface_unlend(s, true);
         if (s->handle)
            gfx_surface_unload(&s->handle);
         s->handle = handle;
         s->texture_filter = s->node.filter;
      }
      else
      {
         s->fmt = GFX_SURFACE_FMT_NONE;
         s->dropped = 1;
         GFX_INSTR_INC(GFX_INSTR_SUBMIT_DROPPED);
      }
   }
   else if (!handle)
   {
      s->can_update = 0;
      s->dropped = 1;
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_DROPPED);
   }
   else if (s->node.lend && !s->node.dropped)
      gfx_surface_lend_adopt(s, slot);
   else if (s->node.dropped)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_DROPPED);
      s->dropped = 1;
   }

   /* A still retains its pixels until the replacement settles. */
   if (     !s->num_slots && !s->dying
         && s->node.kind != VIDEO_THREAD_ASYNC_IMPORT
         && (   (s->node.kind == VIDEO_THREAD_ASYNC_UPDATE
                  && (!handle || s->node.dropped))
             || (handle && s->texture_filter != s->filter)))
   {
      if (s->node.kind != VIDEO_THREAD_ASYNC_COVERAGE)
         s->node.kind = (   !s->can_update || s->texture_filter != s->filter
               || s->filter == TEXTURE_FILTER_MIPMAP_LINEAR
               || s->filter == TEXTURE_FILTER_MIPMAP_NEAREST)
            ? VIDEO_THREAD_ASYNC_LOAD : VIDEO_THREAD_ASYNC_UPDATE;
      s->node.img = &s->img;
      s->node.handle = s->node.kind == VIDEO_THREAD_ASYNC_UPDATE ? s->handle : 0;
      s->node.filter = s->filter;
      s->node.dropped = 0;
      if (video_thread_async_post(&s->node))
      {
         s->inflight = 1;
         return;
      }
      s->dropped = 1;
   }

   if (s->payload_free)
   {
      gfx_surface_payload_free_t payload_free = s->payload_free;
      void *payload                           = s->payload;
      s->payload_free = NULL;
      s->payload      = NULL;
      payload_free(payload);
   }

   if (s->dying)
   {
      gfx_surface_discard_pending(s);
      if (s->imported && s->dropped && s->import.abandon)
         s->import.abandon(s->import.owner, s->import.done,
               s->import.done_value);
      /* A decode still out answers to this surface: it frees it */
      if (s->decoding)
         return;
      if (s->handle)
         gfx_surface_unload(&s->handle);
      if (s->retired_handle)
         gfx_surface_unload(&s->retired_handle);
      gfx_surface_destroy(s);
      return;
   }
   /* An image given while this one was on its way goes up now */
   if (s->next_img)
   {
      struct texture_image *img = s->next_img;
      s->next_img               = NULL;
      if (img == &s->frame.pending.img)
      {
#ifdef HAVE_RBMP
         if (s->pending_type == IMAGE_TYPE_BMP)
            gfx_surface_upload_bmp(s, img, s->frame.pending.bytes);
         else
#endif
#ifdef HAVE_RPNG
         if (s->pending_type == IMAGE_TYPE_PNG)
            gfx_surface_upload_png(s, img, s->frame.pending.bytes);
         else
#endif
            gfx_surface_take_image(s, img);
      }
      else
         gfx_surface_submit_image(s, img);
   }
   /* The last touch: a release may free the surface (gfx_display's
    * texture loads do). dropped is cleared on the next completion. */
   if (s->release)
      s->release(s->user, s, slot);
}
#endif

#ifdef HAVE_THREADS
/* Post an immutable payload retained by the surface until completion. */
static bool gfx_surface_post_still_load(gfx_surface_t *s, uint8_t kind)
{
   s->node.kind        = kind;
   s->node.img         = &s->img;
   s->node.handle      = 0;
   s->node.filter      = s->filter;
   s->node.done        = gfx_surface_done;
   s->node.user        = s;
   s->node.release     = NULL;
   s->node.dropped     = 0;
   s->node.made        = 0;
   s->node.lend        = 0;
   s->node.lend_refresh = 0;
   s->node.lend_padded = 0;
   s->node.lent_idx[0] = s->node.lent_idx[1] = -1;
   s->node.lent_mem[0] = s->node.lent_mem[1] = NULL;
   if (video_thread_async_post(&s->node))
   {
      s->inflight      = 1;
      s->inflight_slot = 0;
      return true;
   }
   return false;
}

static bool gfx_surface_post_compressed(gfx_surface_t *s,
      const struct texture_image *img)
{
   s->img              = *img;
   s->img.pixels       = NULL;
   s->img.planar       = NULL;
   if (gfx_surface_post_still_load(s, VIDEO_THREAD_ASYNC_LOAD))
      return true;
   s->img.compressed   = NULL;
   return false;
}
#endif

static enum gfx_surface_submit_result gfx_surface_submit_img(
      gfx_surface_t *s, unsigned slot, uint8_t fmt)
{
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      bool need_load = !s->handle || s->fmt != fmt || !s->can_update
         || s->texture_filter != s->filter
         || s->filter == TEXTURE_FILTER_MIPMAP_LINEAR
         || s->filter == TEXTURE_FILTER_MIPMAP_NEAREST;

      /* A second replacement while a producer still writes memory
       * lent from the first replaced texture is refused, as it is
       * under direct video */
      if (need_load && s->lent && s->writing && s->retired_handle)
         return GFX_SURFACE_SUBMIT_FAILED;
      if (need_load)
         gfx_surface_pack(s);
      s->node.kind    = !need_load ? VIDEO_THREAD_ASYNC_UPDATE
            : s->menu_mask ? VIDEO_THREAD_ASYNC_MASK : VIDEO_THREAD_ASYNC_LOAD;
      /* An update of a streaming texture asks for its upload memory:
       * the same-numbered driver slot for a surface of two, both for a
       * surface of one, until they are lent */
      s->node.lend        = 0;
      s->node.lend_refresh = 0;
      s->node.lend_padded = s->padded;
      s->node.lent_idx[0] = s->node.lent_idx[1] = -1;
      s->node.lent_mem[0] = s->node.lent_mem[1] = NULL;
      if (!need_load && s->num_slots && !GFX_SURFACE_IS_PLANAR(s)
            && s->img.pixels == s->slots[slot])
      {
         if (s->num_slots >= 2)
            s->node.lend = (slot < 2 && !(s->lent & (1u << slot)))
               ? (uint8_t)(1u << slot) : 0;
         else if (!s->lent)
            s->node.lend = 3;
      }
      s->node.img     = &s->img;
      s->node.handle  = s->handle;
      s->node.filter  = s->filter;
      s->node.done    = gfx_surface_done;
      s->node.user    = s;
      s->node.release = NULL;
      s->node.dropped = 0;
      if (video_thread_async_post(&s->node))
      {
         s->inflight      = 1;
         s->inflight_slot = slot;
         if (need_load)
            s->fmt        = fmt;
         return GFX_SURFACE_SUBMIT_QUEUED;
      }
      /* Refused: the wrapper is going away, or this is the video
       * thread. The driver runs the call in place. */
   }
#endif
   return gfx_surface_upload_sync(s, fmt);
}

/* s->img for an upload of the planar frame @p: the planes as they lie
 * for a driver that converts them itself, else converted once into
 * s->rgb in the order @rgba names. */
static bool gfx_surface_planar(gfx_surface_t *s,
      const gfx_surface_planes_t *src, bool rgba, uint8_t *fmt)
{
   gfx_surface_planes_t vu;
   const gfx_surface_planes_t *p = src;
   unsigned w = VIDEO_SCALE_W(s->dims);
   unsigned h = VIDEO_SCALE_H(s->dims);
   if (     !p->planes[0] || !p->planes[1] || !p->planes[2]
         || !p->chroma_step)
      return false;
   /* Cr first: from here on plane 1 is Cb whatever the source */
   if (s->yuv & IMAGE_YUV_FLAG_VU)
   {
      vu            = *src;
      vu.planes[1]  = src->planes[2];
      vu.planes[2]  = src->planes[1];
      vu.strides[1] = src->strides[2];
      vu.strides[2] = src->strides[1];
      p             = &vu;
   }
   if (video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_YUV420))
   {
      unsigned i;
      for (i = 0; i < 3; i++)
      {
         s->frame.planar.planes[i]  = p->planes[i];
         s->frame.planar.strides[i] = p->strides[i];
      }
      s->frame.planar.chroma_step = p->chroma_step;
      s->frame.planar.yuv         = s->yuv & ~IMAGE_YUV_FLAG_VU;
      s->img.pixels         = NULL;
      s->img.width          = w;
      s->img.height         = h;
      s->img.supports_rgba  = rgba;
      s->img.compressed     = NULL;
      s->img.pix10          = false;
      s->img.fp16           = false;
      s->img.planar         = &s->frame.planar;
      *fmt                  = 8;
      return true;
   }
   /* Made on the first frame a driver cannot take as planes */
   if (!s->rgb && !(s->rgb = (uint32_t*)malloc(VIDEO_SCALE_AREA(s->dims)
               * sizeof(uint32_t))))
      return false;
   image_yuv_420_to_rgb32(s->rgb, w,
         p->planes[0], p->strides[0],
         p->planes[1], p->strides[1],
         p->planes[2], p->strides[2],
         p->chroma_step, w, h,
         (s->yuv & ~IMAGE_YUV_FLAG_VU) | (rgba ? IMAGE_YUV_FLAG_RGBA : 0));
   return gfx_surface_prepare(s, s->rgb, IMAGE_PIXFMT_8888, rgba, false,
         fmt);
}

/* The planes of a frame laid out as a planar slot is (gfx_surface_new) */
static void gfx_surface_planes_of(const gfx_surface_t *s,
      const void *frame, gfx_surface_planes_t *p)
{
   const uint8_t *y = (const uint8_t*)frame;
   unsigned w       = VIDEO_SCALE_W(s->dims);
   unsigned cw      = (w + 1) / 2;
   size_t   csz     = (size_t)cw * ((VIDEO_SCALE_H(s->dims) + 1) / 2);
   p->planes[0]     = y;
   p->strides[0]    = w;
   p->planes[1]     = y + VIDEO_SCALE_AREA(s->dims);
   if (s->pixfmt == IMAGE_PIXFMT_NV12)
   {
      p->planes[2]   = p->planes[1] + 1;
      p->strides[1]  = p->strides[2] = cw * 2;
      p->chroma_step = 2;
   }
   else
   {
      p->planes[2]   = p->planes[1] + csz;
      p->strides[1]  = p->strides[2] = cw;
      p->chroma_step = 1;
   }
}

#ifdef HAVE_THREADS
/* @p copied into @dst, laid out as a planar slot is */
static void gfx_surface_planes_copy(const gfx_surface_t *s,
      const gfx_surface_planes_t *p, void *dst)
{
   gfx_surface_planes_t d;
   unsigned w  = VIDEO_SCALE_W(s->dims);
   unsigned cw = (w + 1) / 2;
   unsigned ch = (VIDEO_SCALE_H(s->dims) + 1) / 2;
   unsigned x, y;
   gfx_surface_planes_of(s, dst, &d);
   for (y = 0; y < VIDEO_SCALE_H(s->dims); y++)
      memcpy((uint8_t*)d.planes[0] + (size_t)y * d.strides[0],
            p->planes[0] + (size_t)y * p->strides[0], w);
   for (y = 0; y < ch; y++)
   {
      const uint8_t *cb = p->planes[1] + (size_t)y * p->strides[1];
      const uint8_t *cr = p->planes[2] + (size_t)y * p->strides[2];
      uint8_t *ob       = (uint8_t*)d.planes[1] + (size_t)y * d.strides[1];
      uint8_t *oc       = (uint8_t*)d.planes[2] + (size_t)y * d.strides[2];
      if (p->chroma_step == 1 && d.chroma_step == 1)
      {
         memcpy(ob, cb, cw);
         memcpy(oc, cr, cw);
      }
      else if (p->chroma_step == 2 && d.chroma_step == 2 && cr == cb + 1)
         memcpy(ob, cb, (size_t)cw * 2);
      else
         for (x = 0; x < cw; x++)
         {
            ob[x * d.chroma_step] = cb[x * p->chroma_step];
            oc[x * d.chroma_step] = cr[x * p->chroma_step];
         }
   }
}
#endif

static void gfx_surface_count(enum gfx_surface_submit_result r)
{
   GFX_INSTR_INC(r == GFX_SURFACE_SUBMIT_QUEUED
         ? GFX_INSTR_SUBMIT_QUEUED
         : r == GFX_SURFACE_SUBMIT_DONE ? GFX_INSTR_SUBMIT_DONE
         : r == GFX_SURFACE_SUBMIT_DROPPED ? GFX_INSTR_SUBMIT_DROPPED
         : GFX_INSTR_SUBMIT_FAILED);
}

enum gfx_surface_submit_result gfx_surface_submit(gfx_surface_t *s,
      unsigned slot, bool rgba)
{
   enum gfx_surface_submit_result r;
   uint8_t fmt;

   if (!s || slot >= s->num_slots)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_FAILED);
      return GFX_SURFACE_SUBMIT_FAILED;
   }
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }

   if (GFX_SURFACE_IS_PLANAR(s))
   {
      gfx_surface_planes_t p;
      gfx_surface_planes_of(s, s->slots[slot], &p);
      r = gfx_surface_planar(s, &p, rgba, &fmt)
         ? gfx_surface_submit_img(s, slot, fmt)
         : GFX_SURFACE_SUBMIT_FAILED;
      gfx_surface_count(r);
      return r;
   }

   if (s->lend_refresh && !gfx_surface_slot_writable(s, slot))
   {
      gfx_surface_count(GFX_SURFACE_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }
   s->inflight_slot = slot;
   r = gfx_surface_prepare(s, s->slots[slot], s->pixfmt, rgba, true, &fmt)
      ? gfx_surface_submit_img(s, slot, fmt)
      : GFX_SURFACE_SUBMIT_FAILED;
   /* Taken in place (direct video): the slot's next frame can go
    * where the driver uploads from. */
   if (r == GFX_SURFACE_SUBMIT_DONE)
      gfx_surface_lend(s, slot);
   gfx_surface_count(r);
   return r;
}

static enum gfx_surface_submit_result gfx_surface_submit_pixels_slot(gfx_surface_t *s,
      const void *pixels, bool rgba, unsigned slot)
{
   enum gfx_surface_submit_result r;
   uint8_t fmt;
   bool narrow;

   if (!s || !pixels || !s->num_slots || slot >= s->num_slots)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_FAILED);
      return GFX_SURFACE_SUBMIT_FAILED;
   }
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }

   if (GFX_SURFACE_IS_PLANAR(s))
   {
      gfx_surface_planes_t p;
      gfx_surface_planes_of(s, pixels, &p);
      return gfx_surface_submit_planes(s, &p, rgba);
   }

   narrow = gfx_surface_must_narrow(s->pixfmt);

   /* The caller's buffer does not outlive this call for the video
    * thread's purposes, and is not the surface's to narrow; a slot is
    * both. Narrow on the way into it when required; otherwise copy. */
   /* With a slot lent, the driver's copy path may have no slot of its
    * own left, so the frame goes through its originating slot. */
   if (     narrow
         || s->lent
#ifdef HAVE_THREADS
         || video_driver_thread_wrapper_active()
#endif
      )
   {
      if (!gfx_surface_slot_writable(s, slot))
      {
         GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
         return GFX_SURFACE_SUBMIT_BUSY;
      }
      {
         unsigned y;
         size_t row = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(s->pixfmt);
         if (narrow)
         {
            /* Read the caller's cached pixels once and convert straight
             * into the slot, including a driver's padded upload loan. */
            if (s->pitch[slot] == row)
               image_texture_narrow_10bit_row(s->slots[slot],
                     (const uint32_t*)pixels,
                     (size_t)VIDEO_SCALE_W(s->dims) * VIDEO_SCALE_H(s->dims), rgba);
            else
               for (y = 0; y < VIDEO_SCALE_H(s->dims); y++)
                  image_texture_narrow_10bit_row(
                     (uint32_t*)((uint8_t*)s->slots[slot] + (size_t)y * s->pitch[slot]),
                     (const uint32_t*)pixels + (size_t)y * VIDEO_SCALE_W(s->dims),
                     VIDEO_SCALE_W(s->dims), rgba);
            s->inflight_slot = slot;
            r = gfx_surface_prepare(s, s->slots[slot], IMAGE_PIXFMT_8888,
                  rgba, true, &fmt)
               ? gfx_surface_submit_img(s, slot, fmt) : GFX_SURFACE_SUBMIT_FAILED;
            if (r == GFX_SURFACE_SUBMIT_DONE)
               gfx_surface_lend(s, slot);
            gfx_surface_count(r);
            return r;
         }
         GFX_INSTR_INC(GFX_INSTR_SUBMIT_COPY);
         if (s->pitch[slot] == row)
            memcpy(s->slots[slot], pixels, row * VIDEO_SCALE_H(s->dims));
         else
            for (y = 0; y < VIDEO_SCALE_H(s->dims); y++)
               memcpy((uint8_t*)s->slots[slot] + (size_t)y * s->pitch[slot],
                     (const uint8_t*)pixels + (size_t)y * row, row);
      }
      return gfx_surface_submit(s, slot, rgba);
   }

   r = gfx_surface_prepare(s, pixels, s->pixfmt, rgba, false, &fmt)
      ? gfx_surface_upload_sync(s, fmt)
      : GFX_SURFACE_SUBMIT_FAILED;
   gfx_surface_count(r);
   return r;
}

enum gfx_surface_submit_result gfx_surface_submit_pixels(gfx_surface_t *s,
      const void *pixels, bool rgba)
{
   return gfx_surface_submit_pixels_slot(s, pixels, rgba, 0);
}

enum gfx_surface_submit_result gfx_surface_submit_pixels_held(gfx_surface_t *s, unsigned slot,
      const void *pixels, bool rgba)
{
   enum gfx_surface_submit_result r;
   uint8_t fmt;
   if (!s || !pixels || !s->num_slots || slot >= s->num_slots)
      return GFX_SURFACE_SUBMIT_FAILED;
   if (s->inflight)
      return GFX_SURFACE_SUBMIT_BUSY;
   if (GFX_SURFACE_IS_PLANAR(s))
   {
      gfx_surface_planes_t p;
      gfx_surface_planes_of(s, pixels, &p);
      return gfx_surface_submit_planes_held(s, slot, &p, rgba);
   }
   if (s->lent || gfx_surface_must_narrow(s->pixfmt))
      return gfx_surface_submit_pixels_slot(s, pixels, rgba, slot);
   r = gfx_surface_prepare(s, pixels, s->pixfmt, rgba, false, &fmt)
      ? gfx_surface_submit_img(s, slot, fmt) : GFX_SURFACE_SUBMIT_FAILED;
   gfx_surface_count(r);
   return r;
}

void gfx_surface_set_yuv(gfx_surface_t *s, unsigned flags)
{
   if (s && GFX_SURFACE_IS_PLANAR(s))
      s->yuv = (uint8_t)(flags & (IMAGE_YUV_FLAG_VU
            | IMAGE_YUV_FLAG_FULL_RANGE | IMAGE_YUV_FLAG_BT709));
}

static enum gfx_surface_submit_result gfx_surface_submit_planes_internal(gfx_surface_t *s,
      const gfx_surface_planes_t *p, bool rgba, bool held, unsigned slot)
{
   enum gfx_surface_submit_result r;
   uint8_t fmt;

   if (!s || !GFX_SURFACE_IS_PLANAR(s) || !p
         || (held && slot >= (s->num_slots ? s->num_slots : 1)))
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_FAILED);
      return GFX_SURFACE_SUBMIT_FAILED;
   }
   /* The last converted frame is still on its way up */
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }
#ifdef HAVE_THREADS
   /* Without a lease the video thread needs its own planes. CPU
    * conversion already writes into the surface's owned buffer. */
   if (     !held && video_driver_thread_wrapper_active()
         && video_driver_supports_texture_format(TEXTURE_GPU_FORMAT_YUV420))
   {
      if (!gfx_surface_slot_writable(s, 0))
      {
         GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
         return GFX_SURFACE_SUBMIT_BUSY;
      }
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_COPY);
      gfx_surface_planes_copy(s, p, s->slots[0]);
      return gfx_surface_submit(s, 0, rgba);
   }
#else
   (void)held;
#endif
   r = gfx_surface_planar(s, p, rgba, &fmt)
      ? gfx_surface_submit_img(s, slot, fmt)
      : GFX_SURFACE_SUBMIT_FAILED;
   gfx_surface_count(r);
   return r;
}

enum gfx_surface_submit_result gfx_surface_submit_planes(gfx_surface_t *s,
      const gfx_surface_planes_t *p, bool rgba)
{
   return gfx_surface_submit_planes_internal(s, p, rgba, false, 0);
}

enum gfx_surface_submit_result gfx_surface_submit_planes_held(gfx_surface_t *s, unsigned slot,
      const gfx_surface_planes_t *p, bool rgba)
{
   return gfx_surface_submit_planes_internal(s, p, rgba, true, slot);
}

enum gfx_surface_submit_result gfx_surface_submit_external(gfx_surface_t *s,
      const gfx_surface_src_t *src,
      gfx_surface_release_t release, void *user)
{
   enum gfx_surface_submit_result r;
   uint8_t fmt;

   if (!s || !src || !src->pixels || s->num_slots)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_FAILED);
      return GFX_SURFACE_SUBMIT_FAILED;
   }
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }
   if (!gfx_surface_prepare(s, src->pixels, src->pixfmt, src->rgba, false,
            &fmt))
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_FAILED);
      return GFX_SURFACE_SUBMIT_FAILED;
   }

   s->release      = release;
   s->user         = user;
   s->payload      = src->payload;
   s->payload_free = src->payload_free;
   /* inflight_slot is meaningless without slots; release() gets 0
    * and the caller looks at the surface, not the slot. */
   r = gfx_surface_submit_img(s, 0, fmt);
   if (r != GFX_SURFACE_SUBMIT_QUEUED)
   {
      s->payload      = NULL;
      s->payload_free = NULL;
   }
   gfx_surface_count(r);
   return r;
}

enum gfx_surface_submit_result gfx_surface_submit_compressed(
      gfx_surface_t *s, struct texture_image *img,
      gfx_surface_release_t release, void *user)
{
   enum gfx_surface_submit_result r = GFX_SURFACE_SUBMIT_FAILED;
   uintptr_t tex                    = 0;

   if (     !s || s->num_slots || !img || !img->compressed
         || !video_driver_supports_texture_format(img->compressed->format))
   {
      gfx_surface_count(r);
      return r;
   }
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }
   s->release = release;
   s->user    = user;
   s->dims    = VIDEO_SCALE_PACK(img->width, img->height);
   s->fmt     = GFX_SURFACE_FMT_NONE;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      /* the payload stays the caller's until the completion */
      if (gfx_surface_post_compressed(s, img))
      {
         r = GFX_SURFACE_SUBMIT_QUEUED;
         gfx_surface_count(r);
         return r;
      }
   }
#endif
   if (video_driver_texture_load(img, s->filter, &tex) && tex)
   {
      if (s->handle)
         gfx_surface_unload(&s->handle);
      s->handle         = tex;
      s->texture_filter = s->filter;
      r                 = GFX_SURFACE_SUBMIT_DONE;
   }
   gfx_surface_count(r);
   return r;
}

void gfx_surface_free(gfx_surface_t *s)
{
   if (!s)
      return;
   GFX_INSTR_INC(GFX_INSTR_SURFACE_FREE);
#ifdef HAVE_RPNG
   /* Only the decoded pixels can still be in flight. The synchronous
    * decoder has returned all scratch storage before submission. */
   if (s->png_pool)
   {
      rpng_pool_release(s->png_pool);
      free(s->png_pool);
      s->png_pool = NULL;
   }
#endif
   if (s->inflight || s->decoding)
   {
      /* The video thread still reads the slot and, for a load, will
       * hand back a texture, or the task queue still decodes for it:
       * the completion unloads and frees. */
      s->dying = 1;
      return;
   }
   gfx_surface_unlend(s, false);
   gfx_surface_discard_pending(s);
   if (s->handle)
      gfx_surface_unload(&s->handle);
   /* Its producers are gone by now: a retired texture goes too */
   if (s->retired_handle)
      gfx_surface_unload(&s->retired_handle);
   gfx_surface_destroy(s);
}

enum gfx_surface_submit_result gfx_surface_submit_import(gfx_surface_t *s,
      const video_frame_import_t *frame)
{
   enum gfx_surface_submit_result r = GFX_SURFACE_SUBMIT_FAILED;
   enum video_texture_update u;

   if (!s || !s->imported || !frame || frame->dims != s->dims)
   {
      gfx_surface_count(r);
      return r;
   }
   if (s->inflight)
   {
      GFX_INSTR_INC(GFX_INSTR_SUBMIT_BUSY);
      return GFX_SURFACE_SUBMIT_BUSY;
   }
   s->import = *frame;
#ifdef HAVE_THREADS
   if (video_driver_thread_wrapper_active())
   {
      s->node.kind        = VIDEO_THREAD_ASYNC_IMPORT;
      s->node.img         = &s->import;
      s->node.handle      = s->handle;
      s->node.filter      = s->filter;
      s->node.done        = gfx_surface_done;
      s->node.user        = s;
      s->node.release     = NULL;
      s->node.dropped     = 0;
      s->node.made        = 0;
      s->node.lend        = 0;
      s->node.lend_padded = s->padded;
      s->node.lent_idx[0] = s->node.lent_idx[1] = -1;
      s->node.lent_mem[0] = s->node.lent_mem[1] = NULL;
      if (video_thread_async_post(&s->node))
      {
         s->inflight      = 1;
         s->inflight_slot = 0;
         r                = GFX_SURFACE_SUBMIT_QUEUED;
         gfx_surface_count(r);
         return r;
      }
   }
#endif
   u = video_driver_texture_import(&s->handle, &s->import, s->filter);
   r = (u == VIDEO_TEXTURE_UPDATE_DONE) ? GFX_SURFACE_SUBMIT_DONE
     : (u == VIDEO_TEXTURE_UPDATE_DROPPED) ? GFX_SURFACE_SUBMIT_DROPPED
     : GFX_SURFACE_SUBMIT_FAILED;
   gfx_surface_count(r);
   return r;
}

static bool gfx_surface_submit_image_internal(gfx_surface_t *s,
      struct texture_image *img, bool borrow_now)
{
   bool ok;
   uintptr_t tex = 0;

   if (!img)
      return false;
   if (     !s || !img->width || !img->height
         || (!img->pixels && !img->compressed))
   {
      if (!borrow_now)
         gfx_surface_image_free(img);
      return false;
   }
   if (s->inflight)
   {
      if (borrow_now)
         return false;
      gfx_surface_discard_pending(s);
      s->next_img = img;
      return true;
   }
   /* Another size is another texture: no update in place */
   if (s->dims != VIDEO_SCALE_PACK(img->width, img->height))
      s->fmt = GFX_SURFACE_FMT_NONE;
   s->dims = VIDEO_SCALE_PACK(img->width, img->height);

   /* Fitted here, where the image is ours to rewrite */
   if (!video_driver_texture_fit(img))
   {
      if (!borrow_now)
         gfx_surface_image_free(img);
      return false;
   }

#ifdef HAVE_THREADS
   /* A payload the driver samples: posted, the image the surface's
    * until the completion */
   if (     !borrow_now && img->compressed && !img->pixels
         && video_driver_thread_wrapper_active()
         && task_is_on_main_thread()
         && video_driver_supports_texture_format(img->compressed->format))
   {
      s->payload      = img;
      s->payload_free = gfx_surface_image_free;
      if (gfx_surface_post_compressed(s, img))
         return true;
      s->payload      = NULL;
      s->payload_free = NULL;
   }
   if (     !borrow_now && img->pixels && !img->compressed
         && VIDEO_SCALE_FITS(img->width, img->height)
         && video_driver_thread_wrapper_active()
         && task_is_on_main_thread())
   {
      gfx_surface_src_t src;
      enum gfx_surface_submit_result r;
      src.pixels       = img->pixels;
      src.payload      = img;
      src.payload_free = gfx_surface_image_free;
      src.pixfmt       = img->fp16  ? IMAGE_PIXFMT_FP16
                       : img->pix10 ? IMAGE_PIXFMT_2101010
                                    : IMAGE_PIXFMT_8888;
      src.rgba         = img->supports_rgba;
      r                = gfx_surface_submit_external(s, &src,
            s->release, s->user);
      if (r == GFX_SURFACE_SUBMIT_QUEUED)
         return true;
      if (r == GFX_SURFACE_SUBMIT_DONE)
      {
         gfx_surface_image_free(img);
         return true;
      }
      /* Refused: the plain load takes it */
   }
#endif
   ok = video_driver_texture_load(img, s->filter, &tex);
   if (!borrow_now)
      gfx_surface_image_free(img);
   if (!ok || !tex)
      return false;
   if (s->handle)
      gfx_surface_unload(&s->handle);
   s->handle = tex;
   s->texture_filter = s->filter;
   /* A plain load's texture is not one an in-place update knows */
   s->fmt    = GFX_SURFACE_FMT_NONE;
   return true;
}


bool gfx_surface_submit_image(gfx_surface_t *s, struct texture_image *img)
{
   return gfx_surface_submit_image_internal(s, img, false);
}

bool gfx_surface_submit_image_now(gfx_surface_t *s, struct texture_image *img)
{
   bool ok = gfx_surface_submit_image_now_borrowed(s, img);
   if (img)
      gfx_surface_image_free(img);
   return ok;
}

bool gfx_surface_submit_image_now_borrowed(gfx_surface_t *s, struct texture_image *img)
{
   return gfx_surface_submit_image_internal(s, img, true);
}

gfx_surface_t *gfx_surface_still(gfx_surface_t **slot,
      enum texture_filter_type filter)
{
   if (!*slot)
      *slot = gfx_surface_new_still(filter);
   else if ((*slot)->filter != filter)
      (*slot)->filter = filter;
   return *slot;
}

void gfx_surface_image_request(image_texture_request_t *req,
      bool rgba, unsigned flags)
{
   gfx_surface_requirements_t want;
   uint32_t formats = gfx_surface_query_requirements(0, &want)
      ? want.formats : IMAGE_PIXFMT_8888;
   req->rgba            = rgba;
   req->want_10bit      = (formats & IMAGE_PIXFMT_2101010) ? true : false;
   req->want_fp16       = (flags & GFX_SURFACE_REQ_HDR)
      && (formats & IMAGE_PIXFMT_FP16);
   req->want_compressed = (flags & GFX_SURFACE_REQ_COMPRESSED) ? true : false;
   req->jpeg_thumbnail  = false;
}

#ifdef HAVE_RPNG
/* The surface lives through its upload completion even on teardown.
 * A retired surface has already dropped its pool, so just free then. */
static void gfx_surface_return_png(void *payload)
{
   gfx_surface_t *s = (gfx_surface_t*)payload;
   rpng_pool_recycle_output(s->png_pool, s->img.pixels);
   s->img.pixels = NULL;
}

static bool gfx_surface_upload_png(gfx_surface_t *s,
      struct texture_image *img, size_t bytes)
{
   s->png_pool->output_bytes = bytes;
   s->img.pixels = img->pixels;
   if (gfx_surface_submit_image_borrowed(s, img, s, gfx_surface_return_png))
      return true;
   gfx_surface_return_png(s);
   return false;
}
#endif

bool gfx_surface_submit_buffer(gfx_surface_t *s,
      enum image_type_enum type, const void *buf, size_t len,
      bool supports_rgba)
{
   image_texture_request_t req;
   struct texture_image img = {0};
   if (!s || !buf || !len)
      return false;
   gfx_surface_image_request(&req, supports_rgba, GFX_SURFACE_REQ_COMPRESSED);
#ifdef HAVE_RBMP
   if (type == IMAGE_TYPE_BMP && (s->handle || s->inflight)
         && !s->num_slots && !GFX_SURFACE_IS_PLANAR(s))
   {
      size_t bytes;
      if (!s->bmp)
         s->bmp = rbmp_alloc();
      img.supports_rgba = req.rgba;
      if (!rbmp_decode_buffer(s->bmp, buf, len, &img.width, &img.height, req.rgba))
         return false;
      img.pixels = rbmp_take_output(s->bmp, &bytes);
      if (!s->inflight)
         return gfx_surface_upload_bmp(s, &img, bytes);
      gfx_surface_queue_still(s, &img, type, bytes);
      return true;
   }
#endif
#ifdef HAVE_RPNG
   /* A second upload is evidence of a stream of stills. Avoid keeping
    * a decoder for a one-off upload. A pool never owns queued pixels. */
   if (type == IMAGE_TYPE_PNG && (s->handle || s->inflight) && !s->png_pool)
      s->png_pool = (struct rpng_pool*)calloc(1, sizeof(*s->png_pool));
   if (type == IMAGE_TYPE_PNG && s->png_pool)
   {
      /* Scratch is idle as soon as decode returns. Preserve the active
       * allocation size even if the new decode fails or detects JPEG. */
      size_t active = s->png_pool->output_bytes;
      size_t bytes;
      bool ok;
      s->png_pool->output_bytes = 0;
      ok = image_texture_load_buffer_sink_pooled(s->png_pool, NULL, NULL,
            &img, type, buf, len, &req, NULL, NULL, NULL, 0, NULL);
      bytes = s->png_pool->output_bytes;
      s->png_pool->output_bytes = active;
      if (!ok)
         return false;
      if (bytes && img.pixels && !img.compressed && !img.planar)
      {
         if (!s->inflight)
            return gfx_surface_upload_png(s, &img, bytes);
         if (!s->num_slots && !GFX_SURFACE_IS_PLANAR(s))
         {
            gfx_surface_queue_still(s, &img, type, bytes);
            return true;
         }
      }
   }
   else
#endif
   if (!image_texture_load_buffer_request(&img, type, buf, len, &req,
            NULL, NULL))
      return false;
   if (gfx_surface_take_image(s, &img))
      return true;
   image_texture_free(&img);
   return false;
}

bool gfx_surface_take_coverage(gfx_surface_t *s, struct texture_image *img)
{
   if (!s || !img || !img->pixels || !img->width || !img->height)
      return false;
#ifdef HAVE_THREADS
   if (!s->handle && !s->inflight && !s->num_slots
         && video_driver_thread_wrapper_active() && task_is_on_main_thread())
   {
      s->img          = *img;
      s->dims         = VIDEO_SCALE_PACK(img->width, img->height);
      s->payload      = img->pixels;
      s->payload_free = free;
      if (gfx_surface_post_still_load(s, VIDEO_THREAD_ASYNC_COVERAGE))
      {
         img->pixels = NULL;
         return true;
      }
      s->payload      = NULL;
      s->payload_free = NULL;
      s->img.pixels   = NULL;
   }
#endif
   gfx_menu_mask_expand(img);
   s->menu_mask = 1;
   return gfx_surface_take_image(s, img);
}

bool gfx_surface_take_image(gfx_surface_t *s, struct texture_image *img)
{
   struct texture_image *own;
   if (!s || !img)
      return false;
   /* A plain upload only retains the pixels. Fit narrows in place,
    * so the completion can free them without a heap descriptor.
    * While busy, keep the next still separate from the driver's image. */
   if (img->pixels && !img->compressed && !img->planar
         && (!s->inflight || (!s->num_slots && !GFX_SURFACE_IS_PLANAR(s))))
   {
      bool ok;
      if (s->inflight && img->width && img->height)
      {
         gfx_surface_queue_still(s, img, IMAGE_TYPE_NONE, 0);
         img->pixels = NULL;
         return true;
      }
      ok = gfx_surface_submit_image_borrowed(s, img, img->pixels, free);
      if (!ok)
         free(img->pixels);
      img->pixels = NULL;
      return ok;
   }
   if (!(own = (struct texture_image*)malloc(sizeof(*own))))
      return false;
   *own            = *img;
   img->pixels     = NULL;
   img->compressed = NULL;
   own->planar     = NULL;
   return gfx_surface_submit_image(s, own);
}

bool gfx_surface_submit_image_borrowed(gfx_surface_t *s,
      struct texture_image *img, void *payload,
      gfx_surface_payload_free_t payload_free)
{
   bool ok;
   bool threaded = false;
   uintptr_t tex = 0;

   if (     !s || !img || !img->width || !img->height
         || !img->pixels || img->compressed || img->planar
         || s->inflight)
      return false;
   /* Another size is another texture: no update in place */
   if (s->dims != VIDEO_SCALE_PACK(img->width, img->height))
      s->fmt = GFX_SURFACE_FMT_NONE;
   s->dims = VIDEO_SCALE_PACK(img->width, img->height);

   if (!video_driver_texture_fit(img))
      return false;

#ifdef HAVE_THREADS
   threaded = video_driver_thread_wrapper_active();
   if (threaded && !task_is_on_main_thread())
      goto plain_load;
#endif
   /* Direct stills can use the same format, size and filter checks
    * as queued uploads when the driver supports texture updates. */
   if (!s->num_slots && (threaded || s->can_update)
         && VIDEO_SCALE_FITS(img->width, img->height))
   {
      gfx_surface_src_t src;
      enum gfx_surface_submit_result r;
      src.pixels       = img->pixels;
      src.payload      = payload;
      src.payload_free = payload_free;
      src.pixfmt       = img->fp16  ? IMAGE_PIXFMT_FP16
                       : img->pix10 ? IMAGE_PIXFMT_2101010
                                    : IMAGE_PIXFMT_8888;
      src.rgba         = img->supports_rgba;
      r                = gfx_surface_submit_external(s, &src,
            s->release, s->user);
      if (r == GFX_SURFACE_SUBMIT_QUEUED)
         return true;
      if (r == GFX_SURFACE_SUBMIT_DONE)
      {
         if (payload_free)
            payload_free(payload);
         return true;
      }
      /* Direct submission already tried a replacement load. */
      if (!threaded)
         return false;
   }
#ifdef HAVE_THREADS
plain_load:
#endif
   ok = video_driver_texture_load(img, s->filter, &tex);
   if (!ok || !tex)
      return false;
   if (payload_free)
      payload_free(payload);
   if (s->handle)
      gfx_surface_unload(&s->handle);
   s->handle = tex;
   s->texture_filter = s->filter;
   /* A plain load's texture is not one an in-place update knows */
   s->fmt    = GFX_SURFACE_FMT_NONE;
   return true;
}

bool gfx_surface_submit_file(gfx_surface_t *s, const char *path,
      bool supports_rgba)
{
   image_texture_request_t req;
   struct texture_image img = {0};
   if (!s || !path || !*path)
      return false;
   gfx_surface_image_request(&req, supports_rgba, GFX_SURFACE_REQ_COMPRESSED);
   if (!image_texture_load_request(&img, path, &req, NULL, NULL))
      return false;
   if (gfx_surface_take_image(s, &img))
      return true;
   image_texture_free(&img);
   return false;
}

/* At most this many decodes in hand before they go up, whatever
 * the set's size: a theme's icons are small, but there are many */
#define GFX_SURFACE_DECODE_BATCH 32

#ifdef HAVE_THREADS
typedef struct
{
   gfx_surface_t *const *slots;
   struct texture_image *imgs;
   unsigned count;
   unsigned done;
   gfx_surface_load_set_t load_set;
} gfx_surface_upload_batch_t;

static uintptr_t gfx_surface_upload_batch(void *data)
{
   gfx_surface_upload_batch_t *batch = (gfx_surface_upload_batch_t*)data;
   unsigned i, done = 0;
   for (i = 0; i < batch->count; )
   {
      unsigned end = batch->count;
      if (batch->load_set)
      {
         uintptr_t ids[8];
         enum texture_filter_type filter = batch->slots[i]->filter;
         /* Keep differently sized sprites (e.g. the archive zipper)
          * from forcing ordinary uploads for adjacent matching masks. */
         end = i + 1;
         while (end < batch->count && end - i < ARRAY_SIZE(ids)
               && batch->slots[end]->filter == filter
               && batch->imgs[end].width == batch->imgs[i].width
               && batch->imgs[end].height == batch->imgs[i].height)
            end++;
         /* A single newly visible menu icon can still use a compact
          * coverage texture. Keep isolated outliers in mixed sets on
          * the ordinary path. */
         if ((batch->count == 1 || end - i > 1)
               && batch->load_set(batch->imgs + i, end - i, filter, ids))
         {
            unsigned first = i;
            done += end - i;
            for (; i < end; i++)
            {
               gfx_surface_t *s = batch->slots[i];
               s->handle         = ids[i - first];
               s->texture_filter = filter;
               s->dims           = VIDEO_SCALE_PACK(batch->imgs[i].width, batch->imgs[i].height);
               s->fmt            = GFX_SURFACE_FMT_NONE;
            }
            continue;
         }
      }
      for (; i < end; i++)
         if (gfx_surface_submit_image_now_borrowed(batch->slots[i], &batch->imgs[i]))
            done++;
   }
   return done;
}

static void gfx_surface_upload_on_caller(void *data)
{
   gfx_surface_upload_batch_t *batch = (gfx_surface_upload_batch_t*)data;
   batch->done = (unsigned)video_thread_run_blocking(
         gfx_surface_upload_batch, batch);
}

unsigned gfx_surface_submit_stills_now(gfx_surface_t *const *slots,
      struct texture_image *imgs, unsigned count, gfx_surface_load_set_t load_set)
{
   gfx_surface_upload_batch_t batch;
   unsigned i;
   if (!slots || !imgs || !count)
      return 0;
   for (i = 0; i < count; i++)
      if (!slots[i] || slots[i]->handle || slots[i]->inflight || slots[i]->num_slots)
         return 0;
   batch.load_set = load_set;
   batch.slots = slots;
   batch.imgs  = imgs;
   batch.count = count;
   gfx_surface_upload_on_caller(&batch);
   return batch.done;
}
#endif

static unsigned gfx_surface_submit_files_internal(gfx_surface_t *const *slots,
      const char *const *paths, unsigned n, bool supports_rgba, bool immediate,
      void (*work)(void*), void *arg)
{
   struct texture_image imgs[GFX_SURFACE_DECODE_BATCH];
   image_texture_request_t req;
   unsigned done = 0, first;

   if (!slots || !paths)
      return 0;

   gfx_surface_image_request(&req, supports_rgba, GFX_SURFACE_REQ_COMPRESSED);

   for (first = 0; first < n; first += GFX_SURFACE_DECODE_BATCH)
   {
      unsigned i;
      unsigned count = n - first;
      if (count > GFX_SURFACE_DECODE_BATCH)
         count = GFX_SURFACE_DECODE_BATCH;

#ifdef HAVE_THREADS
      /* A fresh theme needs all handles before the first draw. Borrow
       * this decode batch for blocking video commands, then release
       * its images here. Replacements retain the caller's retirement
       * path for handles that earlier frames may still reference. */
      if (immediate && count > 1 && video_driver_thread_wrapper_active())
      {
         for (i = 0; i < count; i++)
         {
            gfx_surface_t *slot = slots[first + i];
            if (slot && (slot->handle || slot->inflight))
               break;
         }
         if (i == count)
         {
            gfx_surface_upload_batch_t batch;
            batch.load_set = NULL;
            batch.slots = slots + first;
            batch.imgs  = imgs;
            batch.count = count;
#if defined(_WIN32) && !defined(_XBOX)
            /* Start the video thread on eight ready icons while the
             * decode workers fill the rest of the same bounded batch.
             * Both uploads are synchronous and preserve slot order. */
            if (!work && count >= 16)
            {
               const unsigned head = 8;
               batch.count = head;
               image_texture_load_set_split(paths + first, imgs, count, &req, head,
                     gfx_surface_upload_on_caller, &batch);
               done += batch.done;
               batch.slots += head;
               batch.imgs  += head;
               batch.count  = count - head;
            }
            else
#endif
               image_texture_load_set_split(paths + first, imgs, count,
                     &req, 0, work, arg);
            work = NULL;
            gfx_surface_upload_on_caller(&batch);
            done += batch.done;
            for (i = 0; i < count; i++)
               image_texture_free(&imgs[i]);
            continue;
         }
      }
#endif
      image_texture_load_set_split(paths + first, imgs, count, &req, 0, work, arg);
      work = NULL;
      /* Up, in order, on this thread */
      for (i = 0; i < count; i++)
      {
         struct texture_image *img = &imgs[i];
         if (!img->pixels && !img->compressed)
            continue;
         if (immediate
               ? gfx_surface_submit_image_now_borrowed(slots[first + i], img)
               : gfx_surface_take_image(slots[first + i], img))
            done++;
         if (img->pixels || img->compressed)
            image_texture_free(img);
      }
   }
   return done;
}

unsigned gfx_surface_submit_files(gfx_surface_t *const *slots,
      const char *const *paths, unsigned n, bool supports_rgba)
{
   return gfx_surface_submit_files_internal(slots, paths, n, supports_rgba,
         false, NULL, NULL);
}

bool gfx_surface_submit_file_now(gfx_surface_t *slot, const char *path,
      bool supports_rgba)
{
   return slot && path && *path
         && gfx_surface_submit_files_internal(&slot, &path, 1, supports_rgba,
               true, NULL, NULL);
}

static unsigned gfx_surface_submit_named_internal(gfx_surface_t **slots, unsigned n,
      enum texture_filter_type filter, gfx_surface_path_t path, void *ud,
      bool supports_rgba, bool immediate,
      void (*work)(void*), void *arg)
{
   const char *paths[GFX_SURFACE_DECODE_BATCH];
   unsigned capacity = n < GFX_SURFACE_DECODE_BATCH
         ? n : GFX_SURFACE_DECODE_BATCH;
   /* Pack completed paths together. Always leave a full path for the
    * next callback, submitting early if a long prefix fills the arena. */
   size_t bytes = PATH_MAX_LENGTH + (size_t)(capacity ? capacity - 1 : 0)
         * (PATH_MAX_LENGTH < 256 ? PATH_MAX_LENGTH : 256);
   unsigned first = 0, done = 0;
   char *buf;

   if (!slots || !n || !(buf = (char*)malloc(bytes)))
   {
      if (work)
         work(arg);
      return 0;
   }

   /* The decode workers have joined by the time submit_files returns.
    * Only the current batch needs path storage, even for large themes. */
   while (first < n)
   {
      size_t used = 0;
      unsigned count = 0;
      while (count < capacity && count < n - first && bytes - used >= PATH_MAX_LENGTH)
      {
         char *at = buf + used;
         gfx_surface_still(&slots[first + count], filter);
         *at = '\0';
         path(first + count, ud, at, PATH_MAX_LENGTH);
         at[PATH_MAX_LENGTH - 1] = '\0';
         paths[count++] = at;
         used += strlen(at) + 1;
      }
      done += gfx_surface_submit_files_internal(slots + first, paths, count,
            supports_rgba, immediate, work, arg);
      work = NULL;
      first += count;
   }
   free(buf);
   return done;
}

unsigned gfx_surface_submit_named(gfx_surface_t **slots, unsigned n,
      enum texture_filter_type filter, gfx_surface_path_t path, void *ud,
      bool supports_rgba)
{
   return gfx_surface_submit_named_internal(slots, n, filter, path, ud,
         supports_rgba, false, NULL, NULL);
}

unsigned gfx_surface_submit_named_now(gfx_surface_t **slots, unsigned n,
      enum texture_filter_type filter, gfx_surface_path_t path, void *ud,
      bool supports_rgba)
{
   return gfx_surface_submit_named_internal(slots, n, filter, path, ud,
         supports_rgba, true, NULL, NULL);
}

unsigned gfx_surface_submit_named_with_work(gfx_surface_t **slots,
      unsigned n, enum texture_filter_type filter, gfx_surface_path_t path,
      void *ud, bool supports_rgba, void (*work)(void*), void *arg)
{
   return gfx_surface_submit_named_internal(slots, n, filter, path, ud,
         supports_rgba, false, work, arg);
}

unsigned gfx_surface_submit_named_now_with_work(gfx_surface_t **slots,
      unsigned n, enum texture_filter_type filter, gfx_surface_path_t path,
      void *ud, bool supports_rgba, void (*work)(void*), void *arg)
{
   return gfx_surface_submit_named_internal(slots, n, filter, path, ud,
         supports_rgba, true, work, arg);
}

/* Main thread, the decode done */
static void gfx_surface_decoded(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   struct texture_image *img = (struct texture_image*)task_data;
   gfx_surface_decode_t *d   = (gfx_surface_decode_t*)user_data;
   gfx_surface_t *s;
   bool stale;
   (void)task;
   (void)error;

   if (!d)
   {
      if (img)
         gfx_surface_image_free(img);
      return;
   }
   s     = d->s;
   stale = d->gen != s->decode_gen;
   free(d);
   if (s->decoding)
      s->decoding--;

   if (s->dying)
   {
      if (img)
         gfx_surface_image_free(img);
      if (!s->decoding && !s->inflight)
      {
         gfx_surface_unlend(s, false);
         gfx_surface_discard_pending(s);
         if (s->handle)
            gfx_surface_unload(&s->handle);
         if (s->retired_handle)
            gfx_surface_unload(&s->retired_handle);
         gfx_surface_destroy(s);
      }
      return;
   }
   if (stale || !img)
   {
      if (img)
         gfx_surface_image_free(img);
      return;
   }
   gfx_surface_submit_image(s, img);
}

bool gfx_surface_submit_path(gfx_surface_t *s, const char *path,
      bool supports_rgba)
{
   return gfx_surface_submit_path_capped(s, path, supports_rgba, 0);
}

bool gfx_surface_submit_path_capped(gfx_surface_t *s, const char *path,
      bool supports_rgba, unsigned cap)
{
   gfx_surface_decode_t *d;

   if (!s || !path || !*path || s->decoding == 0xff)
      return false;
   if (!(d = (gfx_surface_decode_t*)malloc(sizeof(*d))))
      return false;
   d->s   = s;
   d->gen = ++s->decode_gen;
   s->decoding++;
   if (!task_push_image_load(path, supports_rgba, 0, cap,
            gfx_surface_decoded, d))
   {
      s->decoding--;
      free(d);
      return false;
   }
   return true;
}

uint32_t *gfx_surface_slot_begin(gfx_surface_t *s, unsigned slot)
{
   if (!s || slot >= s->num_slots)
      return NULL;
   s->writing |= (uint8_t)(1u << slot);
   s->producer_mem[slot] = s->slots[slot];
   s->producer_pitch[slot] = s->pitch[slot];
   return s->slots[slot];
}

void gfx_surface_slot_end(gfx_surface_t *s, unsigned slot)
{
   if (!s || slot >= s->num_slots)
      return;
   if (s->producer_mem[slot] && s->producer_mem[slot] != s->slots[slot]
         && !GFX_SURFACE_IS_PLANAR(s))
   {
      unsigned y;
      size_t row = (size_t)VIDEO_SCALE_W(s->dims) * IMAGE_PIXFMT_BPP(s->pixfmt);
      for (y = 0; y < VIDEO_SCALE_H(s->dims); y++)
         memcpy((uint8_t*)s->slots[slot] + (size_t)y * s->pitch[slot],
               (const uint8_t*)s->producer_mem[slot]
               + (size_t)y * s->producer_pitch[slot], row);
   }
   s->producer_mem[slot] = NULL;
   s->writing &= (uint8_t)~(1u << slot);
   if (!s->writing && s->retired_handle)
      gfx_surface_unload(&s->retired_handle);
}

bool gfx_surface_slot_writable(gfx_surface_t *s, unsigned slot)
{
   uint32_t *other;
   size_t pitch;
   if (!s || slot >= s->num_slots || !(s->lent & (1u << slot)))
      return true;
   if (s->lend_refresh && ((s->writing & (1u << slot))
            || (s->inflight && s->inflight_slot == slot)))
      return false;
   if (s->num_slots >= 2)
      return gfx_surface_lend_ready(s, slot);
   if (gfx_surface_lend_ready(s, s->lent_cur))
      return true;
   if (!gfx_surface_lend_ready(s, s->lent_cur ^ 1u))
      return false;
   if (!s->lent)
      return true;
   /* The other borrowed buffer is free: write that one next. */
   other         = s->lent_spare;
   s->lent_spare = s->slots[0];
   s->slots[0]   = other;
   pitch = s->pitch[0];
   s->pitch[0] = s->lent_spare_pitch;
   s->lent_spare_pitch = pitch;
   s->lent_cur  ^= 1u;
   return true;
}

bool gfx_surface_free_adopt_payload(gfx_surface_t *s, void *payload,
      gfx_surface_payload_free_t payload_free)
{
   if (     s && s->inflight && !s->num_slots && payload && payload_free
         && !s->payload_free)
   {
      GFX_INSTR_INC(GFX_INSTR_SURFACE_FREE);
      s->payload      = payload;
      s->payload_free = payload_free;
      s->dying        = 1;
      return true;
   }
   gfx_surface_free(s);
   return false;
}

bool gfx_surface_free_adopt(gfx_surface_t *s, void *pixels)
{
   return gfx_surface_free_adopt_payload(s, pixels, free);
}
#endif

#if !defined(GFX_SURFACE_ONLY) || defined(GFX_SURFACE_WITH_PLAYER)
static void gfx_surface_scaled_size(unsigned w, unsigned h, unsigned cap,
      unsigned *dw, unsigned *dh)
{
   *dw = w;
   *dh = h;
   if (cap && (w > cap || h > cap))
   {
      unsigned longest = w > h ? w : h;
      *dw = (unsigned)(((uint64_t)w * cap + longest / 2) / longest);
      *dh = (unsigned)(((uint64_t)h * cap + longest / 2) / longest);
      if (!*dw) *dw = 1;
      if (!*dh) *dh = 1;
   }
}

/* An animation's frames are linear scRGB half floats where the source
 * is HDR and the driver offers such a texture (only while the output
 * is HDR); the decoded planes, packed I420, where the source is 8-bit
 * 4:2:0 SDR and the driver converts planes itself, so neither the
 * decode nor the upload pays for RGB; 8888 everywhere else - a driver
 * without the planar path keeps the decoder's SIMD conversion. */
static int gfx_surface_player_start(void *user, unsigned width,
      unsigned height, unsigned num_slots)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_requirements_t req;
   bool have_req   = gfx_surface_query_requirements(0, &req);
   uint32_t pixfmt = IMAGE_PIXFMT_8888;
   gfx_surface_t *s;

   if (!VIDEO_SCALE_FITS(width, height) || !num_slots)
      return -1;
   if (     have_req && (req.formats & IMAGE_PIXFMT_FP16)
         && image_transfer_anim_stream_is_hdr(gsp->stream, gsp->type))
      pixfmt = IMAGE_PIXFMT_FP16;
   else if (have_req && (req.formats & IMAGE_PIXFMT_I420)
         && image_transfer_anim_stream_can_planar(gsp->stream, gsp->type))
      pixfmt = IMAGE_PIXFMT_I420;
   /* Drawn no larger than the cap: the frame's planes into the
    * player's own buffers, made the drawn size in present - into
    * pixels on a driver that takes no planes (the conversion, the slot
    * and the upload all that size, not the frame's), into planes that
    * size on one that converts them itself (a quarter of a 4K frame's
    * upload at 1080p, and of its texture) */
   if (     (pixfmt == IMAGE_PIXFMT_8888 || pixfmt == IMAGE_PIXFMT_I420)
         && gsp->downscale_cap
         && num_slots && num_slots <= 2
         && (width > gsp->downscale_cap || height > gsp->downscale_cap)
         && image_transfer_anim_stream_can_planar(gsp->stream, gsp->type))
   {
      unsigned dw = gsp->downscale_cap, dh = gsp->downscale_cap, i;
      size_t   sz = IMAGE_PIXFMT_FRAME_SIZE(IMAGE_PIXFMT_I420, width,
            height);
      gfx_surface_scaled_size(width, height, gsp->downscale_cap, &dw, &dh);
      for (i = 0; i < num_slots; i++)
      {
         free(gsp->downscale_yuv[i]);
         if (!(gsp->downscale_yuv[i] = (uint8_t*)malloc(sz)))
            break;
      }
      free(gsp->downscale_out_planes);
      gsp->downscale_out_planes = pixfmt == IMAGE_PIXFMT_8888
         ? (uint8_t*)malloc(IMAGE_YUV_SCALE_SCRATCH(dw, dh)) : NULL;
      if (     i == num_slots
            && (gsp->downscale_out_planes || pixfmt == IMAGE_PIXFMT_I420)
            && (s = gsp->cb.surface(gsp->cb.user,
                  VIDEO_SCALE_PACK(dw, dh), num_slots, pixfmt)))
      {
         s->padded     = 1;
         gsp->rgba     = have_req && req.rgba;
         gsp->threaded = num_slots > 1;
         gsp->downscale_src_dims = VIDEO_SCALE_PACK(width, height);
         /* The decoder's own planes are read where they lie, in
          * present: not packed into yuv[] first, which only a decoder
          * that cannot keep them for the worker still does.  The made
          * frame is the slot's, so nothing of the decoder's is read
          * past present. */
         return (gsp->rgba ? VIDEO_PLAYER_RGBA : 0) | VIDEO_PLAYER_I420
              | VIDEO_PLAYER_BORROW_PLANES | VIDEO_PLAYER_BORROW_STRIDED;
      }
      for (i = 0; i < 2; i++)
      {
         free(gsp->downscale_yuv[i]);
         gsp->downscale_yuv[i] = NULL;
      }
      free(gsp->downscale_out_planes);
      gsp->downscale_out_planes = NULL;
      /* at its own size, as without the cap */
   }
   gsp->downscale_src_dims = 0;
   if (!(s = gsp->cb.surface(gsp->cb.user,
         VIDEO_SCALE_PACK(width, height), num_slots, pixfmt)))
      return -1;
   s->padded     = 1;
   gsp->rgba     = have_req && req.rgba;
   gsp->threaded = num_slots > 1;
   return (gsp->hold_canvas && num_slots == 1 ? VIDEO_PLAYER_HOLD_CANVAS : 0)
        | (gsp->hold_canvas && num_slots > 1 && !s->lent ? VIDEO_PLAYER_BORROW_PIXELS : 0)
        | (gsp->rgba ? VIDEO_PLAYER_RGBA : 0)
        | (s->pixfmt == IMAGE_PIXFMT_FP16 ? VIDEO_PLAYER_FP16 : 0)
        | (s->pixfmt == IMAGE_PIXFMT_I420 ? VIDEO_PLAYER_I420 : 0)
        | (s->pixfmt == IMAGE_PIXFMT_I420
              && (gsp->hold_canvas || (num_slots == 1
                    && !video_driver_thread_wrapper_active()))
              ? VIDEO_PLAYER_BORROW_PLANES
                 | (have_req && req.planar_strided ? VIDEO_PLAYER_BORROW_STRIDED : 0)
              : 0);
}

/* On the worker a slot is taken until its job settles, so the memory
 * stays even if the texture behind it is replaced, and a lent slot the
 * GPU still reads is not handed out. On the polling thread the one
 * slot is written only once the last frame is off to the video thread. */
/* Frames on the GPU: an imported surface, converted by the driver. */
static int gfx_surface_player_start_hw(void *user, unsigned width,
      unsigned height, unsigned jobs)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_t *s;
   gfx_surface_requirements_t req;
   gsp->hw_output_pixfmt = IMAGE_PIXFMT_8888;
   if (     gfx_surface_query_requirements(0, &req)
         && (req.formats & IMAGE_PIXFMT_FP16)
         && image_transfer_anim_stream_is_hdr(gsp->stream, gsp->type))
      gsp->hw_output_pixfmt = IMAGE_PIXFMT_FP16;
   if (!VIDEO_SCALE_FITS(width, height))
      return VIDEO_PLAYER_HW_REFUSED;
   if (!(s = gsp->cb.surface(gsp->cb.user,
               VIDEO_SCALE_PACK(width, height), 0, IMAGE_PIXFMT_NV12)))
      return -1;
   if (!s->imported)
      return VIDEO_PLAYER_HW_REFUSED;
   gsp->hw_confirmed = false;
   gsp->threaded = jobs > 1;
   return 0;
}

/* A GPU frame to the driver. One not taken is the player's to give
 * back, but on the worker it is offered again, as a slot's frame is;
 * one decoded in line that the driver dropped is passed over here. */
static enum video_player_present gfx_surface_player_present_hw(
      gfx_surface_player_t *gsp, gfx_surface_t *s,
      const video_player_frame_t *fr)
{
   video_frame_import_t imp;
   const video_hw_frame_t *hw = fr->hw;

   uint32_t pixfmt = hw->pixfmt ? hw->pixfmt : IMAGE_PIXFMT_NV12;
   if (pixfmt != IMAGE_PIXFMT_NV12 && pixfmt != IMAGE_PIXFMT_P010
         && pixfmt != IMAGE_PIXFMT_YUV8_FP16 && pixfmt != IMAGE_PIXFMT_YUV10_FP16)
      return VIDEO_PLAYER_PRESENT_FAILED;

   memset(&imp, 0, sizeof(imp));
   imp.image      = hw->image;
   imp.plane_views[0] = hw->plane_views[0];
   imp.plane_views[1] = hw->plane_views[1];
   imp.wait       = hw->wait;
   imp.wait_value = hw->wait_value;
   imp.done       = hw->done;
   imp.done_value = hw->done_value;
   imp.pixfmt     = pixfmt;
   imp.output_pixfmt = gsp->hw_output_pixfmt;
   if (!VIDEO_SCALE_FITS(hw->width, hw->height))
      return VIDEO_PLAYER_PRESENT_FAILED;
   imp.dims       = VIDEO_SCALE_PACK(hw->width, hw->height);
   if (imp.dims != s->dims)
   {
      /* Retire the previous import only after its asynchronous consumer
       * releases it. The decoder keeps lending this frame for retry. */
      if (s->inflight)
         return VIDEO_PLAYER_PRESENT_BUSY;
      s = gsp->cb.surface(gsp->cb.user, imp.dims, 0, IMAGE_PIXFMT_NV12);
      if (!s || !s->imported)
         return VIDEO_PLAYER_PRESENT_FAILED;
   }
   imp.layout     = hw->layout;
   imp.yuv        = hw->yuv;
   imp.color      = hw->color;
   imp.array_slice = hw->array_slice;
   imp.crop_x = hw->crop_x;
   imp.crop_y = hw->crop_y;
   imp.abandon    = hw->abandon;
   imp.owner      = hw->owner;
   switch (gfx_surface_submit_import(s, &imp))
   {
      case GFX_SURFACE_SUBMIT_DONE:
         gsp->hw_confirmed = true;
         gsp->cb.shown(gsp->cb.user, s);
         return VIDEO_PLAYER_PRESENT_DONE;
      case GFX_SURFACE_SUBMIT_QUEUED:
         gsp->hw_slot   = fr->slot;
         gsp->hw_resent = false;
         return VIDEO_PLAYER_PRESENT_QUEUED;
      case GFX_SURFACE_SUBMIT_BUSY:
         return VIDEO_PLAYER_PRESENT_BUSY;
      case GFX_SURFACE_SUBMIT_DROPPED:
         /* A dropped conversion did not reach the texture. Retain a movie's
          * inline lease for retry too; never confirm an unshown first frame. */
         return VIDEO_PLAYER_PRESENT_BUSY;
      default:
         break;
   }
   return VIDEO_PLAYER_PRESENT_FAILED;
}

static uint32_t *gfx_surface_player_slot_begin(void *user, unsigned slot)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_t *s          = (gfx_surface_t*)*gsp->surface;
   /* capped: the planes into the player's own buffer, the slot
    * written in present */
   if (gsp->downscale_src_dims)
      return slot < 2 ? (uint32_t*)gsp->downscale_yuv[slot] : NULL;
   if (!s || !gfx_surface_slot_writable(s, slot))
      return NULL;
   if (gsp->threaded)
      return gfx_surface_slot_begin(s, slot);
   if (s->inflight)
      return NULL;
   return s->slots[slot];
}

static unsigned gfx_surface_player_slot_stride(void *user, unsigned slot)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_t *s = (gfx_surface_t*)*gsp->surface;
   size_t stride;
   unsigned bpp;
   if (gsp->downscale_src_dims)
      return VIDEO_SCALE_W(gsp->downscale_src_dims);   /* tight planes */
   if (!s || slot >= s->num_slots)
      return 0;
   bpp = IMAGE_PIXFMT_BPP(s->pixfmt);
   stride = s->pitch[slot] / bpp;
   if (s->pitch[slot] % bpp || stride > UINT32_MAX)
      return 0;
   return (unsigned)stride;
}

static void gfx_surface_player_slot_end(void *user, unsigned slot)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_t *s          = (gfx_surface_t*)*gsp->surface;
   if (s && !gsp->downscale_src_dims)
      gfx_surface_slot_end(s, slot);
}

/* A capped frame's planes made the surface's size in its slot: into
 * pixels, or for a planar surface into its packed planes.  Main
 * thread; false while the slot is not to be written. */
static bool gfx_surface_player_scale(gfx_surface_player_t *gsp,
      gfx_surface_t *s, const video_player_frame_t *fr)
{
   unsigned sw = VIDEO_SCALE_W(gsp->downscale_src_dims);
   unsigned sh = VIDEO_SCALE_H(gsp->downscale_src_dims);
   unsigned cw = (sw + 1) >> 1;
   unsigned flags = fr->yuv | (gsp->rgba ? IMAGE_YUV_FLAG_RGBA : 0);
   const uint8_t *y, *cb, *cr;
   unsigned ys, cbs, crs, step = 1;
   uint32_t *dst;
   if (     fr->slot >= s->num_slots || fr->slot >= 2
         || ((!gsp->threaded || GFX_SURFACE_IS_PLANAR(s)) && s->inflight)
         || !gfx_surface_slot_writable(s, fr->slot))
      return false;
   if (fr->planar)
   {
      y    = fr->planar->planes[0];
      cb   = fr->planar->planes[1];
      cr   = fr->planar->planes[2];
      ys   = fr->planar->strides[0];
      cbs  = fr->planar->strides[1];
      crs  = fr->planar->strides[2];
      step = fr->planar->chroma_step;
   }
   else
   {
      y   = gsp->downscale_yuv[fr->slot];
      cb  = y + (size_t)sw * sh;
      cr  = cb + (size_t)cw * ((sh + 1) >> 1);
      ys  = sw;
      cbs = crs = cw;
   }
   if (!(dst = gfx_surface_slot_begin(s, fr->slot)))
      return false;
   if (GFX_SURFACE_IS_PLANAR(s))
   {
      /* the frame's colour space, read by the submit that takes it;
       * none is in flight (that one keeps its own) */
      gfx_surface_set_yuv(s, fr->yuv);
      image_yuv_420_scale_i420((uint8_t*)dst, VIDEO_SCALE_W(s->dims),
            VIDEO_SCALE_H(s->dims), y, ys, cb, cbs, cr, crs, step, sw, sh);
   }
   else
      image_yuv_420_scale_rgb32(dst, (unsigned)(s->pitch[fr->slot] / 4),
            VIDEO_SCALE_W(s->dims), VIDEO_SCALE_H(s->dims),
            y, ys, cb, cbs, cr, crs, step, sw, sh, flags, gsp->downscale_out_planes);
   gfx_surface_slot_end(s, fr->slot);
   return true;
}

static enum video_player_present gfx_surface_player_present(void *user,
      const video_player_frame_t *fr)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   gfx_surface_t *s          = (gfx_surface_t*)*gsp->surface;
   enum gfx_surface_submit_result res;

   if (!s)
   {
      /* a GPU frame waits on the worker; in line the player gives
       * it back */
      return fr->hw ? VIDEO_PLAYER_PRESENT_BUSY
                    : VIDEO_PLAYER_PRESENT_FAILED;
   }
   if (fr->hw)
      return gfx_surface_player_present_hw(gsp, s, fr);
   if (gsp->downscale_src_dims)
   {
      /* A preview can become the viewer during decode. Resize only
       * the output after outstanding uploads release their slots.
       * The worker continues writing the same source planes. */
      if (gsp->resize_pending && !s->inflight)
      {
         unsigned dw, dh;
         uint8_t *scratch = NULL;
         gfx_surface_scaled_size(VIDEO_SCALE_W(gsp->downscale_src_dims),
               VIDEO_SCALE_H(gsp->downscale_src_dims), gsp->downscale_cap, &dw, &dh);
         gsp->resize_pending = false;
         if (s->dims != VIDEO_SCALE_PACK(dw, dh)
               && (GFX_SURFACE_IS_PLANAR(s) ||
                  (scratch = (uint8_t*)malloc(IMAGE_YUV_SCALE_SCRATCH(dw, dh)))))
         {
            s = gsp->cb.surface(gsp->cb.user, VIDEO_SCALE_PACK(dw, dh),
                  s->num_slots, s->pixfmt);
            if (!s)
            {
               free(scratch);
               return VIDEO_PLAYER_PRESENT_FAILED;
            }
            s->padded = 1;
            free(gsp->downscale_out_planes);
            gsp->downscale_out_planes = scratch;
         }
      }
      if (!gfx_surface_player_scale(gsp, s, fr))
         return VIDEO_PLAYER_PRESENT_BUSY;
      res = gfx_surface_submit(s, fr->slot, gsp->rgba);
   }
   else
   {
      /* the frame's colour space, read by the submit that takes it; one
       * still in flight answers BUSY and keeps its own */
      if (GFX_SURFACE_IS_PLANAR(s) && !s->inflight)
         gfx_surface_set_yuv(s, fr->yuv);
      if (fr->planar)
      {
         gfx_surface_planes_t planes;
         unsigned i;
         for (i = 0; i < 3; i++)
         {
            planes.planes[i] = fr->planar->planes[i];
            planes.strides[i] = fr->planar->strides[i];
         }
         planes.chroma_step = fr->planar->chroma_step;
         res = gsp->hold_canvas
            ? gfx_surface_submit_planes_held(s, fr->slot, &planes, gsp->rgba)
            : gfx_surface_submit_planes(s, &planes, gsp->rgba);
      }
      else
         res = fr->pixels
            ? (gsp->hold_canvas
                  ? gfx_surface_submit_pixels_held(s, fr->slot, fr->pixels, gsp->rgba)
                  : gfx_surface_submit_pixels(s, fr->pixels, gsp->rgba))
            : gfx_surface_submit(s, fr->slot, gsp->rgba);
   }
   switch (res)
   {
      case GFX_SURFACE_SUBMIT_DONE:
         gsp->cb.shown(gsp->cb.user, s);
         return VIDEO_PLAYER_PRESENT_DONE;
      case GFX_SURFACE_SUBMIT_QUEUED:
         return VIDEO_PLAYER_PRESENT_QUEUED;
      case GFX_SURFACE_SUBMIT_BUSY:
         return VIDEO_PLAYER_PRESENT_BUSY;
      case GFX_SURFACE_SUBMIT_DROPPED:
         /* the worker's frame waits in its slot for the next try; one
          * decoded in line is passed over, the next is already due */
         return gsp->threaded
            ? VIDEO_PLAYER_PRESENT_BUSY : VIDEO_PLAYER_PRESENT_DONE;
      default:
         break;
   }
   /* nothing uploaded: the frame is gone, the playback goes on */
   return VIDEO_PLAYER_PRESENT_DONE;
}

static bool gfx_surface_player_feed(void *user)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   return gsp->cb.feed(gsp->cb.feed_user);
}

static void gfx_surface_player_decoded(void *user, enum video_player_how how)
{
   (void)user;
   GFX_INSTR_INC(GFX_INSTR_ANIM_FRAME);
   switch (how)
   {
      case VIDEO_PLAYER_DIRECT:
         GFX_INSTR_INC(GFX_INSTR_ANIM_DIRECT);
         break;
      case VIDEO_PLAYER_COPY:
         GFX_INSTR_INC(GFX_INSTR_ANIM_COPY);
         break;
      case VIDEO_PLAYER_SWIZZLE:
         GFX_INSTR_INC(GFX_INSTR_ANIM_SWIZZLE);
         break;
      default:
         break;
   }
}

static int gfx_surface_player_restart_software(void *user)
{
   gfx_surface_player_t *gsp = (gfx_surface_player_t*)user;
   return image_transfer_anim_stream_stop_hw(gsp->stream, gsp->type) ? 1 : -1;
}

gfx_surface_player_t *gfx_surface_player_new(void *stream,
      enum image_type_enum type, int loop_count, void **surface,
      const gfx_surface_player_cbs_t *cb, unsigned flags)
{
   video_player_sink_t sink;
   gfx_surface_player_t *gsp;
   settings_t *settings = config_get_ptr();
   bool hardware = (flags & GFX_SURFACE_PLAYER_GPU)
      && (!settings || settings->uints.video_hw_decode != VIDEO_HW_DECODE_OFF);

   if (!surface || !cb || !cb->surface || !cb->shown)
      return NULL;
   if (!(gsp = (gfx_surface_player_t*)calloc(1, sizeof(*gsp))))
      return NULL;
   /* Snapshot policy on the polling owner, before any decoder work. */
   sink.start_hw   = hardware ? gfx_surface_player_start_hw : NULL;
   gsp->hold_canvas = (flags & GFX_SURFACE_PLAYER_HOLD_CANVAS) != 0;
   flags          &= ~(GFX_SURFACE_PLAYER_GPU | GFX_SURFACE_PLAYER_HOLD_CANVAS);
   gsp->stream     = stream;
   gsp->type       = type;
   gsp->surface    = surface;
   gsp->cb         = *cb;
   sink.user       = gsp;
   sink.start      = gfx_surface_player_start;
   sink.slot_begin = gfx_surface_player_slot_begin;
   sink.slot_stride = gfx_surface_player_slot_stride;
   sink.slot_end   = gfx_surface_player_slot_end;
   sink.present    = gfx_surface_player_present;
   sink.feed       = cb->feed ? gfx_surface_player_feed : NULL;
   sink.decoded    = gfx_surface_player_decoded;
   if (!(gsp->vp = video_player_new(stream, type, loop_count, &sink,
         flags)))
   {
      free(gsp);
      return NULL;
   }
   video_player_set_hw_fallback(gsp->vp,
         gfx_surface_player_restart_software, gsp);
   return gsp;
}

void gfx_surface_player_free(gfx_surface_player_t *gsp)
{
   if (!gsp)
      return;
   video_player_free(gsp->vp);
   free(gsp->downscale_yuv[0]);
   free(gsp->downscale_yuv[1]);
   free(gsp->downscale_out_planes);
   free(gsp);
}

void gfx_surface_player_set_cap(gfx_surface_player_t *gsp, unsigned cap)
{
   if (gsp && gsp->downscale_cap != cap)
   {
      gsp->downscale_cap = cap;
      gsp->resize_pending = gsp->downscale_src_dims != 0;
   }
}

bool gfx_surface_player_release(gfx_surface_player_t *gsp,
      gfx_surface_t *s, unsigned slot)
{
   if (s->imported)
   {
      bool refused = true;
#ifdef HAVE_THREADS
      refused = s->node.kind == VIDEO_THREAD_ASYNC_IMPORT && !s->node.dropped;
#endif
      /* sent again once; then, or with the player gone, the frame
       * goes back to its decoder unread */
      if (s->dropped)
      {
         if (gsp && !gsp->hw_resent)
         {
            enum gfx_surface_submit_result r =
                  gfx_surface_submit_import(s, &s->import);
            if (r == GFX_SURFACE_SUBMIT_QUEUED)
            {
               gsp->hw_resent = true;
               return true;
            }
            if (r == GFX_SURFACE_SUBMIT_DONE)
               s->dropped = 0;
            else if (r == GFX_SURFACE_SUBMIT_DROPPED)
               refused = false;
            else if (r == GFX_SURFACE_SUBMIT_FAILED)
               refused = true;
         }
         if (s->dropped && s->import.abandon)
            s->import.abandon(s->import.owner, s->import.done,
                  s->import.done_value);
      }
      if (gsp)
      {
         if (!s->dropped)
            gsp->hw_confirmed = true;
         else if (refused && !gsp->hw_confirmed)
            video_player_request_software(gsp->vp);
         video_player_slot_released(gsp->vp, gsp->hw_slot);
      }
      return false;
   }
   /* Only a two-slot surface is fed by the worker, whose frame sits in
    * its slot until shown; a frame decoded in line has a successor due
    * already. */
   if (s->dropped && s->num_slots > 1)
   {
      enum gfx_surface_submit_result r;
      bool rgba = gsp ? gsp->rgba : gfx_surface_wants_rgba();
      if (gsp && gsp->hold_canvas && s->img.planar)
      {
         gfx_surface_planes_t planes;
         unsigned i;
         for (i = 0; i < 3; i++)
         {
            planes.planes[i] = s->frame.planar.planes[i];
            planes.strides[i] = s->frame.planar.strides[i];
         }
         planes.chroma_step = s->frame.planar.chroma_step;
         gfx_surface_set_yuv(s, s->frame.planar.yuv);
         r = gfx_surface_submit_planes_held(s, slot, &planes, rgba);
      }
      else if (gsp && gsp->hold_canvas && s->img.pixels
            && s->img.pixels != s->slots[slot])
         r = gfx_surface_submit_pixels_held(s, slot, s->img.pixels, rgba);
      else
         r = gfx_surface_submit(s, slot, rgba);
      if (r == GFX_SURFACE_SUBMIT_QUEUED) return true;
   }
   if (gsp)
      video_player_slot_released(gsp->vp, slot);
   return false;
}
#endif
