/* Regression tests for libretro-common/formats/bmp/rbmp.c
 *
 * Targets (a mix of testable discriminators + honest smokes):
 *
 *  1. img_y = 0x80000000 rejection.  Pre-patch the code did
 *       flip_vertically = ((int) s->img_y) > 0;
 *       s->img_y        = abs((int) s->img_y);
 *     When img_y == 0x80000000u, the cast to int is INT_MIN and
 *     abs(INT_MIN) is undefined behaviour.  On 2's-complement
 *     systems abs(INT_MIN) returns INT_MIN, then the uint32_t
 *     assignment leaves img_y == 0x80000000 -- a huge dimension
 *     that then drives the buffer allocation in a bad direction.
 *     Post-patch this is rejected at the header step and
 *     rbmp_process_image returns IMAGE_PROCESS_ERROR cleanly.
 *
 *  2. img_x * img_y overflow rejection.  A crafted BMP with
 *     width = 0x10001 (65537) and height = 0x10000 (65536)
 *     would pre-patch have wrapped the uint32_t multiplication
 *     to 0x10000 on 32-bit builds, producing a 256 KiB malloc
 *     for 16 GiB of claimed image data -- heap overflow at the
 *     first pixel write.  On 64-bit size_t doesn't wrap, so
 *     we can only directly verify the rejection path on 32-bit,
 *     but the size_t arithmetic IS exercised here and the
 *     17 GiB allocation reliably fails on any realistic test
 *     machine -- the test asserts the decoder returns
 *     IMAGE_PROCESS_ERROR rather than corrupting memory.
 *
 *  3. Happy path: a tiny 1x1 24bpp BMP decodes without error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_endianness.h>
#include <formats/rbmp.h>
#include <formats/image.h>
#include <formats/image_cms.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif

#define ICC_FIXTURES_P3_ONLY
#include "../image_cms/icc_fixtures.h"
#ifdef HAVE_RJPEG
#include <formats/rjpeg.h>
#endif

static int failures = 0;

static void put16le(uint8_t *p, uint16_t v)
{
   p[0] = (uint8_t)(v & 0xFF);
   p[1] = (uint8_t)(v >> 8);
}

static void put32le(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v & 0xFF);
   p[1] = (uint8_t)((v >> 8) & 0xFF);
   p[2] = (uint8_t)((v >> 16) & 0xFF);
   p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Build a BITMAPFILEHEADER + BITMAPINFOHEADER (hsz=40, 24bpp, BI_RGB)
 * into out.  Returns 14 + 40 = 54. */
static int make_bmp_header(uint8_t *out,
      uint32_t width, uint32_t height, uint16_t bpp,
      uint32_t compression)
{
   memset(out, 0, 54);
   /* BITMAPFILEHEADER */
   out[0] = 'B';
   out[1] = 'M';
   put32le(out + 2, 0);     /* file size, ignored */
   put32le(out + 6, 0);     /* reserved */
   put32le(out + 10, 54);   /* offset to pixel data */
   /* BITMAPINFOHEADER */
   put32le(out + 14, 40);   /* hsz */
   put32le(out + 18, width);
   put32le(out + 22, height);
   put16le(out + 26, 1);    /* planes */
   put16le(out + 28, bpp);
   put32le(out + 30, compression);
   /* remaining 40-byte header fields = 0 from memset */
   return 54;
}

static void test_img_y_int_min(void)
{
   /* img_y = 0x80000000 -- pre-patch abs((int)0x80000000) is UB.
    * Post-patch header check bails cleanly. */
   uint8_t file[128];
   rbmp_t *rbmp;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len = make_bmp_header(file, 1u, 0x80000000u, 24, 0);
   /* a few bytes of pseudo pixel data */
   memset(file + hdr_len, 0, 16);

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   rc = rbmp_process_image(rbmp, &out, (size_t)hdr_len + 16, &w, &h, true);

   if (rc != IMAGE_PROCESS_ERROR)
   {
      printf("[ERROR] img_y=0x80000000 not rejected (rc=%d w=%u h=%u)\n",
            rc, w, h);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] BMP img_y=0x80000000 (abs(INT_MIN) UB) rejected\n");
   rbmp_free(rbmp);
}

static void test_dimension_overflow(void)
{
   /* width * height would overflow uint32_t on 32-bit and also
    * requests an unrealistic allocation on 64-bit.  Post-patch
    * this is rejected via the SIZE_MAX overflow guard OR via
    * malloc failure, either way the decoder returns
    * IMAGE_PROCESS_ERROR rather than corrupting memory. */
   uint8_t file[128];
   rbmp_t *rbmp;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len = make_bmp_header(file, 0x10001u, 0x10000u, 24, 0);
   memset(file + hdr_len, 0, 16);

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   rc = rbmp_process_image(rbmp, &out, (size_t)hdr_len + 16, &w, &h, true);

   if (rc != IMAGE_PROCESS_ERROR)
   {
      printf("[ERROR] oversized dimensions not rejected "
            "(rc=%d w=%u h=%u out=%p)\n", rc, w, h, out);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] BMP 0x10001 x 0x10000 rejected (no heap overflow)\n");
   rbmp_free(rbmp);
}

static void test_happy_1x1_24bpp(void)
{
   /* Tiny valid 1x1 24bpp BGR. */
   uint8_t file[64];
   rbmp_t *rbmp;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len = make_bmp_header(file, 1, 1, 24, 0);
   /* One pixel: B=0x12 G=0x34 R=0x56.  BMPs are padded to 4-byte
    * row alignment, so one 24bpp row = 3 bytes pixel + 1 byte pad. */
   file[hdr_len + 0] = 0x12;
   file[hdr_len + 1] = 0x34;
   file[hdr_len + 2] = 0x56;
   file[hdr_len + 3] = 0x00;

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   /* The decoder is sliced: process_image fills a bounded run of the
    * image per call and returns IMAGE_PROCESS_NEXT until the surface is
    * complete, exactly as image_texture_load_buffer() and
    * task_image_process_transfer() drive it.  Loop to completion. */
   do
   {
      rc = rbmp_process_image(rbmp, &out, (size_t)hdr_len + 4, &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc != IMAGE_PROCESS_END || w != 1 || h != 1 || !out)
   {
      printf("[ERROR] happy-path 1x1 BMP: rc=%d w=%u h=%u out=%p\n",
            rc, w, h, out);
      failures++;
   }
   else
      printf("[SUCCESS] BMP 1x1 24bpp happy path\n");
   free(out);
   rbmp_free(rbmp);
}

static void test_1bpp(void)
{
   /* 1-bit paletted, 10x2, bottom-up: rows are 2 bytes of bits (most
    * significant bit first) padded to 4.  Palette: 0 blue, 1 red. */
   static const int want[2][10] = {
      { 1, 0, 1, 0, 1, 1, 0, 0, 1, 1 },  /* top row:    0xAC 0xC0 */
      { 0, 1, 0, 1, 0, 0, 1, 1, 0, 0 }   /* bottom row: 0x53 0x00 */
   };
   uint8_t file[70];
   rbmp_t *rbmp;
   uint32_t *out = NULL;
   unsigned w = 0, h = 0;
   int rc, x, y, bad = 0;
   make_bmp_header(file, 10, 2, 1, 0);
   put32le(file + 10, 62);
   file[54] = 0xFF; file[55] = 0x00; file[56] = 0x00; file[57] = 0; /* blue */
   file[58] = 0x00; file[59] = 0x00; file[60] = 0xFF; file[61] = 0; /* red */
   file[62] = 0x53; file[63] = 0x00; file[64] = 0x00; file[65] = 0x00;
   file[66] = 0xAC; file[67] = 0xC0; file[68] = 0x00; file[69] = 0x00;

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
            &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc == IMAGE_PROCESS_END && w == 10 && h == 2 && out)
      for (y = 0; y < 2; y++)
         for (x = 0; x < 10; x++)
            if (out[y * 10 + x] != (want[y][x] ? 0xFF0000FFu : 0xFFFF0000u))
               bad++;

   if (rc != IMAGE_PROCESS_END || w != 10 || h != 2 || !out || bad)
   {
      printf("[ERROR] BMP 1bpp: rc=%d w=%u h=%u wrong pixels=%d\n",
            rc, w, h, bad);
      failures++;
   }
   else
      printf("[SUCCESS] BMP 1bpp paletted\n");
   free(out);
   rbmp_free(rbmp);
}

static void test_1bpp_tail_short_palette(void)
{
   /* 17x1, 1-bit, one palette entry (blue): the row is three bytes of
    * bits padded to four, so the last pixel comes from a byte of its
    * own, and an index of 1 points past the palette.  The handle has
    * just decoded an 8-bit image whose entry 1 was green: the 1-bit
    * image must read opaque black there, not the old entry. */
   static const uint8_t bits[3] = { 0xA5, 0x0F, 0x80 };
   uint8_t f8[66];
   uint8_t file[62];
   rbmp_t *rbmp;
   uint32_t *out = NULL;
   unsigned w = 0, h = 0;
   int rc, x, bad = 0;

   /* 1x1 8-bit, two palette entries, both green, pixel index 1 */
   make_bmp_header(f8, 1, 1, 8, 0);
   put32le(f8 + 10, 62);
   f8[54] = 0x00; f8[55] = 0xFF; f8[56] = 0x00; f8[57] = 0;
   f8[58] = 0x00; f8[59] = 0xFF; f8[60] = 0x00; f8[61] = 0;
   f8[62] = 1;    f8[63] = 0;    f8[64] = 0;    f8[65] = 0;

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, f8);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, sizeof(f8),
            &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);
   if (rc != IMAGE_PROCESS_END || !out || out[0] != 0xFF00FF00u)
      bad++;
   free(out);
   out = NULL;

   make_bmp_header(file, 17, 1, 1, 0);
   put32le(file + 10, 58);
   file[54] = 0xFF; file[55] = 0x00; file[56] = 0x00; file[57] = 0; /* blue */
   file[58] = bits[0]; file[59] = bits[1]; file[60] = bits[2]; file[61] = 0;

   rbmp_set_buf_ptr(rbmp, file);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
            &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc == IMAGE_PROCESS_END && w == 17 && h == 1 && out)
      for (x = 0; x < 17; x++)
      {
         int set = (bits[x >> 3] >> (7 - (x & 7))) & 1;
         if (out[x] != (set ? 0xFF000000u : 0xFFFF0000u))
            bad++;
      }

   if (rc != IMAGE_PROCESS_END || w != 17 || h != 1 || !out || bad)
   {
      printf("[ERROR] BMP 1bpp tail/short palette: rc=%d w=%u h=%u wrong=%d\n",
            rc, w, h, bad);
      failures++;
   }
   else
      printf("[SUCCESS] BMP 1bpp tail byte, short palette reads black\n");
   free(out);
   rbmp_free(rbmp);
}

static void test_os2_palette(void)
{
   /* OS/2 1.x (12-byte header), 1-bit, 3x1: the palette is two 3-byte
    * entries straight after the header, at 26.  Reading the palette
    * size as (offset - 38) / 3 made it -2 here: no palette was read
    * and the skip past it landed in the pixels. */
   uint8_t file[36];
   rbmp_t *rbmp;
   uint32_t *out = NULL;
   unsigned w = 0, h = 0;
   int rc;

   memset(file, 0, sizeof(file));
   file[0] = 'B'; file[1] = 'M';
   put32le(file + 10, 32);   /* offset to pixel data */
   put32le(file + 14, 12);   /* hsz */
   put16le(file + 18, 3);    /* width */
   put16le(file + 20, 1);    /* height */
   put16le(file + 22, 1);    /* planes */
   put16le(file + 24, 1);    /* bpp */
   file[26] = 0xFF; file[27] = 0x00; file[28] = 0x00; /* 0: blue */
   file[29] = 0x00; file[30] = 0x00; file[31] = 0xFF; /* 1: red  */
   file[32] = 0x40;          /* 0 1 0 */

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
            &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (     rc != IMAGE_PROCESS_END || w != 3 || h != 1 || !out
         || out[0] != 0xFFFF0000u || out[1] != 0xFF0000FFu
         || out[2] != 0xFFFF0000u)
   {
      printf("[ERROR] BMP OS/2 1bpp palette: rc=%d w=%u h=%u\n", rc, w, h);
      failures++;
   }
   else
      printf("[SUCCESS] BMP OS/2 header: the palette at 26 is read whole\n");
   free(out);
   rbmp_free(rbmp);
}

static uint8_t bgra_row[8];
static bool bgra_lent;
static bool bgra_rows_size(void *user, unsigned w, unsigned h)
{
   (void)user; (void)w; (void)h;
   return true;
}
static void bgra_rows_done(void *user, unsigned y, const uint8_t *px)
{
   (void)y;
   bgra_lent = px == user;
   memcpy(bgra_row, px, sizeof(bgra_row));
}

static void test_bgra32_byte_order(void)
{
   /* 2x1 32-bit BI_BITFIELDS with the BGRA masks: the surface holds
    * ARGB (or ABGR) words, and rbmp_set_rows hands its rows over in
    * little-endian byte order, on any host.  The ARGB case was a
    * straight memcpy of the file's bytes, right only on LE. */
   uint8_t file[78];
   int rgba, rows, bad = 0;

   make_bmp_header(file, 2, 1, 32, 3);
   put32le(file + 10, 70);
   put32le(file + 14, 56);
   put32le(file + 54, 0x00FF0000u);
   put32le(file + 58, 0x0000FF00u);
   put32le(file + 62, 0x000000FFu);
   put32le(file + 66, 0xFF000000u);
   file[70] = 0x11; file[71] = 0x22; file[72] = 0x33; file[73] = 0x80;
   file[74] = 0x01; file[75] = 0x02; file[76] = 0x03; file[77] = 0xFF;

   for (rows = 0; rows < 2; rows++)
      for (rgba = 0; rgba < 2; rgba++)
      {
         struct rbmp_rows rr;
         rbmp_t *rbmp     = rbmp_alloc();
         uint32_t *out    = NULL;
         unsigned w = 0, h = 0;
         int rc;
         rr.size = bgra_rows_size;
         rr.done = bgra_rows_done;
         rr.user = file + 70;
         memset(bgra_row, 0, sizeof(bgra_row));
         rbmp_set_buf_ptr(rbmp, file);
         if (rows)
            rbmp_set_rows(rbmp, &rr);
         do
         {
            rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
                  &w, &h, rgba ? true : false);
         } while (rc == IMAGE_PROCESS_NEXT);
         if (rc != IMAGE_PROCESS_END)
            bad++;
         else if (rows)
         {
            static const uint8_t argb[8] =
               { 0x11, 0x22, 0x33, 0x80, 0x01, 0x02, 0x03, 0xFF };
            static const uint8_t abgr[8] =
               { 0x33, 0x22, 0x11, 0x80, 0x03, 0x02, 0x01, 0xFF };
            if (bgra_lent != !rgba || memcmp(bgra_row, rgba ? abgr : argb, 8))
               bad++;
            if (!rgba)
            {
               /* A channel swap needs a writable row on the same handle. */
               rbmp_set_buf_ptr(rbmp, file);
               rbmp_set_rows(rbmp, &rr);
               do
               {
                  rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
                        &w, &h, true);
               } while (rc == IMAGE_PROCESS_NEXT);
               if (rc != IMAGE_PROCESS_END || bgra_lent
                     || memcmp(bgra_row, abgr, 8))
                  bad++;
            }
         }
         else if (!out
               || out[0] != (rgba ? 0x80112233u : 0x80332211u)
               || out[1] != (rgba ? 0xFF010203u : 0xFF030201u))
            bad++;
         free(out);
         rbmp_free(rbmp);
      }

   if (bad)
   {
      printf("[ERROR] BMP 32bpp BGRA byte order: %d failures\n", bad);
      failures++;
   }
   else
      printf("[SUCCESS] BMP 32bpp BGRA: words and lent rows in order\n");
}

static void test_bitfields_40byte_header(void)
{
   /* BI_BITFIELDS with a 40-byte header: the three masks follow the
    * header, so the pixels start at 66, not 54 + 12.  Two RGB565
    * pixels, red then blue. */
   uint8_t file[72];
   rbmp_t *rbmp;
   uint32_t *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   make_bmp_header(file, 2, 1, 16, 3);
   put32le(file + 10, 66);
   put32le(file + 54, 0xF800);
   put32le(file + 58, 0x07E0);
   put32le(file + 62, 0x001F);
   put16le(file + 66, 0xF800);
   put16le(file + 68, 0x001F);
   memset(file + 70, 0xAA, 2); /* bytes a misplaced read would land on */

   rbmp = rbmp_alloc();
   rbmp_set_buf_ptr(rbmp, file);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
            &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc != IMAGE_PROCESS_END || w != 2 || h != 1 || !out
         || out[0] != 0xFF0000FFu || out[1] != 0xFFFF0000u)
   {
      printf("[ERROR] BMP 565 bitfields: rc=%d w=%u h=%u px=%08X %08X\n",
            rc, w, h, out ? (unsigned)out[0] : 0u,
            out ? (unsigned)out[1] : 0u);
      failures++;
   }
   else
      printf("[SUCCESS] BMP 565 bitfields with a 40-byte header\n");
   free(out);
   rbmp_free(rbmp);
}

static void decode_two_px(const char *name, uint8_t *file, unsigned size)
{
   rbmp_t *rbmp     = rbmp_alloc();
   uint32_t *out    = NULL;
   unsigned w = 0, h = 0;
   int rc;
   rbmp_set_buf_ptr(rbmp, file);
   do
   {
      rc = rbmp_process_image(rbmp, (void**)&out, size, &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc != IMAGE_PROCESS_END || w != 2 || h != 1 || !out
         || out[0] != 0xFF0000FFu || out[1] != 0xFFFF0000u)
   {
      printf("[ERROR] %s: rc=%d w=%u h=%u px=%08X %08X\n", name,
            rc, w, h, out ? (unsigned)out[0] : 0u,
            out ? (unsigned)out[1] : 0u);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", name);
   free(out);
   rbmp_free(rbmp);
}

/* Header of 'hsz' bytes, pixels straight after it. */
static unsigned make_bmp_hsz(uint8_t *file, uint32_t hsz, uint16_t bpp,
      uint32_t compression)
{
   unsigned off = 14 + hsz;
   memset(file, 0, off);
   file[0] = 'B';
   file[1] = 'M';
   put32le(file + 10, off);
   put32le(file + 14, hsz);
   put32le(file + 18, 2);
   put32le(file + 22, 1);
   put16le(file + 26, 1);
   put16le(file + 28, bpp);
   put32le(file + 30, compression);
   return off;
}

static void test_bitfields_v3_header(void)
{
   /* BITMAPV3INFOHEADER (56 bytes, Photoshop): the masks are inside
    * the header, nothing follows it.  Was: masks read 12 bytes past
    * the header, i.e. out of the pixel data. */
   uint8_t file[14 + 56 + 4 + 12];
   unsigned off = make_bmp_hsz(file, 56, 16, 3);
   put32le(file + 54, 0xF800);
   put32le(file + 58, 0x07E0);
   put32le(file + 62, 0x001F);
   put16le(file + off,     0xF800);
   put16le(file + off + 2, 0x001F);
   memset(file + off + 4, 0xAA, 12);
   decode_two_px("BMP 565 bitfields with a 56-byte header",
         file, sizeof(file));
}

static void test_bi_rgb_v5_header(void)
{
   /* BITMAPV5HEADER with BI_RGB: the zeroed mask fields must be
    * ignored in favour of the BI_RGB layout, not rejected. */
   uint8_t file[14 + 124 + 8];
   unsigned off = make_bmp_hsz(file, 124, 32, 0);
   put32le(file + off,     0x00FF0000);
   put32le(file + off + 4, 0x000000FF);
   decode_two_px("BMP 32bpp BI_RGB with a 124-byte header",
         file, sizeof(file));
}

static void test_short_rows_not_left_unwritten(void)
{
   /* 32bpp BI_RGB with the pixel offset pointing back inside the
    * header: the reader is already past it, so every row is short.
    * The BGRA copy path used to skip such a row without writing it,
    * handing back whatever the heap held - here the previous decode's
    * pixels.  Short rows read as zeros, forced opaque. */
   uint8_t file[14 + 40 + 2 * 4 * 4];
   unsigned off = make_bmp_hsz(file, 40, 32, 0);
   int pass;
   memset(file + off, 0x77, sizeof(file) - off);
   put32le(file + 18, 4);
   put32le(file + 22, 2);
   for (pass = 0; pass < 2; ++pass)
   {
      rbmp_t *rbmp  = rbmp_alloc();
      uint32_t *out = NULL;
      unsigned w = 0, h = 0, i;
      int rc;
      if (pass == 1)
         put32le(file + 10, 20);
      rbmp_set_buf_ptr(rbmp, file);
      do
      {
         rc = rbmp_process_image(rbmp, (void**)&out, sizeof(file),
               &w, &h, false);
      } while (rc == IMAGE_PROCESS_NEXT);
      if (pass == 1)
      {
         bool ok = (rc == IMAGE_PROCESS_END && out && w == 4 && h == 2);
         for (i = 0; ok && i < 8; ++i)
            ok = out[i] == 0xFF000000u;
         if (!ok)
         {
            printf("[ERROR] BMP short rows: rc=%d px0=%08X\n", rc,
                  out ? (unsigned)out[0] : 0u);
            failures++;
         }
         else
            printf("[SUCCESS] BMP short rows written, not left stale\n");
      }
      free(out);
      rbmp_free(rbmp);
   }
}

/* ---- rbmp_set_rows ---- */

static uint32_t rows_rng = 1;
static uint8_t rows_rand(void)
{
   rows_rng = rows_rng * 1103515245u + 12345u;
   return (uint8_t)(rows_rng >> 16);
}

/* A BMP of the given kind with random pixels: 4/8 palette, 16 (555),
 * 1616 (565 bitfields), 24, 32 (BI_RGB; alpha 0, or one byte set when
 * 'some'), 3232 (bitfields with alpha).  Returns its length. */
static size_t make_rows_bmp(uint8_t *out, int kind, unsigned w, unsigned h,
      int top_down, int some)
{
   int      bpp   = kind == 1616 ? 16 : kind == 3232 ? 32 : kind;
   int      bf    = kind == 1616 || kind == 3232;
   unsigned pal   = bpp < 16 ? (1u << bpp) : 0;
   unsigned hsz   = 40;
   size_t   row   = (((size_t)w * bpp + 31) / 32) * 4;
   size_t   off   = 14 + hsz + (bf ? 16 : 0) + pal * 4;
   size_t   n, i;
   unsigned y;

   memset(out, 0, off);
   out[0] = 'B';
   out[1] = 'M';
   put32le(out + 10, (uint32_t)off);
   put32le(out + 14, bf ? 56 : 40);
   put32le(out + 18, w);
   put32le(out + 22, top_down ? (uint32_t)-(int32_t)h : h);
   put16le(out + 26, 1);
   put16le(out + 28, (uint16_t)bpp);
   put32le(out + 30, bf ? 3 : 0);
   put32le(out + 46, pal);
   if (bf)
   {
      if (kind == 1616)
      {
         put32le(out + 54, 0xF800u);
         put32le(out + 58, 0x07E0u);
         put32le(out + 62, 0x001Fu);
      }
      else
      {
         put32le(out + 54, 0x000000FFu); /* swapped: not the easy path */
         put32le(out + 58, 0x0000FF00u);
         put32le(out + 62, 0x00FF0000u);
         put32le(out + 66, 0xFF000000u);
      }
   }
   for (i = 0; i < pal * 4; i++)
      out[14 + hsz + (bf ? 16 : 0) + i] = rows_rand();
   n = off;
   for (y = 0; y < h; y++)
   {
      for (i = 0; i < row; i++)
         out[n + i] = rows_rand();
      if (kind == 32)
         for (i = 0; i < w; i++)
            out[n + i * 4 + 3] = (some && y == h / 2 && i == w / 2) ? 5 : 0;
      n += row;
   }
   return n;
}

struct rows_seen
{
   uint8_t *img;
   unsigned w, h, told;
   int      refuse, bad;
};

static bool seen_size(void *user, unsigned w, unsigned h)
{
   struct rows_seen *r = (struct rows_seen*)user;
   if (r->refuse)
      return false;
   r->w   = w;
   r->h   = h;
   r->img = (uint8_t*)calloc((size_t)w * h, 4);
   return r->img != NULL;
}

static void seen_done(void *user, unsigned y, const uint8_t *px)
{
   struct rows_seen *r = (struct rows_seen*)user;
   if (y >= r->h)
   {
      r->bad = 1;
      return;
   }
   memcpy(r->img + (size_t)y * r->w * 4, px, (size_t)r->w * 4);
   r->told++;
}

/* Rows are bytes, an image is words */
static int rows_differ(const uint8_t *px, const uint32_t *want, size_t n)
{
   size_t i;
   for (i = 0; i < n * 4; i++)
      if (px[i] != (uint8_t)(want[i / 4] >> (8 * (i % 4))))
         return 1;
   return 0;
}

static int rows_decode(uint8_t *file, size_t len, bool rgba, size_t chunk,
      const struct rbmp_rows *rows, uint32_t **out, unsigned *w,
      unsigned *h)
{
   rbmp_t *b     = rbmp_alloc();
   size_t  avail = chunk && chunk < len ? chunk : len;
   int     rc, guard = 0;

   *out = NULL;
   rbmp_set_buf_ptr(b, file);
   if (chunk)
      rbmp_set_avail(b, avail);
   if (rows)
      rbmp_set_rows(b, rows);
   for (;;)
   {
      rc = rbmp_process_image(b, (void**)out, len, w, h, rgba);
      if (rc == IMAGE_PROCESS_WAIT && avail < len)
      {
         avail = avail + chunk < len ? avail + chunk : len;
         rbmp_set_avail(b, avail);
      }
      else if (rc != IMAGE_PROCESS_NEXT)
         break;
      if (++guard > 1000000)
         break;
   }
   rbmp_free(b);
   return rc;
}

static void test_v2_header(void)
{
   unsigned kind, td, rgba, mode, chunk, cases = 0, bad = 0;
   static const unsigned depths[] = {16, 16, 32, 32, 24, 8};
   static const unsigned chunks[] = {0, 1, 7};
   for (kind = 0; kind < 6; kind++)
      for (td = 0; td < 2; td++)
         for (rgba = 0; rgba < 2; rgba++)
            for (mode = 0; mode < 3; mode++)
               for (chunk = 0; chunk < 3; chunk++)
               {
                  uint8_t file[128];
                  uint32_t want[6], *out = NULL;
                  unsigned bpp = depths[kind], off, stride, x, y, w = 0, h = 0;
                  struct rows_seen seen;
                  struct rbmp_rows rows;
                  int rc;
                  memset(file, 0, sizeof(file));
                  off = make_bmp_hsz(file, 52, (uint16_t)bpp, kind < 3 ? 3 : 0);
                  put32le(file + 18, 3);
                  put32le(file + 22, td ? 0xFFFFFFFEu : 2);
                  /* BI_RGB must ignore these deliberately incorrect masks. */
                  put32le(file + 54, kind == 0 ? 0xF800 :
                        (kind == 1 ? 0x7C00 : 0x000000FF));
                  put32le(file + 58, kind == 0 ? 0x07E0 :
                        (kind == 1 ? 0x03E0 : 0x0000FF00));
                  put32le(file + 62, kind < 2 ? 0x001F : 0x00FF0000);
                  if (bpp == 8)
                  {
                     for (x = 0; x < 3; x++)
                        file[off + x * 4 + 2 - x] = 255;
                     off += 12;
                     put32le(file + 10, off);
                     put32le(file + 46, 3);
                  }
                  stride = ((3 * bpp + 31) / 32) * 4;
                  put32le(file + 2, off + stride * 2);
                  for (y = 0; y < 2; y++)
                     for (x = 0; x < 3; x++)
                     {
                        unsigned color = (x + y) % 3;
                        unsigned dy = td ? y : 1 - y;
                        unsigned shift = color == 1 ? 8 :
                              ((color == 0) == (rgba != 0) ? 0 : 16);
                        uint8_t *p = file + off + y * stride + x * (bpp / 8);
                        want[dy * 3 + x] = 0xFF000000u | (255u << shift);
                        if (bpp == 8)
                           *p = (uint8_t)color;
                        else if (bpp == 16)
                           put16le(p, (uint16_t)(color == 0 ?
                                 (kind == 0 ? 0xF800 : 0x7C00) :
                                 (color == 1 ? (kind == 0 ? 0x07E0 : 0x03E0) : 0x001F)));
                        else
                        {
                           p[kind == 2 ? color : 2 - color] = 255;
                           if (bpp == 32)
                              p[3] = kind == 2 ? 0xA5 : 0;
                        }
                     }
                  memset(&seen, 0, sizeof(seen));
                  seen.refuse = mode == 2;
                  rows.size = seen_size;
                  rows.done = seen_done;
                  rows.user = &seen;
                  if (rbmp_header_ready(file, off - 1)
                        || !rbmp_header_ready(file, off))
                     bad++;
                  rc = rows_decode(file, off + stride * 2, rgba != 0,
                        chunks[chunk], mode ? &rows : NULL, &out, &w, &h);
                  if (rc != IMAGE_PROCESS_END || w != 3 || h != 2)
                     bad++;
                  else if (mode == 1)
                  {
                     if (out || seen.bad || seen.told != 2 || !seen.img)
                        bad++;
                     else
                        for (x = 0; x < 6; x++)
                        {
                           uint8_t expected[4];
                           put32le(expected, want[x]);
                           if (memcmp(seen.img + x * 4, expected, 4))
                              bad++;
                        }
                  }
                  else if (!out || memcmp(out, want, sizeof(want)) || seen.told)
                     bad++;
                  free(out);
                  free(seen.img);
                  cases++;
               }
   failures += (int)bad;
   printf("[%s] BMP V2 header: %u decodes, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_alpha_bitfields(void)
{
   unsigned kind, td, rgba, mode, chunk, header, cases = 0, bad = 0;
   static const unsigned headers[] = {40, 56, 108, 124};
   static const unsigned depths[] = {16, 16, 32};
   static const unsigned chunks[] = {0, 1, 7};
   for (header = 0; header < 8; header++)
      for (kind = 0; kind < 3; kind++)
         for (td = 0; td < 2; td++)
            for (rgba = 0; rgba < 2; rgba++)
               for (mode = 0; mode < 3; mode++)
                  for (chunk = 0; chunk < 3; chunk++)
                  {
                     uint8_t file[162];
                     uint32_t want[6], *out = NULL;
                     unsigned off = headers[header / 2] == 40 ? 70 : 14 + headers[header / 2];
                     unsigned bpp = depths[kind], stride = bpp == 32 ? 12 : 8;
                     unsigned x, y, w = 0, h = 0;
                     struct rows_seen seen;
                     struct rbmp_rows rows;
                     int rc;
                     memset(file, 0, sizeof(file));
                     make_bmp_hsz(file, headers[header / 2], (uint16_t)bpp, 6);
                     put32le(file + 10, off);
                     put32le(file + 18, 3);
                     put32le(file + 22, td ? 0xFFFFFFFEu : 2);
                     put32le(file + 54, kind == 0 ? 0xF00 :
                           (kind == 1 ? 0x7C00 : 0xFF));
                     put32le(file + 58, kind == 0 ? 0xF0 :
                           (kind == 1 ? 0x3E0 : 0xFF00));
                     put32le(file + 62, kind == 0 ? 0xF :
                           (kind == 1 ? 0x1F : 0xFF0000));
                     put32le(file + 66, kind == 0 ? 0xF000 :
                           (kind == 1 ? 0x8000 : 0xFF000000u));
                     for (y = 0; y < 2; y++)
                        for (x = 0; x < 3; x++)
                        {
                           unsigned color = (x + y) % 3, a = x * 127 + (x == 2);
                           unsigned dy = td ? y : 1 - y;
                           unsigned shift = color == 1 ? 8 :
                                 ((color == 0) == (rgba != 0) ? 0 : 16);
                           uint32_t raw;
                           uint8_t *p = file + off + y * stride + x * (bpp / 8);
                           if (kind == 0)
                           {
                              a = x * 119;
                              raw = ((uint32_t)(a / 17) << 12) | (15u << ((2 - color) * 4));
                           }
                           else if (kind == 1)
                           {
                              a = x ? 255 : 0;
                              raw = (x ? 0x8000 : 0) | (31u << ((2 - color) * 5));
                           }
                           else
                              raw = ((uint32_t)a << 24) | (255u << (color * 8));
                           if (header & 1)
                           {
                              a = 0;
                              raw &= kind == 0 ? 0xFFF :
                                    (kind == 1 ? 0x7FFF : 0xFFFFFFu);
                           }
                           want[dy * 3 + x] = ((uint32_t)a << 24) | (255u << shift);
                           if (bpp == 16)
                              put16le(p, (uint16_t)raw);
                           else
                              put32le(p, raw);
                        }
                     memset(&seen, 0, sizeof(seen));
                     seen.refuse = mode == 2;
                     rows.size = seen_size;
                     rows.done = seen_done;
                     rows.user = &seen;
                     rc = rows_decode(file, off + stride * 2, rgba != 0,
                           chunks[chunk], mode ? &rows : NULL, &out, &w, &h);
                     if (rc != IMAGE_PROCESS_END || w != 3 || h != 2)
                        bad++;
                     else if (mode == 1)
                     {
                        if (out || seen.bad || seen.told != 2 || !seen.img)
                           bad++;
                        else
                           for (x = 0; x < 6; x++)
                           {
                              uint8_t expected[4];
                              put32le(expected, want[x]);
                              if (memcmp(seen.img + x * 4, expected, 4))
                                 bad++;
                           }
                     }
                     else if (!out || memcmp(out, want, sizeof(want)) || seen.told)
                        bad++;
                     free(out);
                     free(seen.img);
                     cases++;
                  }
   {
      uint8_t file[78];
      unsigned k, w, h;
      memset(file, 0, sizeof(file));
      make_bmp_hsz(file, 40, 32, 6);
      put32le(file + 10, 70);
      put32le(file + 54, 0xFF);
      put32le(file + 58, 0xFF00);
      put32le(file + 62, 0xFF0000);
      put32le(file + 66, 0xFF000000u);
      for (k = 0; k < 5; k++)
      {
         uint32_t *out = NULL;
         put16le(file + 28, k == 0 ? 24 : 32);
         put32le(file + 10, k == 1 ? 66 : 70);
         put32le(file + 14, k == 2 ? 52 : 40);
         put32le(file + 66, k == 3 ? 0 : 0xFF000000u);
         if (rows_decode(file, k == 4 ? 69 : sizeof(file), true, 0,
                  NULL, &out, &w, &h) != IMAGE_PROCESS_ERROR)
            bad++;
         free(out);
      }
   }
   failures += (int)bad;
   printf("[%s] BMP alpha bitfields: %u decodes, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static size_t convert_os2(uint8_t *out, const uint8_t *windows, size_t len,
      unsigned hsz)
{
   unsigned oldoff = (unsigned)windows[10] | ((unsigned)windows[11] << 8);
   unsigned off = oldoff + hsz - 40;
   memset(out, 0, 14 + hsz);
   memcpy(out, windows, 30);
   if (hsz == 64)
      memcpy(out + 30, windows + 30, 24);
   put32le(out + 14, hsz);
   put32le(out + 10, off);
   memcpy(out + 14 + hsz, windows + 54, len - 54);
   put32le(out + 2, (uint32_t)(len + hsz - 40));
   return len + hsz - 40;
}

static void test_os2_v2_headers(void)
{
   static const unsigned depths[] = {1,4,8,24};
   static const unsigned sizes[][2] = {{1,1},{3,2},{9,7},{129,129}};
   unsigned kind, size, header, order, mode, chunk, cases = 0, bad = 0;
   uint8_t *plain = (uint8_t*)malloc(1 << 17);
   uint8_t *file = (uint8_t*)malloc(1 << 17);
   if (!plain || !file) exit(2);
   for (kind = 0; kind < 4; kind++)
      for (size = 0; size < 4; size++)
         for (header = 0; header < 2; header++)
            for (order = 0; order < 2; order++)
            {
               size_t n, len;
               unsigned w = sizes[size][0], h = sizes[size][1], pw = 0, ph = 0;
               uint32_t *want = NULL;
               n = make_rows_bmp(plain, depths[kind], w, h, 0, 0);
               len = convert_os2(file, plain, n, header ? 64 : 16);
               if (rows_decode(plain, n, order != 0, 0, NULL, &want, &pw, &ph)
                     != IMAGE_PROCESS_END || !want)
                  exit(2);
               for (mode = 0; mode < 3; mode++)
                  for (chunk = 0; chunk < 2; chunk++)
                  {
                     uint32_t *got = NULL;
                     unsigned ow = 0, oh = 0, i;
                     struct rows_seen seen;
                     struct rbmp_rows rows;
                     int rc;
                     memset(&seen, 0, sizeof(seen));
                     seen.refuse = mode == 2;
                     rows.size = seen_size; rows.done = seen_done; rows.user = &seen;
                     rc = rows_decode(file, len, order != 0, chunk ? 1 : 0,
                           mode ? &rows : NULL, &got, &ow, &oh);
                     if (rc != IMAGE_PROCESS_END || ow != w || oh != h)
                        bad++;
                     else if (mode == 1)
                     {
                        if (got || seen.bad || seen.told != h || !seen.img)
                           bad++;
                        else
                           for (i = 0; i < w * h; i++)
                           {
                              uint8_t pixel[4];
                              put32le(pixel, want[i]);
                              if (memcmp(seen.img + i * 4, pixel, 4)) bad++;
                           }
                     }
                     else if (!got || memcmp(got, want, (size_t)w * h * 4) || seen.told)
                        bad++;
                     free(got); free(seen.img);
                     cases++;
                  }
               free(want);
            }
   free(plain); free(file);
   failures += (int)bad;
   printf("[%s] OS/2 2.x headers: %u decodes, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_os2_v2_refused(void)
{
   static const unsigned offsets[] = {18,22,28,30,30,30,30,58,70,10,14};
   static const uint32_t values[] = {0xFFFFFFFFu,0xFFFFFFFFu,16,3,4,5,
      0xFFFFFFFFu,1,1,54,32};
   uint8_t plain[64], file[88];
   unsigned k, w, h, bad = 0;
   size_t len;
   make_bmp_hsz(plain, 40, 24, 0);
   memset(plain + 54, 255, 8);
   for (k = 0; k < sizeof(offsets) / sizeof(offsets[0]) + 1; k++)
   {
      uint32_t *out = NULL;
      len = convert_os2(file, plain, 62, 64);
      if (k < sizeof(offsets) / sizeof(offsets[0]))
         put32le(file + offsets[k], values[k]);
      else
         len = 77; /* A full header must be resident even when metadata is zero. */
      if (k == 4) put16le(file + 28, 8); /* RLE24 cannot use palette data. */
      if (rows_decode(file, len, true, 0, NULL, &out, &w, &h)
            != IMAGE_PROCESS_ERROR)
         bad++;
      free(out);
   }
   failures += (int)bad;
   printf("[%s] OS/2 invalid headers: %u failures\n", bad ? "ERROR" : "SUCCESS", bad);
}

static void test_2bpp(void)
{
   static const unsigned headers[] = {40,52,56,108,124};
   static const unsigned widths[] = {1,2,3,4,5,9,129};
   static const uint32_t colours[] = {0xFF112233u,0xFFAB7654u,0xFF00E391u,0xFFFFFFFFu};
   uint8_t *file = (uint8_t*)malloc(8192);
   unsigned header, size, td, order, mode, chunk, short_pal, cases = 0, bad = 0;
   if (!file) exit(2);
   for (header = 0; header < 5; header++)
      for (size = 0; size < 7; size++)
         for (td = 0; td < 2; td++)
            for (short_pal = 0; short_pal < 2; short_pal++)
               for (order = 0; order < 2; order++)
               {
                  unsigned hsz = headers[header], w = widths[size];
                  unsigned h = size == 6 ? 129 : 3, pal = short_pal ? 2 : 4;
                  unsigned stride = ((w * 2 + 31) / 32) * 4;
                  unsigned off = 14 + hsz + pal * 4, x, y;
                  size_t len = off + (size_t)stride * h;
                  make_bmp_hsz(file, hsz, 2, 0);
                  put32le(file + 10, off); put32le(file + 18, w);
                  put32le(file + 22, td ? (uint32_t)-(int32_t)h : h);
                  put32le(file + 46, pal);
                  if (hsz >= 108) put32le(file + 70, 0x73524742u);
                  for (x = 0; x < pal; x++)
                     put32le(file + 14 + hsz + x * 4, colours[x] & 0xFFFFFFu);
                  memset(file + off, 0xA5, len - off);
                  for (y = 0; y < h; y++)
                  {
                     uint8_t *row = file + off + (size_t)y * stride;
                     memset(row, 0, (w + 3) / 4);
                     for (x = 0; x < w; x++)
                        row[x >> 2] |= (uint8_t)(((x + y) & 3) << (6 - 2 * (x & 3)));
                     if (w & 3) row[w >> 2] |= (uint8_t)((1u << (8 - 2 * (w & 3))) - 1);
                  }
                  for (mode = 0; mode < 3; mode++)
                     for (chunk = 0; chunk < 2; chunk++)
                     {
                        uint32_t *got = NULL;
                        unsigned ow = 0, oh = 0, i;
                        struct rows_seen seen;
                        struct rbmp_rows rows;
                        int rc;
                        memset(&seen, 0, sizeof(seen)); seen.refuse = mode == 2;
                        rows.size = seen_size; rows.done = seen_done; rows.user = &seen;
                        rc = rows_decode(file, len, order != 0, chunk ? 1 : 0,
                              mode ? &rows : NULL, &got, &ow, &oh);
                        if (rc != IMAGE_PROCESS_END || ow != w || oh != h
                              || (mode == 1 && (got || seen.bad || seen.told != h || !seen.img))
                              || (mode != 1 && (!got || seen.told)))
                           bad++;
                        else
                           for (i = 0; i < w * h; i++)
                           {
                              unsigned sy = td ? i / w : h - 1 - i / w;
                              unsigned index = (i % w + sy) & 3;
                              uint32_t expected = index < pal ? colours[index] : 0xFF000000u;
                              if (order)
                                 expected = (expected & 0xFF00FF00u)
                                       | ((expected & 255) << 16) | ((expected >> 16) & 255);
                              if (mode == 1)
                              {
                                 uint8_t pixel[4]; put32le(pixel, expected);
                                 if (memcmp(seen.img + i * 4, pixel, 4)) bad++;
                              }
                              else if (got[i] != expected) bad++;
                           }
                        free(got); free(seen.img); cases++;
                     }
               }
   {
      static const uint32_t compressed[] = {1,2,3,4,5,6,0xFFFFFFFFu};
      unsigned k, w, h;
      uint32_t *out;
      make_bmp_hsz(file, 40, 2, 0);
      put32le(file + 10, 70);
      memset(file + 54, 0, 20);
      for (k = 0; k < sizeof(compressed) / sizeof(compressed[0]); k++)
      {
         out = NULL;
         put32le(file + 30, compressed[k]);
         if (rows_decode(file, 74, true, 0, NULL, &out, &w, &h)
               != IMAGE_PROCESS_ERROR) bad++;
         free(out);
      }
      put32le(file + 30, 0);
      for (k = 0; k < 74; k++)
      {
         out = NULL;
         if (rows_decode(file, k, true, 0, NULL, &out, &w, &h)
               != IMAGE_PROCESS_ERROR) bad++;
         free(out);
      }
      memset(file, 0, 42);
      file[0] = 'B'; file[1] = 'M';
      put32le(file + 10, 38); put32le(file + 14, 12);
      put16le(file + 18, 2); put16le(file + 20, 1);
      put16le(file + 22, 1); put16le(file + 24, 2);
      out = NULL;
      if (rows_decode(file, 42, true, 0, NULL, &out, &w, &h)
            != IMAGE_PROCESS_ERROR) bad++;
      free(out);
   }
   free(file);
   failures += (int)bad;
   printf("[%s] Windows CE 2-bit palettes: %u decodes, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_set_rows(void)
{
   static const int kinds[] = { 4, 8, 16, 1616, 24, 32, 3232 };
   static const unsigned sizes[][2] = { {1, 1}, {3, 2}, {7, 5}, {33, 9}, {64, 3} };
   uint8_t *file = (uint8_t*)malloc(1 << 16);
   int k, z, td, rgba, chunk, refuse, some, cases = 0, bad = 0;

   for (k = 0; k < 7; k++)
      for (z = 0; z < 5; z++)
         for (td = 0; td < 2; td++)
            for (some = 0; some < 2; some++)
               for (rgba = 0; rgba < 2; rgba++)
                  for (chunk = 0; chunk < 2; chunk++)
                     for (refuse = 0; refuse < 2; refuse++)
                     {
                        unsigned w = sizes[z][0], h = sizes[z][1];
                        unsigned rw = 0, rh = 0, ww = 0, wh = 0;
                        uint32_t *want = NULL, *got = NULL;
                        struct rbmp_rows rows;
                        struct rows_seen seen;
                        size_t len;
                        int rc;

                        if (some && kinds[k] != 32)
                           continue;
                        rows_rng = (uint32_t)(k * 100 + z * 10 + td + 1);
                        len = make_rows_bmp(file, kinds[k], w, h, td, some);
                        if (rows_decode(file, len, rgba != 0, 0, NULL,
                                 &want, &ww, &wh) != IMAGE_PROCESS_END)
                        {
                           printf("[ERROR] rbmp_set_rows: kind %d %ux%u "
                                 "does not decode\n", kinds[k], w, h);
                           bad++;
                           free(want);
                           continue;
                        }
                        memset(&seen, 0, sizeof(seen));
                        seen.refuse = refuse;
                        rows.size   = seen_size;
                        rows.done   = seen_done;
                        rows.user   = &seen;
                        rc = rows_decode(file, len, rgba != 0,
                              chunk ? 23 : 0, &rows, &got, &rw, &rh);
                        cases++;
                        if (refuse)
                        {
                           if (     rc != IMAGE_PROCESS_END || !got
                                 || seen.told || rw != ww || rh != wh
                                 || memcmp(got, want, (size_t)ww * wh * 4))
                              bad++;
                        }
                        else if (rc != IMAGE_PROCESS_END || got || seen.bad
                              || seen.told != (int)wh || !seen.img
                              || rows_differ(seen.img, want, (size_t)ww * wh)
                              )
                        {
                           printf("[ERROR] rbmp_set_rows: kind %d %ux%u td %d "
                                 "some %d rgba %d chunk %d\n", kinds[k], w, h,
                                 td, some, rgba, chunk);
                           bad++;
                        }
                        free(seen.img);
                        free(got);
                        free(want);
                     }
   if (bad)
   {
      printf("[ERROR] rbmp_set_rows: %d of %d decodes wrong\n", bad, cases);
      failures++;
   }
   else
      printf("[SUCCESS] rbmp_set_rows: rows whole and over a growing "
            "frontier, opaque fixup kept, the image when refused "
            "(%d decodes)\n", cases);
   free(file);
}

/* RLE8 / RLE4 with every code: encoded and absolute runs (odd counts
 * padded), delta, end of line, end of bitmap.  Pixels the data leaves
 * out are transparent black. */
static uint32_t rle_pal(int i)
{
   return 0xFF000000u | ((uint32_t)i << 16) | ((uint32_t)(0x40 + i) << 8)
        | (uint32_t)(0x80 + i);
}

static size_t make_rle_bmp(uint8_t *file, unsigned w, unsigned h,
      uint16_t bpp, const uint8_t *data, size_t n)
{
   size_t i;
   unsigned colors = 1u << bpp;
   size_t off      = 54 + 4 * colors;
   make_bmp_header(file, w, h, bpp, bpp == 8 ? 1 : 2);
   put32le(file + 10, (uint32_t)off);
   for (i = 0; i < colors; i++)
   {
      file[54 + 4 * i]     = (uint8_t)i;
      file[54 + 4 * i + 1] = (uint8_t)(0x40 + i);
      file[54 + 4 * i + 2] = (uint8_t)(0x80 + i);
      file[54 + 4 * i + 3] = 0;
   }
   memcpy(file + off, data, n);
   return off + n;
}

static int rle_check(const char *name, uint8_t *file, size_t len,
      unsigned w, unsigned h, const int *want)
{
   uint32_t *out = NULL, *part = NULL;
   unsigned ow = 0, oh = 0, pw = 0, ph = 0, i;
   struct rbmp_rows rows;
   struct rows_seen seen;
   int rc, bad = 0;

   rc = rows_decode(file, len, true, 0, NULL, &out, &ow, &oh);
   if (rc == IMAGE_PROCESS_END && out && ow == w && oh == h)
      for (i = 0; i < w * h; i++)
         if (out[i] != (want[i] < 0 ? 0u : rle_pal(want[i])))
            bad++;
   if (rc != IMAGE_PROCESS_END || !out || ow != w || oh != h || bad)
   {
      printf("[ERROR] %s: rc=%d w=%u h=%u wrong pixels=%d\n",
            name, rc, ow, oh, bad);
      free(out);
      return 1;
   }

   /* The same over a growing frontier, and as rows */
   rc = rows_decode(file, len, true, 7, NULL, &part, &pw, &ph);
   if (rc != IMAGE_PROCESS_END || !part || memcmp(part, out, w * h * 4))
      bad++;
   memset(&seen, 0, sizeof(seen));
   rows.size = seen_size;
   rows.done = seen_done;
   rows.user = &seen;
   free(part);
   rc = rows_decode(file, len, true, 7, &rows, &part, &pw, &ph);
   if (     rc != IMAGE_PROCESS_END || part || seen.told != h || !seen.img
         || rows_differ(seen.img, out, w * h)
         )
      bad++;
   free(seen.img);
   free(part);
   free(out);
   if (bad)
   {
      printf("[ERROR] %s: partial or row decode differs\n", name);
      return 1;
   }
   printf("[SUCCESS] %s\n", name);
   return 0;
}

static void test_rle(void)
{
   /* 6x4, bottom row first: run, odd absolute run, end of line; run,
    * delta to x 4 one row up; run, end of line; run, end of bitmap */
   static const uint8_t rle8[] = {
      3, 1,  0, 3, 2, 3, 4, 0,  0, 0,
      2, 5,  0, 2, 2, 1,
      2, 6,  0, 0,
      2, 7,  0, 1
   };
   static const int want8[] = {
       7,  7, -1, -1, -1, -1,
      -1, -1, -1, -1,  6,  6,
       5,  5, -1, -1, -1, -1,
       1,  1,  1,  2,  3,  4
   };
   /* 5x2: run alternating the two nibbles, end of line; absolute run
    * of 3, end of bitmap */
   static const uint8_t rle4[] = {
      5, 0x12,  0, 0,
      0, 3, 0x34, 0x50,  0, 1
   };
   static const int want4[] = {
       3,  4,  5, -1, -1,
       1,  2,  1,  2,  1
   };
   uint8_t file[1200];
   size_t len, os2len;
   uint8_t *os2 = (uint8_t*)malloc(1240);
   if (!os2) exit(2);

   len = make_rle_bmp(file, 6, 4, 8, rle8, sizeof(rle8));
   failures += rle_check("BMP RLE8", file, len, 6, 4, want8);
   os2len = convert_os2(os2, file, len, 64);
   failures += rle_check("OS/2 2.x RLE8", os2, os2len, 6, 4, want8);
   len = make_rle_bmp(file, 5, 2, 4, rle4, sizeof(rle4));
   failures += rle_check("BMP RLE4", file, len, 5, 2, want4);
   os2len = convert_os2(os2, file, len, 64);
   failures += rle_check("OS/2 2.x RLE4", os2, os2len, 5, 2, want4);
   free(os2);
}

/* RLE refused where the format does not define it: top-down, and a
 * compression that does not match the depth */
static void rle24_pixel(uint8_t *p, unsigned id)
{
   p[0] = (uint8_t)id;
   p[1] = (uint8_t)(0x40 + id);
   p[2] = (uint8_t)(0x80 + id);
}

static void test_rle24(void)
{
   static const unsigned counts[] = {3,4,127,254,255};
   static const uint8_t delta[] = {
      3,1,65,129, 0,3,2,66,130,3,67,131,4,68,132,0, 0,0,
      2,5,69,133, 0,2,2,1, 2,6,70,134, 0,0, 2,7,71,135, 0,1
   };
   static const int want_delta[] = {
      7,7,-1,-1,-1,-1, -1,-1,-1,-1,6,6,
      5,5,-1,-1,-1,-1, 1,1,1,2,3,4
   };
   uint8_t file[1024];
   unsigned c, order, mode, chunk, cases = 0, bad = 0;
   size_t n;
   make_bmp_hsz(file, 64, 24, 4);
   put32le(file + 18, 6); put32le(file + 22, 4);
   memcpy(file + 78, delta, sizeof(delta));
   failures += rle_check("OS/2 RLE24 delta, odd literals and early end",
         file, 78 + sizeof(delta), 6, 4, want_delta);
   for (c = 0; c < 5; c++)
   {
      unsigned count = counts[c], w = count + 2, k;
      make_bmp_hsz(file, 64, 24, 4);
      put32le(file + 18, w); put32le(file + 22, 2);
      n = 78;
      file[n++] = 255; rle24_pixel(file + n, 1); n += 3;
      file[n++] = 0; file[n++] = 0;
      file[n++] = 0; file[n++] = (uint8_t)count;
      for (k = 0; k < count; k++)
      {
         rle24_pixel(file + n, k % 7 + 1); n += 3;
      }
      if (count & 1) file[n++] = 0xA5;
      file[n++] = 2; rle24_pixel(file + n, 2); n += 3;
      file[n++] = 0; file[n++] = 1;
      for (order = 0; order < 2; order++)
         for (mode = 0; mode < 3; mode++)
            for (chunk = 0; chunk < 2; chunk++)
            {
               uint32_t *got = NULL;
               unsigned ow = 0, oh = 0, i;
               struct rows_seen seen;
               struct rbmp_rows rows;
               int rc;
               memset(&seen, 0, sizeof(seen)); seen.refuse = mode == 2;
               rows.size = seen_size; rows.done = seen_done; rows.user = &seen;
               rc = rows_decode(file, n, order != 0, chunk ? 1 : 0,
                     mode ? &rows : NULL, &got, &ow, &oh);
               if (rc != IMAGE_PROCESS_END || ow != w || oh != 2
                     || (mode == 1 && (got || seen.bad || seen.told != 2 || !seen.img))
                     || (mode != 1 && (!got || seen.told)))
                  bad++;
               else
                  for (i = 0; i < w * 2; i++)
                  {
                     uint32_t expected;
                     unsigned x = i % w;
                     if (i < w) expected = rle_pal(x < count ? x % 7 + 1 : 2);
                     else expected = x < 255 ? rle_pal(1) : 0;
                     if (!order)
                        expected = (expected & 0xFF00FF00u)
                              | ((expected & 255) << 16) | ((expected >> 16) & 255);
                     if (mode == 1)
                     {
                        uint8_t pixel[4]; put32le(pixel, expected);
                        if (memcmp(seen.img + i * 4, pixel, 4)) bad++;
                     }
                     else if (got[i] != expected) bad++;
                  }
               free(got); free(seen.img); cases++;
            }
      for (k = 0; k < n; k++)
      {
         uint32_t *got = NULL;
         unsigned ow, oh;
         int rc = rows_decode(file, k, true, 0, NULL, &got, &ow, &oh);
         if (rc != IMAGE_PROCESS_END && rc != IMAGE_PROCESS_ERROR) bad++;
         free(got);
      }
   }
   failures += (int)bad;
   printf("[%s] OS/2 RLE24: %u decodes, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_rle_refused(void)
{
   static const uint8_t data[] = { 2, 1, 0, 1 };
   uint8_t  file[1200];
   uint32_t *out = NULL;
   unsigned w = 0, h = 0;
   size_t   len;
   int      rc;

   len = make_rle_bmp(file, 2, 1, 8, data, sizeof(data));
   put32le(file + 22, (uint32_t)-1);
   rc  = rows_decode(file, len, true, 0, NULL, &out, &w, &h);
   free(out);
   if (rc == IMAGE_PROCESS_END)
   {
      printf("[ERROR] BMP top-down RLE8 decoded\n");
      failures++;
   }
   else
      printf("[SUCCESS] BMP top-down RLE8 refused\n");

   len = make_rle_bmp(file, 2, 1, 8, data, sizeof(data));
   put32le(file + 30, 2);
   out = NULL;
   rc  = rows_decode(file, len, true, 0, NULL, &out, &w, &h);
   free(out);
   if (rc == IMAGE_PROCESS_END)
   {
      printf("[ERROR] BMP 8bpp RLE4 decoded\n");
      failures++;
   }
   else
      printf("[SUCCESS] BMP 8bpp RLE4 refused\n");
}

/* Deltas within one row add up past INT_MAX: 16843009 x 255 is
 * 0xFFFFFFFF, so an unclamped column ends at -1 and the run after
 * it writes before the row, then over pixel 0.  Clamped, the run
 * lands past the width and the row stays blank. */
static void test_rle_delta_clamp(void)
{
   const size_t ndelta = 16843009u;
   const size_t off    = 54 + 1024;
   const size_t len    = off + ndelta * 4 + 2;
   uint8_t  *file      = (uint8_t*)calloc(1, len);
   uint8_t  *d;
   uint32_t *out       = NULL;
   unsigned  w = 0, h = 0, i, bad = 0;
   size_t    k;
   int       rc;

   if (!file)
   {
      printf("[ERROR] BMP RLE8 delta clamp: no memory\n");
      failures++;
      return;
   }
   make_bmp_header(file, 16, 1, 8, 1);
   put32le(file + 10, (uint32_t)off);
   for (k = 0; k < 256; k++)
      file[54 + 4 * k] = 0x41;
   d = file + off;
   for (k = 0; k < ndelta; k++, d += 4)
   {
      d[0] = 0;
      d[1] = 2;
      d[2] = 255;
      d[3] = 0;
   }
   d[0] = 2;
   d[1] = 7;

   rc = rows_decode(file, len, true, 0, NULL, &out, &w, &h);
   if (rc == IMAGE_PROCESS_END && out && w == 16 && h == 1)
      for (i = 0; i < 16; i++)
         if (out[i])
            bad++;
   if (rc != IMAGE_PROCESS_END || !out || bad)
   {
      printf("[ERROR] BMP RLE8 delta clamp: rc=%d nonblank=%u\n", rc, bad);
      failures++;
   }
   else
      printf("[SUCCESS] BMP RLE8 deltas past INT_MAX stay in the row\n");
   free(out);
   free(file);
}

#if defined(HAVE_RPNG) || defined(HAVE_RJPEG)
/* 13x7, RGBA with two alpha levels, made by PIL */
static const uint8_t embed_png[] = {
   0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
   0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x07,
   0x08, 0x06, 0x00, 0x00, 0x00, 0xd3, 0x70, 0xc7, 0x1a, 0x00, 0x00, 0x00,
   0x6f, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x8d, 0xce, 0x31, 0x0a, 0xc3,
   0x30, 0x0c, 0x05, 0xd0, 0x57, 0xc8, 0x96, 0x31, 0xe0, 0xdd, 0x83, 0x37,
   0xef, 0xd9, 0x7d, 0x8a, 0x9e, 0xa2, 0x57, 0x70, 0x0d, 0x39, 0x78, 0x86,
   0x8a, 0x62, 0x4a, 0x69, 0xb3, 0x3d, 0xe9, 0x23, 0xf1, 0x6f, 0x78, 0x6e,
   0xf4, 0x0d, 0x1b, 0xe3, 0x8a, 0x17, 0x45, 0x67, 0xc5, 0x3a, 0x58, 0x2f,
   0x79, 0x51, 0xc4, 0x90, 0x3a, 0x09, 0xe9, 0xaf, 0x17, 0x45, 0x7c, 0x4a,
   0xc8, 0x83, 0xdc, 0xc9, 0x3f, 0x7c, 0xcc, 0xf5, 0x52, 0x04, 0x15, 0x75,
   0x50, 0xc3, 0xf7, 0xc9, 0xaf, 0xfd, 0x47, 0xbd, 0x1c, 0xc1, 0xde, 0x69,
   0xd8, 0xc3, 0xfb, 0xe4, 0xe3, 0x5b, 0xbd, 0x1a, 0x07, 0x6d, 0xd0, 0x26,
   0x3f, 0xde, 0x3e, 0x01, 0x8c, 0xfd, 0x2a, 0xcd, 0xfe, 0xd1, 0xcd, 0xb9,
   0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};
static const uint8_t embed_jpg[] = {
   0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01,
   0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43,
   0x00, 0x03, 0x02, 0x02, 0x03, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x04,
   0x03, 0x03, 0x04, 0x05, 0x08, 0x05, 0x05, 0x04, 0x04, 0x05, 0x0a, 0x07,
   0x07, 0x06, 0x08, 0x0c, 0x0a, 0x0c, 0x0c, 0x0b, 0x0a, 0x0b, 0x0b, 0x0d,
   0x0e, 0x12, 0x10, 0x0d, 0x0e, 0x11, 0x0e, 0x0b, 0x0b, 0x10, 0x16, 0x10,
   0x11, 0x13, 0x14, 0x15, 0x15, 0x15, 0x0c, 0x0f, 0x17, 0x18, 0x16, 0x14,
   0x18, 0x12, 0x14, 0x15, 0x14, 0xff, 0xdb, 0x00, 0x43, 0x01, 0x03, 0x04,
   0x04, 0x05, 0x04, 0x05, 0x09, 0x05, 0x05, 0x09, 0x14, 0x0d, 0x0b, 0x0d,
   0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
   0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
   0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
   0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14, 0x14,
   0x14, 0x14, 0xff, 0xc0, 0x00, 0x11, 0x08, 0x00, 0x07, 0x00, 0x0d, 0x03,
   0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xff, 0xc4, 0x00,
   0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
   0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
   0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00,
   0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00,
   0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
   0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81,
   0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24,
   0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25,
   0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
   0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56,
   0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a,
   0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86,
   0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
   0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3,
   0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6,
   0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9,
   0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1,
   0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00,
   0x1f, 0x01, 0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
   0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05,
   0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x11, 0x00,
   0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00,
   0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31,
   0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08,
   0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15,
   0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18,
   0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39,
   0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55,
   0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84,
   0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
   0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa,
   0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4,
   0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7,
   0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
   0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xda, 0x00,
   0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0xf3,
   0xaf, 0x87, 0xbf, 0xb1, 0xdd, 0x81, 0x8a, 0xd9, 0x9e, 0xda, 0x19, 0x64,
   0x90, 0xe1, 0x53, 0x70, 0x19, 0xe9, 0x92, 0x4f, 0xe3, 0x5e, 0xe3, 0xa4,
   0x7e, 0xc8, 0x9a, 0x72, 0x69, 0x90, 0xb0, 0x82, 0xd1, 0x43, 0x7f, 0x12,
   0xa8, 0x01, 0xb8, 0x1e, 0xa1, 0x8f, 0x7f, 0x6f, 0xc6, 0x8a, 0x2b, 0xf1,
   0x9c, 0xf7, 0x88, 0xf1, 0xd8, 0x4c, 0xb2, 0x53, 0xa5, 0xcb, 0x78, 0xc6,
   0x2e, 0xf6, 0xd6, 0xff, 0x00, 0xb8, 0x6d, 0xb7, 0xbe, 0xbe, 0xd1, 0xf5,
   0xd9, 0x2b, 0x5b, 0xde, 0xe6, 0xf9, 0xff, 0x00, 0x0c, 0x78, 0xcf, 0x3b,
   0x94, 0x15, 0xeb, 0xbf, 0xea, 0xff, 0x00, 0xe4, 0x7f, 0xff, 0xd9,
};

/* The payload decoded on its own: what the BMP must give */
static int embed_oracle(uint32_t kind, const uint8_t *p, size_t len,
      uint32_t **out, unsigned *w, unsigned *h)
{
   int rc = IMAGE_PROCESS_ERROR;
   *out = NULL;
#ifdef HAVE_RPNG
   if (kind == 5)
   {
      rpng_t *png = rpng_alloc();
      rpng_set_buf_ptr(png, (void*)p, len);
      if (rpng_start(png))
      {
         while (rpng_iterate_image(png))
            ;
         if (rpng_is_valid(png))
            while ((rc = rpng_process_image(png, (void**)out, len, w, h,
                        true)) == IMAGE_PROCESS_NEXT)
               ;
      }
      rpng_free(png);
   }
#endif
#ifdef HAVE_RJPEG
   if (kind == 4)
   {
      rjpeg_t *jpg = rjpeg_alloc();
      rjpeg_set_buf_ptr(jpg, (void*)p, len);
      rjpeg_set_out_rgba(jpg, true);
      if (rjpeg_start(jpg))
      {
         while (rjpeg_iterate_image(jpg))
            ;
         if (rjpeg_is_valid(jpg))
            while ((rc = rjpeg_process_image(jpg, (void**)out, len, w, h,
                        true)) == IMAGE_PROCESS_NEXT)
               ;
      }
      rjpeg_free(jpg);
   }
#endif
   return rc;
}

/* BI_JPEG/BI_PNG: the image the payload makes, whole, over a growing
 * frontier and as rows; a cut payload or one past the file refused */
static void embed_case(const char *name, uint32_t kind,
      const uint8_t *payload, size_t plen)
{
   uint8_t  *file = (uint8_t*)malloc(54 + plen);
   uint32_t *want = NULL, *got = NULL;
   unsigned  ww = 0, wh = 0, w = 0, h = 0;
   size_t    n, k;
   struct rbmp_rows rows;
   struct rows_seen seen;
   int       rc, bad = 0;

   if (!file)
   {
      failures++;
      return;
   }
   make_bmp_header(file, 13, 7, 0, kind);
   put32le(file + 34, (uint32_t)plen);
   memcpy(file + 54, payload, plen);

   if (     embed_oracle(kind, payload, plen, &want, &ww, &wh)
         != IMAGE_PROCESS_END || !want)
   {
      printf("[ERROR] %s: the payload alone does not decode\n", name);
      failures++;
      free(file);
      return;
   }
   n = (size_t)ww * wh * 4;

   rc = rows_decode(file, 54 + plen, true, 0, NULL, &got, &w, &h);
   if (rc != IMAGE_PROCESS_END || !got || w != ww || h != wh
         || memcmp(got, want, n))
      bad |= 1;
   free(got);
   got = NULL;

   /* A byte at a time and a few at a time: stalls inside the BMP
    * header, the payload's header and its data */
   for (k = 1; k <= 7; k += 6)
   {
      rc = rows_decode(file, 54 + plen, true, k, NULL, &got, &w, &h);
      if (rc != IMAGE_PROCESS_END || !got || w != ww || h != wh
            || memcmp(got, want, n))
         bad |= 2;
      free(got);
      got = NULL;
   }

   /* task_image's order for a small file: the frontier raised to
    * (size_t)-1 before the first process call */
   {
      rbmp_t *b = rbmp_alloc();
      rbmp_set_buf_ptr(b, file);
      rbmp_set_avail(b, (size_t)-1);
      while ((rc = rbmp_process_image(b, (void**)&got, 54 + plen, &w, &h,
                  true)) == IMAGE_PROCESS_NEXT)
         ;
      if (rc != IMAGE_PROCESS_END || !got || w != ww || h != wh
            || memcmp(got, want, n))
         bad |= 32;
      free(got);
      got = NULL;
      rbmp_free(b);
   }

   memset(&seen, 0, sizeof(seen));
   rows.size = seen_size;
   rows.done = seen_done;
   rows.user = &seen;
   rc = rows_decode(file, 54 + plen, true, 7, &rows, &got, &w, &h);
   if (     rc != IMAGE_PROCESS_END || got || seen.told != wh || seen.bad
         || !seen.img || rows_differ(seen.img, want, (size_t)ww * wh))
      bad |= 4;
   free(seen.img);
   free(got);
   got = NULL;

   /* Cut in half: never a finished image */
   rc = rows_decode(file, 54 + plen / 2, true, 0, NULL, &got, &w, &h);
   if (rc == IMAGE_PROCESS_END)
      bad |= 8;
   free(got);
   got = NULL;

   /* Payload offset at the file's end */
   put32le(file + 10, (uint32_t)(54 + plen));
   rc = rows_decode(file, 54 + plen, true, 0, NULL, &got, &w, &h);
   if (rc == IMAGE_PROCESS_END)
      bad |= 16;
   free(got);

   if (bad)
   {
      printf("[ERROR] %s: failed checks 0x%x\n", name, bad);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", name);
   free(want);
   free(file);
}

static void test_embedded(void)
{
#ifdef HAVE_RPNG
   embed_case("BMP BI_PNG payload", 5, embed_png, sizeof(embed_png));
#endif
#ifdef HAVE_RJPEG
   embed_case("BMP BI_JPEG payload", 4, embed_jpg, sizeof(embed_jpg));
#endif
}
#endif

/* ---- V4/V5 colour spaces ----------------------------------------- */

#define CS_SRGB 0x73524742u
#define CS_MBED 0x4D424544u

/* A 124-byte-header BMP of @bpp (8: a 256-entry palette, 24, or 32
 * BI_RGB), its colour space @cs with endpoints/gamma as stored
 * (FXPT2DOT30, 16.16), and @icc after the pixels when given.  @v3
 * makes the same pixels under a 40-byte header instead. */
static size_t make_v5(uint8_t *f, unsigned w, unsigned h, unsigned bpp,
      uint32_t cs, const uint32_t *xyz, const uint32_t *gam,
      const uint8_t *icc, size_t icc_len, int v3)
{
   unsigned hsz  = v3 ? 40 : 124, x, y, i;
   unsigned pal  = bpp == 8 ? 1024 : 0;
   unsigned row  = ((w * bpp + 31) / 32) * 4;
   size_t   off  = 14 + hsz + pal, end;
   memset(f, 0, off);
   f[0] = 'B'; f[1] = 'M';
   put32le(f + 10, (uint32_t)off);
   put32le(f + 14, hsz);
   put32le(f + 18, w);
   put32le(f + 22, h);
   put16le(f + 26, 1);
   put16le(f + 28, (uint16_t)bpp);
   if (!v3)
   {
      put32le(f + 14 + 56, cs);
      for (i = 0; i < 9 && xyz; i++)
         put32le(f + 14 + 60 + 4 * i, xyz[i]);
      for (i = 0; i < 3 && gam; i++)
         put32le(f + 14 + 96 + 4 * i, gam[i]);
   }
   for (i = 0; i < pal / 4; i++)
   {
      f[14 + hsz + 4 * i]     = (uint8_t)(i * 3);
      f[14 + hsz + 4 * i + 1] = (uint8_t)(i * 7 + 11);
      f[14 + hsz + 4 * i + 2] = (uint8_t)(255 - i);
   }
   for (y = 0; y < h; y++)
      for (x = 0; x < row; x++)
         f[off + (size_t)y * row + x] =
            (uint8_t)((x * 29u + y * 61u + x * y) & 0xFF);
   end = off + (size_t)row * h;
   if (icc && !v3)
   {
      /* Placed from the header's start, as V5 places it */
      put32le(f + 14 + 112, (uint32_t)(end - 14));
      put32le(f + 14 + 116, (uint32_t)icc_len);
      memcpy(f + end, icc, icc_len);
      end += icc_len;
   }
   return end;
}

static image_cms_t *cms_from(const uint32_t *xyz, const uint32_t *gam)
{
   struct image_cms_space sp;
   double   e[9];
   int      i;
   image_cms_space_srgb(&sp);
   for (i = 0; i < 9; i++)
      e[i] = xyz[i] / 1073741824.0;
   image_cms_space_set_endpoints(&sp, e);
   for (i = 0; i < 3; i++)
   {
      struct image_cms_space g;
      image_cms_space_set_gamma(&g, gam[i] / 65536.0);
      sp.curve[i] = g.curve[i];
   }
   return image_cms_new(&sp, 0);
}

/* @name decodes as the same pixels under a plain header, put through
 * @cms (none: unchanged), whole, a few bytes at a time and as rows */
static void cs_case(const char *name, unsigned bpp, uint32_t cs,
      const uint32_t *xyz, const uint32_t *gam, const uint8_t *icc,
      size_t icc_len, const image_cms_t *cms, bool rgba)
{
   static uint8_t f[1 << 16], g[1 << 16];
   uint32_t *got = NULL, *plain = NULL, *part = NULL;
   unsigned  w = 23, h = 9, ow = 0, oh = 0, pw = 0, ph = 0;
   size_t    n = (size_t)w * h, len, glen;
   struct rbmp_rows rows;
   struct rows_seen seen;
   int       bad = 0, rc;

   len  = make_v5(f, w, h, bpp, cs, xyz, gam, icc, icc_len, 0);
   glen = make_v5(g, w, h, bpp, cs, xyz, gam, NULL, 0, 1);
   rc   = rows_decode(f, len, rgba, 0, NULL, &got, &ow, &oh);
   if (rows_decode(g, glen, rgba, 0, NULL, &plain, &pw, &ph)
         != IMAGE_PROCESS_END || rc != IMAGE_PROCESS_END || !got || !plain)
      bad |= 1;
   else
   {
      if (cms)
         image_cms_row(cms, plain, n, rgba);
      if (memcmp(got, plain, n * 4))
         bad |= 2;
   }
   rc = rows_decode(f, len, rgba, 7, NULL, &part, &pw, &ph);
   if (rc != IMAGE_PROCESS_END || !part || !got || memcmp(part, got, n * 4))
      bad |= 4;
   free(part);
   part = NULL;
   memset(&seen, 0, sizeof(seen));
   rows.size = seen_size;
   rows.done = seen_done;
   rows.user = &seen;
   rc = rows_decode(f, len, rgba, 7, &rows, &part, &pw, &ph);
   if (     rc != IMAGE_PROCESS_END || part || seen.told != h || !seen.img
         || !got || rows_differ(seen.img, got, n)
         )
      bad |= 8;
   free(seen.img);
   free(part);
   free(got);
   free(plain);
   if (bad)
   {
      printf("[ERROR] %s: failed checks 0x%x\n", name, bad);
      failures++;
   }
   else
      printf("[SUCCESS] %s\n", name);
}

static void test_colour_space(void)
{
   /* P3's primaries in XYZ (D65), FXPT2DOT30, and gamma 1.8 */
   static const uint32_t p3[9] = {
      0x1F23FA7Au, 0x0EA784EEu, 0x00000000u,
      0x1100B311u, 0x2C4571A6u, 0x02E3233Du,
      0x0CAF978Du, 0x0513096Cu, 0x42CFFC0Bu };
   static const uint32_t g18[3] = { 0x1CCCD, 0x1CCCD, 0x1CCCD };
   static const uint32_t g10[3] = { 0x10000, 0x10000, 0x10000 };
   static const uint32_t zero[9] = { 0 };
   image_cms_t *c18 = cms_from(p3, g18);
   image_cms_t *c10 = cms_from(zero, g10);
   image_cms_t *icc = NULL;
   {
      struct image_cms_space sp;
      if (image_cms_space_from_icc(&sp, icc_p3, sizeof(icc_p3)))
         icc = image_cms_new(&sp, 0);
   }

   cs_case("BMP V5 sRGB: as a plain header", 24, CS_SRGB, NULL, NULL,
         NULL, 0, NULL, true);
   cs_case("BMP V5 calibrated, nothing given: as a plain header", 24, 0,
         zero, zero, NULL, 0, NULL, true);
   cs_case("BMP V5 calibrated P3 at gamma 1.8", 24, 0, p3, g18, NULL, 0,
         c18, true);
   cs_case("BMP V5 calibrated P3 at gamma 1.8 (ARGB)", 24, 0, p3, g18,
         NULL, 0, c18, false);
   cs_case("BMP V5 palette at gamma 1.0: the palette through it", 8, 0,
         zero, g10, NULL, 0, c10, true);
   cs_case("BMP V5 embedded P3 profile after the pixels", 24, CS_MBED,
         NULL, NULL, icc_p3, sizeof(icc_p3), icc, true);
   cs_case("BMP V5 32-bit ARGB rows with a profile: not lent unconverted",
         32, CS_MBED, NULL, NULL, icc_p3, sizeof(icc_p3), icc, false);
   cs_case("BMP V5 embedded profile cut short: as a plain header", 24,
         CS_MBED, NULL, NULL, icc_p3, 100, NULL, true);
   image_cms_free(c18);
   image_cms_free(c10);
   image_cms_free(icc);
}

int main(void)
{
   test_img_y_int_min();
   test_dimension_overflow();
   test_happy_1x1_24bpp();
   test_1bpp();
   test_1bpp_tail_short_palette();
   test_os2_palette();
   test_bgra32_byte_order();
   test_bitfields_40byte_header();
   test_bitfields_v3_header();
   test_v2_header();
   test_alpha_bitfields();
   test_2bpp();
   test_os2_v2_headers();
   test_os2_v2_refused();
   test_bi_rgb_v5_header();
   test_short_rows_not_left_unwritten();
   test_set_rows();
   test_rle();
   test_rle24();
   test_rle_refused();
   test_rle_delta_clamp();
#if defined(HAVE_RPNG) || defined(HAVE_RJPEG)
   test_embedded();
#endif
   test_colour_space();

   if (failures)
   {
      printf("\n%d rbmp test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll rbmp regression tests passed.\n");
   return 0;
}
