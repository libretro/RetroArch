/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rtga.c).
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

/* rtga -- Targa (TGA) decoder (modified version of stb_image's TGA
 * sources).
 *
 * What it implements: image types 1 (palettised), 2 (truecolour) and
 * 3 (greyscale), both raw and RLE-compressed variants, at 8/15/16/24/32
 * bits per pixel, with palettes of 15/16/24/32 bits per entry, all four
 * image origins, legacy two/four-way scanline interleaving, and 32-bit output.
 * Indexed images accept 8/16-bit indices and nonzero colour-map origins.
 *
 * What it does not implement: the extension and developer areas of
 * TGA 2.0 (footer metadata is ignored), 15-bit palette indices,
 * reserved interleave mode 3, and encoding. */

#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <stddef.h> /* ptrdiff_t on osx */
#include <stdlib.h>
#include <string.h>
#include <limits.h> /* INT_MAX, SIZE_MAX via stdint */

#include <retro_inline.h>
#include <retro_endianness.h> /* MSB_FIRST: gates the LE memcpy fast path */

#include <formats/image.h>
#include <formats/rtga.h>

/* The read cursor and its hard stop: all the stream state there is. */
typedef struct
{
   uint8_t *img_buffer;
   uint8_t *img_buffer_end;
} rtga_context;

struct rtga
{
   uint8_t       *buff_data;
   uint32_t      *output_image;
   const uint8_t *palette;       /* borrowed from input until decode ends */
   rtga_context   s;             /* stream cursor, latched at begin */
   int width, height, comp, inverted;
   int interleave;
   int right_to_left;
   int indexed, is_RLE, bits_per_pixel;
   int rgb16;                    /* 15/16-bit colour: A1R5G5B5 */
   int palette_len, palette_start, palette_bits;
   int swap_rb;                  /* supports_rgba latched at begin */
   int phase;
   int row;                      /* fast path resume point */
   int pixel_count, pixel_i;     /* generic path resume point */
   int cur_col, cur_row;
   int RLE_count, RLE_repeat, read_next;
   uint32_t pixel;               /* generic path: pixel an RLE run repeats */
   /* Finished pixels for byte indices; word indices borrow the map. */
   uint32_t pal32[256];
   /* Partial-buffer decode (rtga_set_avail).  s.img_buffer_end is the
    * cursor's hard stop and is set to the resident frontier rather
    * than the file's end, so every existing bounds check in the
    * decode doubles as the wall; true_end remembers where the file
    * actually ends so a stop at the wall can be told apart from a
    * stop at EOF.  avail_set stays false for a caller that never
    * calls set_avail, and then true_end == the end passed to
    * process() and nothing below changes behaviour. */
   uint8_t *true_end;
   size_t   avail_req;           /* frontier asked for, clamped at IDLE */
   /* rtga_decode_rows: where the rows go, the row being written (NULL
    * until the row's first pixel), and rtga's own row, kept for the
    * next image */
   const struct rtga_rows *rows;
   uint32_t *dst;
   uint32_t *own_row;
   unsigned  own_row_width;
   bool     avail_set;
   bool     need_more;           /* last slice stopped at the wall */
   bool     rows_soft;           /* rtga_set_rows: a declined size decodes
                                  * to the surface instead of failing */
};

/* Interleave passes count from the file's vertical origin. */
static int rtga_output_row(const rtga_t *tga, int row)
{
   int step = tga->interleave;
   if (step > 1)
   {
      int pass;
      for (pass = 0; pass < step; pass++)
      {
         int count = (tga->height + step - 1 - pass) / step;
         if (row < count)
         {
            row = row * step + pass;
            break;
         }
         row -= count;
      }
   }
   return tga->inverted ? tga->height - 1 - row : row;
}

/* Row y of the image: the surface's, the caller's, or our scratch row. */
static uint32_t *rtga_row(rtga_t *tga, int y)
{
   uint8_t *p;
   if (!tga->rows)
      return tga->output_image + (size_t)y * (size_t)tga->width;
   p = tga->rows->row ? tga->rows->row(tga->rows->user, (unsigned)y) : NULL;
   return p ? (uint32_t*)p : tga->own_row;
}

/* Row y is written.  A row handed out by rtga_decode_rows holds bytes
 * in order, which the pixel words are on a little-endian host. */
static void rtga_row_done(rtga_t *tga, int y, uint32_t *dst)
{
   if (!tga->rows)
      return;
#ifdef MSB_FIRST
   {
      int col;
      for (col = 0; col < tga->width; col++)
      {
         uint32_t v = dst[col];
         dst[col] = (v >> 24) | ((v >> 8) & 0xFF00u)
                  | ((v << 8) & 0xFF0000u) | (v << 24);
      }
   }
#endif
   if (tga->rows->done)
      tga->rows->done(tga->rows->user, (unsigned)y, (const uint8_t*)dst);
}

static INLINE uint8_t rtga_get8(rtga_context *s)
{
   if (s->img_buffer < s->img_buffer_end)
      return *s->img_buffer++;
   return 0;
}

static void rtga_skip(rtga_context *s, int n)
{
   ptrdiff_t remaining;
   if (n < 0)
   {
      s->img_buffer = s->img_buffer_end;
      return;
   }
   /* Keep id/unused-map skips inside the resident buffer. */
   remaining = s->img_buffer_end - s->img_buffer;
   if ((ptrdiff_t)n > remaining)
      s->img_buffer = s->img_buffer_end;
   else
      s->img_buffer += n;
}

static int rtga_get16le(rtga_context *s)
{
   /* Sequenced explicitly.  Combining the two reads in one expression
    * (rtga_get8(s) + (rtga_get8(s) << 8)) leaves no sequence point
    * between them, so their order is unspecified: a compiler free to
    * evaluate the high byte first swaps them, and since this reader
    * supplies the frame's width and height a 320x240 image is decoded
    * as 16385x61440 - reported as success, with the garbage dimensions
    * then driving a multi-gigabyte allocation.  It works today only by
    * the order GCC happens to pick; building with -fsanitize=undefined
    * already flips it. */
   int lo = rtga_get8(s);
   int hi = rtga_get8(s);
   return lo + (hi << 8);
}

/* --- sliced decode ------------------------------------------------ *
 * rtga_begin parses the header, loads any palette and allocates the
 * surface; each later call fills a bounded run and the handle carries
 * the resume point.  The two loop bodies below are the originals
 * verbatim - only the enclosing loops changed - so the locals they read
 * are aliased out of the handle on entry and the mutated ones written
 * back on exit. */

#define RTGA_PHASE_IDLE    0
#define RTGA_PHASE_FAST    1
#define RTGA_PHASE_GENERIC 2
#define RTGA_PHASE_INDEXED 3

/* Output texels per call.  TGA costs a fraction of what the
 * block-compressed formats do per texel, so a budget four times rdds's
 * lands in the same fraction of a millisecond: the slowest variants
 * here (RLE and indexed, ~280 Mtexel/s) come to roughly 0.23 ms. */
#define RTGA_TEXELS_PER_CALL 65536

/* A 15/16-bit TGA colour, little-endian A1R5G5B5, as the finished
 * pixel word: red at bit rs, blue at bit bs (0 and 16, one way round
 * or the other).  The attribute bit is ignored, as in stb_image,
 * since writers rarely set it. */
static INLINE uint32_t rtga_rgb16_word(unsigned v, int rs, int bs)
{
   unsigned r5 = (v >> 10) & 31;
   unsigned g5 = (v >>  5) & 31;
   unsigned b5 =  v        & 31;
   return 0xFF000000u
        | ((uint32_t)((r5 << 3) | (r5 >> 2)) << rs)
        | ((uint32_t)((g5 << 3) | (g5 >> 2)) << 8)
        | ((uint32_t)((b5 << 3) | (b5 >> 2)) << bs);
}

/* One pixel's bytes, as the file stores them, to the pixel word. */
static INLINE uint32_t rtga_assemble(const unsigned char *raw,
      int comp, int rgb16, bool supports_rgba)
{
   unsigned char b, g, r, a;
   if (rgb16)
      return rtga_rgb16_word(raw[0] | ((unsigned)raw[1] << 8),
            supports_rgba ? 0 : 16, supports_rgba ? 16 : 0);
   if (comp >= 3)
   {
      b = raw[0];
      g = raw[1];
      r = raw[2];
      a = (comp >= 4) ? raw[3] : 0xFF;
   }
   else
   {
      r = g = b = raw[0];
      a = (comp >= 2) ? raw[1] : 0xFF;
   }
   if (supports_rgba)
      return ((uint32_t)a << 24) | ((uint32_t)b << 16)
           | ((uint32_t)g << 8)  | (uint32_t)r;
   return ((uint32_t)a << 24) | ((uint32_t)r << 16)
        | ((uint32_t)g << 8)  | (uint32_t)b;
}

/* Byte indices retain one lookup per pixel, including the map origin. */
static void rtga_build_pal32(rtga_t *tga, const unsigned char *pal,
      bool supports_rgba)
{
   int tga_comp        = tga->comp;
   int rgb16           = tga->rgb16;
   int tga_palette_len = tga->palette_len;
   int entry_bytes     = (tga->palette_bits + 7) / 8;
   int e;

   for (e = 0; e < 256; e++)
   {
      int pal_idx = e - tga->palette_start;
      if (pal_idx < 0 || pal_idx >= tga_palette_len)
         pal_idx = 0;
      tga->pal32[e] = rtga_assemble(pal + pal_idx * entry_bytes, tga_comp, rgb16,
            supports_rgba);
   }
}

static INLINE uint32_t rtga_index_pixel(const rtga_t *tga, rtga_context *s)
{
   int index;
   if (tga->bits_per_pixel == 8)
      return tga->pal32[rtga_get8(s)];
   index = rtga_get16le(s) - tga->palette_start;
   if (index < 0 || index >= tga->palette_len)
      index = 0;
   return rtga_assemble(tga->palette + index * ((tga->palette_bits + 7) / 8),
         tga->comp, tga->rgb16, tga->swap_rb != 0);
}

/* Indexed, non-RLE. */
static void rtga_indexed_pixels(rtga_t *tga, int npix)
{
   rtga_context ctx;
   rtga_context *s     = &ctx;
   uint32_t *dst       = tga->dst;
   int width           = tga->width;
   int right_to_left   = tga->right_to_left;
   int cur_col         = tga->cur_col;
   int cur_row         = tga->cur_row;
   int i               = tga->pixel_i;
   int last            = i + npix;
   int index_bytes     = tga->bits_per_pixel / 8;

   ctx.img_buffer          = tga->s.img_buffer;
   ctx.img_buffer_end      = tga->s.img_buffer_end;

   if (last > tga->pixel_count)
      last = tga->pixel_count;

   for (; i < last; ++i)
   {
      int dst_row;
      /* Do not consume half a word index at the resident frontier. */
      if (     tga->avail_set
            && s->img_buffer_end < tga->true_end
            && s->img_buffer_end - s->img_buffer < index_bytes)
         break;
      dst_row = rtga_output_row(tga, cur_row);
      if (!dst)
         dst = rtga_row(tga, dst_row);
      dst[right_to_left ? width - 1 - cur_col : cur_col]
            = rtga_index_pixel(tga, s);
      if (++cur_col >= width)
      {
         rtga_row_done(tga, dst_row, dst);
         dst     = NULL;
         cur_col = 0;
         ++cur_row;
      }
   }

   tga->dst     = dst;
   tga->pixel_i = i;
   tga->cur_col = cur_col;
   tga->cur_row = cur_row;
   tga->s.img_buffer = ctx.img_buffer;
}

static bool rtga_begin(rtga_t *tga, bool supports_rgba)
{
   rtga_context *s         = &tga->s;
   /* Read in the TGA header stuff */
   int tga_offset          = rtga_get8(s);
   int tga_indexed         = rtga_get8(s);
   int tga_image_type      = rtga_get8(s);
   int tga_is_RLE          = 0;
   int tga_palette_start   = rtga_get16le(s);
   int tga_palette_len     = rtga_get16le(s);
   int tga_palette_bits    = rtga_get8(s);
   int tga_x_origin        = rtga_get16le(s);
   int tga_y_origin        = rtga_get16le(s);
   int tga_width           = rtga_get16le(s);
   int tga_height          = rtga_get16le(s);
   int tga_bits_per_pixel  = rtga_get8(s);
   int tga_comp            = tga_bits_per_pixel / 8;
   int tga_inverted        = rtga_get8(s);
   int tga_interleave      = tga_inverted >> 6;
   int tga_right_to_left   = (tga_inverted >> 4) & 1;
   int tga_map_skip        = 0;

   /* Output buffer — always 32bpp ARGB or ABGR */
   uint32_t *output        = NULL;

   (void)tga_x_origin;
   (void)tga_y_origin;

   /*   do a tiny bit of precessing */
   if (tga_image_type >= 8)
   {
      tga_image_type -= 8;
      tga_is_RLE = 1;
   }

   /* int tga_alpha_bits = tga_inverted & 15; */
   tga_inverted = 1 - ((tga_inverted >> 5) & 1);

   /*   error check.  15 bits per pixel is a truecolour-only depth
    *   (A1R5G5B5 with the attribute bit unused).  An indexed image
    *   needs its colour map and an 8- or 16-bit palette index. */
   if (
         (tga_width < 1) || (tga_height < 1) || tga_interleave == 3 ||
         (tga_image_type < 1) || (tga_image_type > 3) ||
         (
          (tga_bits_per_pixel != 8)  && (tga_bits_per_pixel != 16) &&
          (tga_bits_per_pixel != 24) && (tga_bits_per_pixel != 32) &&
          (tga_bits_per_pixel != 15 || tga_image_type != 2)
         ) ||
         (tga_image_type == 1 && (!tga_indexed
             || (tga_bits_per_pixel != 8 && tga_bits_per_pixel != 16)))
      )
      return false;

   /*   A colour map on a truecolour or grayscale image is legal and
    *   unused: the pixels carry their own colour.  Step over it and
    *   decode the image as what its type says it is, rather than
    *   reading truecolour pixels as palette indices. */
   if (tga_indexed && tga_image_type != 1)
   {
      tga_map_skip = tga_palette_len * ((tga_palette_bits + 7) / 8);
      tga_indexed  = 0;
   }

   /*   If paletted, then we will use the number of bits from the palette.
    *
    *   tga_palette_bits is attacker-controlled (TGA byte 7, 0..255).
    *   Pre-patch the indexed-read loop below did
    *       for (j = 0; j * 8 < tga_palette_bits; ++j)
    *           raw_data[j] = tga_palette[pal_idx + j];
    *   raw_data is a 4-byte stack array, so tga_palette_bits > 32
    *   wrote past the end of raw_data -- a stack buffer overflow of
    *   up to 28 bytes, directly driven by the TGA header.  Reject
    *   bogus palette_bits / empty palettes here and everything
    *   downstream runs with bounded buffers. */
   if (tga_indexed)
   {
      if (    tga_palette_len < 1
           || (    tga_palette_bits != 15
                && tga_palette_bits != 16
                && tga_palette_bits != 24
                && tga_palette_bits != 32))
         return false;
      tga_comp = tga_palette_bits / 8;
   }

   /* Bound the output allocation.  TGA dimensions are attacker-
    * controlled 16-bit values (max 65535), so their product is
    * up to ~4.29 G pixels and the decoded RGBA up to 16 GiB.
    *
    * On a 32-bit host that product wraps: (size_t)w * h * 4 for
    * 65535x65535 truncates to a small positive size_t and the
    * per-pixel decode then runs off the undersized malloc.  A
    * ceiling is genuinely required there, and 0x4000 (1 GiB of
    * decoded RGBA) keeps the allocation far from wrap territory
    * while matching the cap rjpeg and rwebp apply on 32-bit.
    *
    * On a 64-bit host no wrap is possible - the full 16 GiB product
    * fits size_t with room to spare - so the same constant would be
    * pure policy, and "larger than any real-world asset" is not a
    * safe assumption to make on a user's behalf: large scans and
    * renders exist, and refusing them outright means no thumbnail at
    * all.  Let the allocation decide instead; a request the host
    * cannot satisfy fails at malloc and is handled below. */
#if SIZE_MAX <= 0xFFFFFFFFu
   if (tga_width > 0x4000 || tga_height > 0x4000)
      return false;
#endif
   tga->width          = tga_width;
   tga->height         = tga_height;
   if (     tga->rows
         && tga->rows->size
         && !tga->rows->size(tga->rows->user,
            (unsigned)tga_width, (unsigned)tga_height))
   {
      if (!tga->rows_soft)
         return false;
      /* rtga_set_rows: the rows were declined, the image is made */
      tga->rows = NULL;
   }
   /* skip to the data's starting position (offset usually = 0) */
   rtga_skip(s, tga_offset);
   rtga_skip(s, tga_map_skip);

   if (tga->rows)
   {
      /* A complete native BGRA file supplies every fallback row itself.
       * Use the final length even when only a prefix is resident. Short
       * files still need writable scratch for the missing rows. */
      bool native_rows = !tga_indexed && !tga_is_RLE && tga_comp == 4
            && !tga_right_to_left && !supports_rgba
            && (size_t)(tga->true_end - s->img_buffer) >=
               (size_t)tga_width * tga_height * 4;
      if (!native_rows && (unsigned)tga_width > tga->own_row_width)
      {
         uint32_t *row = (uint32_t*)realloc(tga->own_row,
               (size_t)tga_width * sizeof(uint32_t));
         if (!row)
            return false;
         tga->own_row       = row;
         tga->own_row_width = (unsigned)tga_width;
      }
   }
   else
   {
      output = (uint32_t*)malloc(
            (size_t)tga_width * (size_t)tga_height * sizeof(uint32_t));
      if (!output)
         return false;
      tga->output_image = output;
   }
   tga->dst = NULL;

   tga->width          = tga_width;
   tga->height         = tga_height;
   tga->comp           = tga_comp;
   tga->inverted       = tga_inverted;
   tga->interleave     = 1 << tga_interleave;
   tga->right_to_left  = tga_right_to_left;
   tga->indexed        = tga_indexed;
   tga->is_RLE         = tga_is_RLE;
   tga->bits_per_pixel = tga_bits_per_pixel;
   tga->palette_len    = tga_palette_len;
   tga->palette_start  = tga_palette_start;
   tga->palette_bits   = tga_palette_bits;
   tga->rgb16          = tga_indexed ? (tga_palette_bits <= 16)
                       : (tga_image_type == 2 && tga_bits_per_pixel <= 16
                                              && tga_bits_per_pixel >= 15);
   tga->swap_rb        = supports_rgba ? 1 : 0;
   tga->row            = 0;

   if (!tga_indexed && !tga_is_RLE && (tga_comp >= 3 || tga->rgb16))
   {
      tga->phase = RTGA_PHASE_FAST;
      return true;
   }

   /* Word indices borrow the resident map; byte indices precompute
    * their small lookup table. The first-entry field is an index,
    * not a byte offset into the file. */
   if (tga_indexed)
   {
      int n;
      n = tga_palette_len * ((tga_palette_bits + 7) / 8);
      if (s->img_buffer_end - s->img_buffer < (ptrdiff_t)n)
         return false;
      tga->palette = s->img_buffer;
      if (tga_bits_per_pixel == 8)
         rtga_build_pal32(tga, tga->palette, supports_rgba);
      s->img_buffer += n;
   }

   tga->pixel_count = tga_width * tga_height;
   tga->pixel_i     = 0;
   tga->cur_col     = 0;
   tga->cur_row     = 0;
   tga->RLE_count   = 0;
   tga->RLE_repeat  = 0;
   tga->read_next   = 1;
   tga->pixel       = 0;

   if (tga_indexed && !tga_is_RLE)
   {
      tga->phase = RTGA_PHASE_INDEXED;
      return true;
   }
   tga->phase = RTGA_PHASE_GENERIC;
   return true;
}

/* Fast path: uncompressed, non-indexed, 15/16/24/32-bit; whole rows. */
static void rtga_fast_rows(rtga_t *tga, int nrows)
{
   /* The cursor is copied to a local rather than used in place: with
    * 's' pointing into the handle, the compiler cannot prove a store
    * through 'output' misses the handle's own fields and reloads the
    * cursor on every pixel.  Aliasing it out and back measured a large
    * fraction of the decode. */
   rtga_context ctx;
   rtga_context *s    = &ctx;
   int tga_width      = tga->width;
   int tga_height     = tga->height;
   int tga_comp       = tga->comp;
   int rgb16          = tga->rgb16;
   int right_to_left  = tga->right_to_left;
   int px_bytes       = rgb16 ? 2 : tga_comp;
   bool supports_rgba = tga->swap_rb ? true : false;
   int rs             = supports_rgba ? 0 : 16;
   int bs             = supports_rgba ? 16 : 0;
   int row            = tga->row;
   int last           = row + nrows;

   ctx.img_buffer          = tga->s.img_buffer;
   ctx.img_buffer_end      = tga->s.img_buffer_end;

   if (last > tga_height)
      last = tga_height;

   for (; row < last; ++row)
   {
         int dst_row     = rtga_output_row(tga, row);
         uint32_t *dst;
         int bytes_needed = tga_width * px_bytes;
         int col;

         if (s->img_buffer + bytes_needed > s->img_buffer_end)
            break;
         dst = rtga_row(tga, dst_row);

         /* A caller that lends no row of its own, for BGRA from a
          * 32-bit file: the file's bytes are already the row, so they
          * are what done() is shown - nothing is copied. */
         if (     tga->rows && dst == tga->own_row
               && tga_comp == 4
               && !rgb16
               && !right_to_left
               && !supports_rgba)
         {
            if (tga->rows->done)
               tga->rows->done(tga->rows->user, (unsigned)dst_row,
                     s->img_buffer);
            s->img_buffer += bytes_needed;
            continue;
         }

         if (rgb16)
         {
            const uint8_t *src = s->img_buffer;
            for (col = 0; col < tga_width; ++col)
            {
               dst[right_to_left ? tga_width - 1 - col : col] = rtga_rgb16_word(
                     src[0] | ((unsigned)src[1] << 8), rs, bs);
               src += 2;
            }
         }
         else if (tga_comp == 4)
         {
            const uint8_t *src = s->img_buffer;
            if (supports_rgba)
            {
               for (col = 0; col < tga_width; ++col)
               {
                  uint8_t b = src[0], g = src[1], r = src[2], a = src[3];
                  dst[right_to_left ? tga_width - 1 - col : col]
                           = ((uint32_t)a << 24) | ((uint32_t)b << 16)
                           | ((uint32_t)g << 8)  | (uint32_t)r;
                  src += 4;
               }
            }
            else
            {
               /* Native BGRA rows can be copied only in file order. */
#ifndef MSB_FIRST
               if (!right_to_left)
                  memcpy(dst, src, tga_width * 4);
               else
#endif
               {
                  for (col = 0; col < tga_width; ++col)
                  {
                     uint8_t b = src[0], g = src[1], r = src[2], a = src[3];
                     dst[right_to_left ? tga_width - 1 - col : col]
                           = ((uint32_t)a << 24) | ((uint32_t)r << 16)
                           | ((uint32_t)g << 8)  | (uint32_t)b;
                     src += 4;
                  }
               }
            }
         }
         else /* tga_comp == 3 */
         {
            const uint8_t *src = s->img_buffer;
            if (supports_rgba)
            {
               for (col = 0; col < tga_width; ++col)
               {
                  uint8_t b = src[0], g = src[1], r = src[2];
                  dst[right_to_left ? tga_width - 1 - col : col]
                           = 0xFF000000u | ((uint32_t)b << 16)
                           | ((uint32_t)g << 8)  | (uint32_t)r;
                  src += 3;
               }
            }
            else
            {
               for (col = 0; col < tga_width; ++col)
               {
                  uint8_t b = src[0], g = src[1], r = src[2];
                  dst[right_to_left ? tga_width - 1 - col : col]
                           = 0xFF000000u | ((uint32_t)r << 16)
                           | ((uint32_t)g << 8)  | (uint32_t)b;
                  src += 3;
               }
            }
         }

         s->img_buffer += bytes_needed;
         rtga_row_done(tga, dst_row, dst);
   }

   /* The body's only early exit is the truncation check, so stopping
    * short of 'last' means the file ran out.  The rows it could not
    * supply have never been written, and the surface came from malloc,
    * so leaving it here hands the caller uninitialised heap - decoding
    * the same short file twice returns different pixels.  Fill them
    * with what the loop itself would have produced from zero bytes,
    * which is also what the generic path yields on a short file, since
    * rtga_get8 reads zero past the end: transparent for 32-bit,
    * opaque black for 24-, 16- and 15-bit. Interleaved rows need the
    * same mapping as decoded rows; only sequential rows allow one
    * contiguous fill. */
   /* ...unless the shortfall is the resident frontier rather than
    * the file's end.  Then the rows are not missing, they have not
    * arrived: padding them would bake zeros into the surface and
    * declaring the image finished would lose the rest of it.  Leave
    * 'row' where the loop stopped, so the caller sees no progress,
    * waits for more bytes and resumes here. */
   if (     row < last
         && tga->avail_set
         && tga->s.img_buffer_end < tga->true_end)
   {
      tga->row          = row;
      tga->s.img_buffer = ctx.img_buffer;
      return;
   }

   if (row < last && (tga->rows || tga->interleave > 1))
   {
      uint32_t fill = (tga_comp == 4) ? 0u : 0xFF000000u;
      for (; row < tga_height; ++row)
      {
         int       dst_row = rtga_output_row(tga, row);
         uint32_t *dst     = rtga_row(tga, dst_row);
         int       col;
         for (col = 0; col < tga_width; col++)
            dst[col] = fill;
         rtga_row_done(tga, dst_row, dst);
      }
   }
   else if (row < last)
   {
      uint32_t *output = tga->output_image;
      size_t   n    = (size_t)(tga_height - row) * (size_t)tga_width;
      uint32_t fill = (tga_comp == 4) ? 0u : 0xFF000000u;
      uint32_t *p   = tga->inverted
                    ? output
                    : output + (size_t)row * (size_t)tga_width;
      size_t   k;
      for (k = 0; k < n; k++)
         p[k] = fill;
      row = tga_height;
   }

   tga->row              = row;
   tga->s.img_buffer     = ctx.img_buffer;
}

/* Generic path: RLE, indexed, or grayscale; bounded pixel run. */
static void rtga_generic_pixels(rtga_t *tga, int npix)
{
   /* The cursor is copied to a local rather than used in place: with
    * 's' pointing into the handle, the compiler cannot prove a store
    * through 'output' misses the handle's own fields and reloads the
    * cursor on every pixel.  Aliasing it out and back measured a large
    * fraction of the decode. */
   rtga_context ctx;
   rtga_context *s            = &ctx;
   uint32_t *dst              = tga->dst;
   int tga_width              = tga->width;
   int right_to_left          = tga->right_to_left;
   int tga_height             = tga->height;
   int tga_comp               = tga->comp;
   int rgb16                  = tga->rgb16;
   int tga_indexed            = tga->indexed;
   int tga_is_RLE             = tga->is_RLE;
   int tga_bits_per_pixel     = tga->bits_per_pixel;
   uint32_t pixel             = tga->pixel;
   bool supports_rgba         = tga->swap_rb ? true : false;
   int RLE_repeating          = tga->RLE_repeat;
   int RLE_count              = tga->RLE_count;
   int read_next_pixel        = tga->read_next;
   int cur_col                = tga->cur_col;
   int cur_row                = tga->cur_row;
   int i                      = tga->pixel_i;
   int last                   = i + npix;

   ctx.img_buffer          = tga->s.img_buffer;
   ctx.img_buffer_end      = tga->s.img_buffer_end;
   if (last > tga->pixel_count)
      last = tga->pixel_count;

   for (; i < last; ++i)
   {
         int dst_row;

         /* Stop at the resident frontier rather than reading the
          * zeros rtga_get8 hands back past it.  One pixel needs at
          * most a packet header plus four component bytes, so five
          * resident bytes is the conservative bound that covers RLE,
          * indexed and truecolour alike; stalling up to four bytes
          * early costs a slice, decoding one byte late corrupts the
          * surface.  At the true end of the file this does not fire
          * and short input behaves exactly as it always did. */
         if (     tga->avail_set
               && s->img_buffer_end < tga->true_end
               && s->img_buffer_end - s->img_buffer < 5)
            break;

         /* RLE handling */
         if (tga_is_RLE)
         {
            if (RLE_count == 0)
            {
               int RLE_cmd     = rtga_get8(s);
               RLE_count       = 1 + (RLE_cmd & 127);
               RLE_repeating   = RLE_cmd >> 7;
               read_next_pixel = 1;
            }
            else if (!RLE_repeating)
               read_next_pixel = 1;
         }
         else
            read_next_pixel = 1;

         /* Read the next pixel; an RLE run's repeats reuse the word
          * already assembled. */
         if (read_next_pixel)
         {
            if (tga_indexed)
               pixel = rtga_index_pixel(tga, s);
            else
            {
               unsigned char raw_data[4];
               int j = 0;
               switch (tga_bits_per_pixel)
               {
                  case 32:
                     raw_data[j++] = rtga_get8(s); /* fallthrough */
                  case 24:
                     raw_data[j++] = rtga_get8(s); /* fallthrough */
                  case 16:
                  case 15:
                     raw_data[j++] = rtga_get8(s); /* fallthrough */
                  case  8:
                     raw_data[j++] = rtga_get8(s);
               }
               (void)j;
               pixel = rtga_assemble(raw_data, tga_comp, rgb16,
                     supports_rgba);
            }
            read_next_pixel = 0;
         }

         /* Map the file's row before writing its pixels. */
         dst_row = rtga_output_row(tga, cur_row);
         if (!dst)
            dst = rtga_row(tga, dst_row);
         dst[right_to_left ? tga_width - 1 - cur_col : cur_col] = pixel;

         if (++cur_col >= tga_width)
         {
            rtga_row_done(tga, dst_row, dst);
            dst     = NULL;
            cur_col = 0;
            ++cur_row;
         }

         --RLE_count;
   }

   tga->dst        = dst;
   tga->pixel_i    = i;
   tga->cur_col    = cur_col;
   tga->cur_row    = cur_row;
   tga->RLE_count  = RLE_count;
   tga->RLE_repeat = RLE_repeating;
   tga->read_next  = read_next_pixel;
   tga->pixel      = pixel;
   tga->s.img_buffer = ctx.img_buffer;
   (void)tga_height;
}

/* Abandon an in-flight decode, or one rtga_begin() refused after
 * making its surface.  The END path clears output_image first,
 * transferring ownership, so this only frees what nobody received. */
static void rtga_proc_reset(rtga_t *rtga)
{
   free(rtga->output_image);
   rtga->output_image = NULL;
   rtga->palette      = NULL;
   rtga->phase        = RTGA_PHASE_IDLE;
   rtga->rows         = NULL;
   rtga->rows_soft    = false;
   rtga->dst          = NULL;
}

/* Smallest prefix that rtga_begin can parse: the 18-byte header plus
 * the id field and colour map it may skip past.  Anything shorter and
 * begin would read past the wall. */
#define RTGA_MIN_HEADER 18

/* A slice that produced nothing while the file still has bytes to
 * come has not failed - it is waiting.  The test is progress, not
 * cursor position: the loops stop on whole units (a row, a pixel, an
 * RLE packet), so a stall typically leaves the cursor short of the
 * wall with a partial unit's worth of bytes unread, and "cursor ==
 * wall" would miss it.  At EOF the same no-progress condition is a
 * genuinely truncated file and the decode ends as it always did. */
static bool rtga_stalled(rtga_t *tga, int before_row, int before_pixel)
{
   if (     !tga->avail_set
         ||  tga->s.img_buffer_end >= tga->true_end
         ||  tga->row     != before_row
         ||  tga->pixel_i != before_pixel)
   {
      tga->need_more = false;
      return false;
   }
   tga->need_more = true;
   return true;
}

bool rtga_header_ready(const uint8_t *data, size_t len)
{
   size_t need;
   if (!data || len < RTGA_MIN_HEADER)
      return false;
   if ((data[17] >> 6) == 3)
      return false;
   /* TGA has no magic, so the check is that the header describes
    * something this decoder handles and that everything begin() reads
    * before the pixels - the id field and the colour map, both sized
    * by the header - is already here.  A file whose type byte is not
    * one of the supported ones is declined, and the caller loads it
    * whole exactly as before. */
   switch (data[2])
   {
      case 1:  /* indexed          */
      case 2:  /* truecolour       */
      case 3:  /* grayscale        */
      case 9:  /* RLE indexed      */
      case 10: /* RLE truecolour   */
      case 11: /* RLE grayscale    */
         break;
      default:
         return false;
   }
   if (!(data[12] | (data[13] << 8)) || !(data[14] | (data[15] << 8)))
      return false;   /* zero width or height */
   need  = RTGA_MIN_HEADER + data[0];
   need += (size_t)(data[5] | (data[6] << 8))
         * (size_t)((data[7] + 7) / 8);
   return len >= need;
}

void rtga_set_avail(rtga_t *rtga, size_t avail)
{
   if (!rtga)
      return;
   rtga->avail_set = true;
   /* Recorded, not resolved: a caller may raise the frontier before
    * the first process() call, when the buffer length is not yet
    * known.  task_image does exactly that with (size_t)-1 when a
    * small file finishes reading before any decode has run, and
    * buff_data + that wraps the pointer. */
   if (avail > rtga->avail_req)
      rtga->avail_req = avail;
   if (rtga->true_end && rtga->buff_data)
   {
      uint8_t *wall = (rtga->avail_req
            > (size_t)(rtga->true_end - rtga->buff_data))
                    ? rtga->true_end
                    : rtga->buff_data + rtga->avail_req;
      if (wall > rtga->s.img_buffer_end)
         rtga->s.img_buffer_end = wall;
   }
}

size_t rtga_consumed(const rtga_t *tga, size_t *lo, size_t *hi)
{
   if (!lo || !hi) return 0;
   *lo = *hi = 0;
   if (!tga || tga->phase == RTGA_PHASE_IDLE)
      return 0;
   if (tga->indexed && tga->bits_per_pixel == 16)
   {
      *lo = (size_t)(tga->palette - tga->buff_data);
      *hi = *lo + (size_t)tga->palette_len * ((tga->palette_bits + 7) / 8);
   }
   return (size_t)(tga->s.img_buffer - tga->buff_data);
}

bool rtga_need_more(rtga_t *rtga)
{
   return rtga && rtga->need_more;
}

int rtga_process_image(rtga_t *rtga, void **buf_data,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   if (!rtga || !buf_data)
      return IMAGE_PROCESS_ERROR;

   if (rtga->phase == RTGA_PHASE_IDLE)
   {
      *buf_data = NULL;
      /* Reject sizes that don't fit in int before casting.  A TGA
       * file larger than INT_MAX handed to an int-taking API would
       * truncate, the truncated value (potentially negative)
       * propagated to img_buffer_end = buffer + len, producing
       * pointer arithmetic outside the source object (UB).  A 2 GiB
       * TGA is unreasonable; reject early. */
      if (size > (size_t)INT_MAX)
         return IMAGE_PROCESS_ERROR;
      if (!rtga->buff_data)
         return IMAGE_PROCESS_ERROR;

      rtga->s.img_buffer          = rtga->buff_data;
      rtga->true_end              = rtga->buff_data + (int)size;
      rtga->s.img_buffer_end      = !rtga->avail_set ? rtga->true_end
                                  : ((rtga->avail_req >= size)
                                     ? rtga->true_end
                                     : rtga->buff_data + rtga->avail_req);
      /* The header, the colour map and the first pixel must be
       * resident before anything can be parsed at all; below that
       * the caller has to come back with more. */
      if (rtga->avail_set)
      {
         ptrdiff_t have = rtga->s.img_buffer_end - rtga->buff_data;
         ptrdiff_t need = RTGA_MIN_HEADER;

         if (have < need)
         {
            rtga->need_more = true;
            return IMAGE_PROCESS_WAIT;
         }
         /* The header is resident, so the id field and colour map it
          * describes can be sized: begin() skips the first and reads
          * the second, and neither may be answered with the zeros
          * rtga_get8 returns past the frontier. */
         need += rtga->buff_data[0];                       /* id field   */
         need += (ptrdiff_t)(rtga->buff_data[5]
               | (rtga->buff_data[6] << 8))                /* map length */
               * (ptrdiff_t)((rtga->buff_data[7] + 7) / 8);/* entry size */
         if (have < need && need <= (ptrdiff_t)size)
         {
            rtga->need_more = true;
            return IMAGE_PROCESS_WAIT;
         }
      }
      if (!rtga_begin(rtga, supports_rgba))
      {
         rtga_proc_reset(rtga);
         return IMAGE_PROCESS_ERROR;
      }
      *width  = (unsigned)rtga->width;
      *height = (unsigned)rtga->height;
      return IMAGE_PROCESS_NEXT;
   }

   *width  = (unsigned)rtga->width;
   *height = (unsigned)rtga->height;

   if (rtga->phase == RTGA_PHASE_FAST)
   {
      int before;
      int rows = (rtga->width > 0)
               ? (RTGA_TEXELS_PER_CALL / rtga->width) : rtga->height;
      if (rows < 1)
         rows = 1;
      before = rtga->row;
      rtga_fast_rows(rtga, rows);
      if (rtga_stalled(rtga, before, rtga->pixel_i))
         return IMAGE_PROCESS_WAIT;
      if (rtga->row < rtga->height)
         return IMAGE_PROCESS_NEXT;
   }
   else
   {
      int before = rtga->pixel_i;

      if (rtga->phase == RTGA_PHASE_INDEXED)
         rtga_indexed_pixels(rtga, RTGA_TEXELS_PER_CALL);
      else
         rtga_generic_pixels(rtga, RTGA_TEXELS_PER_CALL);
      if (rtga_stalled(rtga, rtga->row, before))
         return IMAGE_PROCESS_WAIT;
      if (rtga->pixel_i < rtga->pixel_count)
         return IMAGE_PROCESS_NEXT;
   }

   /* NULL when rtga_set_rows took the rows: they went to the caller */
   *buf_data          = rtga->output_image;
   rtga->output_image = NULL;   /* ownership -> caller */
   rtga->phase        = RTGA_PHASE_IDLE;
   rtga->rows         = NULL;
   rtga->rows_soft    = false;
   rtga->dst          = NULL;
   return IMAGE_PROCESS_END;
}

void rtga_set_rows(rtga_t *rtga, const struct rtga_rows *rows)
{
   if (!rtga || rtga->phase != RTGA_PHASE_IDLE)
      return;
   rtga->rows      = rows;
   rtga->rows_soft = rows != NULL;
}

bool rtga_decode_rows(rtga_t *rtga, const uint8_t *data, size_t len,
      bool rgba, const struct rtga_rows *rows,
      unsigned *width, unsigned *height)
{
   bool ok;
   if (width)
      *width  = 0;
   if (height)
      *height = 0;
   if (!rtga || !data || !rows || len < RTGA_MIN_HEADER
         || len > (size_t)INT_MAX)
      return false;

   rtga_proc_reset(rtga);
   rtga->buff_data             = (uint8_t*)data;
   rtga->s.img_buffer          = (uint8_t*)data;
   rtga->s.img_buffer_end      = (uint8_t*)data + len;
   rtga->true_end              = rtga->s.img_buffer_end;
   rtga->avail_set             = false;
   rtga->avail_req             = 0;
   rtga->need_more             = false;
   rtga->rows                  = rows;
   rtga->rows_soft             = false;
   rtga->width                 = 0;
   rtga->height                = 0;

   ok = rtga_begin(rtga, rgba);
   if (width)
      *width  = (unsigned)rtga->width;
   if (height)
      *height = (unsigned)rtga->height;
   if (ok)
   {
      if (rtga->phase == RTGA_PHASE_FAST)
         rtga_fast_rows(rtga, rtga->height);
      else if (rtga->phase == RTGA_PHASE_INDEXED)
         rtga_indexed_pixels(rtga, rtga->pixel_count);
      else
         rtga_generic_pixels(rtga, rtga->pixel_count);
   }
   rtga->rows      = NULL;
   rtga->dst       = NULL;
   rtga->phase     = RTGA_PHASE_IDLE;
   rtga->buff_data = NULL;
   return ok;
}

bool rtga_set_buf_ptr(rtga_t *rtga, void *data)
{
   if (!rtga)
      return false;

   /* Repointing invalidates any decode still in flight. */
   rtga_proc_reset(rtga);
   rtga->buff_data = (uint8_t*)data;

   return true;
}

void rtga_free(rtga_t *rtga)
{
   if (!rtga)
      return;

   /* A finished decode handed its surface to the caller; an abandoned
    * one still holds a partial surface. */
   rtga_proc_reset(rtga);
   free(rtga->own_row);
   free(rtga);
}

rtga_t *rtga_alloc(void)
{
   rtga_t *rtga = (rtga_t*)calloc(1, sizeof(*rtga));
   if (!rtga)
      return NULL;
   return rtga;
}
