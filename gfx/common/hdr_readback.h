/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __HDR_READBACK_H
#define __HDR_READBACK_H

#include <stddef.h>
#include <stdint.h>
#include <retro_common_api.h>
#include <boolean.h>
#include <formats/rpng.h>

RETRO_BEGIN_DECLS

/* The rows of an HDR backbuffer, for a screenshot: RGB of 16 bits a
 * channel, PQ-coded in the primaries that they came in. What is outside
 * 0 to 10000 nits is clamped, as a PNG has no more. */

/* How bright they were, by each pixel's brightest channel in nits. Zeroed
 * by the caller before the first row. */
typedef struct
{
   double sum;
   float max;
} hdr_readback_light_t;

/* scRGB: RGBA, linear Rec.709, 1.0 is 80 nits */
void hdr_readback_row_half(uint16_t *dst, const uint16_t *src,
      unsigned width, hdr_readback_light_t *light);
/* Pitched RGBA16F to tightly packed RGB48. Flip reverses output rows. */
void hdr_readback_half_rect(uint16_t *dst, const uint8_t *src, size_t pitch,
      unsigned width, unsigned height, bool flip, hdr_readback_light_t *light);
void hdr_readback_row_float(uint16_t *dst, const float *src,
      unsigned width, hdr_readback_light_t *light);

#define HDR_READBACK_HALF_MIN_PIXELS (512u * 1024u)

/* Return the number of complete RGBA16F rows converted. Finish the
 * remaining rows with hdr_readback_float_rect after releasing the table. */
unsigned hdr_readback_half_batches(uint16_t *dst, int x, int y,
      unsigned width, unsigned height, hdr_readback_light_t *light,
      void (*read_pixels)(int, int, unsigned, unsigned, uint16_t *));

/* Read tightly packed RGBA floats in bottom-up order, borrowing the
 * unwritten part of the RGB48 destination for complete batches. */
void hdr_readback_float_rect(uint16_t *dst, int x, int y,
      unsigned width, unsigned height, hdr_readback_light_t *light,
      void (*read_pixels)(int, int, unsigned, unsigned, float *));

/* HDR10: PQ in 10 bits a channel, green in the middle, and red in the
 * lowest bits or with @red_high in the highest (above them the alpha) */
void hdr_readback_row_pq10(uint16_t *dst, const uint32_t *src,
      unsigned width, bool red_high, hdr_readback_light_t *light);

/* The frame's average (MaxFALL) of @width by @height pixels */
float hdr_readback_average(const hdr_readback_light_t *light,
      unsigned width, unsigned height);

/* What a PNG says of a frame that was scRGB, and of the display it was
 * made for where nothing is known of that */
void hdr_readback_meta_scrgb(struct rpng_hdr_metadata *meta,
      const hdr_readback_light_t *light, unsigned width, unsigned height);

/* The same of one that was HDR10 */
void hdr_readback_meta_hdr10(struct rpng_hdr_metadata *meta,
      const hdr_readback_light_t *light, unsigned width, unsigned height);

RETRO_END_DECLS

#endif
