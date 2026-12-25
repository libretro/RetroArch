/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rbmp.c).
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

/* rbmp -- BMP decoder (modified version of stb_image's BMP sources).
 *
 * What it implements: Windows BMP with core (12-byte) and
 * BITMAPINFOHEADER/V2/V3/V4/V5 (40/52/56/108/124-byte) headers, 1/4/8-bit
 * palettised (4/8-bit also RLE4/RLE8 compressed), 16-bit with
 * arbitrary channel bitfields (including Windows CE BI_ALPHABITFIELDS),
 * and 24/32-bit images, top-down and bottom-up row order, with all-alpha-zero
 * detection for 32-bit files that leave the alpha channel empty.
 * Windows info headers also accept uncompressed 2-bit Windows CE palettes.
 * Embedded PNG/JPEG payloads (BI_PNG/BI_JPEG) go to rpng/rjpeg
 * where they lie in the file, when those are built.  A V4/V5 header's
 * colour space (calibrated RGB, or an embedded ICC profile read where
 * it lies) is converted to sRGB: a palette once, other pixels a row
 * at a time as they are made.
 * OS/2 2.x 16/64-byte headers accept 1/4/8-bit palettes and 24-bit RGB,
 * including RLE4/RLE8/RLE24 with the full header.
 * What it does not implement: OS/2 Huffman compression, other OS/2
 * 2.x header lengths or linked external colour profiles. The matching
 * encoder (24/32-bit uncompressed) lives in
 * rbmp_encode.c. */

#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <stddef.h> /* ptrdiff_t on osx */
#include <stdlib.h>
#include <string.h>
#include <limits.h> /* INT_MAX */

#include <retro_inline.h>
#include <retro_endianness.h>

#include <formats/image.h>
#include <formats/image_cms.h>
#include <formats/rbmp.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#ifdef HAVE_RJPEG
#include <formats/rjpeg.h>
#endif

#if defined(HAVE_RPNG) || defined(HAVE_RJPEG)
#define RBMP_HAVE_EMBED
#endif

/* bV4CSType */
#define RBMP_LCS_CALIBRATED_RGB 0
#define RBMP_LCS_EMBEDDED       0x4D424544u /* 'MBED' */

/* biCompression values */
#define RBMP_BI_JPEG 4
#define RBMP_BI_PNG  5
#define RBMP_BI_ALPHABITFIELDS 6

/* truncate int to byte without warnings */
#define RBMP_BYTECAST(x)  ((unsigned char) ((x) & 255))

typedef struct
{
   unsigned char *img_buffer;
   unsigned char *img_buffer_end;
   unsigned char *img_buffer_original;
   uint32_t img_x;
   uint32_t img_y;
} rbmp_context;

struct rbmp
{
   uint8_t      *buff_data;
   uint32_t     *output_image;
   uint32_t     *spare;
   size_t        spare_bytes;
   rbmp_context  s;              /* stream cursor, latched at begin */
   uint32_t      pal32[256];     /* palette modes: entry -> pixel */
   unsigned int  mr, mg, mb, ma;
   int bpp, flip_vertically, pad, width, easy;
   /* RLE4/RLE8: column the next row starts at, blank rows still to
    * write before it, and whether the data has ended */
   int rle_x, rle_skip, rle_done;
   int rshift, gshift, bshift, ashift;
   int rcount, gcount, bcount, acount;
   /* Bitmask modes whose channels are each a contiguous run of at most
    * eight bits (565, 555, 4444, custom 8888): the expanded byte of
    * every possible channel value, built once at begin, replaces the
    * per-pixel shift-and-replicate.  Index is (v >> lut_lo) & lut_im. */
   unsigned char lut[4][256];
   unsigned char lut_lo[4], lut_im[4];
   int use_lut;
   unsigned char all_a;
   int swap_rb;                  /* supports_rgba latched at begin */
   int phase;
   int row;                      /* row cursor */
   size_t fixup_k;               /* opaque-fixup cursor */
   /* Partial-buffer decode (rbmp_set_avail).  s.img_buffer_end is the
    * cursor's hard stop and is set to the resident frontier rather
    * than the file's end, so the decoder's existing bounds checks
    * double as the wall; true_end remembers where the data actually
    * ends, which is what tells a stall apart from a truncated file.
    * A caller that never calls set_avail leaves avail_set false and
    * nothing below changes behaviour. */
   unsigned char *true_end;
   size_t         avail_req;    /* frontier asked for, clamped at IDLE */
   bool           avail_set;
   bool           need_more;
   /* rbmp_set_rows: where the rows go (NULL once declined or done), the
    * row they are made in, and whether they are made opaque - the
    * whole-image fixup, decided before the first row from the file */
   const struct rbmp_rows *rows;
   uint32_t      *rows_row;
   size_t         rows_row_w;
   bool           rows_opaque;
   bool           rows_wait;    /* begin wants more of the file first */
   /* The file's colour space to sRGB, for truecolour rows (a palette
    * is converted at begin and needs none); NULL: nothing to do */
   image_cms_t   *cms;
#ifdef RBMP_HAVE_EMBED
   /* BI_JPEG/BI_PNG: the payload's decoder over the file where it
    * lies, at embed_off; embed_step 0 header, 1 iterate, 2 process */
   void          *embed;
   size_t         embed_off;
   int            embed_kind;
   int            embed_step;
#ifdef HAVE_RPNG
   struct rpng_out_rows embed_png_rows;
#endif
#ifdef HAVE_RJPEG
   struct rjpeg_rows    embed_jpg_rows;
#endif
#endif
};

static INLINE unsigned char rbmp_get8(rbmp_context *s)
{
   if (s->img_buffer < s->img_buffer_end)
      return *s->img_buffer++;

   return 0;
}

static void rbmp_skip(rbmp_context *s, int n)
{
   ptrdiff_t remaining;
   if (n < 0)
   {
      s->img_buffer = s->img_buffer_end;
      return;
   }
   /* Clamp to remaining input to avoid pointer arithmetic beyond
    * img_buffer_end (UB per C99).  Subsequent rbmp_get8 calls
    * check "buffer < buffer_end" and parse as EOF. */
   remaining = s->img_buffer_end - s->img_buffer;
   if ((ptrdiff_t)n > remaining)
      s->img_buffer = s->img_buffer_end;
   else
      s->img_buffer += n;
}

static int rbmp_get16le(rbmp_context *s)
{
   /* Sequenced explicitly: two side-effecting reads in one expression
    * have no sequence point between them, so their order is
    * unspecified and the halves can swap.  See rbmp_get32le below. */
   int lo = rbmp_get8(s);
   int hi = rbmp_get8(s);
   return lo + (hi << 8);
}

/* Read a 32-bit little-endian value as two 16-bit halves.
 *
 * This was a macro expanding to
 *    (rbmp_get16le(s) + (rbmp_get16le(s) << 16))
 * which places two side-effecting calls in one expression with no
 * sequence point between them.  Their relative order is unspecified,
 * so a compiler is free to evaluate the high half first and the two
 * halves get swapped - a header field of 40 reads back as 2621440,
 * and every 32-bit BMP field is misparsed.  It happened to work with
 * the ordering GCC picked at the usual optimisation levels, but it is
 * not something the language guarantees: building with sanitizers
 * instrumented (which perturbs the order) already flips it, and so
 * could a different compiler, target or -O level.
 *
 * Sequence the reads explicitly. */
static INLINE uint32_t rbmp_get32le(rbmp_context *s)
{
   uint32_t lo = (uint32_t)rbmp_get16le(s);
   uint32_t hi = (uint32_t)rbmp_get16le(s);
   return lo + (hi << 16);
}
#define RBMP_GET32LE(s) rbmp_get32le(s)

/* Microsoft/Windows BMP image */

/* returns 0..31 for the highest set bit */
static int rbmp_high_bit(unsigned int z)
{
   int n=0;
   if (z == 0)
      return -1;

   if (z >= 0x10000)
   {
      n  += 16;
      z >>= 16;
   }
   if (z >= 0x00100)
   {
      n  +=  8;
      z >>=  8;
   }
   if (z >= 0x00010)
   {
      n  +=  4;
      z >>=  4;
   }
   if (z >= 0x00004)
   {
      n  +=  2;
      z >>=  2;
   }
   if (z >= 0x00002)
      n +=  1;
   return n;
}

static int rbmp_bitcount(unsigned int a)
{
   a = (a & 0x55555555) + ((a >>  1) & 0x55555555); /* max 2 */
   a = (a & 0x33333333) + ((a >>  2) & 0x33333333); /* max 4 */
   a = (a + (a >> 4)) & 0x0f0f0f0f; /* max 8 per 4, now 8 bits */
   a = (a + (a >> 8));              /* max 16 per 8 bits */
   a = (a + (a >> 16));             /* max 32 per 8 bits */
   return a & 0xff;
}

static int rbmp_shiftsigned(int v, int shift, int bits)
{
   int ret;
   int z = bits;

   if (shift < 0)
      v <<= -shift;
   else
      v >>= shift;

   ret = v;

   while (z < 8)
   {
      ret += v >> z;
      z   += bits;
   }
   return ret;
}

/* Fill one channel's expansion table; false when the mask is not a
 * contiguous run of at most eight bits.  Entries come from the same
 * rbmp_shiftsigned call the per-pixel path makes, so the output is
 * identical. */
static bool rbmp_build_lut(unsigned char *lut, unsigned char *lo_out,
      unsigned char *im_out, unsigned m, int shift, int count)
{
   int lo, k, n;
   if (count < 1 || count > 8)
      return false;
   lo = rbmp_high_bit(m) + 1 - count;
   if (lo < 0 || (m >> lo) != (1u << count) - 1u)
      return false;
   n = 1 << count;
   for (k = 0; k < n; ++k)
      lut[k] = RBMP_BYTECAST(rbmp_shiftsigned(
               (int)((unsigned)k << lo), shift, count));
   *lo_out = (unsigned char)lo;
   *im_out = (unsigned char)(n - 1);
   return true;
}

/* --- sliced decode ------------------------------------------------ *
 * rbmp_begin parses the header, converts any palette and allocates the
 * surface; each later call fills a bounded run of rows.  The two row
 * bodies below are the originals verbatim - only the enclosing loops
 * changed - so the locals they read are aliased out of the handle on
 * entry and the mutated ones written back on exit. */

#define RBMP_PHASE_IDLE  0
#define RBMP_PHASE_PAL   1
#define RBMP_PHASE_RAW   2
#define RBMP_PHASE_FIXUP 3
#define RBMP_PHASE_RLE   4
#define RBMP_PHASE_EMBED 5

/* Output texels per call; see rtga.c for the sizing argument.  BMP runs
 * 200-600 Mtexel/s depending on depth, so 64K texels is well under a
 * tenth of a frame. */
#define RBMP_TEXELS_PER_CALL 65536

/* BI_RGB has no masks in the file: the standard layout
 * (stbi__bmp_set_mask_defaults).  32bpp is BGRx with the 4th byte taken
 * as alpha - the all-zero-alpha fixup handles files that leave it 0;
 * 16bpp is X1R5G5B5. */
static void rbmp_default_masks(int bpp, unsigned *mr, unsigned *mg,
      unsigned *mb, unsigned *ma)
{
   if (bpp == 32)
   {
      *mr = 0xffu << 16;
      *mg = 0xffu << 8;
      *mb = 0xffu;
      *ma = 0xffu << 24;
   }
   else
   {
      *mr = 31u << 10;
      *mg = 31u << 5;
      *mb = 31u;
      *ma = 0;
   }
}

/* BI_JPEG/BI_PNG: the payload is a whole file of its own from the
 * pixel offset to the end; its decoder starts in the embed phase */
static bool rbmp_embed_begin(rbmp_t *bmp, int compress, int offset,
      int hsz)
{
#ifdef RBMP_HAVE_EMBED
   size_t total = (size_t)(bmp->true_end - bmp->buff_data);
#ifndef HAVE_RPNG
   if (compress == RBMP_BI_PNG)
      return false;
#endif
#ifndef HAVE_RJPEG
   if (compress == RBMP_BI_JPEG)
      return false;
#endif
   if (offset < 14 + hsz || (size_t)offset >= total)
      return false;
   bmp->embed_off  = (size_t)offset;
   bmp->embed_kind = compress;
   bmp->embed_step = 0;
   bmp->phase      = RBMP_PHASE_EMBED;
   return true;
#else
   (void)bmp;
   (void)compress;
   (void)offset;
   (void)hsz;
   return false;
#endif
}

/* The V4/V5 colour space to sRGB in bmp->cms, NULL when there is
 * nothing to change or the space is broken (the image is then left
 * as it is).  False while an embedded profile is still to arrive. */
static bool rbmp_cms_begin(rbmp_t *bmp, uint32_t type,
      const double *xyz, const double *gamma, uint32_t off, uint32_t size)
{
   struct image_cms_space sp;
   int c;

   image_cms_free(bmp->cms);
   bmp->cms = NULL;
   image_cms_space_srgb(&sp);
   if (type == RBMP_LCS_EMBEDDED)
   {
      /* Placed from the V5 header's start, the file's 14th byte, and
       * read there */
      size_t total = (size_t)(bmp->true_end - bmp->buff_data);
      size_t start = 14 + (size_t)off;
      if (!size || start > total || size > total - start)
         return true;
      if (bmp->s.img_buffer_end < bmp->buff_data + start + size)
         return false;
      if (!image_cms_space_from_icc(&sp, bmp->buff_data + start, size))
         return true;
   }
   else if (type == RBMP_LCS_CALIBRATED_RGB)
   {
      /* No endpoints: sRGB's primaries; no gamma: sRGB's curve */
      for (c = 0; c < 9 && xyz[c] == 0.0; c++) { }
      if (c < 9 && !image_cms_space_set_endpoints(&sp, xyz))
         return true;
      for (c = 0; c < 3; c++)
      {
         struct image_cms_space g;
         image_cms_space_set_gamma(&g, gamma[c]);
         sp.curve[c] = g.curve[c];
      }
   }
   else
      return true;
   bmp->cms = image_cms_new(&sp, 0);
   return true;
}

static bool rbmp_begin(rbmp_t *bmp, bool supports_rgba)
{
   rbmp_context *s = &bmp->s;
   uint32_t *output;
   int bpp, flip_vertically, pad, offset, hsz;
   int psize=0,i,j,width,rle=0;
   int explicit_alpha = 0;
   unsigned int mr=0,mg=0,mb=0,ma=0;
   /* V4/V5 colour space; any other value of cs_type than these two
    * (sRGB, the system's, a linked profile) is left as sRGB */
   uint32_t cs_type = 0x73524742u, cs_off = 0, cs_size = 0;
   double   cs_xyz[9], cs_gamma[3];

   memset(cs_xyz, 0, sizeof(cs_xyz));
   memset(cs_gamma, 0, sizeof(cs_gamma));

   /* Corrupt BMP? */
   if (rbmp_get8(s) != 'B' || rbmp_get8(s) != 'M')
      return false;

   /* discard filesize */
   rbmp_get16le(s);
   rbmp_get16le(s);
   /* discard reserved */
   rbmp_get16le(s);
   rbmp_get16le(s);

   offset = (uint32_t)RBMP_GET32LE(s);
   hsz    = (uint32_t)RBMP_GET32LE(s);

   /* BMP type not supported? */
   if (hsz != 12 && hsz != 16 && hsz != 40 && hsz != 52
         && hsz != 56 && hsz != 64 && hsz != 108 && hsz != 124)
      return false;

   if (hsz == 12)
   {
      s->img_x = rbmp_get16le(s);
      s->img_y = rbmp_get16le(s);
   }
   else
   {
      s->img_x = (uint32_t)RBMP_GET32LE(s);
      s->img_y = (uint32_t)RBMP_GET32LE(s);
   }

   /* Bad BMP? */
   if (rbmp_get16le(s) != 1)
      return false;

   bpp = rbmp_get16le(s);
   if (hsz == 12 && bpp == 2)
      return false;

   if ((hsz == 16 || hsz == 64)
         && (s->img_x > INT_MAX || s->img_y > INT_MAX
            || (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 24)
            || offset < 14 + hsz || bmp->true_end - bmp->buff_data < 14 + hsz))
      return false;

   /* img_y can legitimately be a negative int (top-down BMP).
    * Pre-patch the code did abs((int)s->img_y) -- if the uint32
    * happened to be 0x80000000, the cast to int is INT_MIN and
    * abs(INT_MIN) is undefined behaviour.  Detect that case and
    * treat as bottom-up zero-height (rejected by the overflow
    * guard below). */
   if (s->img_y == 0x80000000u)
      return false;
   flip_vertically = ((int) s->img_y) > 0;
   s->img_y        = (uint32_t)abs((int) s->img_y);

   if (hsz == 12 || hsz == 16)
   {
      /* Core palettes use triples; OS/2 2.x uses four-byte RGB2 entries. */
      if (bpp < 24)
         psize = (offset - 14 - hsz) / (hsz == 12 ? 3 : 4);
   }
   else
   {
      int compress = (uint32_t)RBMP_GET32LE(s);
      explicit_alpha = compress == RBMP_BI_ALPHABITFIELDS;
      if (bpp == 2 && compress != 0)
         return false;
      /* OS/2 assigns 3 and 4 to Huffman and RLE24, not Windows masks/JPEG. */
      if (hsz == 64)
      {
         if (compress == 4 && bpp == 24)
            rle = 1;
         else if (compress != 0 && compress != 1 && compress != 2)
            return false;
      }

      if (hsz != 64 && (compress == RBMP_BI_JPEG || compress == RBMP_BI_PNG))
         return rbmp_embed_begin(bmp, compress, offset, hsz);
      if (compress == RBMP_BI_ALPHABITFIELDS
            && ((bpp != 16 && bpp != 32) || hsz == 52))
         return false;
      /* RLE8 (1) is 8-bit and RLE4 (2) 4-bit only, and always
       * bottom-up */
      if (compress == 1 || compress == 2)
      {
         if (bpp != (compress == 1 ? 8 : 4) || !flip_vertically)
            return false;
         rle = 1;
      }

      /* discard sizeof */
      rbmp_get16le(s);
      rbmp_get16le(s);
      /* discard hres */
      rbmp_get16le(s);
      rbmp_get16le(s);
      /* discard vres */
      rbmp_get16le(s);
      rbmp_get16le(s);
      /* discard colors used */
      rbmp_get16le(s);
      rbmp_get16le(s);
      /* discard max important */
      rbmp_get16le(s);
      rbmp_get16le(s);

      if (hsz == 64)
      {
         rbmp_skip(s, 4); /* units and reserved */
         if (rbmp_get16le(s) != 0) /* bottom-up recording only */
            return false;
         rbmp_skip(s, 10); /* halftoning metadata */
         if (RBMP_GET32LE(s) != 0) /* RGB2 colour encoding */
            return false;
         rbmp_skip(s, 4); /* application identifier */
      }
      else if (hsz == 40 || hsz == 52 || hsz == 56)
      {
         /* V2 embeds RGB masks; V3 also embeds alpha. Only the
          * 40-byte header stores bitfield masks after the header. */
         if (hsz >= 52)
         {
            mr = (uint32_t)RBMP_GET32LE(s);
            mg = (uint32_t)RBMP_GET32LE(s);
            mb = (uint32_t)RBMP_GET32LE(s);
            if (hsz == 56)
               ma = (uint32_t)RBMP_GET32LE(s);
         }
         if (bpp == 16 || bpp == 32)
         {
            switch (compress)
            {
               case 0:
                  rbmp_default_masks(bpp, &mr, &mg, &mb, &ma);
                  break;
               case 3:
               case RBMP_BI_ALPHABITFIELDS:
                  if (hsz == 40)
                  {
                     mr = (uint32_t)RBMP_GET32LE(s);
                     mg = (uint32_t)RBMP_GET32LE(s);
                     mb = (uint32_t)RBMP_GET32LE(s);
                     if (compress == RBMP_BI_ALPHABITFIELDS)
                     {
                        if (offset < 70 || bmp->true_end - bmp->buff_data < 70)
                           return false;
                        ma = (uint32_t)RBMP_GET32LE(s);
                     }
                  }
                  /* not documented, but generated by
                   * Photoshop and handled by MS Paint */
                  /* Bad BMP ?*/
                  if (mr == mg && mg == mb)
                     return false;
                  break;
               default:
                  /* Bad BMP? */
                  return false;
            }
         }
      }
      else
      {
         mr = (uint32_t)RBMP_GET32LE(s);
         mg = (uint32_t)RBMP_GET32LE(s);
         mb = (uint32_t)RBMP_GET32LE(s);
         ma = (uint32_t)RBMP_GET32LE(s);
         cs_type = (uint32_t)RBMP_GET32LE(s);
         /* Endpoints (FXPT2DOT30), then gamma (16.16) */
         for (i = 0; i < 9; ++i)
            cs_xyz[i] = (double)(uint32_t)RBMP_GET32LE(s) / 1073741824.0;
         for (i = 0; i < 3; ++i)
            cs_gamma[i] = (double)(uint32_t)RBMP_GET32LE(s) / 65536.0;
         if (hsz == 124)
         {
            /* intent, then the profile's place from the header */
            rbmp_get16le(s);
            rbmp_get16le(s);
            cs_off  = (uint32_t)RBMP_GET32LE(s);
            cs_size = (uint32_t)RBMP_GET32LE(s);
            /* Discard reserved */
            rbmp_get16le(s);
            rbmp_get16le(s);
         }
         /* The V4/V5 mask fields only mean something for BI_BITFIELDS;
          * BI_RGB writers (GIMP, ImageMagick) leave them zero, which
          * read as masks rejected every 16/32bpp file. */
         if (compress == 0 && (bpp == 16 || bpp == 32))
            rbmp_default_masks(bpp, &mr, &mg, &mb, &ma);
      }
      if (compress == RBMP_BI_ALPHABITFIELDS && !ma)
         return false;
      if (bpp < 16)
         psize = (offset - 14 - hsz) >> 2;
   }

   /* Always output as uint32 (4 bytes per pixel).
    *
    * Pre-patch this multiplied two uint32_t dimensions at uint32_t
    * width, so img_x * img_y silently wrapped on 32-bit -- e.g.
    * 0x10001 * 0x10000 = 0x100010000 wraps to 0x10000, and the
    * subsequent malloc returned a 256 KiB buffer that the pixel
    * decode loop wrote off the end of (4 GiB+ of writes).
    *
    * BMP dimensions come from 32-bit header fields, so unlike TGA's
    * 16-bit ones the product can overflow even a 64-bit size_t
    * (0xFFFFFFFF squared, times four, is ~64 EiB).  The
    * multiplication therefore has to be checked rather than merely
    * widened - but the check should bound what is *addressable*, not
    * what someone guessed a realistic asset looks like.  A fixed
    * 0x4000 ceiling refused large scans and renders outright, leaving
    * no thumbnail at all, and "far beyond any realistic libretro
    * asset" is not a safe assumption to make on a user's behalf.
    *
    * Divide instead of multiply so nothing can wrap: if the pixel
    * count exceeds SIZE_MAX/4 the RGBA buffer is unrepresentable on
    * this host and the file is refused; otherwise let the allocation
    * decide, and a request the host cannot satisfy fails at malloc,
    * which is handled below.  On a 32-bit host that division-based
    * ceiling is itself the old wrap guard, now exact rather than
    * approximate. */
   if (s->img_x == 0 || s->img_y == 0)
      return false;
   {
      size_t max_px = (size_t)-1 / sizeof(uint32_t);
      if ((size_t)s->img_x > max_px / (size_t)s->img_y)
         return false;
   }

   /* The dimensions are representable, but that alone does not make
    * them real: they are attacker-controlled header fields, and letting
    * the allocation decide only works where an over-large request
    * actually fails.  Under Linux overcommit it does not - a 128-byte
    * file declaring 0x10001 x 0x10000 gets a 16 GiB mapping and the
    * decoder then faults it all in, one zero-filled row at a time, for
    * an out-of-memory kill or a very long stall from a trivially small
    * input.
    *
    * A declared image cannot need more pixel data than the file has
    * left to give, so require the input to hold what it claims: one
    * padded row stride per row, from the pixel-data offset onwards.
    * That is a property of the file rather than a guess about what a
    * realistic asset looks like, so it refuses nothing a real decode
    * would have produced - a genuinely large BMP carries genuinely
    * large pixel data and still loads.  Rows are computed in size_t
    * from values already bounded above, so nothing here can wrap. */
   {
      /* The whole file, not the resident frontier: this rejects a
       * header whose stated geometry cannot fit the data that exists,
       * which is a property of the file.  Measuring it against a
       * partially filled buffer would reject every prefix of a
       * perfectly good image. */
      size_t total     = (size_t)((bmp->avail_set ? bmp->true_end
                                                  : s->img_buffer_end)
                        - s->img_buffer_original);
      size_t data_off  = (offset > 0) ? (size_t)offset : 0;
      size_t row_bits  = (size_t)s->img_x * (size_t)((bpp > 0) ? bpp : 1);
      size_t row_bytes = ((row_bits + 31) / 32) * 4; /* 4-byte aligned rows */

      if (data_off >= total)
         return false;
      if (rle)
      {
         /* A run gives at most 255 pixels for 2 bytes.  End-of-line,
          * delta and end-of-bitmap leave pixels undefined, so allow
          * twice that, and refuse a file that leaves most of a large
          * image undefined rather than allocating it. */
         if (     (size_t)s->img_x * (size_t)s->img_y / 255
               >  total - data_off)
            return false;
      }
      else if (row_bytes > (total - data_off) / (size_t)s->img_y)
         return false;
   }

   /* rbmp_set_rows: the rows go to the caller rather than an image,
    * unless the caller declines the size.  A 32-bit image with an
    * 8-bit alpha is forced opaque when every alpha is 0 (the fixup
    * below), which only the whole file can tell: with the whole file
    * here its alpha bytes are read now, and the rows made opaque or
    * not from the first; with only a prefix here, begin waits for the
    * rest (nothing is taken before this point, so it starts again),
    * the caller not yet asked anything. */
   if (!rbmp_cms_begin(bmp, cs_type, cs_xyz, cs_gamma, cs_off, cs_size))
   {
      /* Its profile lies past the frontier: from the start once here */
      bmp->rows_wait = true;
      return false;
   }

   bmp->rows_opaque = false;
   if (bmp->rows)
   {
      bool fixup = !explicit_alpha && bpp == 32 && ma == 0xffu << 24;
      if (fixup && s->img_buffer_end < bmp->true_end)
      {
         bmp->rows_wait = true;
         return false;
      }
      if (     bmp->rows->size
            && !bmp->rows->size(bmp->rows->user, s->img_x, s->img_y))
         bmp->rows = NULL;
      else
      {
         if (fixup)
         {
            /* Past the file's end the pixels decode as 0, as here */
            const unsigned char *p   = s->img_buffer_original
                                     + ((offset > 0) ? offset : 0);
            const unsigned char *end = s->img_buffer_end;
            unsigned char        any = 0;
            if ((size_t)(end - p) / 4 > (size_t)s->img_x * s->img_y)
               end = p + (size_t)s->img_x * s->img_y * 4;
            /* One alpha that is not 0 settles it: stop there, testing
             * a block of 16 pixels at a time rather than every byte */
            for (p += 3; !any && end - p >= 64; p += 64)
               any = p[0]  | p[4]  | p[8]  | p[12] | p[16] | p[20]
                   | p[24] | p[28] | p[32] | p[36] | p[40] | p[44]
                   | p[48] | p[52] | p[56] | p[60];
            for (; !any && p < end; p += 4)
               any = *p;
            bmp->rows_opaque = !any;
         }
      }
   }

   if (!bmp->rows)
   {
      size_t bytes = (size_t)s->img_x * s->img_y * sizeof(uint32_t);
      if (bmp->spare && bmp->spare_bytes >= bytes)
      {
         output = bmp->spare;
         bmp->spare = NULL;
      }
      else
      {
         if (bmp->spare)
         {
            free(bmp->spare);
            bmp->spare = NULL;
         }
         bmp->spare_bytes = bytes;
         output = (uint32_t*)malloc(bytes);
      }
      if (!output)
         return false;
      bmp->output_image = output;
   }

   bmp->flip_vertically = flip_vertically;
   bmp->bpp             = bpp;
   bmp->swap_rb         = supports_rgba ? 1 : 0;
   bmp->mr              = mr;
   bmp->mg              = mg;
   bmp->mb              = mb;
   bmp->ma              = ma;
   /* Explicit alpha must retain an entirely transparent image. */
   bmp->all_a           = explicit_alpha ? 255 : 0;
   bmp->row             = 0;
   bmp->fixup_k         = 0;

   if (rle && bpp == 24)
   {
      rbmp_skip(s, offset - (int)(s->img_buffer - s->img_buffer_original));
      bmp->width = bmp->pad = 0;
      bmp->phase = RBMP_PHASE_RLE;
      bmp->rle_x = bmp->rle_skip = bmp->rle_done = 0;
      return true;
   }

   if (bpp < 16)
   {
      /* Palette mode: pre-convert palette to uint32 in target byte order */
      uint32_t *pal32 = bmp->pal32;

      if (psize <= 0 || psize > 256)
      {
         return false;
      }

      for (i = 0; i < psize; ++i)
      {
         unsigned char b = rbmp_get8(s);
         unsigned char g = rbmp_get8(s);
         unsigned char r = rbmp_get8(s);
         if (hsz != 12)
            rbmp_get8(s);
         if (supports_rgba)
            pal32[i] = 0xFF000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | r;
         else
            pal32[i] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
      }

      /* An index past a short palette reads opaque black, not
       * whatever the previous image on this handle left there. */
      for (; i < (1 << bpp) && i < 256; ++i)
         pal32[i] = 0xFF000000u;

      /* The colour space once, on the palette, rather than a pixel at
       * a time */
      if (bmp->cms)
      {
         image_cms_row(bmp->cms, pal32, (size_t)i, supports_rgba);
         image_cms_free(bmp->cms);
         bmp->cms = NULL;
      }

      rbmp_skip(s, offset - 14 - hsz - psize * (hsz == 12 ? 3 : 4));
      if (bpp == 1)
         width = (s->img_x + 7) >> 3;
      else if (bpp == 2)
         width = (s->img_x + 3) >> 2;
      else if (bpp == 4)
         width = (s->img_x + 1) >> 1;
      else if (bpp == 8)
         width = s->img_x;
      else
      {
         return false;
      }

      pad = (-width)&3;

      bmp->width    = width;
      bmp->pad      = pad;
      bmp->phase    = rle ? RBMP_PHASE_RLE : RBMP_PHASE_PAL;
      bmp->rle_x    = 0;
      bmp->rle_skip = 0;
      bmp->rle_done = 0;
      (void)i;
      (void)j;
      return true;
   }

   {
      int rshift = 0, gshift = 0, bshift = 0, ashift = 0;
      int rcount = 0, gcount = 0, bcount = 0, acount = 0;
      int easy   = 0;
      /* OR of every alpha value read; BI_RGB 32bpp files routinely leave
       * the 4th byte 0, which would decode fully transparent - if the
       * whole image had alpha 0, force it opaque afterwards (mirrors
       * stb_image's all_a fixup). */

      rbmp_skip(s, offset - (int)(s->img_buffer - s->img_buffer_original));

      if (bpp == 24)
         width = 3 * s->img_x;
      else if (bpp == 16)
         width = 2 * s->img_x;
      else /* bpp = 32 and pad = 0 */
         width = 0;

      pad = (-width) & 3;

      switch (bpp)
      {
         case 24:
            easy = 1;
            break;
         case 32:
            if (mb == 0xff && mg == 0xff00 && mr == 0x00ff0000 && ma == 0xff000000)
               easy = 2;
            break;
         default:
            break;
      }

      if (!easy)
      {
         /* Corrupt BMP? */
         if (!mr || !mg || !mb)
         {
            return false;
         }

         rshift = rbmp_high_bit(mr)-7;
         rcount = rbmp_bitcount(mr);
         gshift = rbmp_high_bit(mg)-7;
         gcount = rbmp_bitcount(mg);
         bshift = rbmp_high_bit(mb)-7;
         bcount = rbmp_bitcount(mb);
         ashift = rbmp_high_bit(ma)-7;
         acount = rbmp_bitcount(ma);

         bmp->use_lut =
               rbmp_build_lut(bmp->lut[0], &bmp->lut_lo[0], &bmp->lut_im[0],
                  mr, rshift, rcount)
            && rbmp_build_lut(bmp->lut[1], &bmp->lut_lo[1], &bmp->lut_im[1],
                  mg, gshift, gcount)
            && rbmp_build_lut(bmp->lut[2], &bmp->lut_lo[2], &bmp->lut_im[2],
                  mb, bshift, bcount)
            && (!ma || rbmp_build_lut(bmp->lut[3], &bmp->lut_lo[3],
                  &bmp->lut_im[3], ma, ashift, acount));
      }
      else
         bmp->use_lut = 0;

      bmp->width  = width;
      bmp->pad    = pad;
      bmp->easy   = easy;
      bmp->rshift = rshift; bmp->rcount = rcount;
      bmp->gshift = gshift; bmp->gcount = gcount;
      bmp->bshift = bshift; bmp->bcount = bcount;
      bmp->ashift = ashift; bmp->acount = acount;
      (void)i;
      (void)j;
   }
   bmp->phase = RBMP_PHASE_RAW;
   return true;
}

/* A row made for rbmp_set_rows's caller: opaque if the whole image is
 * to be, in byte order, and told */
static void rbmp_row_out(rbmp_t *bmp, int y, uint32_t *row)
{
   size_t n = bmp->s.img_x, x;
   if (bmp->rows_opaque)
      for (x = 0; x < n; x++)
         row[x] |= 0xFF000000u;
#ifdef MSB_FIRST
   for (x = 0; x < n; x++)
   {
      uint32_t v = row[x];
      row[x] = (v >> 24) | ((v >> 8) & 0xFF00u)
             | ((v << 8) & 0xFF0000u) | (v << 24);
   }
#endif
   (void)x;
   if (bmp->rows->done)
      bmp->rows->done(bmp->rows->user, (unsigned)y, (const uint8_t*)row);
}

/* Palette modes (bpp < 16): whole rows. */
/* Bytes one source row occupies, padding included.  bmp->width is
 * already the packed row size for the paletted and 16/24bpp cases and
 * zero for 32bpp, where the row is four bytes per pixel with no pad. */
static ptrdiff_t rbmp_row_bytes(rbmp_t *bmp)
{
   if (bmp->width > 0)
      return (ptrdiff_t)bmp->width + bmp->pad;
   return (ptrdiff_t)bmp->s.img_x * 4;
}

static bool rbmp_can_lend_rows(const rbmp_t *bmp)
{
   return bmp->rows && bmp->rows->done && bmp->phase == RBMP_PHASE_RAW
         && bmp->easy == 2 && !bmp->swap_rb && !bmp->rows_opaque && !bmp->cms;
}

/* Once the pixel cursor and format are known, only conversions and
 * short rows need scratch. A sliced input waits for complete rows up
 * to true_end, so the resident prefix need not cover them yet. */
static bool rbmp_prepare_rows(rbmp_t *bmp)
{
   uint32_t *row;
   size_t width = bmp->s.img_x;
   if (!bmp->rows || bmp->phase == RBMP_PHASE_EMBED || bmp->rows_row_w >= width)
      return true;
   if (rbmp_can_lend_rows(bmp) &&
         (size_t)(bmp->true_end - bmp->s.img_buffer) / 4 >= width * bmp->s.img_y)
      return true;
   row = (uint32_t*)realloc(bmp->rows_row, width * sizeof(*row));
   if (!row)
      return false;
   bmp->rows_row = row;
   bmp->rows_row_w = width;
   return true;
}

static void rbmp_pal_rows(rbmp_t *bmp, int nrows)
{
   /* Cursor copied to a local rather than used in place: with 's'
    * pointing into the handle the compiler cannot prove a store through
    * 'output' misses the handle's own fields, and reloads it per pixel.
    * Only the fields this decoder uses are copied. */
   rbmp_context ctx;
   rbmp_context *s      = &ctx;
   uint32_t *output     = bmp->output_image;
   uint32_t *pal32      = bmp->pal32;
   int flip_vertically  = bmp->flip_vertically;
   int bpp              = bmp->bpp;
   int pad              = bmp->pad;
   int j                = bmp->row;
   int last             = j + nrows;
   ptrdiff_t row_bytes  = rbmp_row_bytes(bmp);
   int i;

   ctx.img_buffer          = bmp->s.img_buffer;
   ctx.img_buffer_end      = bmp->s.img_buffer_end;
   ctx.img_buffer_original = bmp->s.img_buffer_original;
   ctx.img_x               = bmp->s.img_x;
   ctx.img_y               = bmp->s.img_y;

   if (last > (int)ctx.img_y)
      last = (int)ctx.img_y;

   for (; j < last; ++j)
   {
         int dst_row;
         uint32_t *dst;
         int col;

         /* Stop at the resident frontier rather than decoding the
          * zeros rbmp_get8 returns past it: for a paletted image zero
          * is a valid index and for a truecolour one a valid pixel,
          * so the wall has to be tested, not detected afterwards. */
         if (     bmp->avail_set
               && s->img_buffer_end < bmp->true_end
               && s->img_buffer_end - s->img_buffer < row_bytes)
            break;

         /* Use size_t for the row-stride offset.  dst_row *
          * s->img_x in signed-int could overflow for a legitimate
          * 2 GiB BMP (e.g. 46341 x 46341).  Post-patch the
          * pointer math matches the size_t-based allocation. */
         dst_row = flip_vertically ? (int)(s->img_y - 1 - j) : j;
         dst     = bmp->rows ? bmp->rows_row
                 : output + (size_t)dst_row * (size_t)s->img_x;
         col     = 0;

         /* Whole row resident (always, outside a truncated or
          * malformed file): read it straight from the source with one
          * bounds test per row instead of one per byte. */
         if (s->img_buffer_end - s->img_buffer >= row_bytes)
         {
            const unsigned char *p = s->img_buffer;
            int n                  = (int)s->img_x;
            if (bpp == 8)
               for (i = 0; i < n; ++i)
                  dst[i] = pal32[p[i]];
            else if (bpp == 2)
               for (i = 0; i < n; ++i)
                  dst[i] = pal32[(p[i >> 2] >> (6 - 2 * (i & 3))) & 3];
            else if (bpp == 1)
            {
               /* Both colours in registers and a byte per eight
                * pixels, rather than a table load and a shift per
                * pixel. */
               uint32_t c0 = pal32[0];
               uint32_t c1 = pal32[1];
               for (i = 0; i + 8 <= n; i += 8, ++p)
               {
                  unsigned b = *p;
                  dst[i]     = (b & 0x80) ? c1 : c0;
                  dst[i + 1] = (b & 0x40) ? c1 : c0;
                  dst[i + 2] = (b & 0x20) ? c1 : c0;
                  dst[i + 3] = (b & 0x10) ? c1 : c0;
                  dst[i + 4] = (b & 0x08) ? c1 : c0;
                  dst[i + 5] = (b & 0x04) ? c1 : c0;
                  dst[i + 6] = (b & 0x02) ? c1 : c0;
                  dst[i + 7] = (b & 0x01) ? c1 : c0;
               }
               if (i < n)
               {
                  unsigned b = *p;
                  for (; i < n; ++i, b <<= 1)
                     dst[i] = (b & 0x80) ? c1 : c0;
               }
            }
            else
            {
               for (i = 0; i + 1 < n; i += 2, ++p)
               {
                  dst[i]     = pal32[*p >> 4];
                  dst[i + 1] = pal32[*p & 15];
               }
               if (i < n)
                  dst[i] = pal32[*p >> 4];
            }
            s->img_buffer += row_bytes;
            goto row_done;
         }

         if (bpp == 2)
         {
            int v = 0;
            for (i = 0; i < (int)s->img_x; ++i)
            {
               if ((i & 3) == 0)
                  v = rbmp_get8(s);
               dst[col++] = pal32[(v >> (6 - 2 * (i & 3))) & 3];
            }
            rbmp_skip(s, pad);
            goto row_done;
         }

         if (bpp == 1)
         {
            int v = 0;
            for (i = 0; i < (int)s->img_x; ++i)
            {
               if ((i & 7) == 0)
                  v = rbmp_get8(s);
               dst[col++] = pal32[(v >> (7 - (i & 7))) & 1];
            }
            rbmp_skip(s, pad);
            goto row_done;
         }

         for (i = 0; i < (int)s->img_x; i += 2)
         {
            int v  = rbmp_get8(s);
            int v2 = 0;
            if (bpp == 4)
            {
               v2  = v & 15;
               v >>= 4;
            }
            dst[col++] = pal32[v];

            if (i + 1 == (int)s->img_x)
               break;

            v = (bpp == 8) ? rbmp_get8(s) : v2;
            dst[col++] = pal32[v];
         }
         rbmp_skip(s, pad);
row_done:
         /* rbmp_set_rows: the row to its caller */
         if (bmp->rows)
            rbmp_row_out(bmp, dst_row, dst);
   }

   bmp->row              = j;
   bmp->s.img_buffer     = ctx.img_buffer;
}

/* RLE8/RLE4/RLE24: whole rows, bottom-up.  Pixels the data leaves out
 * (end of line, delta, end of bitmap) are transparent black. */
static void rbmp_rle_rows(rbmp_t *bmp, int nrows)
{
   rbmp_context *s      = &bmp->s;
   const uint32_t *pal  = bmp->pal32;
   int n                = (int)s->img_x;
   int j                = bmp->row;
   int last             = j + nrows;

   /* A row can end anywhere in the data: wait for the whole file */
   if (bmp->avail_set && s->img_buffer_end < bmp->true_end)
      return;
   if (last > (int)s->img_y)
      last = (int)s->img_y;

   for (; j < last; ++j)
   {
      int dst_row   = (int)s->img_y - 1 - j;
      uint32_t *dst = bmp->rows ? bmp->rows_row
                    : bmp->output_image + (size_t)dst_row * (size_t)n;
      int x         = bmp->rle_x;
      /* Pixels up to f are written; gaps are cleared as runs pass
       * them, not the row cleared and written over */
      int f         = 0;

      if (bmp->rle_skip > 0)
         bmp->rle_skip--;
      else
      {
         bmp->rle_x = 0;
         while (!bmp->rle_done)
         {
            int c, v, k;
            if (s->img_buffer_end - s->img_buffer < 2)
            {
               bmp->rle_done = 1;
               break;
            }
            c = s->img_buffer[0];
            v = s->img_buffer[1];
            s->img_buffer += 2;
            if (c)
            {
               /* Encoded run: a BGR triplet, an index or alternating nibbles. */
               uint32_t hi, lo;
               if (bmp->bpp == 24)
               {
                  unsigned g, r;
                  if (s->img_buffer_end - s->img_buffer < 2)
                  {
                     bmp->rle_done = 1;
                     break;
                  }
                  g = s->img_buffer[0]; r = s->img_buffer[1];
                  s->img_buffer += 2;
                  hi = 0xFF000000u | ((uint32_t)g << 8)
                        | (bmp->swap_rb ? ((uint32_t)v << 16) | r
                              : ((uint32_t)r << 16) | (unsigned)v);
                  lo = hi;
               }
               else
               {
                  hi = pal[bmp->bpp == 8 ? v : v >> 4];
                  lo = pal[bmp->bpp == 8 ? v : v & 15];
               }
               if (x > f)
                  memset(dst + f, 0, (size_t)(x - f) * sizeof(uint32_t));
               for (k = 0; k < c && x < n; ++k, ++x)
                  dst[x] = (k & 1) ? lo : hi;
               f = x;
               continue;
            }
            if (v == 0) /* end of line */
               break;
            if (v == 1) /* end of bitmap */
            {
               bmp->rle_done = 1;
               break;
            }
            if (v == 2) /* delta: right dx, up dy */
            {
               int dx, dy;
               if (s->img_buffer_end - s->img_buffer < 2)
               {
                  bmp->rle_done = 1;
                  break;
               }
               dx = s->img_buffer[0];
               dy = s->img_buffer[1];
               s->img_buffer += 2;
               /* Clamped: deltas alone would otherwise carry x past
                * INT_MAX and negative, writing before the row */
               x  = (dx < n - x) ? x + dx : n;
               if (dy)
               {
                  bmp->rle_x    = x;
                  bmp->rle_skip = dy - 1;
                  break;
               }
               continue;
            }
            /* Absolute run: v pixels, padded to a 16-bit boundary. */
            {
               int bytes = bmp->bpp == 24 ? v * 3 :
                     ((bmp->bpp == 8) ? v : (v + 1) >> 1);
               const unsigned char *p = s->img_buffer;
               if (s->img_buffer_end - s->img_buffer < bytes)
               {
                  bmp->rle_done = 1;
                  break;
               }
               if (x > f)
                  memset(dst + f, 0, (size_t)(x - f) * sizeof(uint32_t));
               for (k = 0; k < v && x < n; ++k, ++x)
               {
                  if (bmp->bpp == 24)
                  {
                     const unsigned char *pixel = p + k * 3;
                     dst[x] = 0xFF000000u | ((uint32_t)pixel[1] << 8)
                           | (bmp->swap_rb ? ((uint32_t)pixel[0] << 16) | pixel[2]
                                 : ((uint32_t)pixel[2] << 16) | pixel[0]);
                  }
                  else
                     dst[x] = pal[bmp->bpp == 8 ? p[k]
                           : (k & 1) ? p[k >> 1] & 15 : p[k >> 1] >> 4];
               }
               rbmp_skip(s, bytes + (bytes & 1));
               f = x;
            }
         }
      }
      if (f < n)
         memset(dst + f, 0, (size_t)(n - f) * sizeof(uint32_t));
      if (bmp->rows)
         rbmp_row_out(bmp, dst_row, dst);
   }

   bmp->row = j;
}

/* Direct and bitmask modes (bpp >= 16): whole rows. */
static void rbmp_raw_rows(rbmp_t *bmp, int nrows)
{
   /* Cursor copied to a local rather than used in place: with 's'
    * pointing into the handle the compiler cannot prove a store through
    * 'output' misses the handle's own fields, and reloads it per pixel.
    * Only the fields this decoder uses are copied. */
   rbmp_context ctx;
   rbmp_context *s      = &ctx;
   uint32_t *output     = bmp->output_image;
   bool supports_rgba   = bmp->swap_rb ? true : false;
   int flip_vertically  = bmp->flip_vertically;
   int bpp              = bmp->bpp;
   int pad              = bmp->pad;
   int easy             = bmp->easy;
   unsigned int mr      = bmp->mr, mg = bmp->mg;
   unsigned int mb      = bmp->mb, ma = bmp->ma;
   int rshift           = bmp->rshift, rcount = bmp->rcount;
   int gshift           = bmp->gshift, gcount = bmp->gcount;
   int bshift           = bmp->bshift, bcount = bmp->bcount;
   int ashift           = bmp->ashift, acount = bmp->acount;
   unsigned char all_a  = bmp->all_a;
   bool lend            = rbmp_can_lend_rows(bmp);
   int j                = bmp->row;
   int last             = j + nrows;
   ptrdiff_t row_bytes  = rbmp_row_bytes(bmp);
   int i;

   ctx.img_buffer          = bmp->s.img_buffer;
   ctx.img_buffer_end      = bmp->s.img_buffer_end;
   ctx.img_buffer_original = bmp->s.img_buffer_original;
   ctx.img_x               = bmp->s.img_x;
   ctx.img_y               = bmp->s.img_y;

   if (last > (int)ctx.img_y)
      last = (int)ctx.img_y;

   for (; j < last; ++j)
   {
         int dst_row;
         uint32_t *dst;

         /* Stop at the resident frontier rather than decoding the
          * zeros rbmp_get8 returns past it: for a paletted image zero
          * is a valid index and for a truecolour one a valid pixel,
          * so the wall has to be tested, not detected afterwards. */
         if (     bmp->avail_set
               && s->img_buffer_end < bmp->true_end
               && s->img_buffer_end - s->img_buffer < row_bytes)
            break;

         dst_row = flip_vertically ? (int)(s->img_y - 1 - j) : j;

         if (lend && s->img_buffer_end - s->img_buffer >= row_bytes)
         {
            bmp->rows->done(bmp->rows->user, (unsigned)dst_row,
                  s->img_buffer);
            s->img_buffer += row_bytes;
            continue;
         }

         /* size_t, as in the palette path: dst_row * img_x in 32 bits
          * wraps past 4 Gi pixels, which a 64-bit host can allocate. */
         dst     = bmp->rows ? bmp->rows_row
                 : output + (size_t)dst_row * (size_t)s->img_x;

         /* Whole row resident (always, outside a truncated or
          * malformed file): read it straight from the source with one
          * bounds test per row instead of one per byte.  The per-byte
          * reader below stays for a short final row, where it yields
          * zeros past the end as before. */
         if (s->img_buffer_end - s->img_buffer >= row_bytes)
         {
            const unsigned char *p = s->img_buffer;
            int n                  = (int)s->img_x;

#ifndef MSB_FIRST
            if (easy == 2 && !supports_rgba)
            {
               /* BMP bytes [B,G,R,A] are uint32 ARGB on LE: a straight
                * copy into the surface.  The alpha scan only matters
                * while every alpha seen so far is 0; the first row with
                * real alpha ends it for the rest of the image. */
               memcpy(dst, p, (size_t)n * 4);
               if (!all_a)
                  for (i = 0; i < n; ++i)
                     all_a |= p[4 * i + 3];
            }
            else
#endif
            if (easy == 2 && !supports_rgba)
            {
               /* Big-endian: [B,G,R,A] read as a word is BGRA, not
                * ARGB, so the value is built */
               for (i = 0; i < n; ++i, p += 4)
               {
                  all_a |= p[3];
                  dst[i] = ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
                         | ((uint32_t)p[1] << 8)  |  (uint32_t)p[0];
               }
            }
            else if (easy == 2)
            {
               for (i = 0; i < n; ++i, p += 4)
               {
                  all_a |= p[3];
                  dst[i] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16)
                         | ((uint32_t)p[1] << 8)  |  (uint32_t)p[2];
               }
            }
            else if (easy)
            {
               if (!supports_rgba)
                  for (i = 0; i < n; ++i, p += 3)
                     dst[i] = 0xFF000000u      | ((uint32_t)p[2] << 16)
                            | ((uint32_t)p[1] << 8) |  (uint32_t)p[0];
               else
                  for (i = 0; i < n; ++i, p += 3)
                     dst[i] = 0xFF000000u      | ((uint32_t)p[0] << 16)
                            | ((uint32_t)p[1] << 8) |  (uint32_t)p[2];
            }
            else if (bmp->use_lut)
            {
               const unsigned char *lr = bmp->lut[0], *lg = bmp->lut[1];
               const unsigned char *lb = bmp->lut[2], *la = bmp->lut[3];
               unsigned rl = bmp->lut_lo[0], ri = bmp->lut_im[0];
               unsigned gl = bmp->lut_lo[1], gi = bmp->lut_im[1];
               unsigned bl = bmp->lut_lo[2], bi = bmp->lut_im[2];
               unsigned al = bmp->lut_lo[3], ai = bmp->lut_im[3];
               int step    = (bpp == 16) ? 2 : 4;
               for (i = 0; i < n; ++i, p += step)
               {
                  uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                  uint32_t r, g, b, a;
                  if (step == 4)
                     v |= ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
                  r = lr[(v >> rl) & ri];
                  g = lg[(v >> gl) & gi];
                  b = lb[(v >> bl) & bi];
                  a = ma ? la[(v >> al) & ai] : 255;
                  all_a |= (unsigned char)a;
                  dst[i] = supports_rgba
                     ? (a << 24) | (b << 16) | (g << 8) | r
                     : (a << 24) | (r << 16) | (g << 8) | b;
               }
            }
            else
            {
               for (i = 0; i < n; ++i)
               {
                  unsigned char r, g, b, a;
                  uint32_t v;
                  if (bpp == 16)
                  {
                     v  = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
                     p += 2;
                  }
                  else
                  {
                     v  =  (uint32_t)p[0]        | ((uint32_t)p[1] << 8)
                        | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
                     p += 4;
                  }
                  r = RBMP_BYTECAST(rbmp_shiftsigned(v & mr, rshift, rcount));
                  g = RBMP_BYTECAST(rbmp_shiftsigned(v & mg, gshift, gcount));
                  b = RBMP_BYTECAST(rbmp_shiftsigned(v & mb, bshift, bcount));
                  a = ma ? RBMP_BYTECAST(rbmp_shiftsigned(v & ma, ashift, acount)) : 255;
                  all_a |= a;

                  if (supports_rgba)
                     dst[i] = ((uint32_t)a << 24) | ((uint32_t)b << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)r;
                  else
                     dst[i] = ((uint32_t)a << 24) | ((uint32_t)r << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)b;
               }
            }
            s->img_buffer += row_bytes;
            goto row_done;
         }

         if (easy)
         {
            if (easy == 2)
            {
               /* 32bpp BGRA, short row: per byte, zeros past the end */
               if (!supports_rgba)
               {
                  for (i = 0; i < (int)s->img_x; ++i)
                  {
                     unsigned char b = rbmp_get8(s);
                     unsigned char g = rbmp_get8(s);
                     unsigned char r = rbmp_get8(s);
                     unsigned char a = rbmp_get8(s);
                     all_a |= a;
                     dst[i] = ((uint32_t)a << 24) | ((uint32_t)r << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)b;
                  }
               }
               else
               {
                  /* Need ABGR — swap R and B during read */
                  for (i = 0; i < (int)s->img_x; ++i)
                  {
                     unsigned char b = rbmp_get8(s);
                     unsigned char g = rbmp_get8(s);
                     unsigned char r = rbmp_get8(s);
                     unsigned char a = rbmp_get8(s);
                     all_a |= a;
                     dst[i] = ((uint32_t)a << 24) | ((uint32_t)b << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)r;
                  }
               }
            }
            else
            {
               /* 24bpp BGR */
               if (!supports_rgba)
               {
                  /* Need ARGB */
                  for (i = 0; i < (int)s->img_x; ++i)
                  {
                     unsigned char b = rbmp_get8(s);
                     unsigned char g = rbmp_get8(s);
                     unsigned char r = rbmp_get8(s);
                     dst[i] = 0xFF000000u | ((uint32_t)r << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)b;
                  }
               }
               else
               {
                  /* Need ABGR */
                  for (i = 0; i < (int)s->img_x; ++i)
                  {
                     unsigned char b = rbmp_get8(s);
                     unsigned char g = rbmp_get8(s);
                     unsigned char r = rbmp_get8(s);
                     dst[i] = 0xFF000000u | ((uint32_t)b << 16)
                            | ((uint32_t)g << 8)  | (uint32_t)r;
                  }
               }
            }
         }
         else
         {
            /* Bitmask mode (16bpp or non-standard 32bpp) */
            for (i = 0; i < (int)s->img_x; ++i)
            {
               unsigned char r, g, b, a;
               uint32_t v = (bpp == 16)
                  ? (uint32_t)rbmp_get16le(s)
                  : (uint32_t)RBMP_GET32LE(s);
               r = RBMP_BYTECAST(rbmp_shiftsigned(v & mr, rshift, rcount));
               g = RBMP_BYTECAST(rbmp_shiftsigned(v & mg, gshift, gcount));
               b = RBMP_BYTECAST(rbmp_shiftsigned(v & mb, bshift, bcount));
               a = ma ? RBMP_BYTECAST(rbmp_shiftsigned(v & ma, ashift, acount)) : 255;
               all_a |= a;

               if (supports_rgba)
                  dst[i] = ((uint32_t)a << 24) | ((uint32_t)b << 16)
                         | ((uint32_t)g << 8)  | (uint32_t)r;
               else
                  dst[i] = ((uint32_t)a << 24) | ((uint32_t)r << 16)
                         | ((uint32_t)g << 8)  | (uint32_t)b;
            }
         }
         rbmp_skip(s, pad);
row_done:
         /* To sRGB in place, while the row is still in cache */
         if (bmp->cms)
            image_cms_row(bmp->cms, dst, s->img_x, supports_rgba);
         /* rbmp_set_rows: the row to its caller */
         if (bmp->rows)
            rbmp_row_out(bmp, dst_row, dst);
   }

   bmp->row          = j;
   bmp->all_a        = all_a;
   bmp->s.img_buffer = ctx.img_buffer;
}

/* Whole image decoded with alpha 0 (typical BI_RGB 32bpp with a zeroed
 * pad byte): force opaque, like stb_image.  Sliced like the rows, since
 * on a large surface the sweep alone is milliseconds. */
static void rbmp_fixup_pixels(rbmp_t *bmp, size_t npix)
{
   uint32_t *output = bmp->output_image;
   size_t n         = (size_t)bmp->s.img_x * (size_t)bmp->s.img_y;
   size_t k         = bmp->fixup_k;
   size_t last      = k + npix;

   if (last > n)
      last = n;
   for (; k < last; ++k)
      output[k] |= 0xFF000000u;
   bmp->fixup_k = k;
}

static bool rbmp_needs_fixup(const rbmp_t *bmp)
{
   return (bmp->easy == 2
        || (bmp->bpp == 32 && bmp->ma == 0xffu << 24))
        && bmp->all_a == 0;
}

/* Abandon an in-flight decode.  The END path clears output_image
 * first, transferring ownership, so this only frees what nobody
 * received. */
#ifdef RBMP_HAVE_EMBED
static void rbmp_embed_free(rbmp_t *bmp)
{
#ifdef HAVE_RPNG
   if (bmp->embed && bmp->embed_kind == RBMP_BI_PNG)
      rpng_free((rpng_t*)bmp->embed);
#endif
#ifdef HAVE_RJPEG
   if (bmp->embed && bmp->embed_kind == RBMP_BI_JPEG)
      rjpeg_free((rjpeg_t*)bmp->embed);
#endif
   bmp->embed = NULL;
}

/* The payload's frontier, from the file's */
static size_t rbmp_embed_avail(const rbmp_t *bmp)
{
   size_t have = (size_t)(bmp->s.img_buffer_end - bmp->buff_data);
   return (have > bmp->embed_off) ? have - bmp->embed_off : 0;
}

/* The payload's decoder, given the payload where it lies in the file
 * and the caller's rows as they are: started once its header is
 * here, iterated, then processed, a step per call */
static int rbmp_embed_process(rbmp_t *bmp, void **buf_data,
      unsigned *width, unsigned *height, bool supports_rgba)
{
   uint8_t *p     = bmp->buff_data + bmp->embed_off;
   size_t   len   = (size_t)(bmp->true_end - p);
   size_t   have  = rbmp_embed_avail(bmp);
   bool     whole = bmp->s.img_buffer_end >= bmp->true_end;
   bool     more  = false;
   bool     ok    = false;
   int      ret   = IMAGE_PROCESS_ERROR;

   bmp->need_more = false;

   if (bmp->embed_step == 0)
   {
#ifdef HAVE_RPNG
      if (bmp->embed_kind == RBMP_BI_PNG)
         ok = rpng_header_ready(p, have);
#endif
#ifdef HAVE_RJPEG
      if (bmp->embed_kind == RBMP_BI_JPEG)
         ok = rjpeg_header_ready(p, have);
#endif
      if (!ok)
      {
         if (whole)
            return IMAGE_PROCESS_ERROR;
         bmp->need_more = true;
         return IMAGE_PROCESS_WAIT;
      }
      ok = false;
#ifdef HAVE_RPNG
      if (bmp->embed_kind == RBMP_BI_PNG)
      {
         rpng_t *png = rpng_alloc();
         if (!(bmp->embed = png) || !rpng_set_buf_ptr(png, p, len))
            return IMAGE_PROCESS_ERROR;
         if (!whole)
            rpng_set_avail(png, have);
         if (bmp->rows)
         {
            bmp->embed_png_rows.size = bmp->rows->size;
            bmp->embed_png_rows.done = bmp->rows->done;
            bmp->embed_png_rows.user = bmp->rows->user;
            rpng_set_rows(png, &bmp->embed_png_rows);
         }
         ok = rpng_start(png);
      }
#endif
#ifdef HAVE_RJPEG
      if (bmp->embed_kind == RBMP_BI_JPEG)
      {
         rjpeg_t *jpg = rjpeg_alloc();
         if (!(bmp->embed = jpg) || !rjpeg_set_buf_ptr(jpg, p, len))
            return IMAGE_PROCESS_ERROR;
         if (!whole)
            rjpeg_set_avail(jpg, have);
         rjpeg_set_out_rgba(jpg, supports_rgba);
         if (bmp->rows)
         {
            bmp->embed_jpg_rows.size = bmp->rows->size;
            bmp->embed_jpg_rows.row  = NULL;
            bmp->embed_jpg_rows.done = bmp->rows->done;
            bmp->embed_jpg_rows.user = bmp->rows->user;
            rjpeg_set_rows(jpg, &bmp->embed_jpg_rows);
         }
         ok = rjpeg_start(jpg);
      }
#endif
      if (!ok)
         return IMAGE_PROCESS_ERROR;
      bmp->embed_step = 1;
      return IMAGE_PROCESS_NEXT;
   }

   if (bmp->embed_step == 1)
   {
#ifdef HAVE_RPNG
      if (bmp->embed_kind == RBMP_BI_PNG)
      {
         if (rpng_iterate_image((rpng_t*)bmp->embed))
            return IMAGE_PROCESS_NEXT;
         more = rpng_need_more((const rpng_t*)bmp->embed);
         ok   = rpng_is_valid((rpng_t*)bmp->embed);
      }
#endif
#ifdef HAVE_RJPEG
      if (bmp->embed_kind == RBMP_BI_JPEG)
      {
         if (rjpeg_iterate_image((rjpeg_t*)bmp->embed))
            return IMAGE_PROCESS_NEXT;
         more = rjpeg_need_more((const rjpeg_t*)bmp->embed);
         ok   = rjpeg_is_valid((rjpeg_t*)bmp->embed);
      }
#endif
      if (more)
      {
         bmp->need_more = true;
         return IMAGE_PROCESS_WAIT;
      }
      if (!ok)
         return IMAGE_PROCESS_ERROR;
      bmp->embed_step = 2;
      return IMAGE_PROCESS_NEXT;
   }

#ifdef HAVE_RPNG
   if (bmp->embed_kind == RBMP_BI_PNG)
      ret = rpng_process_image((rpng_t*)bmp->embed, buf_data, len,
            width, height, supports_rgba);
#endif
#ifdef HAVE_RJPEG
   if (bmp->embed_kind == RBMP_BI_JPEG)
      ret = rjpeg_process_image((rjpeg_t*)bmp->embed, buf_data, len,
            width, height, supports_rgba);
#endif
   if (ret == IMAGE_PROCESS_WAIT)
      bmp->need_more = true;
   return ret;
}
#endif

static void rbmp_proc_reset(rbmp_t *rbmp)
{
   /* Unconditional: rbmp_begin() allocates output_image before it
    * sets a phase, and returns false between the two for a palette
    * header claiming a bpp other than 1, 4 or 8.  Gating the free on
    * phase != IDLE therefore leaked the surface for any such image,
    * and free(NULL) is a no-op so the guard bought nothing. */
   free(rbmp->output_image);
   rbmp->output_image = NULL;
   rbmp->phase        = RBMP_PHASE_IDLE;
   rbmp->rows         = NULL;
   image_cms_free(rbmp->cms);
   rbmp->cms          = NULL;
#ifdef RBMP_HAVE_EMBED
   rbmp_embed_free(rbmp);
#endif
}

/* A slice that produced no rows while the file still has bytes to
 * come is waiting, not finished.  Progress rather than cursor
 * position is the test: the row loops stop on whole rows, so a stall
 * usually leaves part of a row's worth of bytes unread below the
 * wall. */
static bool rbmp_stalled(rbmp_t *bmp, int before_row, size_t before_fixup)
{
   if (     !bmp->avail_set
         ||  bmp->s.img_buffer_end >= bmp->true_end
         ||  bmp->row     != before_row
         ||  bmp->fixup_k != before_fixup)
   {
      bmp->need_more = false;
      return false;
   }
   bmp->need_more = true;
   return true;
}

bool rbmp_header_ready(const uint8_t *data, size_t len)
{
   size_t off;
   if (!data || len < 14)
      return false;
   if (data[0] != 'B' || data[1] != 'M')
      return false;
   /* bfOffBits: where the pixel data starts, and everything begin()
    * reads - the DIB header, any bitfield masks, the palette - lies
    * below it.  Once that much is resident the decode can start. */
   off = (size_t)data[10] | ((size_t)data[11] << 8)
       | ((size_t)data[12] << 16) | ((size_t)data[13] << 24);
   if (off < 14)
      return false;
   return len >= off;
}

void rbmp_set_avail(rbmp_t *rbmp, size_t avail)
{
   if (!rbmp)
      return;
   rbmp->avail_set = true;
   /* Only ever forward.  The request is recorded rather than turned
    * into a pointer here: a caller may raise the frontier before the
    * first process() call, when the buffer length - and so the end it
    * has to be clamped against - is not yet known.  task_image does
    * exactly that, with (size_t)-1, the moment a small file finishes
    * reading before any decode has run; computing buff_data + that
    * wraps the pointer and every later comparison against it is
    * nonsense. */
   if (avail > rbmp->avail_req)
      rbmp->avail_req = avail;
   if (rbmp->true_end && rbmp->buff_data)
   {
      unsigned char *wall = (rbmp->avail_req
            > (size_t)(rbmp->true_end - rbmp->buff_data))
                          ? rbmp->true_end
                          : rbmp->buff_data + rbmp->avail_req;
      if (wall > rbmp->s.img_buffer_end)
         rbmp->s.img_buffer_end = wall;
#ifdef RBMP_HAVE_EMBED
      /* The payload's decoder sees the same frontier, from its start */
#ifdef HAVE_RPNG
      if (rbmp->embed && rbmp->embed_kind == RBMP_BI_PNG)
         rpng_set_avail((rpng_t*)rbmp->embed, rbmp_embed_avail(rbmp));
#endif
#ifdef HAVE_RJPEG
      if (rbmp->embed && rbmp->embed_kind == RBMP_BI_JPEG)
         rjpeg_set_avail((rjpeg_t*)rbmp->embed, rbmp_embed_avail(rbmp));
#endif
#endif
   }
}

size_t rbmp_consumed(const rbmp_t *bmp)
{
   /* Header retries and nested decoders can still read the prefix. */
   if (!bmp || bmp->phase == RBMP_PHASE_IDLE || bmp->phase == RBMP_PHASE_EMBED)
      return 0;
   return (size_t)(bmp->s.img_buffer - bmp->buff_data);
}

bool rbmp_need_more(rbmp_t *rbmp)
{
   return rbmp && rbmp->need_more;
}

int rbmp_process_image(rbmp_t *rbmp, void **buf_data,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   int rows;

   if (!rbmp || !buf_data)
      return IMAGE_PROCESS_ERROR;

   if (rbmp->phase == RBMP_PHASE_IDLE)
   {
      *buf_data = NULL;
      /* Reject sizes that don't fit in int before casting: the
       * truncated value would propagate to img_buffer_end and produce
       * pointer arithmetic outside the source object. */
      if (size > (size_t)INT_MAX)
         return IMAGE_PROCESS_ERROR;
      if (!rbmp->buff_data)
         return IMAGE_PROCESS_ERROR;

      rbmp->s.img_buffer          = rbmp->buff_data;
      rbmp->s.img_buffer_original = rbmp->buff_data;
      rbmp->true_end              = rbmp->buff_data + (int)size;
      if (!rbmp->avail_set)
         rbmp->s.img_buffer_end   = rbmp->true_end;
      else
         /* Now the length is known, resolve the recorded frontier. */
         rbmp->s.img_buffer_end   = (rbmp->avail_req >= size)
                                  ? rbmp->true_end
                                  : rbmp->buff_data + rbmp->avail_req;

      /* rbmp_begin walks the file header, the DIB header (whose size
       * the file states), any bitfield masks and the whole palette,
       * then skips to the pixel offset - all of which the header
       * itself locates.  Rather than bound each of those reads, wait
       * until the pixel data starts: bfOffBits at byte 10 is exactly
       * that point, and it is the smallest prefix from which begin
       * can run to completion.  A file too short to hold its own
       * stated offset is malformed and falls through to begin, which
       * rejects it as it always did. */
      if (rbmp->avail_set)
      {
         ptrdiff_t have = rbmp->s.img_buffer_end - rbmp->buff_data;
         if (have < 14)
         {
            rbmp->need_more = true;
            return IMAGE_PROCESS_WAIT;
         }
         {
            const unsigned char *p = rbmp->buff_data;
            ptrdiff_t need = (ptrdiff_t)((uint32_t)p[10]
                  | ((uint32_t)p[11] << 8)
                  | ((uint32_t)p[12] << 16)
                  | ((uint32_t)p[13] << 24));
            if (have < need && need <= (ptrdiff_t)size)
            {
               rbmp->need_more = true;
               return IMAGE_PROCESS_WAIT;
            }
         }
      }

      rbmp->rows_wait = false;
      if (!rbmp_begin(rbmp, supports_rgba) || !rbmp_prepare_rows(rbmp))
      {
         if (rbmp->rows_wait)
         {
            /* Back to the start, for when the whole file is here */
            rbmp->need_more = true;
            return IMAGE_PROCESS_WAIT;
         }
         rbmp_proc_reset(rbmp);
         return IMAGE_PROCESS_ERROR;
      }
      *width  = rbmp->s.img_x;
      *height = rbmp->s.img_y;
      return IMAGE_PROCESS_NEXT;
   }

#ifdef RBMP_HAVE_EMBED
   if (rbmp->phase == RBMP_PHASE_EMBED)
   {
      int ret = rbmp_embed_process(rbmp, buf_data, width, height,
            supports_rgba);
      if (ret == IMAGE_PROCESS_END)
      {
         /* The image, or with rbmp_set_rows none, is the caller's */
         rbmp_embed_free(rbmp);
         rbmp->phase = RBMP_PHASE_IDLE;
         rbmp->rows  = NULL;
      }
      else if (ret < 0)
         rbmp_proc_reset(rbmp);
      return ret;
   }
#endif

   *width  = rbmp->s.img_x;
   *height = rbmp->s.img_y;

   rows = (rbmp->s.img_x > 0)
        ? (int)(RBMP_TEXELS_PER_CALL / rbmp->s.img_x) : (int)rbmp->s.img_y;
   if (rows < 1)
      rows = 1;

   if (rbmp->phase == RBMP_PHASE_RLE)
   {
      int before = rbmp->row;
      rbmp_rle_rows(rbmp, rows);
      if (rbmp_stalled(rbmp, before, rbmp->fixup_k))
         return IMAGE_PROCESS_WAIT;
      if (rbmp->row < (int)rbmp->s.img_y)
         return IMAGE_PROCESS_NEXT;
   }
   else if (rbmp->phase == RBMP_PHASE_PAL)
   {
      int before = rbmp->row;
      rbmp_pal_rows(rbmp, rows);
      if (rbmp_stalled(rbmp, before, rbmp->fixup_k))
         return IMAGE_PROCESS_WAIT;
      if (rbmp->row < (int)rbmp->s.img_y)
         return IMAGE_PROCESS_NEXT;
   }
   else if (rbmp->phase == RBMP_PHASE_RAW)
   {
      int before = rbmp->row;
      rbmp_raw_rows(rbmp, rows);
      if (rbmp_stalled(rbmp, before, rbmp->fixup_k))
         return IMAGE_PROCESS_WAIT;
      if (rbmp->row < (int)rbmp->s.img_y)
         return IMAGE_PROCESS_NEXT;
      if (!rbmp->rows && rbmp_needs_fixup(rbmp))
      {
         rbmp->phase = RBMP_PHASE_FIXUP;
         return IMAGE_PROCESS_NEXT;
      }
   }
   else
   {
      rbmp_fixup_pixels(rbmp, RBMP_TEXELS_PER_CALL);
      if (rbmp->fixup_k < (size_t)rbmp->s.img_x * (size_t)rbmp->s.img_y)
         return IMAGE_PROCESS_NEXT;
   }

   /* NULL when rbmp_set_rows took the rows: they went to the caller */
   *buf_data          = rbmp->output_image;
   rbmp->output_image = NULL;   /* ownership -> caller */
   rbmp->phase        = RBMP_PHASE_IDLE;
   rbmp->rows         = NULL;
   image_cms_free(rbmp->cms);
   rbmp->cms          = NULL;
   return IMAGE_PROCESS_END;
}

bool rbmp_set_rows(rbmp_t *rbmp, const struct rbmp_rows *rows)
{
   if (!rbmp || rbmp->phase != RBMP_PHASE_IDLE)
      return false;
   rbmp->rows = rows;
   return true;
}

bool rbmp_set_buf_ptr(rbmp_t *rbmp, void *data)
{
   if (!rbmp)
      return false;

   /* Repointing invalidates any decode still in flight. */
   rbmp_proc_reset(rbmp);
   rbmp->buff_data = (uint8_t*)data;

   return true;
}

uint32_t *rbmp_decode_buffer(rbmp_t *bmp, const void *data, size_t len,
      unsigned *width, unsigned *height, bool supports_rgba)
{
   uint32_t *spare;
   size_t capacity;
   void *pixels = NULL;
   int ret;
   if (!bmp || !data || !len || !width || !height)
      return NULL;

   spare = bmp->spare;
   capacity = spare ? bmp->spare_bytes : 0;
   rbmp_proc_reset(bmp);
   if (bmp->rows_row)
      free(bmp->rows_row);
   memset(bmp, 0, sizeof(*bmp));
   bmp->spare = spare;
   bmp->spare_bytes = capacity;
   bmp->buff_data = (uint8_t*)data;
   do
      ret = rbmp_process_image(bmp, &pixels, len, width, height, supports_rgba);
   while (ret == IMAGE_PROCESS_NEXT);
   if (ret != IMAGE_PROCESS_END || !pixels)
   {
      rbmp_proc_reset(bmp);
      return NULL;
   }
   /* Embedded PNG/JPEG decoders supply their own allocation and may
    * leave the previous BMP spare untouched. */
   if (bmp->spare || !bmp->spare_bytes)
   {
      free(bmp->spare);
      bmp->spare_bytes = (size_t)*width * *height * sizeof(uint32_t);
   }
   bmp->spare = (uint32_t*)pixels;
   return bmp->spare;
}

uint32_t *rbmp_take_output(rbmp_t *bmp, size_t *capacity)
{
   uint32_t *pixels;
   if (!bmp || !capacity)
      return NULL;
   pixels = bmp->spare;
   *capacity = bmp->spare_bytes;
   bmp->spare = NULL;
   bmp->spare_bytes = 0;
   return pixels;
}

void rbmp_recycle_output(rbmp_t *bmp, uint32_t *pixels, size_t capacity)
{
   if (!pixels)
      return;
   if (!bmp || (bmp->spare && bmp->spare_bytes >= capacity))
   {
      free(pixels);
      return;
   }
   if (bmp->spare)
      free(bmp->spare);
   bmp->spare = pixels;
   bmp->spare_bytes = capacity;
}

void rbmp_free(rbmp_t *rbmp)
{
   if (!rbmp)
      return;

   /* A finished decode handed its surface to the caller; an abandoned
    * one still holds a partial surface. */
   rbmp_proc_reset(rbmp);

   if (rbmp->spare)
      free(rbmp->spare);
   free(rbmp->rows_row);
   free(rbmp);
}

rbmp_t *rbmp_alloc(void)
{
   rbmp_t *rbmp = (rbmp_t*)calloc(1, sizeof(*rbmp));
   if (!rbmp)
      return NULL;
   return rbmp;
}
