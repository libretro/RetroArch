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

#ifndef __CPU_FRAME_XRGB_H
#define __CPU_FRAME_XRGB_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>

#include "../video_defines.h"

/* Where a frame is made XRGB8888 when it is not yet */
typedef struct cpu_frame_xrgb
{
   uint32_t *buf;
   size_t size;
} cpu_frame_xrgb_t;

static INLINE uint32_t cpu_frame_xrgb_pixel(const uint8_t *row, unsigned x,
      enum scaler_pix_fmt fmt)
{
   uint32_t p;
   if (fmt == SCALER_FMT_ARGB8888)
      return ((const uint32_t*)row)[x];
   p = ((const uint16_t*)row)[x];
   if (fmt == SCALER_FMT_RGB565)
   {
      uint32_t r = p >> 11, g = (p >> 5) & 0x3f, b = p & 0x1f;
      return 0xff000000 | ((r << 3 | r >> 2) << 16)
         | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
   }
   /* RGBA4444, drawn solid */
   return 0xff000000 | ((p >> 12) * 0x110000)
      | (((p >> 8) & 15) * 0x1100) | (((p >> 4) & 15) * 0x11);
}

/* @frame, XRGB8888, RGB565 or RGUI's RGBA4444, as packed XRGB8888 rows
 * @out_dims large, the nearest pixel taken: @frame itself where it is
 * that already, otherwise in @to. NULL without the memory. */
static INLINE const uint32_t *cpu_frame_xrgb(cpu_frame_xrgb_t *to,
      unsigned out_dims, const void *frame, unsigned dims, unsigned pitch,
      enum scaler_pix_fmt fmt)
{
   unsigned x, y;
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned out_w  = VIDEO_SCALE_W(out_dims);
   unsigned out_h  = VIDEO_SCALE_H(out_dims);
   size_t size     = (size_t)out_w * out_h * sizeof(uint32_t);

   if (!frame || !size || !width || !height)
      return NULL;
   if (     dims == out_dims && fmt == SCALER_FMT_ARGB8888
         && pitch == width * sizeof(uint32_t))
      return (const uint32_t*)frame;

   if (size > to->size)
   {
      free(to->buf);
      to->buf  = (uint32_t*)malloc(size);
      to->size = to->buf ? size : 0;
      if (!to->buf)
         return NULL;
   }

   if (dims == out_dims && fmt == SCALER_FMT_RGB565)
      conv_rgb565_argb8888(to->buf, frame, width, height,
            width * sizeof(uint32_t), pitch);
   else if (dims == out_dims && fmt == SCALER_FMT_ARGB8888)
      conv_copy_32(to->buf, frame, width, height,
            width * sizeof(uint32_t), pitch);
   else
   {
      const uint32_t *above = NULL;
      unsigned last         = 0;
      for (y = 0; y < out_h; y++)
      {
         uint32_t *out      = to->buf + (size_t)y * out_w;
         unsigned from      = (unsigned)((uint64_t)height * y / out_h);
         const uint8_t *row = (const uint8_t*)frame + (size_t)from * pitch;
         /* width * x / out_w, kept as its whole part and the rest */
         unsigned at        = 0;
         unsigned rest      = 0;

         if (above && from == last)
         {
            memcpy(out, above, out_w * sizeof(uint32_t));
            continue;
         }
         above = out;
         last  = from;
         for (x = 0; x < out_w; x++)
         {
            out[x] = cpu_frame_xrgb_pixel(row, at, fmt);
            at    += width / out_w;
            rest  += width % out_w;
            if (rest >= out_w)
            {
               rest -= out_w;
               at++;
            }
         }
      }
   }
   return to->buf;
}

static INLINE void cpu_frame_xrgb_free(cpu_frame_xrgb_t *to)
{
   free(to->buf);
   to->buf  = NULL;
   to->size = 0;
}

#endif
