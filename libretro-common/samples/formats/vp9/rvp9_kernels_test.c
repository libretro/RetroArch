/* SPDX-License-Identifier: MIT */
/* The VP9 decoder's transforms, residuals, interpolation and, for deep
 * video, loop filters against the same done a sample at a time: every
 * size and type of transform, with coefficients in every corner of the
 * block, and one or two references, at 8, 10 and 12 bits. The transforms
 * themselves are checked against the cosines and sines they stand for.
 * Blocks are allocated to the size they have, so that a sanitizer sees a
 * read or a write past one. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The decoder's own, with whichever vectors it has */
#include "../../../formats/vp9/rvp9.c"

/* and its transforms again, with none */
#undef RVP9_TX_SSE2
#undef RVP9_TX_NEON
#define rvp9_idct4_w16     plain_idct4_w16
#define rvp9_idct8_w16     plain_idct8_w16
#define rvp9_idct16_w16    plain_idct16_w16
#define rvp9_idct32_w16    plain_idct32_w16
#define rvp9_iadst4_w16    plain_iadst4_w16
#define rvp9_iadst8_w16    plain_iadst8_w16
#define rvp9_iadst16_w16   plain_iadst16_w16
#define rvp9_transform_w16 plain_transform_w16
#define rvp9_inverse_w16   plain_inverse_w16
#define rvp9_idct4_w32     plain_idct4_w32
#define rvp9_idct8_w32     plain_idct8_w32
#define rvp9_idct16_w32    plain_idct16_w32
#define rvp9_idct32_w32    plain_idct32_w32
#define rvp9_iadst4_w32    plain_iadst4_w32
#define rvp9_iadst8_w32    plain_iadst8_w32
#define rvp9_iadst16_w32   plain_iadst16_w32
#define rvp9_transform_w32 plain_transform_w32
#define rvp9_inverse_w32   plain_inverse_w32
#define TX_BITS 16
#include "../../../formats/vp9/rvp9_txfm.inc"
#undef TX_BITS
#define TX_BITS 32
#include "../../../formats/vp9/rvp9_txfm.inc"
#undef TX_BITS
#undef rvp9_transform_w16
#undef rvp9_inverse_w16
#undef rvp9_transform_w32
#undef rvp9_inverse_w32


/* and the reconstruction of deep video, for its loop filters */
#undef RVP9_SSE2
#undef RVP9_NEON
#define RVP9_RECON_DEPTH 10
#define RVP9_DEPTH_FN(name) name##_plain10
#include "../../../formats/vp9/rvp9_highbd.inc"
#undef RVP9_DEPTH_FN
#undef RVP9_RECON_DEPTH
#define RVP9_RECON_DEPTH 12
#define RVP9_DEPTH_FN(name) name##_plain12
#include "../../../formats/vp9/rvp9_highbd.inc"
#undef RVP9_DEPTH_FN
#undef RVP9_RECON_DEPTH

static unsigned failures;

static void failed(const char *what, int depth, int a, int b, int c,
      int at, int got, int want)
{
   if (++failures <= 20)
      printf("[FAILED] %s, %d bits (%d %d %d), at %d: %d, not %d\n",
            what, depth, a, b, c, at, got, want);
}

static uint32_t seed = 2463534242u;
static uint32_t rnd(void)
{
   seed ^= seed << 13;
   seed ^= seed >> 17;
   seed ^= seed << 5;
   return seed;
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

static int clip(int v, int lo, int hi)
{
   return v < lo ? lo : v > hi ? hi : v;
}

/* Output @at of a transform of a unit at frequency @k (9.3 of libvpx's
 * design: sqrt(n / 2) times the orthonormal one) */
static double basis(int n, int adst, int k, int at)
{
   const double pi = 3.14159265358979323846;
   if (adst && n == 4)
      return sin(pi * (at + 1) * (2 * k + 1) / 9.0) * 2.0 * sqrt(2.0) / 3.0;
   if (adst)
      return sin(pi * (2 * at + 1) * (2 * k + 1) / (4.0 * n));
   return cos(pi * (2 * at + 1) * k / (2.0 * n)) * (k ? 1.0 : sqrt(0.5));
}

static void accuracy(void)
{
   int size, adst, n, i, k;
   for (size = 0; size < 4; size++)
      for (adst = 0; adst < (size < 3 ? 2 : 1); adst++)
         for (n = 0; n < 200; n++)
         {
            const int len = 4 << size;
            int32_t deep[32];
            int16_t slim[32];
            double want[32];
            for (k = 0; k < len; k++)
               deep[k] = slim[k] = (int16_t)((int)(rnd() % 1601) - 800);
            for (i = 0; i < len; i++)
               for (want[i] = 0, k = 0; k < len; k++)
                  want[i] += deep[k] * basis(len, adst, k, i);
            plain_transform_w32(deep, size, adst);
            plain_transform_w16(slim, size, adst);
            for (i = 0; i < len; i++)
            {
               /* every step rounds, and a longer one has more of them */
               if (fabs(deep[i] - want[i]) > (len < 32 ? 4.0 : 8.0))
                  failed(adst ? "a sine transform" : "a cosine transform",
                        32, len, n, 0, i, deep[i], (int)floor(want[i] + 0.5));
               if (slim[i] != deep[i])
                  failed("a transform in 16 bits", 16, len, adst, n, i,
                        slim[i], deep[i]);
            }
         }
}

/* @top: the sum that the coefficients' sizes stay within; 0 for none */
static void transforms(int bits, int depth, int top)
{
   int n;
   for (n = 0; n < 12000; n++)
   {
      const int size  = (int)(rnd() % 4), len = 4 << size;
      const int type  = size < 3 ? (int)(rnd() % 4) : 0;
      const int width = len < 8 ? 8 : len;
      const int rows  = 1 << rnd() % (size + 3);
      const int cols  = 1 << rnd() % (size + 3);
      const int count = 1 + (int)(rnd() % (unsigned)(rows * cols));
      const int large = 1 << (1 + rnd() % (bits == 16 ? 15 : 19));
      size_t area     = (size_t)len * len;
      rvp9_tran *c    = (rvp9_tran*)need(area * sizeof(*c));
      int16_t *got    = (int16_t*)need((size_t)width * len * sizeof(*got));
      int16_t *want   = (int16_t*)need((size_t)width * len * sizeof(*want));
      void *tmp       = need((size_t)width * len * (size_t)(bits / 8));
      int i, x, left  = top;
      memset(c, 0, area * sizeof(*c));
      for (i = 0; i < count; i++)
      {
         int at = (int)(rnd() % (unsigned)rows) * len
               + (int)(rnd() % (unsigned)cols);
         int v  = (int)(rnd() % (unsigned)large);
         if (n % 7 == 0)
            v = large - 1;
         if (c[at])
            continue;
         if (top)
         {
            v     = v < left ? v : left;
            left -= v;
         }
         c[at] = rnd() & 1 ? -v : v;
      }
      if (bits == 16)
      {
         rvp9_inverse_w16(c, size, type, rows, cols, (int16_t*)tmp, got);
         plain_inverse_w16(c, size, type, rows, cols, (int16_t*)tmp, want);
      }
      else
      {
         rvp9_inverse_w32(c, size, type, rows, cols, (int32_t*)tmp, got);
         plain_inverse_w32(c, size, type, rows, cols, (int32_t*)tmp, want);
      }
      for (i = 0; i < len * len; i++)
      {
         x = i / len * width + i % len;
         if (got[x] != want[x])
         {
            failed("a block", bits, len, type, rows * 100 + cols, i,
                  got[x], want[x]);
            break;
         }
      }
      if (top)
      {
         /* the same whichever lanes it is done in */
         void *wide = need((size_t)width * len * sizeof(int32_t));
         rvp9_inverse_w32(c, size, type, rows, cols, (int32_t*)wide, want);
         for (i = 0; i < len * len; i++)
         {
            x = i / len * width + i % len;
            if (got[x] != want[x])
            {
               failed("a block that fits 16 bits", depth, len, type,
                     rows * 100 + cols, i, got[x], want[x]);
               break;
            }
         }
         free(wide);
      }
      free(tmp);
      free(want);
      free(got);
      free(c);
   }
}

#define KERNELS(bd, pel, add_, predict_) \
static void kernels_##bd(rvp9_dec *d) \
{ \
   const int max = (1 << bd) - 1; \
   int n, x, y; \
   for (n = 0; n < 6000; n++) \
   { \
      /* a transform's block, over its residual */ \
      const int len = 4 << rnd() % 4, width = len < 8 ? 8 : len; \
      const int stride = len + (int)(rnd() % 3) * 8; \
      size_t area  = (size_t)stride * (len - 1) + len; \
      pel *dst     = (pel*)need(area * sizeof(*dst)); \
      pel *was     = (pel*)need(area * sizeof(*was)); \
      int16_t *res = (int16_t*)need((size_t)width * len * sizeof(*res)); \
      for (x = 0; x < width * len; x++) \
         res[x] = (int16_t)(rnd() % 8 ? (int)(rnd() % 513) - 256 : (int)rnd()); \
      for (x = 0; x < (int)area; x++) \
         was[x] = dst[x] = (pel)(rnd() & max); \
      add_(res, width, dst, stride, len); \
      for (x = 0; x < (int)area; x++) \
      { \
         int want = was[x]; \
         if (x % stride < len) \
            want = clip(want + res[x / stride * width + x % stride], 0, max); \
         if (dst[x] != want) \
         { \
            failed("a residual", bd, len, stride, n, x, dst[x], want); \
            break; \
         } \
      } \
      free(res); \
      free(was); \
      free(dst); \
   } \
   for (n = 0; n < 6000; n++) \
   { \
      /* a predicted block, in a reference no larger than it reads */ \
      const int w = 4 << rnd() % 5, h = 4 << rnd() % 5; \
      const int fx = rnd() % 4 ? (int)(rnd() % 16) : 0; \
      const int fy = rnd() % 4 ? (int)(rnd() % 16) : 0; \
      const int avg = (int)(rnd() & 1), kind = (int)(rnd() % 4); \
      const int left = fx ? 3 : 0, up = fy ? 3 : 0; \
      const int sw = w + (fx ? 7 : 0), sh = h + (fy ? 7 : 0); \
      pel *src = (pel*)need((size_t)sw * sh * sizeof(*src)); \
      pel *dst = (pel*)need((size_t)w * h * sizeof(*dst)); \
      pel *was = (pel*)need((size_t)w * h * sizeof(*was)); \
      int *mid = (int*)need((size_t)w * sh * sizeof(*mid)); \
      const int16_t *ax = rvp9_filter_kernels[kind][fx]; \
      const int16_t *ay = rvp9_filter_kernels[kind][fy]; \
      for (x = 0; x < sw * sh; x++) \
         src[x] = (pel)(n % 5 ? rnd() & max : rnd() & 1 ? max : 0); \
      for (x = 0; x < w * h; x++) \
         was[x] = dst[x] = (pel)(rnd() & max); \
      predict_(d, src + up * sw + left, sw, dst, w, fx, fy, w, h, avg, \
            rvp9_filter_kernels[kind], 16, 16); \
      for (y = 0; y < sh; y++) \
         for (x = 0; x < w; x++) \
         { \
            const pel *s = src + y * sw + x; \
            int k, sum = 64; \
            if (fx) \
            { \
               for (k = 0; k < 8; k++) \
                  sum += s[k] * ax[k]; \
               mid[y * w + x] = clip(sum >> 7, 0, max); \
            } \
            else \
               mid[y * w + x] = *s; \
         } \
      for (y = 0; y < w * h; y++) \
      { \
         int k, want = mid[y]; \
         if (fy) \
         { \
            int sum = 64; \
            for (k = 0; k < 8; k++) \
               sum += mid[y + k * w] * ay[k]; \
            want = clip(sum >> 7, 0, max); \
         } \
         if (avg) \
            want = (was[y] + want + 1) >> 1; \
         if (dst[y] != want) \
         { \
            failed(avg ? "a second prediction" : "a prediction", bd, w, h, \
                  fx * 100 + fy, y, dst[y], want); \
            break; \
         } \
      } \
      free(mid); \
      free(was); \
      free(dst); \
      free(src); \
   } \
}

KERNELS(8,  uint8_t,  rvp9_add_residual,     rvp9_inter_predict)
KERNELS(10, uint16_t, rvp9_add_residual_hbd, rvp9_inter_predict_hbd)
KERNELS(12, uint16_t, rvp9_add_residual_12,  rvp9_inter_predict_12)

typedef void (*edge_fn)(uint16_t *s, int pitch, const uint8_t *blimit,
      const uint8_t *limit, const uint8_t *thresh);

/* An edge through the middle of 16x8 samples or 8x16, filtered by both */
static void edges(int bd, const edge_fn *ours, const edge_fn *plain)
{
   int n, i;
   for (n = 0; n < 60000; n++)
   {
      const int which = n % 6, down = which & 1, kind = (int)(rnd() % 5);
      const int w = down ? 16 : 8, max = (1 << bd) - 1, s = 1 << (bd - 8);
      const int base = (int)(rnd() & max), rise = ((int)(rnd() % 13) - 6) * s;
      uint8_t blimit[16], limit[16], thresh[16];
      uint16_t *got  = (uint16_t*)need(128 * sizeof(*got));
      uint16_t *want = (uint16_t*)need(128 * sizeof(*want));
      const int level = 1 + (int)(rnd() % 63);
      memset(limit,  level, sizeof(limit));
      memset(blimit, 2 * (level + 2) + level, sizeof(blimit));
      memset(thresh, level >> 4, sizeof(thresh));
      for (i = 0; i < 128; i++)
      {
         const int across = down ? i % 16 : i / 8;
         /* flat enough for each filter, and not */
         int v = base + (across >= 8 ? rise : 0)
            + (int)(rnd() % (unsigned)(kind ? 1 + kind * s : 1));
         if (kind == 4)
            v = n % 3 ? (int)(rnd() & max)
               : (rnd() % 16 == 0) != (across >= 8) ? max : 0;
         want[i] = got[i] = (uint16_t)clip(v, 0, max);
      }
      ours[which](got + (down ? 8 : 64), w, blimit, limit, thresh);
      plain[which](want + (down ? 8 : 64), w, blimit, limit, thresh);
      for (i = 0; i < 128; i++)
         if (got[i] != want[i])
         {
            failed("an edge", bd, which, kind, level, i, got[i], want[i]);
            break;
         }
      free(want);
      free(got);
   }
}

static void loop_filters(void)
{
   static const edge_fn deep10[6] = {
      rvp9_lpf_horizontal_4_hbd,      rvp9_lpf_vertical_4_hbd,
      rvp9_lpf_horizontal_8_hbd,      rvp9_lpf_vertical_8_hbd,
      rvp9_lpf_horizontal_16_hbd,     rvp9_lpf_vertical_16_hbd };
   static const edge_fn plain10[6] = {
      rvp9_lpf_horizontal_4_plain10,  rvp9_lpf_vertical_4_plain10,
      rvp9_lpf_horizontal_8_plain10,  rvp9_lpf_vertical_8_plain10,
      rvp9_lpf_horizontal_16_plain10, rvp9_lpf_vertical_16_plain10 };
   static const edge_fn deep12[6] = {
      rvp9_lpf_horizontal_4_12,       rvp9_lpf_vertical_4_12,
      rvp9_lpf_horizontal_8_12,       rvp9_lpf_vertical_8_12,
      rvp9_lpf_horizontal_16_12,      rvp9_lpf_vertical_16_12 };
   static const edge_fn plain12[6] = {
      rvp9_lpf_horizontal_4_plain12,  rvp9_lpf_vertical_4_plain12,
      rvp9_lpf_horizontal_8_plain12,  rvp9_lpf_vertical_8_plain12,
      rvp9_lpf_horizontal_16_plain12, rvp9_lpf_vertical_16_plain12 };
   /* the rest of each is not for here */
   (void)rvp9_decode_frame_impl_plain10;
   (void)rvp9_decode_frame_impl_plain12;
   edges(10, deep10, plain10);
   edges(12, deep12, plain12);
}

int main(void)
{
   rvp9_dec *d = (rvp9_dec*)calloc(1, sizeof(*d));
   if (!d)
      return 1;
   accuracy();
   transforms(16, 8,  0);
   transforms(16, 10, RVP9_TX_16BIT_SUM);
   transforms(32, 12, 0);
   kernels_8(d);
   kernels_10(d);
   kernels_12(d);
   loop_filters();
   free(d);
   if (failures)
   {
      printf("%u failures\n", failures);
      return 1;
   }
   printf("PASS: VP9 transforms, residuals, interpolation and deep loop filters\n");
   return 0;
}
