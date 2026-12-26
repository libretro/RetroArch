/*  RetroArch - A frontend for libretro.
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


#ifndef __GL_RECORD_H
#define __GL_RECORD_H

#include <string.h>

#include <boolean.h>
#include <retro_inline.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/video_frame.h>
#include <glsym/glsym.h>

#include "record_ring.h"
#include "../video_defines.h"

/* A GPU recording's frames in GL2 and GL3: each read into a pixel buffer
 * before its swap, and copied from there once the fence behind it is
 * reached. The buffers are made as they are needed. */
typedef struct
{
   record_ring_t ring;
   struct
   {
      void *sync;          /* a GLsync, NULL without fences */
      GLuint pbo;
      unsigned pbo_dims;
      unsigned dims;       /* what was read of the viewport */
      unsigned vp_dims;
      bool pending;
   } slot[RECORD_RING_SLOTS];
} gl_record_t;

/* As gl_capture.h has it for a screenshot */
#if !defined(HAVE_PSGL) \
   && (!defined(HAVE_OPENGLES) || defined(HAVE_OPENGLES3)) \
   && defined(GL_PIXEL_PACK_BUFFER) \
   && defined(GL_SYNC_GPU_COMMANDS_COMPLETE)
#define GL_RECORD_ASYNC

/* What glReadPixels is asked for: BGRA is what a recording takes, but
 * GLES has only RGBA for certain */
#ifdef HAVE_OPENGLES
#define GL_RECORD_FMT  GL_RGBA
#define GL_RECORD_TYPE GL_UNSIGNED_BYTE
#else
#define GL_RECORD_FMT  GL_BGRA
#define GL_RECORD_TYPE GL_UNSIGNED_INT_8_8_8_8_REV
#endif

static INLINE void gl_record_start(gl_record_t *rec)
{
   memset(rec, 0, sizeof(*rec));
   record_ring_reset(&rec->ring);
}

static INLINE void gl_record_free(gl_record_t *rec)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (rec->slot[i].sync)
         glDeleteSync((GLsync)rec->slot[i].sync);
      if (rec->slot[i].pbo)
         glDeleteBuffers(1, &rec->slot[i].pbo);
   }
   gl_record_start(rec);
}

/* Whether mapping @slot waits for nothing. Without fences a frame is
 * taken to be there once three more have been shown. */
static INLINE bool gl_record_there(gl_record_t *rec, int slot)
{
   if (!rec->slot[slot].pending)
      return true;
   if (rec->slot[slot].sync)
   {
      GLenum status = glClientWaitSync((GLsync)rec->slot[slot].sync, 0, 0);
      if (     status != GL_ALREADY_SIGNALED
            && status != GL_CONDITION_SATISFIED)
         return false;
      glDeleteSync((GLsync)rec->slot[slot].sync);
      rec->slot[slot].sync = NULL;
   }
   else if (rec->ring.next_order - rec->ring.order[slot] < 4)
      return false;
   rec->slot[slot].pending = false;
   return true;
}

/* Binds a buffer for the @dims pixels of the frame about to be shown,
 * which glReadPixels is to fill, and then gl_record_put(). -1 for none. */
static INLINE int gl_record_bind(gl_record_t *rec, unsigned dims)
{
   int i, slot;
   unsigned busy = 0;
   unsigned made = 0;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return -1;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      /* Reading into one the GPU has yet to fill may wait for it */
      if (rec->slot[i].sync && !gl_record_there(rec, i))
         busy |= 1u << i;
      if (rec->slot[i].pbo)
         made |= 1u << i;
   }
   if ((slot = record_ring_slot(&rec->ring, busy, made)) < 0)
      return -1;
   if (!rec->slot[slot].pbo)
   {
      glGenBuffers(1, &rec->slot[slot].pbo);
      rec->slot[slot].pbo_dims = 0;
   }
   glBindBuffer(GL_PIXEL_PACK_BUFFER, rec->slot[slot].pbo);
   if (rec->slot[slot].pbo_dims != dims)
      glBufferData(GL_PIXEL_PACK_BUFFER,
            VIDEO_SCALE_AREA(dims) * sizeof(uint32_t), NULL,
            GL_STREAM_READ);
   rec->slot[slot].pbo_dims = dims;
   rec->slot[slot].dims     = dims;
   return slot;
}

static INLINE void gl_record_put(gl_record_t *rec, int slot,
      unsigned vp_dims, bool fence)
{
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   rec->slot[slot].sync    = fence
      ? (void*)glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0) : NULL;
   rec->slot[slot].pending = true;
   rec->slot[slot].vp_dims = vp_dims;
   record_ring_shown(&rec->ring, slot);
}

/* Bottom row first, as BGR24 or with @bgrx as B,G,R,X */
static INLINE bool gl_record_copy(gl_record_t *rec, int slot,
      unsigned vp_dims, uint8_t *buffer, bool bgrx)
{
   const uint8_t *rows;
   bool ret        = false;
   unsigned dims   = rec->slot[slot].dims;
   unsigned w      = VIDEO_SCALE_W(dims);
   unsigned h      = VIDEO_SCALE_H(dims);
   unsigned width  = VIDEO_SCALE_W(vp_dims);
   unsigned height = VIDEO_SCALE_H(vp_dims);
   if (rec->slot[slot].vp_dims != vp_dims)
      return false;
   glBindBuffer(GL_PIXEL_PACK_BUFFER, rec->slot[slot].pbo);
#ifdef HAVE_OPENGLES
   rows = (const uint8_t*)glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0,
         VIDEO_SCALE_AREA(dims) * sizeof(uint32_t), GL_MAP_READ_BIT);
#else
   rows = (const uint8_t*)glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
#endif
   if (rows)
   {
      /* The map has waited for the GPU, had it been needed */
      if (rec->slot[slot].sync)
         glDeleteSync((GLsync)rec->slot[slot].sync);
      rec->slot[slot].sync    = NULL;
      rec->slot[slot].pending = false;
      if (bgrx)
         video_frame_copy_to_bgrx(buffer, width, height, rows,
               (size_t)w * 4, w, h, GL_RECORD_FMT == GL_RGBA);
      else
      {
         if (w < width || h < height)
            memset(buffer, 0, (size_t)width * height * 3);
#ifdef HAVE_OPENGLES
         conv_abgr8888_bgr24(buffer, rows, (int)w, (int)h,
               (int)width * 3, (int)w * 4);
#else
         conv_argb8888_bgr24(buffer, rows, (int)w, (int)h,
               (int)width * 3, (int)w * 4);
#endif
      }
      ret = glUnmapBuffer(GL_PIXEL_PACK_BUFFER) ? true : false;
   }
   glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
   return ret;
}

/* The next frame in turn. False when it is not there yet, unless that
 * would leave the recording too far behind: the map waits for it then. */
static INLINE bool gl_record_next(gl_record_t *rec, unsigned vp_dims,
      uint8_t *buffer, bool bgrx)
{
   bool ret;
   int slot = record_ring_next(&rec->ring);
   if (     slot < 0
         || (  !gl_record_there(rec, slot)
            && rec->ring.behind < RECORD_RING_FULL))
      return false;
   ret = gl_record_copy(rec, slot, vp_dims, buffer, bgrx);
   record_ring_read(&rec->ring, slot);
   return ret;
}

/* The newest frame that is there, for the threaded wrapper: what it does
 * not take in time is as good as never shown */
static INLINE bool gl_record_newest(gl_record_t *rec, unsigned vp_dims,
      uint8_t *buffer, bool bgrx)
{
   int i;
   int slot            = -1;
   record_ring_t *ring = &rec->ring;
   ring->shown         = false;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (     ring->reads[i]
            && (  slot < 0
               || (int)(ring->order[i] - ring->order[slot]) > 0)
            && gl_record_there(rec, i))
         slot = i;
   if (slot < 0)
      return false;
   record_ring_skip(ring, slot);
   return gl_record_copy(rec, slot, vp_dims, buffer, bgrx);
}
#endif

#endif
