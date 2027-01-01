/* SPDX-License-Identifier: MIT */
/* The H.264 decoder's kernels for video above 8 bits against the plain C
 * they stand in for, and its 8x8 transform against 8.5.13.2: residuals,
 * deblocking in both directions and every strength, prediction at every
 * quarter sample, weights and averages, at 9 to 14 bits. Blocks are
 * allocated to the size they have, so that a sanitizer sees a read or a
 * write past one. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The decoder's own, with whichever vectors it has */
#include "../../../formats/h264/rh264.c"

/* and its sample kernels again, with none */
#undef RH264_SSE2
#undef RH264_NEON
#undef RH264_DEEP_VEC
#define RH264_BD  16
#define RH264_PEL uint16_t
#define RH264_FN(name) plain_ ## name
#include "../../../formats/h264/rh264_bd.inc"
#undef RH264_BD
#undef RH264_PEL
#undef RH264_FN

static unsigned failures;

static uint32_t seed = 2463534242u;
static uint32_t rnd(void)
{
   seed ^= seed << 13;
   seed ^= seed >> 17;
   seed ^= seed << 5;
   return seed;
}

static int upto(int n)
{
   return (int)(rnd() % (unsigned)n);
}

static void *need(size_t size)
{
   void *p = malloc(size);
   if (!p)
   {
      printf("out of memory\n");
      exit(1);
   }
   return p;
}

static uint16_t *copy_of(const uint16_t *p, size_t n)
{
   uint16_t *c = (uint16_t*)need(n * sizeof(*c));
   memcpy(c, p, n * sizeof(*c));
   return c;
}

static void same(const char *what, int bd, int a, int b, int c,
      const uint16_t *got, const uint16_t *want, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (got[i] != want[i])
      {
         if (++failures <= 20)
            printf("[FAILED] %s, %d bits (%d %d %d), at %u: %u, not %u\n",
                  what, bd, a, b, c, (unsigned)i, got[i], want[i]);
         return;
      }
}

/* Samples that an edge at @side of each line of @w changes now and then:
 * nearly flat, a step, noise, and the ends alone */
static uint16_t *samples(size_t n, int w, int side, int down, int bd)
{
   uint16_t *p = (uint16_t*)need(n * sizeof(*p));
   const int max = (1 << bd) - 1, kind = upto(5), s = 1 << (bd - 8);
   const int base = upto(max + 1), step = (upto(25) - 12) * s;
   size_t i;
   for (i = 0; i < n; i++)
   {
      const int across = (int)(down ? i / (size_t)w : i % (size_t)w);
      int v = base + (across >= side ? step : 0) + upto(kind ? 4 * s : 2);
      if (kind == 3)
         v = upto(max + 1);
      else if (kind == 4)
         v = (upto(16) == 0) != (across >= side) ? max : 0;
      p[i] = (uint16_t)(v < 0 ? 0 : v > max ? max : v);
   }
   return p;
}

static void transform(void)
{
   int n, i, pass;
   for (n = 0; n < 20000; n++)
   {
      int32_t c[64], got[64], m[64];
      const int size = 1 << (1 + upto(20));
      for (i = 0; i < 64; i++)
         c[i] = m[i] = upto(3) ? 0 : upto(size) - size / 2;
      rh264_itransform8x8(c, got);
      /* rows, then columns */
      for (pass = 0; pass < 2; pass++)
         for (i = 0; i < 8; i++)
         {
            int32_t *p = m + (pass ? i : i * 8), e[8], f[8];
            const int s = pass ? 8 : 1;
            e[0] = p[0] + p[4 * s];
            e[1] = -p[3 * s] + p[5 * s] - p[7 * s] - (p[7 * s] >> 1);
            e[2] = p[0] - p[4 * s];
            e[3] = p[1 * s] + p[7 * s] - p[3 * s] - (p[3 * s] >> 1);
            e[4] = (p[2 * s] >> 1) - p[6 * s];
            e[5] = -p[1 * s] + p[7 * s] + p[5 * s] + (p[5 * s] >> 1);
            e[6] = p[2 * s] + (p[6 * s] >> 1);
            e[7] = p[3 * s] + p[5 * s] + p[1 * s] + (p[1 * s] >> 1);
            f[0] = e[0] + e[6];
            f[1] = e[1] + (e[7] >> 2);
            f[2] = e[2] + e[4];
            f[3] = e[3] + (e[5] >> 2);
            f[4] = e[2] - e[4];
            f[5] = (e[3] >> 2) - e[5];
            f[6] = e[0] - e[6];
            f[7] = e[7] - (e[1] >> 2);
            p[0]     = f[0] + f[7];
            p[1 * s] = f[2] + f[5];
            p[2 * s] = f[4] + f[3];
            p[3 * s] = f[6] + f[1];
            p[4 * s] = f[6] - f[1];
            p[5 * s] = f[4] - f[3];
            p[6 * s] = f[2] - f[5];
            p[7 * s] = f[0] - f[7];
         }
      if (memcmp(got, m, sizeof(m)))
      {
         if (++failures <= 20)
            printf("[FAILED] an 8x8 transform, block %d\n", n);
      }
   }
}

static void residuals(int bd)
{
   int n, i;
   for (n = 0; n < 4000; n++)
   {
      const int len = n & 1 ? 8 : 4, stride = len + upto(3);
      const size_t size = (size_t)stride * (len - 1) + len;
      uint16_t *got = samples(size, stride, 0, 0, bd), *want = copy_of(got, size);
      int32_t *r = (int32_t*)need((size_t)len * len * sizeof(*r));
      const int reach = 1 << (4 + upto(24));
      for (i = 0; i < len * len; i++)
         r[i] = upto(reach) - reach / 2;
      rh264_add_residual_16(got, stride, r, len, bd);
      plain_add_residual(want, stride, r, len, bd);
      same("a residual", bd, len, stride, n, got, want, size);
      free(r);
      free(want);
      free(got);
   }
}

static void edges(int bd)
{
   int n, i;
   for (n = 0; n < 40000; n++)
   {
      const int down = n & 1, kind = upto(4), side = kind < 2 ? 4 : 2;
      const int lines = kind == 1 ? 8 : 4 << upto(3);
      const int w = down ? lines : 2 * side;
      const size_t size = (size_t)lines * 2 * side;
      const int s = down ? w : 1, ls = down ? 1 : w, scale = 1 << (bd - 8);
      const int q = 16 + upto(36);
      const int a = rh264_alpha[q] * scale, be = rh264_beta[q] * scale;
      int bS[4], tc[4];
      uint16_t *got = samples(size, w, side, down, bd);
      uint16_t *want = copy_of(got, size);
      const size_t at = (size_t)side * s;
      for (i = 0; i < 4; i++)
      {
         bS[i] = upto(5);
         tc[i] = rh264_tc0[bS[i] && bS[i] < 4 ? bS[i] - 1 : 2][q] * scale;
      }
      if (kind == 0)
      {
         if (!bS[0])
            bS[0] = 4;
         rh264_filter_luma_edge_n_16(got + at, s, ls, lines, bS[0], a, be, tc[0], bd);
         plain_filter_luma_edge_n(want + at, s, ls, lines, bS[0], a, be, tc[0], bd);
      }
      else if (kind == 1)
      {
         /* two segments that are both strong or neither */
         if (bS[0] == 4)
            bS[1] = 4;
         else
         {
            bS[0] = 1 + upto(3);
            bS[1] = 1 + upto(3);
         }
         rh264_filter_luma_edge_pair_16(got + at, s, ls, bS[0], tc[0], bS[1],
               tc[1], a, be, bd);
         plain_filter_luma_edge_pair(want + at, s, ls, bS[0], tc[0], bS[1],
               tc[1], a, be, bd);
      }
      else if (kind == 2)
      {
         if (!bS[0])
            bS[0] = 4;
         rh264_filter_chroma_edge_n_16(got + at, s, ls, lines, bS[0], a, be, tc[0], bd);
         plain_filter_chroma_edge_n(want + at, s, ls, lines, bS[0], a, be, tc[0], bd);
      }
      else
      {
         rh264_filter_chroma_edge_seg_16(got + at, s, ls, lines, bS, tc, a, be, bd);
         plain_filter_chroma_edge_seg(want + at, s, ls, lines, bS, tc, a, be, bd);
      }
      same(kind < 2 ? "a luma edge" : "a chroma edge", bd, kind, down, bS[0],
            got, want, size);
      free(want);
      free(got);
   }
}

static void predictions(int bd)
{
   int n;
   void *scratch = need(4096), *other = need(4096);
   for (n = 0; n < 20000; n++)
   {
      const int luma = n & 1;
      const int w = luma ? 4 << upto(3) : 2 << upto(3);
      const int h = luma ? 4 << upto(3) : 2 << upto(4);
      /* a picture hardly larger than the block, and vectors out of it */
      const int rw = w + 1 + upto(12), rh = h + 1 + upto(12);
      const int mx = upto(rw * 8) - rw * 4, my = upto(rh * 8) - rh * 4;
      const int stride = w + upto(4);
      const size_t size = (size_t)stride * (h - 1) + w;
      uint16_t *ref  = samples((size_t)rw * rh, rw, w / 2, 0, bd);
      uint16_t *got  = (uint16_t*)calloc(size, sizeof(*got));
      uint16_t *want = (uint16_t*)calloc(size, sizeof(*want));
      if (!got || !want)
         exit(1);
      if (luma)
      {
         rh264_mc_luma_16(got, stride, ref, rw, rw, rh, 0, 0, w, h, mx, my,
               bd, scratch);
         plain_mc_luma(want, stride, ref, rw, rw, rh, 0, 0, w, h, mx, my,
               bd, other);
      }
      else
      {
         rh264_mc_chroma_16(got, stride, ref, rw, rw, rh, 0, 0, w, h, mx, my);
         plain_mc_chroma(want, stride, ref, rw, rw, rh, 0, 0, w, h, mx, my);
      }
      same(luma ? "a luma prediction" : "a chroma prediction", bd,
            w * 100 + h, mx & (luma ? 3 : 7), my & (luma ? 3 : 7),
            got, want, size);
      free(want);
      free(got);
      free(ref);
   }
   free(other);
   free(scratch);
}

static void weights(int bd)
{
   int n, y;
   for (n = 0; n < 10000; n++)
   {
      const int w = 2 << upto(4), h = 2 << upto(4), kind = n % 3;
      const size_t size = (size_t)w * h;
      uint16_t *a = samples(size, w, w / 2, 0, bd);
      uint16_t *b = samples(size, w, w / 2, 0, bd);
      uint16_t *got = copy_of(a, size), *want = copy_of(a, size);
      const int w0 = upto(193) - 64, sh = upto(8);
      const int o  = (upto(256) - 128) * (1 << (bd - 8));
      if (kind == 0)
         for (y = 0; y < h; y++)
         {
            const int k = w0 > 127 ? 127 : w0;
            rh264_wp_row_16(got + y * w, w, k, sh ? 1 << (sh - 1) : 0, sh, o, bd);
            plain_wp_row(want + y * w, w, k, sh ? 1 << (sh - 1) : 0, sh, o, bd);
         }
      else if (kind == 1)
      {
         rh264_bi_block_16(got, w, a, w, b, w, w, h, w0, 64 - w0, 1 << sh,
               sh + 1, o, bd);
         plain_bi_block(want, w, a, w, b, w, w, h, w0, 64 - w0, 1 << sh,
               sh + 1, o, bd);
      }
      else
      {
         rh264_avg_block_16(got, w, a, w, b, w, w, h);
         plain_avg_block(want, w, a, w, b, w, w, h);
      }
      same("a weighted prediction", bd, kind, w, h, got, want, size);
      free(want);
      free(got);
      free(b);
      free(a);
   }
}

int main(void)
{
   int bd;
   transform();
   for (bd = 9; bd <= 14; bd++)
   {
      residuals(bd);
      edges(bd);
      predictions(bd);
      weights(bd);
   }
   if (failures)
   {
      printf("%u failures\n", failures);
      return 1;
   }
   printf("PASS: H.264 kernels above 8 bits, and the 8x8 transform\n");
   return 0;
}
