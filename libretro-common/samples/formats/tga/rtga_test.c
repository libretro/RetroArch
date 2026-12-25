/* Regression tests for libretro-common/formats/tga/rtga.c
 *
 * Targets:
 *
 *  1. Header-level palette validation.  Pre-patch a crafted TGA
 *     with tga_indexed=1 and tga_palette_bits=255 let the indexed
 *     read loop
 *          for (j = 0; j * 8 < tga_palette_bits; ++j)
 *              raw_data[j] = tga_palette[pal_idx + j];
 *     iterate j=0..31, writing up to 32 bytes into a 4-byte stack
 *     array raw_data[4].  This is a directly reachable stack
 *     buffer overflow driven by a single attacker-controlled
 *     header byte.  Under ASan the unpatched decoder reports
 *     "stack-buffer-overflow WRITE of size 1" inside the indexed
 *     read loop.  Post-patch the header check rejects
 *     palette_bits not in {15, 16, 24, 32} and the decoder
 *     returns IMAGE_PROCESS_ERROR cleanly.
 *
 *  2. Rejection of indexed TGA with empty palette (palette_len=0).
 *     Pre-patch the indexed code clamped pal_idx to 0 and then
 *     read tga_palette[0] from a malloc(0) buffer -- OOB read.
 *
 *  3. Happy-path decode of a tiny 2x2 uncompressed RGB TGA --
 *     smoke test for the fast path.
 *
 *  4. Rejection of a TGA whose declared size > INT_MAX.  Pre-patch
 *     the (int)size cast in rtga_process_image truncated and
 *     propagated a negative "len" into the buffer-end pointer.
 *     This is hard to reproduce without > 2 GiB of memory so we
 *     simulate with a small buffer and a size_t value that would
 *     pre-patch have truncated; post-patch we get an early
 *     IMAGE_PROCESS_ERROR without even calling the decoder.
 *
 *  5. An indexed TGA whose colour map is cut short is refused after
 *     the surface is made, and the surface is freed (LeakSanitizer).
 *
 *  6. rtga_decode_rows gives the bytes rtga_process_image gives, for
 *     every type, depth and origin, raw and RLE, a file cut short,
 *     either byte order, into the caller's rows and into rtga's own,
 *     on one decoder reused across sizes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <formats/rtga.h>
#include <formats/image.h>

static int failures = 0;

/* Build a TGA header into `out` starting at offset 0.
 * Returns the header size (always 18). */
static int make_tga_header(uint8_t *out,
      uint8_t id_len,
      uint8_t cmap_type,
      uint8_t image_type,
      uint16_t cmap_start,
      uint16_t cmap_len,
      uint8_t cmap_bits,
      uint16_t width,
      uint16_t height,
      uint8_t bpp,
      uint8_t descriptor)
{
   out[0]  = id_len;
   out[1]  = cmap_type;
   out[2]  = image_type;
   out[3]  = (uint8_t)(cmap_start & 0xFF);
   out[4]  = (uint8_t)(cmap_start >> 8);
   out[5]  = (uint8_t)(cmap_len & 0xFF);
   out[6]  = (uint8_t)(cmap_len >> 8);
   out[7]  = cmap_bits;
   out[8]  = 0; out[9]  = 0; /* x origin */
   out[10] = 0; out[11] = 0; /* y origin */
   out[12] = (uint8_t)(width & 0xFF);
   out[13] = (uint8_t)(width >> 8);
   out[14] = (uint8_t)(height & 0xFF);
   out[15] = (uint8_t)(height >> 8);
   out[16] = bpp;
   out[17] = descriptor;
   return 18;
}

static void test_malicious_palette_bits(void)
{
   /* Indexed uncompressed TGA, 1x1 pixel, palette_bits = 255.
    * Pre-patch: stack-buffer-overflow on raw_data[4..31]. */
   uint8_t file[128];
   rtga_t *rtga;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len;
   memset(file, 0, sizeof(file));

   hdr_len = make_tga_header(file,
         /* id_len      */ 0,
         /* cmap_type   */ 1,
         /* image_type  */ 1,     /* indexed uncompressed */
         /* cmap_start  */ 0,
         /* cmap_len    */ 1,
         /* cmap_bits   */ 255,   /* THE ATTACK */
         /* width       */ 1,
         /* height      */ 1,
         /* bpp         */ 8,
         /* descriptor  */ 0);
   /* A few bytes of "palette" and one pixel index -- doesn't matter
    * what they are, we expect to fail at the header check. */
   file[hdr_len]   = 0xFF;
   file[hdr_len+1] = 0xFF;
   file[hdr_len+2] = 0x00;  /* pal_idx = 0 */

   rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   rc = rtga_process_image(rtga, &out, (size_t)hdr_len + 16, &w, &h, true);

   if (rc != IMAGE_PROCESS_ERROR)
   {
      printf("[ERROR] malicious palette_bits=255 was not rejected "
             "(rc=%d, w=%u h=%u out=%p)\n", rc, w, h, out);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] TGA palette_bits=255 rejected at header\n");
   rtga_free(rtga);
}

static void test_empty_indexed_palette(void)
{
   /* Indexed TGA with cmap_len = 0.  Pre-patch this malloc'd a
    * 0-byte palette and the indexed read was OOB. */
   uint8_t file[64];
   rtga_t *rtga;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len;
   memset(file, 0, sizeof(file));

   hdr_len = make_tga_header(file, 0, 1, 1, 0,
         /* cmap_len=   */ 0,
         /* cmap_bits=  */ 24,
         1, 1, 8, 0);
   file[hdr_len] = 0x00;

   rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   rc = rtga_process_image(rtga, &out, (size_t)hdr_len + 8, &w, &h, true);

   if (rc != IMAGE_PROCESS_ERROR)
   {
      printf("[ERROR] empty palette was not rejected "
             "(rc=%d out=%p)\n", rc, out);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] TGA indexed with empty palette rejected\n");
   rtga_free(rtga);
}

static void test_happy_path_rgb(void)
{
   /* 2x2 uncompressed 24bpp BGR.  Just a smoke test. */
   uint8_t file[64];
   rtga_t *rtga;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len;
   int i;
   memset(file, 0, sizeof(file));

   hdr_len = make_tga_header(file, 0, 0,
         /* image_type= */ 2,    /* uncompressed RGB */
         0, 0, 0,
         /* width */ 2,
         /* height*/ 2,
         /* bpp   */ 24,
         /* descr */ 0);
   /* 4 pixels * 3 bytes */
   for (i = 0; i < 4 * 3; ++i)
      file[hdr_len + i] = (uint8_t)(0x10 * i);

   rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   /* The decoder is sliced: process_image fills a bounded run of the
    * image per call and returns IMAGE_PROCESS_NEXT until the surface is
    * complete, exactly as image_texture_load_buffer() and
    * task_image_process_transfer() drive it.  Loop to completion. */
   do
   {
      rc = rtga_process_image(rtga, &out, (size_t)hdr_len + 12, &w, &h, true);
   } while (rc == IMAGE_PROCESS_NEXT);

   if (rc != IMAGE_PROCESS_END || w != 2 || h != 2 || !out)
   {
      printf("[ERROR] happy-path decode: rc=%d w=%u h=%u out=%p\n",
            rc, w, h, out);
      failures++;
   }
   else
      printf("[SUCCESS] TGA 2x2 RGB happy path\n");
   free(out);
   rtga_free(rtga);
}

static void test_cut_palette(void)
{
   /* 2x2 indexed, a 256-entry 24-bit colour map of which 9 bytes
    * are there */
   uint8_t file[32];
   rtga_t *rtga;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   int hdr_len;
   memset(file, 0, sizeof(file));

   hdr_len = make_tga_header(file, 0, 1, 1, 0, 256, 24, 2, 2, 8, 0);

   rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   rc = rtga_process_image(rtga, &out, (size_t)hdr_len + 9, &w, &h, true);
   if (rc != IMAGE_PROCESS_ERROR || out)
   {
      printf("[ERROR] cut colour map not refused (rc=%d)\n", rc);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] TGA with a cut colour map refused\n");
   rtga_free(rtga);
}

static void test_oversized_size(void)
{
   /* A size > INT_MAX should be rejected before the (int)size
    * cast that pre-patch produced a negative buffer-length. */
   uint8_t file[32];
   rtga_t *rtga;
   void *out = NULL;
   unsigned w = 0, h = 0;
   int rc;
   memset(file, 0, sizeof(file));
   /* The file contents don't matter -- we expect an early-out. */

   rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   rc = rtga_process_image(rtga, &out, (size_t)0x100000000ULL,
         &w, &h, true);

   if (rc != IMAGE_PROCESS_ERROR)
   {
      printf("[ERROR] oversized size not rejected (rc=%d)\n", rc);
      failures++;
      free(out);
   }
   else
      printf("[SUCCESS] TGA with size > INT_MAX rejected\n");
   rtga_free(rtga);
}

/* ---- 5: rtga_decode_rows against rtga_process_image ---- */

static uint32_t rng_state = 12345;

static unsigned rng(void)
{
   rng_state = rng_state * 1103515245u + 12345u;
   return (rng_state >> 16) & 0x7FFF;
}

struct rows_dst
{
   uint8_t *pic;      /* the caller's rows, or NULL for rtga's own */
   uint8_t *copy;     /* where done() puts rtga's own rows */
   unsigned w, h;
   int      asked, told, bad_order;
   int      refuse;
};

static bool rows_size(void *user, unsigned w, unsigned h)
{
   struct rows_dst *d = (struct rows_dst*)user;
   if (d->refuse)
      return false;
   d->w    = w;
   d->h    = h;
   d->pic  = (uint8_t*)malloc((size_t)w * h * 4);
   d->copy = (uint8_t*)malloc((size_t)w * h * 4);
   return d->pic && d->copy;
}

static uint8_t *rows_row(void *user, unsigned y)
{
   struct rows_dst *d = (struct rows_dst*)user;
   d->asked++;
   return (y & 1) ? NULL : d->pic + (size_t)y * d->w * 4;
}

static void rows_done(void *user, unsigned y, const uint8_t *px)
{
   struct rows_dst *d = (struct rows_dst*)user;
   d->told++;
   if (y >= d->h)
      d->bad_order++;
   else
      memcpy(d->copy + (size_t)y * d->w * 4, px, (size_t)d->w * 4);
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

/* A TGA of the given type, bpp and origin with random pixels; RLE
 * types get runs and literals.  Returns the length. */
static size_t make_tga(uint8_t *out, int type, int bpp, int w, int h,
      int top_down, int pal_bits)
{
   int    indexed = ((type & 7) == 1);
   int    pal_len = indexed ? 1 + (int)(rng() % 300) : 0;
   int    pix_bytes = indexed ? 1 : (bpp + 7) / 8;
   int    npix    = w * h;
   size_t n       = (size_t)make_tga_header(out, (uint8_t)(rng() % 3),
         (uint8_t)indexed, (uint8_t)type, 0, (uint16_t)pal_len,
         (uint8_t)(indexed ? pal_bits : 0), (uint16_t)w, (uint16_t)h,
         (uint8_t)(indexed ? 8 : bpp), (uint8_t)(top_down ? 0x20 : 0));
   int    i, k;
   for (i = 0; i < out[0]; i++)
      out[n++] = (uint8_t)rng();
   for (i = 0; i < pal_len * ((pal_bits + 7) / 8); i++)
      out[n++] = (uint8_t)rng();
   if (type < 8)
   {
      for (i = 0; i < npix * pix_bytes; i++)
         out[n++] = (uint8_t)rng();
      return n;
   }
   for (i = 0; i < npix; )
   {
      int run = 1 + (int)(rng() % 128);
      if (run > npix - i)
         run = npix - i;
      if (rng() & 1)
      {
         out[n++] = (uint8_t)(0x80 | (run - 1));
         for (k = 0; k < pix_bytes; k++)
            out[n++] = (uint8_t)rng();
      }
      else
      {
         out[n++] = (uint8_t)(run - 1);
         for (k = 0; k < run * pix_bytes; k++)
            out[n++] = (uint8_t)rng();
      }
      i += run;
   }
   return n;
}

static int compare_rows(rtga_t *dec, const uint8_t *file, size_t len,
      bool rgba, const char *what)
{
   rtga_t *ref = rtga_alloc();
   void *out   = NULL;
   unsigned w = 0, h = 0, rw = 0, rh = 0, y, x;
   struct rtga_rows rows;
   struct rows_dst d;
   int rc, bad = 0;

   rtga_set_buf_ptr(ref, (void*)file);
   do
   {
      rc = rtga_process_image(ref, &out, len, &w, &h, rgba);
   } while (rc == IMAGE_PROCESS_NEXT);
   rtga_free(ref);

   memset(&d, 0, sizeof(d));
   rows.size = rows_size;
   rows.row  = rows_row;
   rows.done = rows_done;
   rows.user = &d;
   if (!rtga_decode_rows(dec, file, len, rgba, &rows, &rw, &rh))
      bad = (rc == IMAGE_PROCESS_END);
   else if (rc != IMAGE_PROCESS_END || rw != w || rh != h
         || d.asked != (int)h || d.told != (int)h || d.bad_order)
      bad = 1;
   else
   {
      for (y = 0; y < h && !bad; y++)
         for (x = 0; x < w; x++)
         {
            uint32_t v = ((const uint32_t*)out)[(size_t)y * w + x];
            const uint8_t *p = ((y & 1) ? d.copy : d.pic)
               + ((size_t)y * w + x) * 4;
            const uint8_t *c = d.copy + ((size_t)y * w + x) * 4;
            if (     p[0] != (uint8_t)v         || p[1] != (uint8_t)(v >> 8)
                  || p[2] != (uint8_t)(v >> 16) || p[3] != (uint8_t)(v >> 24)
                  || memcmp(p, c, 4))
            {
               bad = 1;
               break;
            }
         }
   }
   if (bad)
      printf("[ERROR] decode_rows differs: %s (%ux%u)\n", what, w, h);
   free(out);
   free(d.pic);
   free(d.copy);
   return bad;
}

static void test_decode_rows(void)
{
   static const int types[] = { 1, 2, 3, 9, 10, 11 };
   static const int sizes[][2] = { {1, 1}, {7, 3}, {64, 5}, {300, 17}, {2, 40} };
   uint8_t *file = (uint8_t*)malloc(1 << 20);
   rtga_t  *dec  = rtga_alloc();
   char what[96];
   int t, b, z, o, rgba, cut, cases = 0, bad = 0;

   for (t = 0; t < 6; t++)
      for (b = 8; b <= 32; b += 8)
         for (z = 0; z < 5; z++)
            for (o = 0; o < 2; o++)
               for (cut = 0; cut < 2; cut++)
                  for (rgba = 0; rgba < 2; rgba++)
                  {
                     int    indexed = ((types[t] & 7) == 1);
                     int    pal_bits;
                     size_t len;
                     if (types[t] == 3 || types[t] == 11)
                     {
                        if (b > 16)
                           continue;
                     }
                     else if (!indexed && b < 16)
                        continue;
                     pal_bits = (b == 8) ? 15 : (b == 16 ? 16 : b);
                     rng_state = (uint32_t)(t * 1000 + b * 100 + z * 10 + o);
                     len = make_tga(file, types[t], b, sizes[z][0],
                           sizes[z][1], o, pal_bits);
                     if (cut)
                        len -= len / 3;
                     sprintf(what, "type %d bpp %d %s%s%s", types[t], b,
                           o ? "top-down" : "bottom-up",
                           cut ? " cut short" : "", rgba ? " rgba" : " bgra");
                     bad += compare_rows(dec, file, len, rgba ? true : false,
                           what);
                     cases++;
                  }

   {
      struct rtga_rows rows;
      struct rows_dst d;
      unsigned w, h;
      size_t len = make_tga(file, 2, 32, 4, 4, 0, 0);
      memset(&d, 0, sizeof(d));
      d.refuse  = 1;
      rows.size = rows_size;
      rows.row  = rows_row;
      rows.done = rows_done;
      rows.user = &d;
      if (rtga_decode_rows(dec, file, len, true, &rows, &w, &h)
            || d.asked || w != 4 || h != 4)
      {
         printf("[ERROR] decode_rows went on after size() said no\n");
         bad++;
      }
      if (rtga_decode_rows(dec, file, 10, true, &rows, &w, &h) || w || h)
      {
         printf("[ERROR] decode_rows took a cut header\n");
         bad++;
      }
   }

   if (bad)
      failures++;
   else
      printf("[SUCCESS] rtga_decode_rows matches rtga_process_image (%d files)\n",
            cases);
   rtga_free(dec);
   free(file);
}

static int decode_tga(uint8_t *file, size_t len, uint32_t **out,
      unsigned *w, unsigned *h)
{
   int rc;
   rtga_t *rtga = rtga_alloc();
   rtga_set_buf_ptr(rtga, file);
   do
   {
      rc = rtga_process_image(rtga, (void**)out, len, w, h, true);
   } while (rc == IMAGE_PROCESS_NEXT);
   rtga_free(rtga);
   return rc;
}

static void test_16bit_colour(void)
{
   /* 15/16-bit TGA colour is A1R5G5B5, for truecolour pixels and for
    * palette entries alike: red, green, blue. */
   static const uint16_t px[3] = { 0x7C00, 0x03E0, 0x001F };
   static const uint32_t want[3] =
      { 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u };
   uint8_t file[64];
   uint32_t *out;
   unsigned w, h;
   int rc, i, pass, n, ok;

   for (pass = 0; pass < 3; pass++)
   {
      int indexed = (pass > 0);
      int bits    = (pass == 2) ? 15 : 16;
      memset(file, 0, sizeof(file));
      n = make_tga_header(file, 0, (uint8_t)indexed,
            (uint8_t)(indexed ? 1 : 2), 0, (uint16_t)(indexed ? 3 : 0),
            (uint8_t)(indexed ? bits : 0), 3, 1,
            (uint8_t)(indexed ? 8 : 16), 0x20);
      for (i = 0; i < 3; i++)
      {
         file[n++] = (uint8_t)(px[i] & 0xFF);
         file[n++] = (uint8_t)(px[i] >> 8);
      }
      if (indexed)
         for (i = 0; i < 3; i++)
            file[n++] = (uint8_t)i;

      out = NULL;
      w = h = 0;
      rc  = decode_tga(file, (size_t)n, &out, &w, &h);
      ok  = (rc == IMAGE_PROCESS_END && w == 3 && h == 1 && out);
      for (i = 0; ok && i < 3; i++)
         if (out[i] != want[i])
            ok = 0;
      if (!ok)
      {
         printf("[ERROR] TGA %s %d-bit colour: rc=%d px=%08X %08X %08X\n",
               indexed ? "palette" : "truecolour", bits, rc,
               out ? (unsigned)out[0] : 0u, out ? (unsigned)out[1] : 0u,
               out ? (unsigned)out[2] : 0u);
         failures++;
      }
      else
         printf("[SUCCESS] TGA %s %d-bit colour\n",
               indexed ? "palette" : "truecolour", bits);
      free(out);
   }
}

static void test_header_layouts(void)
{
   /* Red, green, blue as A1R5G5B5. */
   static const uint16_t px[3] = { 0x7C00, 0x03E0, 0x001F };
   static const uint32_t want[3] =
      { 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u };
   uint8_t  file[64];
   uint32_t *out;
   unsigned w, h;
   int      rc, i, n, ok;

   /* 15-bit truecolour, plain and RLE (one raw packet). */
   for (i = 0; i < 2; i++)
   {
      int k;
      memset(file, 0, sizeof(file));
      n = make_tga_header(file, 0, 0, (uint8_t)(i ? 10 : 2), 0, 0, 0,
            3, 1, 15, 0x20);
      if (i)
         file[n++] = 0x02;
      for (k = 0; k < 3; k++)
      {
         file[n++] = (uint8_t)(px[k] & 0xFF);
         file[n++] = (uint8_t)(px[k] >> 8);
      }
      out = NULL;
      rc  = decode_tga(file, (size_t)n, &out, &w, &h);
      ok  = (rc == IMAGE_PROCESS_END && w == 3 && h == 1 && out
            && out[0] == want[0] && out[1] == want[1] && out[2] == want[2]);
      if (!ok)
      {
         printf("[ERROR] TGA %s 15-bit truecolour not decoded\n",
               i ? "RLE" : "plain");
         failures++;
      }
      else
         printf("[SUCCESS] TGA %s 15-bit truecolour\n", i ? "RLE" : "plain");
      free(out);
   }

   /* A truecolour image carrying an unused colour map: the map is
    * skipped and the pixels are read as colour, not as indices. */
   memset(file, 0, sizeof(file));
   n = make_tga_header(file, 0, 1, 2, 0, 2, 24, 3, 1, 16, 0x20);
   for (i = 0; i < 6; i++)
      file[n++] = 0xAA;
   for (i = 0; i < 3; i++)
   {
      file[n++] = (uint8_t)(px[i] & 0xFF);
      file[n++] = (uint8_t)(px[i] >> 8);
   }
   out = NULL;
   rc  = decode_tga(file, (size_t)n, &out, &w, &h);
   ok  = (rc == IMAGE_PROCESS_END && w == 3 && h == 1 && out
         && out[0] == want[0] && out[1] == want[1] && out[2] == want[2]);
   if (!ok)
   {
      printf("[ERROR] TGA truecolour with a colour map misdecoded\n");
      failures++;
   }
   else
      printf("[SUCCESS] TGA truecolour with a colour map\n");
   free(out);

   /* Indexed with a 24-bit index, and indexed with no colour map:
    * both refused rather than decoded as noise. */
   for (i = 0; i < 2; i++)
   {
      memset(file, 0, sizeof(file));
      n = make_tga_header(file, 0, (uint8_t)(i ? 0 : 1), 1, 0,
            (uint16_t)(i ? 0 : 2), (uint8_t)(i ? 0 : 24), 2, 1,
            (uint8_t)(i ? 8 : 24), 0x20);
      n += 16;
      out = NULL;
      rc  = decode_tga(file, (size_t)n, &out, &w, &h);
      if (rc != IMAGE_PROCESS_ERROR)
      {
         printf("[ERROR] TGA indexed %s accepted\n",
               i ? "without a colour map" : "with a 24-bit index");
         failures++;
      }
      else
         printf("[SUCCESS] TGA indexed %s refused\n",
               i ? "without a colour map" : "with a 24-bit index");
      free(out);
   }
}

struct lend_dst
{
   const uint8_t *lo, *hi;
   unsigned       w;
   int            told, inside, bad;
   uint8_t        copy[4 * 8 * 3];
};

static void lend_done(void *user, unsigned y, const uint8_t *px)
{
   struct lend_dst *d = (struct lend_dst*)user;
   d->told++;
   if ((uintptr_t)px - (uintptr_t)d->lo <= (size_t)(d->hi - d->lo) - d->w * 4)
      d->inside++;
   if (y < 3)
      memcpy(d->copy + (size_t)y * d->w * 4, px, (size_t)d->w * 4);
   else
      d->bad++;
}

static void test_rows_lent_from_file(void)
{
   /* Native BGRA rows are byte spans on either byte order. */
   static uint8_t file[18 + 8 * 3 * 4];
   struct rtga_rows rows;
   struct lend_dst  d;
   rtga_t  *dec = rtga_alloc();
   uint32_t *out = NULL;
   unsigned w, h;
   int      n, i, ok;

   n = make_tga_header(file, 0, 0, 2, 0, 0, 0, 8, 3, 32, 0x20);
   for (i = 0; i < 8 * 3 * 4; i++)
      file[n++] = (uint8_t)(i * 37 + 11);

   memset(&d, 0, sizeof(d));
   d.lo   = file;
   d.hi   = file + n;
   d.w    = 8;
   rows.size = NULL;
   rows.row  = NULL;
   rows.done = lend_done;
   rows.user = &d;
   ok = rtga_decode_rows(dec, file, (size_t)n, false, &rows, &w, &h)
      && w == 8 && h == 3 && d.told == 3 && !d.bad
      && !memcmp(file + 18, d.copy, sizeof(d.copy));
   if (ok)
   {
      rtga_t *ref = rtga_alloc();
      int     rc;
      rtga_set_buf_ptr(ref, file);
      do
      {
         rc = rtga_process_image(ref, (void**)&out, (size_t)n, &w, &h,
               false);
      } while (rc == IMAGE_PROCESS_NEXT);
      rtga_free(ref);
      ok = rc == IMAGE_PROCESS_END && out;
      for (i = 0; ok && i < (int)sizeof(d.copy); i++)
         ok = d.copy[i] == (uint8_t)(out[i / 4] >> (8 * (i % 4)));
   }
   ok = ok && d.inside == 3;
   /* Reusing the same decoder for a short file must provide a zero row. */
   d.told = d.inside = 0;
   d.hi = file + n - 1;
   ok = ok && rtga_decode_rows(dec, file, (size_t)n - 1, false, &rows, &w, &h)
      && d.told == 3 && d.inside == 2 && !memcmp(file + 18, d.copy, 64);
   for (i = 64; i < (int)sizeof(d.copy); i++)
      ok = ok && !d.copy[i];
   if (!ok)
   {
      printf("[ERROR] decode_rows 32-bit BGRA rows not lent from the file "
            "(told %d, inside %d)\n", d.told, d.inside);
      failures++;
   }
   else
      printf("[SUCCESS] decode_rows lends 32-bit BGRA rows from the file\n");
   free(out);
   rtga_free(dec);
}

/* rtga_set_rows: the sliced decode, over a whole file and over a
 * frontier that grows, gives every row and no image; refused by
 * size(), it makes the image as it would have, and gives no row */
static int set_rows_decode(uint8_t *file, size_t len, bool rgba,
      size_t chunk, const struct rtga_rows *rows, uint32_t **image,
      unsigned *w, unsigned *h)
{
   rtga_t *dec   = rtga_alloc();
   size_t  avail = chunk && chunk < len ? chunk : len;
   int     rc, guard = 0;

   *image = NULL;
   rtga_set_buf_ptr(dec, file);
   if (chunk)
      rtga_set_avail(dec, avail);
   rtga_set_rows(dec, rows);
   for (;;)
   {
      rc = rtga_process_image(dec, (void**)image, len, w, h, rgba);
      if (rc == IMAGE_PROCESS_WAIT && avail < len)
      {
         avail = avail + chunk < len ? avail + chunk : len;
         rtga_set_avail(dec, avail);
      }
      else if (rc != IMAGE_PROCESS_NEXT)
         break;
      if (++guard > 10000000)
         break;
   }
   rtga_free(dec);
   return rc;
}

static void test_set_rows(void)
{
   static const int types[] = { 1, 2, 3, 9, 10, 11 };
   static const int sizes[][2] = { {1, 1}, {7, 3}, {64, 5}, {300, 17} };
   uint8_t *file = (uint8_t*)malloc(1 << 20);
   int t, b, z, o, rgba, k, refuse, cases = 0, bad = 0;

   for (t = 0; t < 6; t++)
      for (b = 8; b <= 32; b += 8)
         for (z = 0; z < 4; z++)
            for (o = 0; o < 2; o++)
               for (rgba = 0; rgba < 2; rgba++)
                  for (k = 0; k < 2; k++)
                     for (refuse = 0; refuse < 2; refuse++)
                     {
                        int    indexed = ((types[t] & 7) == 1);
                        int    pal_bits;
                        size_t len;
                        uint32_t *want = NULL, *got = NULL;
                        unsigned  w = 0, h = 0, rw = 0, rh = 0, y;
                        struct rtga_rows rows;
                        struct rows_dst  d;
                        int rc;

                        if (types[t] == 3 || types[t] == 11)
                        {
                           if (b > 16)
                              continue;
                        }
                        else if (!indexed && b < 16)
                           continue;
                        pal_bits  = (b == 8) ? 15 : (b == 16 ? 16 : b);
                        rng_state = (uint32_t)(t * 1000 + b * 100 + z * 10 + o);
                        len = make_tga(file, types[t], b, sizes[z][0],
                              sizes[z][1], o, pal_bits);

                        if (set_rows_decode(file, len, rgba != 0, 0, NULL,
                                 &want, &w, &h) != IMAGE_PROCESS_END)
                        {
                           free(want);
                           continue;
                        }

                        memset(&d, 0, sizeof(d));
                        d.refuse  = refuse;
                        rows.size = rows_size;
                        rows.row  = rows_row;
                        rows.done = rows_done;
                        rows.user = &d;
                        rc = set_rows_decode(file, len, rgba != 0,
                              k ? 37 : 0, &rows, &got, &rw, &rh);
                        cases++;
                        if (refuse)
                        {
                           if (     rc != IMAGE_PROCESS_END || !got
                                 || d.told || rw != w || rh != h
                                 || memcmp(got, want, (size_t)w * h * 4))
                              bad++;
                        }
                        else
                        {
                           if (     rc != IMAGE_PROCESS_END || got
                                 || d.asked != (int)h || d.told != (int)h
                                 || d.bad_order)
                              bad++;
                           else
                              for (y = 0; y < h; y++)
                              {
                                 const uint8_t *p = ((y & 1) ? d.copy : d.pic)
                                    + (size_t)y * w * 4;
                                 if (rows_differ(p, want + (size_t)y * w, w))
                                 {
                                    bad++;
                                    break;
                                 }
                              }
                        }
                        free(d.pic);
                        free(d.copy);
                        free(got);
                        free(want);
                     }

   if (bad)
   {
      printf("[ERROR] rtga_set_rows: %d of %d decodes wrong\n", bad, cases);
      failures++;
   }
   else
      printf("[SUCCESS] rtga_set_rows: rows sliced and over a growing "
            "frontier, or the image when refused (%d decodes)\n", cases);
   free(file);
}

static void test_interleave(void)
{
   /* Legacy Truevision descriptor flags: even/odd and four row passes.
    * https://www.paulbourke.org/dataformats/tga/ */
   static const int types[] = {1, 2, 3, 9, 10, 11};
   uint8_t file[512];
   uint32_t want[27];
   rtga_t *dec = rtga_alloc();
   int mode, h, top, t, rgba, cut, packet, cases = 0, bad = 0;
   for (mode = 0; mode < 3; mode++)
      for (h = 1; h <= 9; h++)
         for (top = 0; top < 2; top++)
            for (t = 0; t < 6; t++)
               for (rgba = 0; rgba < 2; rgba++)
                  for (cut = 0; cut < 2; cut++)
                     for (packet = 0; packet < 2; packet++)
                     {
                        int indexed = (types[t] & 7) == 1;
                        int colour = (types[t] & 7) == 2;
                        int bytes = colour ? (packet ? 4 : 3) : 1;
                        int step = 1 << mode;
                        int pass, y, x, k, row = 0, n, rc, ok;
                        uint32_t *out = NULL;
                        unsigned w = 0, height = 0;
                        n = make_tga_header(file, 0, (uint8_t)indexed,
                              (uint8_t)types[t], 0, indexed ? 10 : 0,
                              indexed ? 24 : 0, 3, (uint16_t)h,
                              (uint8_t)(bytes * 8),
                              (uint8_t)((mode << 6) | (top ? 0x20 : 0)));
                        if (indexed)
                           for (k = 0; k < 10; k++)
                              for (x = 0; x < 3; x++)
                                 file[n++] = (uint8_t)(k * 17);
                        for (y = 0; y < h; y++)
                           for (x = 0; x < 3; x++)
                              want[y * 3 + x] = colour && bytes == 4
                                    ? 0 : 0xFF000000u;
                        /* A literal RLE packet crosses all scanlines; the
                         * alternate case repeats each row's pixel. */
                        if (types[t] > 8 && !packet)
                           file[n++] = (uint8_t)(3 * h - 1);
                        for (pass = 0; pass < step; pass++)
                           for (y = pass; y < h; y += step, row++)
                           {
                              int value = (y + 1) * 17;
                              int dst = top ? y : h - 1 - y;
                              if (cut && row >= h / 2)
                                 continue;
                              if (types[t] > 8 && packet)
                                 file[n++] = 0x82;
                              for (x = 0; x < 3; x++)
                              {
                                 want[dst * 3 + x] = 0xFF000000u
                                       | (uint32_t)value * 0x010101u;
                                 if (x && types[t] > 8 && packet)
                                    continue;
                                 for (k = 0; k < bytes; k++)
                                    file[n++] = (uint8_t)(indexed ? y + 1
                                          : (k == 3 ? 255 : value));
                              }
                           }
                        rc = set_rows_decode(file, (size_t)n, rgba != 0,
                              1, NULL, &out, &w, &height);
                        ok = rc == IMAGE_PROCESS_END && out && w == 3
                              && height == (unsigned)h
                              && !memcmp(out, want, (size_t)h * 12);
                        if (!ok)
                           bad++;
                        free(out);
                        bad += compare_rows(dec, file, (size_t)n,
                              rgba != 0, "interleaved");
                        if (!cut)
                        {
                           struct rows_dst d;
                           struct rtga_rows rows;
                           memset(&d, 0, sizeof(d));
                           rows.size = rows_size;
                           rows.row = rows_row;
                           rows.done = rows_done;
                           rows.user = &d;
                           out = NULL;
                           rc = set_rows_decode(file, (size_t)n, rgba != 0,
                                 1, &rows, &out, &w, &height);
                           if (rc != IMAGE_PROCESS_END || out
                                 || d.told != h || d.asked != h || d.bad_order
                                 || rows_differ(d.copy, want, (size_t)h * 3))
                              bad++;
                           free(out);
                           free(d.pic);
                           free(d.copy);
                        }
                        cases++;
                     }
   /* Descriptor 11 is reserved, not another row permutation. */
   file[17] = 0xE0;
   {
      uint32_t *out = NULL;
      unsigned w = 0, hgt = 0;
      if (rtga_header_ready(file, sizeof(file))
            || decode_tga(file, sizeof(file), &out, &w, &hgt)
                  != IMAGE_PROCESS_ERROR)
         bad++;
      free(out);
   }
   rtga_free(dec);
   failures += bad;
   printf("[%s] TGA interleave: %d cases, %d failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_horizontal_origin(void)
{
   static const int types[] = {1, 2, 3, 9, 10, 11};
   static const int bits[] = {8, 15, 16, 24, 32};
   static const int sizes[][2] = {{1, 1}, {7, 5}, {129, 129}};
   uint8_t *file = (uint8_t*)malloc(1 << 20);
   int t, b, z, top, mode, rgba, cut, bad = 0, cases = 0;
   for (t = 0; t < 6; t++)
      for (b = 0; b < 5; b++)
         for (z = 0; z < 3; z++)
            for (top = 0; top < 2; top++)
               for (mode = 0; mode < 3; mode++)
                  for (rgba = 0; rgba < 2; rgba++)
                     for (cut = 0; cut < 2; cut++)
                     {
                        int indexed = (types[t] & 7) == 1;
                        int gray = (types[t] & 7) == 3;
                        int depth = bits[b];
                        size_t len;
                        uint32_t *want = NULL, *got = NULL;
                        unsigned w = 0, h = 0, rw = 0, rh = 0, x, y;
                        struct rows_dst d;
                        struct rtga_rows rows;
                        int rc;
                        if ((indexed && depth == 15)
                              || (gray && depth != 8 && depth != 16)
                              || (!indexed && !gray && depth == 8))
                           continue;
                        rng_state = (uint32_t)(t * 10000 + b * 1000 + z);
                        len = make_tga(file, types[t], depth, sizes[z][0],
                              sizes[z][1], top, depth == 8 ? 15 : depth);
                        file[17] |= (uint8_t)(mode << 6);
                        if (cut)
                           len--;
                        rc = set_rows_decode(file, len, rgba != 0, 0,
                              NULL, &want, &w, &h);
                        if (rc != IMAGE_PROCESS_END || !want)
                           exit(2);
                        for (y = 0; y < h; y++)
                           for (x = 0; x < w / 2; x++)
                           {
                              uint32_t v = want[(size_t)y * w + x];
                              want[(size_t)y * w + x]
                                    = want[(size_t)y * w + w - 1 - x];
                              want[(size_t)y * w + w - 1 - x] = v;
                           }
                        file[17] |= 0x10;
                        rc = set_rows_decode(file, len, rgba != 0, 37,
                              NULL, &got, &rw, &rh);
                        if (rc != IMAGE_PROCESS_END || !got || rw != w
                              || rh != h || memcmp(want, got, (size_t)w * h * 4))
                           bad++;
                        free(got);
                        memset(&d, 0, sizeof(d));
                        rows.size = rows_size;
                        rows.row = rows_row;
                        rows.done = rows_done;
                        rows.user = &d;
                        got = NULL;
                        rc = set_rows_decode(file, len, rgba != 0, 37,
                              &rows, &got, &rw, &rh);
                        if (rc != IMAGE_PROCESS_END || got || rw != w
                              || rh != h || d.asked != (int)h
                              || d.told != (int)h || d.bad_order)
                           bad++;
                        else
                           for (y = 0; y < h; y++)
                              for (x = 0; x < w; x++)
                              {
                                 uint32_t v = want[(size_t)y * w + x];
                                 const uint8_t *p = d.copy
                                       + ((size_t)y * w + x) * 4;
                                 if (p[0] != (uint8_t)v
                                       || p[1] != (uint8_t)(v >> 8)
                                       || p[2] != (uint8_t)(v >> 16)
                                       || p[3] != (uint8_t)(v >> 24))
                                    bad++;
                              }
                        free(got);
                        free(want);
                        free(d.pic);
                        free(d.copy);
                        cases++;
                     }
   free(file);
   failures += bad;
   printf("[%s] TGA horizontal origin: %d cases, %d failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

static void test_palette_indices(void)
{
   static const unsigned maps[][3] = {
      {8, 17, 3}, {8, 200, 20}, {16, 17, 3},
      {16, 60000, 300}, {16, 0, 65535}, {16, 1, 65535}
   };
   static const unsigned depths[] = {15, 16, 24, 32};
   static const uint16_t rgb16[] = {0x7C00, 0x03E0, 0x001F};
   uint8_t *file = (uint8_t*)malloc(1 << 20);
   uint32_t want[35];
   rtga_t *dec = rtga_alloc();
   unsigned m, b, rle, origin, mode, rgba, cases = 0, bad = 0;
   for (m = 0; m < 6; m++)
      for (b = 0; b < 4; b++)
         for (rle = 0; rle < 3; rle++)
            for (origin = 0; origin < 4; origin++)
               for (mode = 0; mode < 3; mode++)
                  for (rgba = 0; rgba < 2; rgba++)
                  {
                     unsigned bits = maps[m][0], first = maps[m][1];
                     unsigned count = maps[m][2], bytes = (depths[b] + 7) / 8;
                     unsigned k, pass, y, x, header;
                     size_t n;
                     uint32_t *got = NULL;
                     unsigned w = 0, h = 0;
                     int rc;
                     n = make_tga_header(file, 0, 1, rle ? 9 : 1,
                           (uint16_t)first, (uint16_t)count, (uint8_t)depths[b],
                           7, 5, (uint8_t)bits,
                           (uint8_t)((origin << 4) | (mode << 6)));
                     for (k = 0; k < count; k++)
                     {
                        if (depths[b] <= 16)
                        {
                           file[n++] = (uint8_t)rgb16[k % 3];
                           file[n++] = (uint8_t)(rgb16[k % 3] >> 8);
                        }
                        else
                        {
                           file[n++] = k % 3 == 2 ? 255 : 0;
                           file[n++] = k % 3 == 1 ? 255 : 0;
                           file[n++] = k % 3 == 0 ? 255 : 0;
                           if (depths[b] == 32)
                              file[n++] = (uint8_t)(50 + k % 3 * 70);
                        }
                     }
                     header = (unsigned)n;
                     if (rle == 1)
                        file[n++] = 34; /* One literal packet crosses rows. */
                     for (pass = 0; pass < (1u << mode); pass++)
                        for (y = pass; y < 5; y += 1u << mode)
                        {
                           if (rle == 2)
                              file[n++] = 0x86;
                           for (x = 0; x < 7; x++)
                           {
                              unsigned entry = ((y * 7 + (rle == 2 ? 0 : x))
                                    * 257) % count;
                              unsigned index = first + entry;
                              unsigned dx = origin & 1 ? 6 - x : x;
                              unsigned dy = origin & 2 ? y : 4 - y;
                              unsigned a, shift;
                              if (y == 4)
                              {
                                 entry = count - 1;
                                 index = first + entry;
                              }
                              if (first && y == 0 && (rle == 2 || x == 0))
                              {
                                 index = 0; /* Outside map: first entry fallback. */
                                 entry = 0;
                              }
                              a = depths[b] == 32 ? 50 + entry % 3 * 70 : 255;
                              shift = entry % 3 == 1 ? 8
                                    : ((entry % 3 == 0) == (rgba != 0) ? 0 : 16);
                              want[dy * 7 + dx] = ((uint32_t)a << 24)
                                    | (255u << shift);
                              if (rle == 2 && x)
                                 continue;
                              file[n++] = (uint8_t)index;
                              if (bits == 16)
                                 file[n++] = (uint8_t)(index >> 8);
                           }
                        }
                     rc = set_rows_decode(file, n, rgba != 0, header + 1,
                           NULL, &got, &w, &h);
                     if (rc != IMAGE_PROCESS_END || !got || w != 7 || h != 5
                           || memcmp(want, got, sizeof(want)))
                        bad++;
                     free(got);
                     bad += compare_rows(dec, file, n, rgba != 0,
                           "palette index width/origin");
                     /* A partial colour-map entry is not pixel data. */
                     got = NULL;
                     if (decode_tga(file, 18 + count * bytes - 1,
                              &got, &w, &h) != IMAGE_PROCESS_ERROR)
                        bad++;
                     free(got);
                     cases++;
                  }
   rtga_free(dec);
   free(file);
   failures += (int)bad;
   printf("[%s] TGA palette indices: %u cases, %u failures\n",
         bad ? "ERROR" : "SUCCESS", cases, bad);
}

int main(void)
{
   test_malicious_palette_bits();
   test_empty_indexed_palette();
   test_happy_path_rgb();
   test_oversized_size();
   test_cut_palette();
   test_decode_rows();
   test_16bit_colour();
   test_header_layouts();
   test_rows_lent_from_file();
   test_set_rows();
   test_interleave();
   test_horizontal_origin();
   test_palette_indices();

   if (failures)
   {
      printf("\n%d rtga test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll rtga regression tests passed.\n");
   return 0;
}
