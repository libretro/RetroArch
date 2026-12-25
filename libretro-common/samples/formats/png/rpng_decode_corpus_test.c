/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng_decode_corpus_test.c).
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

/* Decode-side corpus regression test.
 *
 * rpng_roundtrip_test.c already covers encode-then-decode, but that only
 * ever feeds the decoder images rpng itself wrote: colour type 2 or 6,
 * 8-bit, and whichever filter the encoder's heuristic happened to pick.
 * Whole decode paths - 1/2/4/16-bit depths, palette, grayscale, gray+
 * alpha, Adam7, and four of the five filter types on most rows - are
 * never reached that way.
 *
 * This test builds PNG streams itself, in memory, with the filter type
 * forced per scanline, so every (colour type, bit depth, filter, width)
 * combination is exercised and the expected pixels are known exactly
 * without needing a second decoder as an oracle.  Deflate comes from
 * libretro-common's own backend, so there is no external dependency.
 *
 * The cases here are the ones that have actually broken:
 *
 *  - Narrow widths.  A vectorised reverse filter runs its loop zero or
 *    one times at small widths and the scalar tail does the rest; a tail
 *    that assumed the vector loop had advanced past the first pixel read
 *    before the start of the scanline (found by ASan on a 1-pixel-wide
 *    16-bit grayscale image).
 *
 *  - Scanlines wider than the 32 KB inflate slice.  The decoder's driver
 *    stopped pulling once the compressed input was consumed, discarding
 *    output the codec still had buffered, and failed the whole image -
 *    which reached users as black screenshots for anything above about
 *    10900 pixels wide at RGB8.  A 16384-wide row is 49153 bytes.
 *
 *  - Every filter on every pixel stride.  The reverse filters are
 *    stride-generic SIMD; strides 1 through 8 all take different lane
 *    counts and different tail lengths.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_endianness.h>
#include <encodings/crc32.h>
#include <formats/rpng.h>
#include <formats/image.h>
#include <formats/image_cms.h>
#include <streams/trans_stream.h>

/* ------------------------------------------------------------------ */
/* PNG writer with a forced filter type                                */
/* ------------------------------------------------------------------ */

static const uint8_t png_sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };

struct buf
{
   uint8_t *p;
   size_t   len;
   size_t   cap;
};

static int buf_add(struct buf *b, const void *data, size_t n)
{
   if (b->len + n > b->cap)
   {
      size_t cap = (b->cap ? b->cap * 2 : 4096);
      uint8_t *np;
      while (cap < b->len + n)
         cap *= 2;
      if (!(np = (uint8_t*)realloc(b->p, cap)))
         return 0;
      b->p   = np;
      b->cap = cap;
   }
   memcpy(b->p + b->len, data, n);
   b->len += n;
   return 1;
}

static void be32(uint8_t *d, uint32_t v)
{
   d[0] = (uint8_t)(v >> 24); d[1] = (uint8_t)(v >> 16);
   d[2] = (uint8_t)(v >>  8); d[3] = (uint8_t)v;
}

static int chunk(struct buf *b, const char *tag, const uint8_t *data, size_t n)
{
   uint8_t hdr[8], crcb[4];
   uint32_t crc;
   be32(hdr, (uint32_t)n);
   memcpy(hdr + 4, tag, 4);
   crc = encoding_crc32(0, hdr + 4, 4);
   if (n)
      crc = encoding_crc32(crc, data, n);
   be32(crcb, crc);
   return buf_add(b, hdr, 8) && (n ? buf_add(b, data, n) : 1)
       && buf_add(b, crcb, 4);
}

static int paeth_ref(int a, int b, int c)
{
   int p  = a + b - c;
   int pa = p > a ? p - a : a - p;
   int pb = p > b ? p - b : b - p;
   int pc = p > c ? p - c : c - p;
   if (pa <= pb && pa <= pc)
      return a;
   if (pb <= pc)
      return b;
   return c;
}

/* Filter one scanline forward.  All inputs are raw bytes, so this is a
 * direct transcription of RFC 2083 section 6 with no state. */
static void filter_row(uint8_t *dst, const uint8_t *raw, const uint8_t *prev,
      size_t pitch, unsigned bpp, int ftype)
{
   size_t i;
   for (i = 0; i < pitch; i++)
   {
      int a = (i >= bpp) ? raw[i - bpp] : 0;
      int b = prev ? prev[i] : 0;
      int c = (prev && i >= bpp) ? prev[i - bpp] : 0;
      switch (ftype)
      {
         case 0: dst[i] = raw[i]; break;
         case 1: dst[i] = (uint8_t)(raw[i] - a); break;
         case 2: dst[i] = (uint8_t)(raw[i] - b); break;
         case 3: dst[i] = (uint8_t)(raw[i] - ((a + b) >> 1)); break;
         default: dst[i] = (uint8_t)(raw[i] - paeth_ref(a, b, c)); break;
      }
   }
}

/* Deflate through libretro-common's own backend, so the test needs no
 * zlib of its own.  Level 1: the compression ratio is irrelevant here
 * and CI runs this at -O0 under sanitizers. */
static uint8_t *deflate_all(const uint8_t *in, size_t in_len, size_t *out_len)
{
   const struct trans_stream_backend *be =
      trans_stream_get_deflate_deflate_backend();
   void *st;
   uint8_t *out;
   uint32_t rd = 0, wn = 0;
   size_t cap = in_len + (in_len / 2) + 4096;
   enum trans_stream_error err = TRANS_STREAM_ERROR_NONE;

   if (!be || !(st = be->stream_new()))
      return NULL;
   if (!(out = (uint8_t*)malloc(cap)))
   {
      be->stream_free(st);
      return NULL;
   }
   be->define(st, "level", 1);
   be->set_in(st, in, (uint32_t)in_len);
   be->set_out(st, out, (uint32_t)cap);
   if (!be->trans(st, true, &rd, &wn, &err)
         || err != TRANS_STREAM_ERROR_NONE
         || rd != (uint32_t)in_len)
   {
      be->stream_free(st);
      free(out);
      return NULL;
   }
   be->stream_free(st);
   *out_len = wn;
   return out;
}

/* ------------------------------------------------------------------ */
/* Image model                                                         */
/* ------------------------------------------------------------------ */

/* Sample values are a deterministic function of position and channel so
 * the expected ARGB output can be recomputed without storing it. */
static int palette_runs;
static image_cms_t *test_cms;
static const uint8_t linear_gamma[] = { 0, 1, 0x86, 0xa0 }; /* 100000 */

static unsigned sample_at(unsigned x, unsigned y, unsigned ch, unsigned maxv)
{
   unsigned v = (x * 37u + y * 101u + ch * 17u);
   if (palette_runs && x < 64)
      return (y + (x < 32 ? 0 : (x & 1) * 9)) & maxv;
   if (test_cms)
      v++; /* Give tRNS a nonblack sample that changes under gamma. */
   v ^= (v >> 5);
   return v % (maxv + 1u);
}

struct fmt
{
   int      color_type;
   unsigned depth;
   unsigned channels;
   const char *name;
};

static const struct fmt formats[] = {
   { 0, 1,  1, "gray1"    },
   { 0, 2,  1, "gray2"    },
   { 0, 4,  1, "gray4"    },
   { 0, 8,  1, "gray8"    },
   { 0, 16, 1, "gray16"   },
   { 2, 8,  3, "rgb8"     },
   { 2, 16, 3, "rgb16"    },
   { 3, 1,  1, "plt1"     },
   { 3, 2,  1, "plt2"     },
   { 3, 4,  1, "plt4"     },
   { 3, 8,  1, "plt8"     },
   { 4, 8,  2, "graya8"   },
   { 4, 16, 2, "graya16"  },
   { 6, 8,  4, "rgba8"    },
   { 6, 16, 4, "rgba16"   }
};

static uint32_t palette_entry(unsigned i)
{
   return 0xff000000u
        | ((uint32_t)((i * 7u)  & 0xff) << 16)
        | ((uint32_t)((i * 13u) & 0xff) <<  8)
        |  (uint32_t)((i * 29u) & 0xff);
}

/* What rpng is expected to produce for one pixel, in the ARGB8888
 * layout its !supports_rgba path emits. */
static uint32_t expect_pixel(const struct fmt *f, unsigned x, unsigned y)
{
   unsigned maxv = (f->depth >= 8) ? 255u : ((1u << f->depth) - 1u);
   switch (f->color_type)
   {
      case 0:
      {
         /* Sub-8-bit grays are scaled to 8 bits by the replication
          * multiplier; 16-bit keeps the high byte. */
         static const unsigned mul[9] = { 0, 0xff, 0x55, 0, 0x11, 0, 0, 0, 0x01 };
         unsigned v = sample_at(x, y, 0, maxv);
         if (f->depth < 8)
            v *= mul[f->depth];
         return 0xff000000u | (v * 0x010101u);
      }
      case 2:
      {
         unsigned r = sample_at(x, y, 0, maxv);
         unsigned g = sample_at(x, y, 1, maxv);
         unsigned b = sample_at(x, y, 2, maxv);
         return 0xff000000u | (r << 16) | (g << 8) | b;
      }
      case 3:
         return palette_entry(sample_at(x, y, 0, maxv));
      case 4:
      {
         unsigned g = sample_at(x, y, 0, maxv);
         unsigned a = sample_at(x, y, 1, maxv);
         return (a << 24) | (g * 0x010101u);
      }
      default:
      {
         unsigned r = sample_at(x, y, 0, maxv);
         unsigned g = sample_at(x, y, 1, maxv);
         unsigned b = sample_at(x, y, 2, maxv);
         unsigned a = sample_at(x, y, 3, maxv);
         return (a << 24) | (r << 16) | (g << 8) | b;
      }
   }
}

/* Pack one scanline of raw sample bytes for the given format. */
static void pack_row(uint8_t *dst, const struct fmt *f,
      unsigned y, unsigned width)
{
   unsigned x, c;
   unsigned maxv = (f->depth >= 8) ? 255u : ((1u << f->depth) - 1u);
   if (f->depth < 8)
   {
      unsigned per = 8u / f->depth;
      size_t   n   = ((size_t)width + per - 1) / per;
      memset(dst, 0, n);
      for (x = 0; x < width; x++)
      {
         unsigned v   = sample_at(x, y, 0, maxv);
         unsigned slot = x % per;
         dst[x / per] |= (uint8_t)(v << (8u - f->depth * (slot + 1u)));
      }
      return;
   }
   for (x = 0; x < width; x++)
      for (c = 0; c < f->channels; c++)
      {
         unsigned v = sample_at(x, y, c, maxv);
         if (f->depth == 16)
         {
            /* High byte carries the value the decoder keeps; the low
             * byte is deliberately different so a decoder that read the
             * wrong half would be caught. */
            dst[((size_t)x * f->channels + c) * 2 + 0] = (uint8_t)v;
            dst[((size_t)x * f->channels + c) * 2 + 1] = (uint8_t)(v ^ 0x5a);
         }
         else
            dst[(size_t)x * f->channels + c] = (uint8_t)v;
      }
}

static size_t row_bytes(const struct fmt *f, unsigned width)
{
   if (f->depth < 8)
   {
      unsigned per = 8u / f->depth;
      return ((size_t)width + per - 1) / per;
   }
   return (size_t)width * f->channels * (f->depth / 8);
}

static unsigned pixel_stride(const struct fmt *f)
{
   unsigned bpp = f->channels * f->depth / 8;
   return bpp ? bpp : 1;
}

/* With trns_key set, grey and RGB images carry a tRNS colour key equal
 * to pixel (0,0), and every pixel matching it decodes transparent.
 * With trns_oor also set, the key's first sample is one past the
 * depth's maximum instead: it can never match, nothing turns
 * transparent.  decode_rgba and decode_10bit pick the output layout
 * (the supports_rgba ABGR words; XRGB2101010 for 16-bit RGB). */
static int trns_key;
static int trns_oor;
static int trns_low_mismatch;
static int decode_rgba;
static int split_idat;
static int decode_10bit;

static int has_key(const struct fmt *f)
{
   return trns_key && (f->color_type == 0 || f->color_type == 2);
}

static int matches_key(const struct fmt *f, unsigned x, unsigned y)
{
   unsigned maxv = (f->depth >= 8) ? 255u : ((1u << f->depth) - 1u);
   unsigned c;
   if (trns_oor || trns_low_mismatch)
      return 0;
   for (c = 0; c < f->channels; c++)
      if (sample_at(x, y, c, maxv) != sample_at(0, 0, c, maxv))
         return 0;
   return 1;
}

static int add_trns(struct buf *b, const struct fmt *f)
{
   uint8_t key[6];
   unsigned maxv = (f->depth >= 8) ? 255u : ((1u << f->depth) - 1u);
   unsigned c;
   for (c = 0; c < f->channels; c++)
   {
      unsigned v = sample_at(0, 0, c, maxv);
      /* 16-bit samples are packed as v, v ^ 0x5a (see pack_row) */
      key[c * 2 + 0] = (uint8_t)(f->depth == 16 ? v : 0);
      key[c * 2 + 1] = (uint8_t)(f->depth == 16 ? (v ^ 0x5a) : v);
   }
   if (trns_low_mismatch)
      key[2 * trns_low_mismatch - 1] ^= 1;
   if (trns_oor) /* depth < 16: one past the largest sample */
   {
      unsigned oor = (f->depth == 8) ? 256u : (1u << f->depth);
      key[0] = (uint8_t)(oor >> 8);
      key[1] = (uint8_t)oor;
   }
   return chunk(b, "tRNS", key, (size_t)f->channels * 2);
}

/* Build a complete non-interlaced PNG with `ftype` forced on every row. */
static uint8_t *build_png(const struct fmt *f, unsigned width, unsigned height,
      int ftype, size_t *out_len)
{
   struct buf b;
   uint8_t ihdr[13];
   uint8_t *raw = NULL, *prev = NULL, *stream = NULL, *comp = NULL;
   uint8_t *plte = NULL;
   size_t pitch = row_bytes(f, width);
   size_t slen = 0, clen = 0;
   unsigned y, bpp = pixel_stride(f);
   int ok = 0;

   memset(&b, 0, sizeof(b));
   raw    = (uint8_t*)calloc(1, pitch ? pitch : 1);
   prev   = (uint8_t*)calloc(1, pitch ? pitch : 1);
   stream = (uint8_t*)malloc((pitch + 1) * (size_t)height);
   if (!raw || !prev || !stream)
      goto done;

   for (y = 0; y < height; y++)
   {
      uint8_t *row = stream + (size_t)y * (pitch + 1);
      pack_row(raw, f, y, width);
      row[0] = ftype < 0 ? (uint8_t)(3 + ((y / 3) & 1)) : (uint8_t)ftype;
      filter_row(row + 1, raw, y ? prev : NULL, pitch, bpp, row[0]);
      memcpy(prev, raw, pitch);
   }
   slen = (pitch + 1) * (size_t)height;

   be32(ihdr + 0, width);
   be32(ihdr + 4, height);
   ihdr[8]  = (uint8_t)f->depth;
   ihdr[9]  = (uint8_t)f->color_type;
   ihdr[10] = 0;
   ihdr[11] = 0;
   ihdr[12] = 0;

   if (!buf_add(&b, png_sig, sizeof(png_sig)))
      goto done;
   if (!chunk(&b, "IHDR", ihdr, sizeof(ihdr)))
      goto done;
   if (test_cms && !chunk(&b, "gAMA", linear_gamma, sizeof(linear_gamma)))
      goto done;
   if (f->color_type == 3)
   {
      unsigned n = 1u << f->depth, i;
      if (!(plte = (uint8_t*)malloc((size_t)n * 3)))
         goto done;
      for (i = 0; i < n; i++)
      {
         uint32_t e = palette_entry(i);
         plte[i * 3 + 0] = (uint8_t)(e >> 16);
         plte[i * 3 + 1] = (uint8_t)(e >> 8);
         plte[i * 3 + 2] = (uint8_t)e;
      }
      if (!chunk(&b, "PLTE", plte, (size_t)n * 3))
         goto done;
   }
   if (has_key(f) && !add_trns(&b, f))
      goto done;
   if (!(comp = deflate_all(stream, slen, &clen)))
      goto done;
   if (split_idat)
   {
      size_t off = 0;
      while (off < clen)
      {
         size_t n = off ? 1021 : 1;
         if (split_idat == 2 && off)
         {
            n = 127;
            if ((off - 1) % (3 * n) == 0 && !chunk(&b, "IDAT", comp, 0))
               goto done;
         }
         if (n > clen - off)
            n = clen - off;
         if (!chunk(&b, "IDAT", comp + off, n))
            goto done;
         off += n;
      }
   }
   else if (!chunk(&b, "IDAT", comp, clen))
      goto done;
   if (!chunk(&b, "IEND", NULL, 0))
      goto done;
   ok = 1;

done:
   free(raw); free(prev); free(stream); free(comp); free(plte);
   if (!ok)
   {
      free(b.p);
      return NULL;
   }
   *out_len = b.len;
   return b.p;
}

/* Adam7: seven passes of (x offset, y offset, x stride, y stride).  Each
 * pass is an independent sub-image with its own filter state and its own
 * scanline width, which is why the decoder has a separate driver for it -
 * and why nothing above reaches that driver. */
static const unsigned adam7[7][4] = {
   { 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 },
   { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 }
};

static unsigned pass_count(unsigned total, unsigned offset, unsigned stride)
{
   if (total <= offset)
      return 0;
   return (total - offset + stride - 1) / stride;
}

/* Pack one scanline of a pass, sampling the full-image grid at the
 * pass's stride so the expected pixels stay the same function of
 * position that expect_pixel() uses. */
static void pack_pass_row(uint8_t *dst, const struct fmt *f,
      unsigned pass, unsigned sy, unsigned pw)
{
   unsigned i, c;
   unsigned maxv = (f->depth >= 8) ? 255u : ((1u << f->depth) - 1u);
   unsigned xo = adam7[pass][0], yo = adam7[pass][1];
   unsigned xs = adam7[pass][2], ys = adam7[pass][3];
   unsigned y  = yo + sy * ys;
   if (f->depth < 8)
   {
      unsigned per = 8u / f->depth;
      size_t   n   = ((size_t)pw + per - 1) / per;
      memset(dst, 0, n);
      for (i = 0; i < pw; i++)
      {
         unsigned v    = sample_at(xo + i * xs, y, 0, maxv);
         unsigned slot = i % per;
         dst[i / per] |= (uint8_t)(v << (8u - f->depth * (slot + 1u)));
      }
      /* Padding in one pass must never become a later sample. */
      if (pw % per)
         dst[n - 1] |= (uint8_t)((1u << (8 - (pw % per) * f->depth)) - 1);
      return;
   }
   for (i = 0; i < pw; i++)
      for (c = 0; c < f->channels; c++)
      {
         unsigned v = sample_at(xo + i * xs, y, c, maxv);
         if (f->depth == 16)
         {
            dst[((size_t)i * f->channels + c) * 2 + 0] = (uint8_t)v;
            dst[((size_t)i * f->channels + c) * 2 + 1] = (uint8_t)(v ^ 0x5a);
         }
         else
            dst[(size_t)i * f->channels + c] = (uint8_t)v;
      }
}

/* Build an interlaced PNG with `ftype` forced on every row of every
 * pass.  Empty passes contribute nothing to the stream, which is itself
 * a case worth covering: at small widths several of the seven are
 * empty. */
static uint8_t *build_png_adam7(const struct fmt *f, unsigned width,
      unsigned height, int ftype, size_t *out_len)
{
   struct buf b;
   uint8_t ihdr[13];
   uint8_t *raw = NULL, *prev = NULL, *stream = NULL, *comp = NULL;
   uint8_t *plte = NULL;
   size_t maxpitch = row_bytes(f, width) + 8;
   size_t slen = 0, clen = 0, cap;
   unsigned pass, bpp = pixel_stride(f);
   int ok = 0;

   memset(&b, 0, sizeof(b));
   cap    = (maxpitch + 1) * (size_t)height * 2 + 64;
   raw    = (uint8_t*)calloc(1, maxpitch);
   prev   = (uint8_t*)calloc(1, maxpitch);
   stream = (uint8_t*)malloc(cap);
   if (!raw || !prev || !stream)
      goto done;

   for (pass = 0; pass < 7; pass++)
   {
      unsigned pw = pass_count(width,  adam7[pass][0], adam7[pass][2]);
      unsigned ph = pass_count(height, adam7[pass][1], adam7[pass][3]);
      size_t   pitch;
      unsigned sy;
      if (!pw || !ph)
         continue;
      pitch = row_bytes(f, pw);
      memset(prev, 0, pitch);
      for (sy = 0; sy < ph; sy++)
      {
         uint8_t *row = stream + slen;
         pack_pass_row(raw, f, pass, sy, pw);
         row[0] = ftype < 0 ? (uint8_t)(3 + ((sy / 3) & 1)) : (uint8_t)ftype;
         filter_row(row + 1, raw, sy ? prev : NULL, pitch, bpp, row[0]);
         memcpy(prev, raw, pitch);
         slen += pitch + 1;
      }
   }

   be32(ihdr + 0, width);
   be32(ihdr + 4, height);
   ihdr[8]  = (uint8_t)f->depth;
   ihdr[9]  = (uint8_t)f->color_type;
   ihdr[10] = 0;
   ihdr[11] = 0;
   ihdr[12] = 1;   /* Adam7 */

   if (!buf_add(&b, png_sig, sizeof(png_sig)))
      goto done;
   if (!chunk(&b, "IHDR", ihdr, sizeof(ihdr)))
      goto done;
   if (test_cms && !chunk(&b, "gAMA", linear_gamma, sizeof(linear_gamma)))
      goto done;
   if (f->color_type == 3)
   {
      unsigned n = 1u << f->depth, i;
      if (!(plte = (uint8_t*)malloc((size_t)n * 3)))
         goto done;
      for (i = 0; i < n; i++)
      {
         uint32_t e = palette_entry(i);
         plte[i * 3 + 0] = (uint8_t)(e >> 16);
         plte[i * 3 + 1] = (uint8_t)(e >> 8);
         plte[i * 3 + 2] = (uint8_t)e;
      }
      if (!chunk(&b, "PLTE", plte, (size_t)n * 3))
         goto done;
   }
   if (has_key(f) && !add_trns(&b, f))
      goto done;
   if (!(comp = deflate_all(stream, slen, &clen)))
      goto done;
   if (!chunk(&b, "IDAT", comp, clen))
      goto done;
   if (!chunk(&b, "IEND", NULL, 0))
      goto done;
   ok = 1;

done:
   free(raw); free(prev); free(stream); free(comp); free(plte);
   if (!ok)
   {
      free(b.p);
      return NULL;
   }
   *out_len = b.len;
   return b.p;
}

/* ------------------------------------------------------------------ */
/* Decode and compare                                                  */
/* ------------------------------------------------------------------ */

static uint32_t *decode(const uint8_t *png, size_t len, bool streaming,
      unsigned *w, unsigned *h)
{
   rpng_t   *rpng = rpng_alloc();
   uint32_t *data = NULL;
   int ret;
   if (!rpng)
      return NULL;
   if (!rpng_set_buf_ptr(rpng, (void*)png, len) || !rpng_start(rpng))
      goto fail;
   rpng_set_want_10bit(rpng, decode_10bit);
   if (streaming)
   {
      size_t avail = 33, floor = 0;
      rpng_set_avail(rpng, avail);
      do
      {
         size_t next;
         ret = rpng_stream_step(rpng, (void**)&data, w, h, decode_rgba != 0);
         next = rpng_stream_consumed(rpng);
         if (next < floor || next > avail) goto fail;
         floor = next;
         if (ret == IMAGE_PROCESS_WAIT)
         {
            if (avail == len) goto fail;
            avail += len - avail > 257 ? 257 : len - avail;
            rpng_set_avail(rpng, avail);
         }
      } while (ret == IMAGE_PROCESS_NEXT || ret == IMAGE_PROCESS_WAIT);
   }
   else
   {
      while (rpng_iterate_image(rpng)) { }
      if (!rpng_is_valid(rpng)) goto fail;
      do
      {
         ret = rpng_process_image(rpng, (void**)&data, len, w, h,
               decode_rgba ? true : false);
      } while (ret == IMAGE_PROCESS_NEXT);
   }
   if (ret != IMAGE_PROCESS_END) goto fail;
   rpng_free(rpng);
   return data;
fail:
   rpng_free(rpng);
   free(data);
   return NULL;
}

static int failures;

/* rpng_set_rows: the rows gathered, in order, once each */
struct rows_got
{
   uint8_t *img;
   unsigned w, h, next;
   int      bad, sized;
};

static bool rows_size_cb(void *user, unsigned w, unsigned h)
{
   struct rows_got *g = (struct rows_got*)user;
   g->sized++;
   g->w   = w;
   g->h   = h;
   g->img = (uint8_t*)malloc((size_t)w * h * 4);
   return g->img != NULL;
}

static void rows_done_cb(void *user, unsigned y, const uint8_t *px)
{
   struct rows_got *g = (struct rows_got*)user;
   if (y != g->next || y >= g->h)
   {
      g->bad = 1;
      return;
   }
   memcpy(g->img + (size_t)y * g->w * 4, px, (size_t)g->w * 4);
   g->next++;
}

/* The same decode with rpng_set_rows: the rows when it takes them, else
 * (10-bit) the image as without it.  Either way what comes back must be
 * what decode() gave - an interlaced image's rows too, in order. */
static void check_rows(const uint8_t *png, size_t len, const uint32_t *want,
      unsigned width, unsigned height, int interlaced, int ten,
      const char *name, int ftype)
{
   struct rpng_out_rows rows;
   struct rows_got      g;
   rpng_t   *rpng = rpng_alloc();
   uint32_t *data = NULL;
   unsigned  w = 0, h = 0;
   int ret = IMAGE_PROCESS_ERROR, declines = ten, ok;

   memset(&g, 0, sizeof(g));
   rows.size = rows_size_cb;
   rows.done = rows_done_cb;
   rows.user = &g;
   if (     rpng && rpng_set_buf_ptr(rpng, (void*)png, len)
         && rpng_set_rows(rpng, &rows) && rpng_start(rpng))
   {
      while (rpng_iterate_image(rpng));
      rpng_set_want_10bit(rpng, decode_10bit);
      do
      {
         ret = rpng_process_image(rpng, (void**)&data, len, &w, &h,
               decode_rgba ? true : false);
      } while (ret == IMAGE_PROCESS_NEXT);
   }
   rpng_free(rpng);
   if (declines)
      ok = ret == IMAGE_PROCESS_END && data && !g.sized
         && !memcmp(data, want, (size_t)width * height * 4);
   else
   {
      ok = ret == IMAGE_PROCESS_END && !data && g.sized == 1 && !g.bad
         && g.next == height && g.img;
#ifndef MSB_FIRST
      ok = ok && !memcmp(g.img, want, (size_t)width * height * 4);
#endif
   }
   if (!ok)
   {
      printf("FAIL %-8s w=%-5u h=%u f=%d i=%d: rpng_set_rows (%s)\n",
            name, width, height, ftype, interlaced,
            declines ? "declined" : "rows");
      failures++;
   }
   free(g.img);
   free(data);
}

/* expect_pixel in the layout decode_rgba / decode_10bit ask for */
static uint32_t expect_pixel_mode(const struct fmt *f,
      unsigned x, unsigned y)
{
   uint32_t v = expect_pixel(f, x, y);
   if (decode_10bit && f->depth == 16 && f->color_type == 2)
   {
      /* 16-bit samples are v, v ^ 0x5a (pack_row), scaled to 10 bits */
      uint32_t r = sample_at(x, y, 0, 255u);
      uint32_t g = sample_at(x, y, 1, 255u);
      uint32_t b = sample_at(x, y, 2, 255u);
      r = ((r << 8) | (r ^ 0x5a)) >> 6;
      g = ((g << 8) | (g ^ 0x5a)) >> 6;
      b = ((b << 8) | (b ^ 0x5a)) >> 6;
      return 0xc0000000u | (r << 20) | (g << 10) | b;
   }
   if (decode_rgba)
      v = (v & 0xff00ff00u) | ((v & 0xffu) << 16) | ((v >> 16) & 0xffu);
   return v;
}

/* Packed Adam7 expansion uses the tail of each destination row.
 * Keep the logical width distinct from a caller's padded stride. */
static void check_padded_adam7(const uint8_t *png, size_t len,
      const uint32_t *want, unsigned width, unsigned height)
{
   size_t stride = width + 5;
   uint32_t *dst = (uint32_t*)malloc(stride * height * sizeof(*dst));
   uint32_t *data = NULL;
   rpng_t *r = rpng_alloc();
   unsigned w = 0, h = 0, x, y;
   int ret;
   if (!r || !dst || !rpng_set_buf_ptr(r, (void*)png, len) || !rpng_start(r))
      goto fail;
   memset(dst, 0xa5, stride * height * sizeof(*dst));
   while (rpng_iterate_image(r)) { }
   if (!rpng_set_output(r, dst, stride))
      goto fail;
   rpng_set_want_10bit(r, decode_10bit);
   do
   {
      ret = rpng_process_image(r, (void**)&data, len, &w, &h, decode_rgba != 0);
   } while (ret == IMAGE_PROCESS_NEXT);
   if (ret != IMAGE_PROCESS_END || data != dst || w != width || h != height)
      goto fail;
   for (y = 0; y < h; y++)
   {
      if (memcmp(dst + stride * y, want + (size_t)w * y, w * sizeof(*dst)))
         goto fail;
      for (x = w; x < stride; x++)
         if (dst[stride * y + x] != 0xa5a5a5a5u)
            goto fail;
   }
   goto done;
fail:
   printf("FAIL padded Adam7 %ux%u\n", width, height);
   failures++;
done:
   free(dst);
   rpng_free(r);
}

static void check_image_mode(const struct fmt *f, unsigned width,
      unsigned height, int ftype, int interlaced)
{
   size_t len = 0;
   uint8_t *png = interlaced
      ? build_png_adam7(f, width, height, ftype, &len)
      : build_png(f, width, height, ftype, &len);
   uint32_t *got;
   unsigned dw = 0, dh = 0, x, y;

#if SIZE_MAX <= 0xFFFFFFFFu
   /* rpng refuses these on a 32-bit host */
   if (width > 0x4000u || height > 0x4000u)
   {
      if (png && (got = decode(png, len, false, &dw, &dh)))
      {
         printf("FAIL %-8s w=%-5u h=%u: decoded on a 32-bit host\n",
               f->name, width, height);
         failures++;
         free(got);
      }
      free(png);
      return;
   }
#endif
   if (!png)
   {
      printf("FAIL %-8s w=%-5u f=%d i=%d: could not build test image\n",
            f->name, width, ftype, interlaced);
      failures++;
      return;
   }
   if (!(got = decode(png, len, false, &dw, &dh)))
   {
      printf("FAIL %-8s w=%-5u h=%u f=%d: decode failed\n",
            f->name, width, height, ftype);
      failures++;
      free(png);
      return;
   }
   if (dw != width || dh != height)
   {
      printf("FAIL %-8s w=%-5u f=%d: got %ux%u\n",
            f->name, width, ftype, dw, dh);
      failures++;
      free(png); free(got);
      return;
   }
   for (y = 0; y < height; y++)
      for (x = 0; x < width; x++)
      {
         uint32_t want = expect_pixel_mode(f, x, y);
         uint32_t have = got[(size_t)y * width + x];
         if (has_key(f) && matches_key(f, x, y))
            want &= (decode_10bit && f->depth == 16 && f->color_type == 2)
               ? 0x3fffffffu : 0x00ffffffu;
         else if (test_cms && decode_10bit && f->depth == 16 && f->color_type == 2)
            image_cms_row_2101010(test_cms, &want, 1);
         else if (test_cms)
            image_cms_row(test_cms, &want, 1, decode_rgba != 0);
         if (want != have)
         {
            printf("FAIL %-8s w=%-5u f=%d: pixel (%u,%u) want %08x got %08x\n",
                  f->name, width, ftype, x, y,
                  (unsigned)want, (unsigned)have);
            failures++;
            free(png); free(got);
            return;
         }
      }
   {
      uint32_t *streamed = decode(png, len, true, &dw, &dh);
      if (!streamed || dw != width || dh != height
            || memcmp(streamed, got, (size_t)width * height * 4))
      {
         printf("FAIL streaming %s %ux%u filter %d Adam7 %d\n",
               f->name, width, height, ftype, interlaced);
         failures++;
      }
      free(streamed);
   }
   if (interlaced)
      check_padded_adam7(png, len, got, width, height);
   check_rows(png, len, got, width, height, interlaced,
         decode_10bit && f->depth == 16, f->name, ftype);
   free(png); free(got);
}

static void check_image(const struct fmt *f, unsigned width, unsigned height,
      int ftype)
{
   check_image_mode(f, width, height, ftype, 0);
}

int main(void)
{
   /* Widths 1..20 put the vector loops at zero or one iteration with a
    * tail of every possible length; the rest straddle the 4-, 8- and
    * 16-byte boundaries the kernels step by. */
   static const unsigned widths[] = {
      1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20,
      31, 33, 63, 65, 127, 257
   };
   unsigned fi, wi;
   int ft;
   size_t nfmt   = sizeof(formats) / sizeof(formats[0]);
   size_t nwidth = sizeof(widths)  / sizeof(widths[0]);
   unsigned cases = 0;

   for (fi = 0; fi < nfmt; fi++)
      for (wi = 0; wi < nwidth; wi++)
         for (ft = 0; ft < 5; ft++)
         {
            check_image(&formats[fi], widths[wi], 3, ft);
            cases++;
         }
   printf("%u format/width/filter combinations checked\n", cases);

   /* Taller images, so the paired-row unfilter runs and rows alternate
    * between the halves rpng_set_rows makes them in many times over */
   for (fi = 0; fi < nfmt; fi++)
      for (ft = 0; ft < 5; ft++)
      {
         check_image(&formats[fi], 33, 37, ft);
         check_image(&formats[fi], 64, 16, ft);
      }
   printf("taller images checked\n");

   /* Scanlines wider than the 32 KB inflate slice: 16384 RGB8 pixels is
    * 49153 bytes with the filter byte.  This is the shape that decoded
    * as black before 551ff75. */
   {
      static const unsigned wide_fmts[] = { 5, 13 }; /* rgb8, rgba8 */
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         check_image(&formats[wide_fmts[i]], 16384, 4, 1);
         check_image(&formats[wide_fmts[i]], 16384, 4, 4);
         check_image(&formats[wide_fmts[i]], 11000, 4, 4);
      }
      printf("6 wide-scanline images checked\n");
   }

   /* Adam7.  Widths below 8 leave several of the seven passes empty,
    * and heights below 8 leave others with a single row, so the small
    * sizes here are as much of the point as the large ones. */
   {
      static const unsigned iw[] = { 1, 2, 3, 5, 7, 8, 9, 15, 16, 17, 33, 64, 129 };
      static const unsigned ih[] = { 1, 2, 3, 5, 8, 9, 16, 17 };
      unsigned n = 0;
      for (fi = 0; fi < nfmt; fi++)
         for (wi = 0; wi < sizeof(iw) / sizeof(iw[0]); wi++)
         {
            unsigned hi = wi % (sizeof(ih) / sizeof(ih[0]));
            for (ft = 0; ft < 5; ft++)
            {
               check_image_mode(&formats[fi], iw[wi], ih[hi], ft, 1);
               n++;
            }
         }
      printf("%u interlaced combinations checked\n", n);
   }

   /* Every packed-byte remainder and each merge boundary, including
    * a final even sample with no corresponding odd sample. */
   for (fi = 0; fi < nfmt; fi++)
      if (formats[fi].depth < 8)
         for (wi = 1; wi <= 65; wi++)
            check_image_mode(&formats[fi], wi, 17, -1, 1);
   decode_10bit = 1;
   check_image_mode(&formats[6], 701, 301, 3, 1);
   decode_10bit = 0;

   /* Even the first two passes wrap at this size. */
   check_image_mode(&formats[14], 1025, 1057, 4, 1);
   /* Wide lines on both sides of the three-row history limit. */
   check_image_mode(&formats[14], 2305, 37, 3, 1);
   check_image_mode(&formats[14], 4097, 35, 4, 1);

   /* Split the zlib header before the first pixel. Exercise partial
    * input, multiple wraps and a final short fill with every filter. */
   decode_rgba = split_idat = 1;
   check_image_mode(&formats[13], 513, 1027, 3, 1);
   /* Draining the last pixel must not signal END before IEND.
    * Truncate within IEND and the preceding IDAT CRC. */
   {
      size_t len, cut;
      unsigned w, h;
      uint8_t *png = build_png(&formats[5], 71, 37, 0, &len);
      if (!png)
         return 1;
      for (cut = 1; cut <= 16; cut++)
      {
         uint32_t *pixels = decode(png, len - cut, true, &w, &h);
         if (pixels)
         {
            printf("FAIL streaming accepted PNG missing %u bytes\n",
                  (unsigned)cut);
            failures++;
            free(pixels);
         }
      }
      free(png);
   }
   /* Direct callback pairs overwrite the previous predictor with
    * their second row. Include a single pixel and changes in parity. */
   for (wi = 1; wi <= 17; wi++)
   {
      check_image_mode(&formats[13], wi, 67, -1, 0);
      check_image_mode(&formats[13], wi, 66, 4, 0);
   }
   /* One-fill grayscale rings share the output. Exercise the final
    * predictor and paired rows with fragmented input near the limit. */
   for (fi = 0; fi <= 4; fi++)
      for (ft = 0; ft < 5; ft++)
         check_image_mode(&formats[fi], 701, 89, ft, 0);
   for (wi = 1; wi <= 33; wi++)
   {
      check_image_mode(&formats[3], wi, 2, 2, 0);
      check_image_mode(&formats[4], wi, 2, 2, 0);
   }
   /* Solid, repeating-pair and mixed packed indices in the same row.
    * Exercise each vector remainder and partially filled final byte. */
   for (fi = 0; fi < 3; fi++) /* gray1..4 and plt1..4 */
   {
      palette_runs = 1;
      for (wi = 96; wi < 112; wi++)
      {
         check_image_mode(&formats[fi], wi, 17, 0, 0);
         check_image_mode(&formats[fi + 7], wi, 17, 0, 0);
      }
      palette_runs = 0;
      for (ft = 0; ft < 5; ft++)
      {
         check_image_mode(&formats[fi], 701, 301, ft, 0);
         check_image_mode(&formats[fi + 7], 701, 301, ft, 0);
      }
   }
   /* Exercise gray and gray-alpha Sub and Up with every vector remainder. */
   for (ft = 1; ft <= 2; ft++)
   {
      for (wi = 16; wi < 32; wi++)
      {
         check_image_mode(&formats[3], wi, 9, ft, 0);
         check_image_mode(&formats[4], wi, 9, ft, 0);
         check_image_mode(&formats[11], wi, 9, ft, 0);
         check_image_mode(&formats[12], wi, 9, ft, 0);
      }
      check_image_mode(&formats[3], 701, 301, ft, 0);
      check_image_mode(&formats[4], 701, 301, ft, 0);
      check_image_mode(&formats[11], 701, 301, ft, 0);
      check_image_mode(&formats[12], 701, 301, ft, 0);
   }
   /* The second Average row supplies the predictor across pairs. */
   for (wi = 2; wi <= 7; wi++)
      check_image_mode(&formats[6], wi, 9, 3, 0);
   check_image_mode(&formats[6], 701, 301, 3, 0);
   check_image_mode(&formats[5], 2, 9, 3, 0);
   check_image_mode(&formats[5], 701, 301, 3, 0);
   /* Exercise complete Sub blocks and every possible trailing pixel count. */
   for (wi = 0; wi < 16; wi++)
   {
      check_image_mode(&formats[5], 32 + wi, 9, 1, 0);
      check_image_mode(&formats[6], 32 + wi, 9, 1, 0);
   }
   check_image_mode(&formats[5], 701, 301, 2, 0);
   check_image_mode(&formats[6], 701, 301, 2, 0);
   for (ft = 0; ft < 5; ft++)
   {
      check_image_mode(&formats[13], 701, 301, ft, 0);
      check_image_mode(&formats[13], 256, 256, ft, 0);
      check_image_mode(&formats[13], 16385, 5, ft, 0);
   }
   /* Alternate runs of Average and Paeth across odd-sized ring fills. */
   check_image_mode(&formats[13], 733, 301, -1, 0);
   check_image_mode(&formats[13], 113, 119, -1, 0);
   decode_rgba = 0;
   check_image_mode(&formats[5], 701, 301, 2, 0);
   check_image_mode(&formats[6], 701, 301, 2, 0);
   /* The longest eligible in-place line, then a line one byte too
    * long. Cross several wraps with both paired and unpaired rows. */
   check_image_mode(&formats[3], 16383, 35, -1, 0);
   check_image_mode(&formats[3], 16384, 35, -1, 0);
   check_image_mode(&formats[10], 1023, 399, 0, 0);
   check_image_mode(&formats[6], 733, 301, -1, 0);
   /* In-place RGB rows hold their predecessor across ring wraps. */
   for (ft = 3; ft <= 4; ft++)
   {
      check_image_mode(&formats[5], 701, 301, ft, 0);
      check_image_mode(&formats[6], 701, 301, ft, 0);
      check_image_mode(&formats[13], 701, 301, ft, 0);
      check_image_mode(&formats[14], 16385, 5, ft, 0);
   }
   check_image_mode(&formats[5], 733, 301, 1, 0);
   check_image_mode(&formats[6], 733, 301, 1, 0);
   /* Empty chunks interrupt runs of equal-sized payloads. Cross
    * both the inline descriptor limit and the first heap capacity. */
   split_idat = 2;
   check_image_mode(&formats[13], 701, 301, 0, 0);
   split_idat = 0;

   /* Height one has no odd row to borrow. Cross the 64-pixel
    * conversion block and end on a partially filled packed byte. */
   for (fi = 0; fi < sizeof(formats) / sizeof(formats[0]); fi++)
      check_image_mode(&formats[fi], 523, 1, 1, 1);

   /* Alternate single and paired callback flushes with narrow even
    * samples, full pixels and an unpaired final even row. */
   for (fi = 0; fi < sizeof(formats) / sizeof(formats[0]); fi++)
   {
      check_image_mode(&formats[fi], 137, 67, -1, 0);
      check_image_mode(&formats[fi], 137, 67, -1, 1);
      /* A single odd row, then a pair with and without a final
       * even row. Narrow samples reuse the delivered odd slots. */
      check_image_mode(&formats[fi], 31, 2, 4, 1);
      check_image_mode(&formats[fi], 31, 6, 4, 1);
      check_image_mode(&formats[fi], 31, 7, 4, 1);
   }

   /* At 256 RGBA8 pixels the ring holds 128 full-width lines.
    * Adam7 filter tags push height 128 just beyond that capacity. */
   check_image_mode(&formats[13], 256, 127, 4, 1);
   check_image_mode(&formats[13], 256, 128, 4, 1);

   /* Adam7 reuses the buffer from its base at each pass boundary.
    * Cover exact fills, empty passes and a streaming seventh pass. */
   {
      static const unsigned big_fmts[] = { 5, 13 }; /* rgb8, rgba8 */
      unsigned i, n = 0;
      for (i = 0; i < 2; i++)
         for (ft = 0; ft < 5; ft++)
         {
            check_image_mode(&formats[big_fmts[i]], 1024, 257, ft, 1);
            check_image_mode(&formats[big_fmts[i]],  701, 300, ft, 1);
            n += 2;
         }
      /* Direct RGBA8 keeps pass seven's raw history across input
       * fragments, output extensions and a wrap on an odd width. */
      decode_rgba = 1;
      /* Alternate single and paired callback writes as the odd rows
       * reuse already delivered even rows. Cover both final parities. */
      check_image_mode(&formats[13], 137, 66, -1, 1);
      check_image_mode(&formats[13], 137, 67, -1, 1);
      n += 2;
      for (ft = 0; ft < 5; ft++)
      {
         check_image_mode(&formats[13], 701, 301, ft, 1);
         n++;
      }
      decode_rgba = 0;
      check_image_mode(&formats[14], 1, 32769, 4, 1);
      check_image_mode(&formats[13], 65537, 1, 1, 1);
      check_image_mode(&formats[4], 701, 301, 3, 1);
      n += 3;
      printf("%u large interlaced images checked\n", n);
   }

   /* tRNS colour keys on grey and RGB images, plain and interlaced */
   {
      static const unsigned kw[] = { 1, 3, 7, 16, 17, 33 };
      unsigned n = 0;
      trns_key = 1;
      for (fi = 0; fi < 7; fi++) /* gray1 .. rgb16 */
         for (wi = 0; wi < sizeof(kw) / sizeof(kw[0]); wi++)
            for (ft = 0; ft < 5; ft++)
            {
               check_image_mode(&formats[fi], kw[wi], 9, ft, 0);
               check_image_mode(&formats[fi], kw[wi], 9, ft, 1);
               n += 2;
            }
      /* the same keys in the ABGR and XRGB2101010 layouts */
      for (decode_rgba = 0; decode_rgba < 2; decode_rgba++)
         for (fi = 0; fi < 7; fi++)
            for (wi = 0; wi < sizeof(kw) / sizeof(kw[0]); wi++)
            {
               decode_10bit = !decode_rgba && formats[fi].depth == 16;
               check_image_mode(&formats[fi], kw[wi], 9, 4, 0);
               check_image_mode(&formats[fi], kw[wi], 9, 4, 1);
               n += 2;
            }
      decode_rgba  = 0;
      decode_10bit = 0;
      /* a key sample past the depth's range matches nothing */
      trns_oor = 1;
      for (fi = 0; fi < 7; fi++)
         if (formats[fi].depth < 16)
            for (wi = 0; wi < sizeof(kw) / sizeof(kw[0]); wi++)
            {
               check_image_mode(&formats[fi], kw[wi], 9, 0, 0);
               check_image_mode(&formats[fi], kw[wi], 9, 0, 1);
               n += 2;
            }
      trns_oor = 0;
      /* Gray16 must compare both bytes, even though only the high
       * byte is displayed. Include scalar and vector-sized rows. */
      trns_low_mismatch = 1;
      for (wi = 1; wi <= 17; wi++)
      {
         check_image_mode(&formats[4], wi, 9, 0, 0);
         check_image_mode(&formats[4], wi, 9, 2, 1);
         n += 2;
      }
      /* Flip one discarded bit in each RGB16 channel in turn.
       * Include exact matches in all three output layouts. */
      for (trns_low_mismatch = 0; trns_low_mismatch <= 3; trns_low_mismatch++)
         for (wi = 3; wi <= 9; wi++)
         {
            decode_rgba = 0;
            check_image_mode(&formats[6], wi, 9, 0, 0);
            decode_rgba = 1;
            check_image_mode(&formats[6], wi, 9, 1, 1);
            decode_rgba = 0;
            decode_10bit = 1;
            check_image_mode(&formats[6], wi, 9, 2, 0);
            decode_10bit = 0;
            n += 3;
         }
      trns_low_mismatch = 0;
      /* The transparent sample retains its original RGB. All other
       * samples follow the same transform as a full output row. */
      {
         struct image_cms_space sp;
         image_cms_space_srgb(&sp);
         image_cms_space_set_gamma(&sp, 1.0);
         test_cms = image_cms_new(&sp, IMAGE_CMS_10BIT);
         if (!test_cms)
            return 1;
         for (fi = 0; fi < 7; fi++)
         {
            check_image_mode(&formats[fi], 47, 17, 1, 0);
            check_image_mode(&formats[fi], 47, 17, 2, 1);
            n += 2;
         }
         for (decode_rgba = 0; decode_rgba < 2; decode_rgba++)
            for (fi = 0; fi < nfmt; fi++)
            {
               check_image_mode(&formats[fi], 1, 17, 4, 1);
               check_image_mode(&formats[fi], 79, 19, 3, 1);
            }
         decode_rgba = 0;
         decode_10bit = 1;
         check_image_mode(&formats[6], 79, 19, 3, 1);
         decode_10bit = 0;
         image_cms_free(test_cms);
         test_cms = NULL;
      }
      trns_key = 0;
      printf("%u colour-key combinations checked\n", n);
   }

   if (failures)
   {
      printf("rpng_decode_corpus_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("rpng_decode_corpus_test: all passed\n");
   return 0;
}
