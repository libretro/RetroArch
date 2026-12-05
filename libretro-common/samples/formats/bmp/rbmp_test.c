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

int main(void)
{
   test_img_y_int_min();
   test_dimension_overflow();
   test_happy_1x1_24bpp();
   test_bitfields_40byte_header();
   test_bitfields_v3_header();
   test_bi_rgb_v5_header();
   test_short_rows_not_left_unwritten();

   if (failures)
   {
      printf("\n%d rbmp test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll rbmp regression tests passed.\n");
   return 0;
}
