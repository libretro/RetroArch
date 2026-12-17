/* Copyright (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------
 * The following license statement only applies to this file (rjpeg_encode_test.c).
 * ---------------------------------------------------------------------------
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

/* rjpeg_encode: pictures made here (gradients, edges, noise) at sizes
 * that are and are not whole MCUs, 4:2:0 and 4:2:2, three qualities,
 * each encoded and decoded back with rjpeg:
 *   - the file is the bytes it was when checked against libjpeg at the
 *     same quality (sizes within a few percent, PSNR within 0.2 dB) and
 *     FFmpeg and libjpeg decoded it;
 *   - what rjpeg decodes is within the PSNR that quality gives;
 *   - noise at quality 100, the worst case, fits rjpeg_encode_bound()
 *     (its PSNR only says it decoded: rjpeg's chroma upsampling and the
 *     repeated chroma it is measured against differ most on noise);
 *   - a buffer a byte short gives 0 and writes nothing past its end;
 *   - rjpeg_encode_blocks, given the same planes a block at a time,
 *     writes the same bytes; with restart markers it decodes to the same
 *     pixels; greyscale is one component, within the PSNR of its quality.
 *
 * With a directory argument it also writes the files there, for the CI
 * workflow to decode with FFmpeg.
 *
 * Build and run:  make && ./rjpeg_encode_test [dir]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <boolean.h>
#include <formats/rjpeg.h>
#include <formats/rjpeg_encode.h>

static unsigned failures;

#define CHECK(c) do { if (!(c)) { printf("  FAIL  %s (line %u)\n", #c, \
      (unsigned)__LINE__); failures++; } } while (0)

typedef struct
{
   unsigned       w, h, cw, ch;
   unsigned char *y, *cb, *cr;
} picture_t;

static unsigned long fnv(const unsigned char *p, size_t n)
{
   unsigned long h = 2166136261UL;
   size_t i;
   for (i = 0; i < n; i++)
      h = ((h ^ p[i]) * 16777619UL) & 0xFFFFFFFFUL;
   return h;
}

static unsigned char clip(int v)
{
   return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* kind 0: gradients and a sharp-edged box; kind 1: noise */
static void make(picture_t *p, unsigned w, unsigned h, bool c422, int kind)
{
   unsigned long seed = 99;
   unsigned x, y;
   p->w  = w;
   p->h  = h;
   p->cw = (w + 1) / 2;
   p->ch = c422 ? h : (h + 1) / 2;
   p->y  = (unsigned char*)malloc((size_t)w * h);
   p->cb = (unsigned char*)malloc((size_t)p->cw * p->ch);
   p->cr = (unsigned char*)malloc((size_t)p->cw * p->ch);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         int v;
         seed = seed * 1103515245UL + 12345UL;
         if (kind)
            v = (int)((seed >> 16) & 0xFF);
         else
         {
            v = (int)(x * 255 / (w > 1 ? w - 1 : 1)) / 2 + (int)(y * 127 / (h > 1 ? h - 1 : 1));
            if (x > w / 4 && x < w / 2 && y > h / 4 && y < h / 2)
               v = 235;
         }
         p->y[y * w + x] = clip(v);
      }
   for (y = 0; y < p->ch; y++)
      for (x = 0; x < p->cw; x++)
      {
         seed = seed * 1103515245UL + 12345UL;
         p->cb[y * p->cw + x] = kind ? (unsigned char)(seed >> 20) : clip(64 + (int)(x * 128 / p->cw));
         p->cr[y * p->cw + x] = kind ? (unsigned char)(seed >> 12) : clip(200 - (int)(y * 128 / p->ch));
      }
}

static void release(picture_t *p)
{
   free(p->y);
   free(p->cb);
   free(p->cr);
}

/* rjpeg's rows, kept whole */
typedef struct
{
   unsigned char *rgba;
   unsigned       w, h;
} sink_t;

static bool sink_size(void *user, unsigned w, unsigned h)
{
   sink_t *s = (sink_t*)user;
   s->w = w;
   s->h = h;
   s->rgba = (unsigned char*)malloc((size_t)w * h * 4);
   return s->rgba != NULL;
}

static uint8_t *sink_row(void *user, unsigned y)
{
   sink_t *s = (sink_t*)user;
   return s->rgba + (size_t)y * s->w * 4;
}

static void sink_done(void *user, unsigned y, const uint8_t *px)
{
   sink_t *s = (sink_t*)user;
   if (px != s->rgba + (size_t)y * s->w * 4)
      memcpy(s->rgba + (size_t)y * s->w * 4, px, (size_t)s->w * 4);
}

/* PSNR of what rjpeg decodes against the picture taken to RGB with
 * JFIF's equations, chroma repeated */
static double decoded_psnr(const picture_t *p, const unsigned char *jpg, size_t n,
      bool c422)
{
   rjpeg_t *dec = rjpeg_alloc();
   sink_t   s;
   struct rjpeg_rows rows;
   unsigned w = 0, h = 0, x, y;
   double   se = 0;

   memset(&s, 0, sizeof(s));
   rows.size = sink_size;
   rows.row  = sink_row;
   rows.done = sink_done;
   rows.user = &s;
   if (!dec || !rjpeg_decode_rows(dec, jpg, n, true, &rows, &w, &h)
         || w != p->w || h != p->h)
   {
      rjpeg_free(dec);
      free(s.rgba);
      return 0;
   }
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         unsigned ci = (c422 ? y : y / 2) * p->cw + x / 2;
         double Y = p->y[y * w + x], Cb = p->cb[ci] - 128.0, Cr = p->cr[ci] - 128.0;
         double rgb[3];
         int k;
         rgb[0] = Y + 1.402 * Cr;
         rgb[1] = Y - 0.344136 * Cb - 0.714136 * Cr;
         rgb[2] = Y + 1.772 * Cb;
         for (k = 0; k < 3; k++)
         {
            double want = rgb[k] < 0 ? 0 : rgb[k] > 255 ? 255 : rgb[k];
            double d    = want - s.rgba[((size_t)y * w + x) * 4 + k];
            se += d * d;
         }
      }
   rjpeg_free(dec);
   free(s.rgba);
   se /= (double)w * h * 3;
   return se > 0 ? 10 * log10(255.0 * 255.0 / se) : 99;
}

static void test_case(const char *dir, unsigned w, unsigned h, bool c422,
      int kind, unsigned quality, double min_psnr, unsigned long want)
{
   static rjpeg_encoder_t e;
   picture_t      p;
   size_t         cap = rjpeg_encode_bound(w, h), n;
   unsigned char *out = (unsigned char*)malloc(cap);
   unsigned char *exact;
   double         psnr;
   unsigned long  hash;

   make(&p, w, h, c422, kind);
   rjpeg_encoder_init(&e, quality);
   n = rjpeg_encode(&e, out, cap, w, h,
         c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420,
         p.y, w, p.cb, p.cw, p.cr, p.cw);
   hash = n ? fnv(out, n) : 0;
   psnr = n ? decoded_psnr(&p, out, n, c422) : 0;
   printf("%ux%u %s %s q%u: %lu bytes, hash %08lx, PSNR %.2f\n", w, h,
         c422 ? "4:2:2" : "4:2:0", kind ? "noise" : "edges", quality,
         (unsigned long)n, hash, psnr);
   CHECK(n > 0);
   CHECK(psnr >= min_psnr);
   CHECK(!want || hash == want);

   /* a buffer exactly as big works, one byte short does not, and
    * nothing lands past either */
   if (n)
   {
      exact = (unsigned char*)malloc(n);
      CHECK(rjpeg_encode(&e, exact, n, w, h,
               c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420,
               p.y, w, p.cb, p.cw, p.cr, p.cw) == n);
      CHECK(!memcmp(exact, out, n));
      CHECK(rjpeg_encode(&e, exact, n - 1, w, h,
               c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420,
               p.y, w, p.cb, p.cw, p.cr, p.cw) == 0);
      free(exact);
   }

   if (dir && n)
   {
      char  path[1024];
      FILE *f;
      sprintf(path, "%.900s/%ux%u_%s_%d_q%u.jpg", dir, w, h, c422 ? "422" : "420", kind, quality);
      if ((f = fopen(path, "wb")))
      {
         fwrite(out, 1, n, f);
         fclose(f);
      }
   }
   release(&p);
   free(out);
}

/* The picture's planes, a block at a time, for rjpeg_encode_blocks */
static void plane_block(void *user, unsigned c, unsigned x, unsigned y, uint8_t *px)
{
   const picture_t     *p  = (const picture_t*)user;
   const unsigned char *pl = c == 0 ? p->y : c == 1 ? p->cb : p->cr;
   unsigned             w  = c ? p->cw : p->w, h = c ? p->ch : p->h, i, j;
   for (j = 0; j < 8; j++)
   {
      unsigned yy = y + j < h ? y + j : h - 1;
      for (i = 0; i < 8; i++)
         px[j * 8 + i] = pl[yy * w + (x + i < w ? x + i : w - 1)];
   }
}

/* What rjpeg decodes, as RGBA (NULL if it does not) */
static unsigned char *decode_all(const unsigned char *jpg, size_t n,
      unsigned *w, unsigned *h)
{
   rjpeg_t *dec = rjpeg_alloc();
   sink_t   s;
   struct rjpeg_rows rows;
   memset(&s, 0, sizeof(s));
   rows.size = sink_size;
   rows.row  = sink_row;
   rows.done = sink_done;
   rows.user = &s;
   if (!dec || !rjpeg_decode_rows(dec, jpg, n, true, &rows, w, h))
   {
      free(s.rgba);
      s.rgba = NULL;
   }
   rjpeg_free(dec);
   return s.rgba;
}

static void test_optimized(unsigned w, unsigned h, bool c422, unsigned kind,
      unsigned quality)
{
   static rjpeg_encoder_t e;
   static rjpeg_huffman_workspace_t work;
   picture_t p;
   struct rjpeg_encode_source src;
   size_t cap = rjpeg_encode_bound(w, h);
   uint8_t *ref = (uint8_t*)malloc(cap), *buf = (uint8_t*)malloc(cap);
   unsigned mode;
   make(&p, w, h, c422, kind);
   rjpeg_encoder_init(&e, quality);
   memset(&src, 0, sizeof(src));
   src.block = plane_block;
   src.user = &p;
   src.sampling = c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420;
   for (mode = 0; mode < 6; mode++)
   {
      unsigned prog = mode & 1;
      unsigned aw = 0, ah = 0, bw = 0, bh = 0;
      uint8_t *a, *b;
      size_t n, m;
      src.grey = mode >= 4;
      src.restart_interval = mode >= 2 ? 3 : 0;
      n = (prog ? rjpeg_encode_progressive_blocks : rjpeg_encode_blocks)(
            &e, ref, cap, w, h, &src);
      m = rjpeg_encode_optimized_blocks(&e, &work, prog, buf, cap, w, h, &src);
      CHECK(n && m && m < n);
      a = n ? decode_all(ref, n, &aw, &ah) : NULL;
      b = m ? decode_all(buf, m, &bw, &bh) : NULL;
      CHECK(a && b && aw == w && ah == h && bw == w && bh == h
            && !memcmp(a, b, (size_t)w * h * 4));
      free(a);
      free(b);
      if (mode < 2)
      {
         printf("%ux%u %s optimized %lu -> %lu bytes\n", w, h,
               prog ? "progressive" : "baseline", (unsigned long)n, (unsigned long)m);
         CHECK(m && rjpeg_encode_optimized(&e, &work, prog, ref, m, w, h,
                  src.sampling, p.y, w, p.cb, p.cw, p.cr, p.cw) == m
               && !memcmp(ref, buf, m));
      }
      CHECK(m && !rjpeg_encode_optimized_blocks(&e, &work, prog, buf, m-1, w, h, &src));
   }
   release(&p);
   free(ref);
   free(buf);
}

static void test_blocks(unsigned w, unsigned h, bool c422, unsigned quality,
      double min_grey_psnr)
{
   static rjpeg_encoder_t e;
   picture_t      p;
   struct rjpeg_encode_source src;
   size_t         cap = rjpeg_encode_bound(w, h), n, nb, nr, ng, np;
   unsigned char *out = (unsigned char*)malloc(cap);
   unsigned char *blk = (unsigned char*)malloc(cap);
   unsigned char *rst = (unsigned char*)malloc(cap + 4096);
   unsigned char *grey = (unsigned char*)malloc(cap);
   unsigned char *a, *b;
   unsigned       aw = 0, ah = 0, bw = 0, bh = 0, i;
   double         se = 0, psnr = 0;

   make(&p, w, h, c422, 0);
   rjpeg_encoder_init(&e, quality);
   n = rjpeg_encode(&e, out, cap, w, h,
         c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420,
         p.y, w, p.cb, p.cw, p.cr, p.cw);

   memset(&src, 0, sizeof(src));
   src.block    = plane_block;
   src.user     = &p;
   src.sampling = c422 ? RJPEG_ENCODE_422 : RJPEG_ENCODE_420;
   nb = rjpeg_encode_blocks(&e, blk, cap, w, h, &src);
   CHECK(n > 0 && nb == n && !memcmp(blk, out, n));

   src.restart_interval = 3;
   nr = rjpeg_encode_blocks(&e, rst, cap + 4096, w, h, &src);
   CHECK(nr > n);
   a = decode_all(out, n, &aw, &ah);
   b = nr ? decode_all(rst, nr, &bw, &bh) : NULL;
   CHECK(a && b && aw == bw && ah == bh && !memcmp(a, b, (size_t)aw * ah * 4));
   free(b);

   src.restart_interval = 0;
   ng = rjpeg_encode_progressive(&e, blk, cap, w, h, src.sampling,
         p.y, w, p.cb, p.cw, p.cr, p.cw);
   CHECK(ng && rjpeg_encode_progressive_blocks(&e, rst, cap, w, h, &src) == ng
         && !memcmp(blk, rst, ng));
   CHECK(ng && !rjpeg_encode_progressive_blocks(&e, rst, ng - 1, w, h, &src));
   src.restart_interval = 3;
   ng = rjpeg_encode_progressive_blocks(&e, rst, cap + 4096, w, h, &src);
   b = ng ? decode_all(rst, ng, &bw, &bh) : NULL;
   CHECK(a && b && aw == bw && ah == bh && !memcmp(a, b, (size_t)aw * ah * 4));
   free(a);
   free(b);

   src.restart_interval = 0;
   src.grey = 1;
   ng = rjpeg_encode_blocks(&e, grey, cap, w, h, &src);
   CHECK(ng > 0 && ng < n);
   a = ng ? decode_all(grey, ng, &aw, &ah) : NULL;
   CHECK(a && aw == w && ah == h);
   if (a && aw == w && ah == h)
   {
      for (i = 0; i < w * h; i++)
      {
         double d = (double)p.y[i] - a[i * 4];
         se += d * d;
         CHECK(a[i * 4] == a[i * 4 + 1] && a[i * 4] == a[i * 4 + 2]);
      }
      se /= (double)w * h;
      psnr = se > 0 ? 10 * log10(255.0 * 255.0 / se) : 99;
   }
   np = rjpeg_encode_progressive_blocks(&e, blk, cap, w, h, &src);
   b = np ? decode_all(blk, np, &bw, &bh) : NULL;
   CHECK(a && b && aw == bw && ah == bh && !memcmp(a, b, (size_t)aw * ah * 4));
   free(b);
   free(a);
   printf("%ux%u %s q%u blocks: same bytes %s, restart %lu bytes, grey %lu bytes PSNR %.2f\n",
         w, h, c422 ? "4:2:2" : "4:2:0", quality, nb == n ? "yes" : "no",
         (unsigned long)nr, (unsigned long)ng, psnr);
   CHECK(psnr >= min_grey_psnr);

   release(&p);
   free(out);
   free(blk);
   free(rst);
   free(grey);
}

int main(int argc, char **argv)
{
   const char *dir = argc > 1 ? argv[1] : NULL;

   test_case(dir, 352, 288, false, 0,  75, 38.0, 0x4ffe451cUL);
   test_case(dir, 352, 288, false, 0,  95, 42.0, 0x81051d6cUL);
   test_case(dir, 352, 288, false, 0,  20, 30.0, 0x12dc327bUL);
   test_case(dir, 333, 197, false, 0,  75, 36.0, 0xaa69fba9UL);
   test_case(dir, 333, 197, true,  0,  75, 36.0, 0xbbced5acUL);
   test_case(dir,  17,   9, false, 0,  90, 30.0, 0xe3550eb4UL);
   test_case(dir,   1,   1, false, 0,  90, 30.0, 0x1ed9e03eUL);
   test_case(dir, 128,  64, false, 1, 100, 12.0, 0xb50e30a3UL);
   test_case(dir, 130,  66, true,  1, 100, 12.0, 0x4e3b7a4dUL);

   test_blocks(352, 288, false, 75, 38.0);
   test_blocks(333, 197, true,  75, 36.0);
   test_blocks( 17,   9, false, 90, 30.0);
   test_blocks(  1,   1, true,  90, 30.0);

   test_optimized(352, 288, false, 0, 75);
   test_optimized(333, 197, true, 0, 75);
   test_optimized(1, 1, false, 0, 90);
   test_optimized(130, 66, true, 1, 100);

   if (failures)
      printf("\n%u check(s) failed\n", failures);
   else
      printf("\nall checks passed\n");
   return failures ? 1 : 0;
}
