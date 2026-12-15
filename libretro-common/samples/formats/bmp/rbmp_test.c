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
#include <formats/rbmp.h>
#include <formats/image.h>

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
static bool bgra_rows_size(void *user, unsigned w, unsigned h)
{
   (void)user; (void)w; (void)h;
   return true;
}
static void bgra_rows_done(void *user, unsigned y, const uint8_t *px)
{
   (void)user; (void)y;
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
         rr.user = NULL;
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
            if (memcmp(bgra_row, rgba ? abgr : argb, 8))
               bad++;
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
      printf("[ERROR] BMP 32bpp BGRA byte order: %d of 4 wrong\n", bad);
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
#ifndef MSB_FIRST
                              || memcmp(seen.img, want, (size_t)ww * wh * 4)
#endif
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
#ifndef MSB_FIRST
         || memcmp(seen.img, out, w * h * 4)
#endif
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
   size_t len;

   len = make_rle_bmp(file, 6, 4, 8, rle8, sizeof(rle8));
   failures += rle_check("BMP RLE8", file, len, 6, 4, want8);
   len = make_rle_bmp(file, 5, 2, 4, rle4, sizeof(rle4));
   failures += rle_check("BMP RLE4", file, len, 5, 2, want4);
}

/* RLE refused where the format does not define it: top-down, and a
 * compression that does not match the depth */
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
   test_bi_rgb_v5_header();
   test_short_rows_not_left_unwritten();
   test_set_rows();
   test_rle();
   test_rle_refused();
   test_rle_delta_clamp();

   if (failures)
   {
      printf("\n%d rbmp test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll rbmp regression tests passed.\n");
   return 0;
}
