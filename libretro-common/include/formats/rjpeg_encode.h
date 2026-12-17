/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rjpeg_encode.h).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef __LIBRETRO_SDK_FORMAT_RJPEG_ENCODE_H__
#define __LIBRETRO_SDK_FORMAT_RJPEG_ENCODE_H__

/* Baseline and progressive JPEG encoder (ITU-T T.81): the frames of motion JPEG, and
 * still pictures.
 *
 * Takes 4:2:0 or 4:2:2 planes in JFIF's full-range BT.601 YCbCr, read
 * where they lie, and writes a complete JFIF file - SOI to EOI, the
 * quantisation tables of T.81 Annex K scaled to a quality as the IJG
 * encoder scales them, standard or image-specific Huffman tables - into
 * the caller's buffer. The caller owns the quality tables, output and
 * optional optimization workspace. No heap allocation is required.
 * Pictures up to 65535 x 65535 are supported. Partial blocks at the
 * right and bottom edges repeat the last column and row. */

#include <stdint.h>
#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

enum rjpeg_encode_sampling
{
   RJPEG_ENCODE_420 = 0,   /* chroma halved both ways */
   RJPEG_ENCODE_422        /* chroma halved horizontally */
};

typedef struct
{
   uint8_t  qt[2][64];       /* in zigzag order, as DQT carries them */
   uint32_t recip[2][64];    /* 2^16 over each divisor, raster order */
   uint16_t code[4][256];    /* Huffman codes: DC and AC luma, DC and AC chroma */
   uint8_t  len[4][256];
} rjpeg_encoder_t;

/* Prepares @e for @quality, 1 (smallest) to 100 (best), 75 being the
 * usual default */
void   rjpeg_encoder_init(rjpeg_encoder_t *e, unsigned quality);

/* The most bytes a picture of this size can take */
size_t rjpeg_encode_bound(unsigned width, unsigned height);

/**
 * rjpeg_encode:
 * @e        : tables from rjpeg_encoder_init()
 * @dst      : the output
 * @cap      : its size
 * @width    : the picture's size
 * @height   :
 * @sampling : how the chroma planes are subsampled
 * @y, @y_stride, @cb, @cb_stride, @cr, @cr_stride : the planes
 *
 * Returns: the bytes written, or 0 if @cap was too small or the size is
 * not one JPEG can carry.
 */
size_t rjpeg_encode(const rjpeg_encoder_t *e, uint8_t *dst, size_t cap,
      unsigned width, unsigned height, enum rjpeg_encode_sampling sampling,
      const uint8_t *y, size_t y_stride,
      const uint8_t *cb, size_t cb_stride,
      const uint8_t *cr, size_t cr_stride);

/* Where rjpeg_encode_blocks() takes its samples from: a block at a time,
 * so a picture in any layout (RGB, packed YUV, ...) is encoded where it
 * lies, with no planes made of it. */
struct rjpeg_encode_source
{
   /* Writes the 8x8 block of component @c (0 Y, 1 Cb, 2 Cr) whose
    * top-left sample is (@x, @y) of that component's plane, as 64 samples
    * row by row, past-the-edge samples repeating the plane's last row and
    * column. Y's plane is the picture's size; Cb's and Cr's are
    * (width + 1) / 2 wide, and (height + 1) / 2 tall under 4:2:0 or the
    * picture's height under 4:2:2. Blocks are asked for in the order the
    * file holds them. */
   void (*block)(void *user, unsigned c, unsigned x, unsigned y, uint8_t *px);
   void *user;
   enum rjpeg_encode_sampling sampling; /* not read when grey */
   unsigned grey;             /* non-zero: one component, Y only */
   unsigned restart_interval; /* MCUs between restart markers, 0 for none */
};

/**
 * rjpeg_encode_blocks:
 * @e      : tables from rjpeg_encoder_init()
 * @dst    : the output
 * @cap    : its size
 * @width  : the picture's size
 * @height :
 * @src    : where the samples come from
 *
 * As rjpeg_encode(), with the samples asked of @src a block at a time,
 * a greyscale picture written as one component, and restart markers
 * when @src asks for them. rjpeg_encode_bound() bounds the output when
 * there are none.
 *
 * Returns: the bytes written, or 0 if @cap was too small or the size is
 * not one JPEG can carry.
 */
size_t rjpeg_encode_blocks(const rjpeg_encoder_t *e, uint8_t *dst, size_t cap,
      unsigned width, unsigned height, const struct rjpeg_encode_source *src);

/* SOF2 spectral selection. Same limits and output contract as the
 * baseline calls. The block callback must supply identical samples
 * when revisited for the AC scan. No frame-sized scratch is needed. */
size_t rjpeg_encode_progressive_blocks(const rjpeg_encoder_t *e,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src);
size_t rjpeg_encode_progressive(const rjpeg_encoder_t *e, uint8_t *dst,
      size_t cap, unsigned width, unsigned height, enum rjpeg_encode_sampling sampling,
      const uint8_t *y, size_t y_stride, const uint8_t *cb, size_t cb_stride,
      const uint8_t *cr, size_t cr_stride);

/* Reusable scratch for the two-pass encoders. Keep it off small stacks.
 * One workspace per concurrent encode, no initialization required. */
typedef struct
{
   rjpeg_encoder_t tables;
   uint32_t count[4][257];
   uint8_t bits[4][16], vals[4][256];
} rjpeg_huffman_workspace_t;

/* Build length-limited Huffman tables for this picture. The quality
 * tables in e stay unchanged. Set progressive to zero for baseline, or
 * nonzero for SOF2. Input must be identical on every visit, including
 * repeated calls to the block source. Same capacity and return contract
 * as the corresponding standard-table encoders. */
size_t rjpeg_encode_optimized(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      enum rjpeg_encode_sampling sampling, const uint8_t *y, size_t y_stride,
      const uint8_t *cb, size_t cb_stride, const uint8_t *cr, size_t cr_stride);
size_t rjpeg_encode_optimized_blocks(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src);

RETRO_END_DECLS

#endif
