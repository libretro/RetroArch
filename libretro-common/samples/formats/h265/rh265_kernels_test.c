/* The HEVC decoder's sample kernels, which are vectors where the CPU has
 * them, against the formulas of the standard worked a sample at a time:
 * the inverse transform, interpolation in each direction and both with
 * one or two references, weighted and not, residuals, edge offset and
 * deblocking, at 8, 10 and 12 bits, over noise and over what reaches the largest and the
 * smallest sums. Blocks sit in allocations of their size, so that a
 * sanitizer sees a read or a write past one. The arithmetic decoder's
 * bins are checked against the standard's procedure, a bit at a time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../../formats/h265/rh265.c"

static unsigned seed = 1, failures;

static unsigned rnd(void)
{
   seed = seed * 1103515245u + 12345u;
   return (seed >> 16) & 0x7fff;
}

static int clip(int64_t v, int lo, int hi)
{
   return v < lo ? lo : v > hi ? hi : (int)v;
}

#define FAIL(...) do { if (failures++ < 10) { printf("[FAIL] "); \
   printf(__VA_ARGS__); printf("\n"); } } while (0)

static void *need(size_t size)
{
   void *p = malloc(size);
   if (!p)
      abort();
   return p;
}

static void idct(void)
{
   static int16_t scratch[32 * 32];
   int log2, bd, n, k, x, y, i;
   for (log2 = 2; log2 <= 5; log2++)
      for (bd = 8; bd <= 12; bd += 2)
         for (n = 0; n < 200; n++)
   {
      int size   = 1 << log2, step = 32 >> log2, shift = 20 - bd;
      size_t all = (size_t)size * size;
      int32_t *c = (int32_t*)need(all * sizeof(*c));
      int32_t *t = (int32_t*)need(all * sizeof(*t));
      int32_t *e = (int32_t*)need(all * sizeof(*e));
      /* a corner of coefficients, all of them, or the ends alone */
      int reach  = n % 3 == 0 ? 1 + (int)rnd() % size : size;
      memset(c, 0, all * sizeof(*c));
      for (y = 0; y < reach; y++)
         for (x = 0; x < reach; x++)
         {
            if (n % 5 == 4)
               c[y * size + x] = rnd() & 1 ? 32767 : -32768;
            else if (n % 5 == 3)
               /* in step with one output, for the largest sum there is */
               c[y * size + x] = (rh265_t32[y * step][n % size] < 0)
                  == (rh265_t32[x * step][n % size] < 0) ? 32767 : -32768;
            else if (rnd() % 3 == 0)
               c[y * size + x] = (int)(rnd() << 1) - 32768;
         }
      if (n < 5)
      {
         memset(c, 0, all * sizeof(*c));
         c[n ? (int)rnd() % (int)all : 0] = n == 1 ? -32768 : 1234;
      }
      for (x = 0; x < size; x++)
         for (i = 0; i < size; i++)
         {
            int64_t sum = 64;
            for (k = 0; k < size; k++)
               sum += (int64_t)c[k * size + x] * rh265_t32[k * step][i];
            t[i * size + x] = clip(sum >> 7, -32768, 32767);
         }
      for (y = 0; y < size; y++)
         for (i = 0; i < size; i++)
         {
            int64_t sum = 1 << (shift - 1);
            for (k = 0; k < size; k++)
               sum += (int64_t)t[y * size + k] * rh265_t32[k * step][i];
            e[y * size + i] = (int32_t)(sum >> shift);
         }
      {
         /* the least the decoder would pass */
         int rows = 1, cols = 1;
         for (i = 1; i < (int)all; i++)
            if (c[i])
            {
               if (rows < (i / size & ~3) + 4)
                  rows = (i / size & ~3) + 4;
               if (cols < (i % size & ~3) + 4)
                  cols = (i % size & ~3) + 4;
            }
         rh265_idct(c, log2, bd, 15, rows, cols, scratch);
      }
      if (memcmp(c, e, all * sizeof(*c)))
         FAIL("%dx%d transform, %d bits, case %d", size, size, bd, n);
      free(c);
      free(t);
      free(e);
   }
}

/* One reference's prediction by the formula; the picture is @pw by @ph
 * and its edges repeat */
static void predict(const uint16_t *ref, int pw, int ph, int x, int y,
      const int8_t *fx, const int8_t *fy, int taps, int bd, int *out,
      int w, int h)
{
   int i, j, k, l, before = taps / 2 - 1;
   for (j = 0; j < h; j++)
      for (i = 0; i < w; i++)
      {
         int rows[8];
         for (l = 0; l < taps; l++)
         {
            int sy = clip(y + j + l - before, 0, ph - 1);
            rows[l] = 0;
            for (k = 0; k < taps; k++)
               rows[l] += (fx ? fx[k] : (k == before) * 64)
                  * ref[sy * pw + clip(x + i + k - before, 0, pw - 1)];
         }
         if (fx && fy)
         {
            int sum = 0;
            for (l = 0; l < taps; l++)
               sum += fy[l] * (rows[l] >> (bd - 8));
            out[j * w + i] = sum >> 6;
         }
         else
         {
            int sum = 0;
            for (l = 0; l < taps; l++)
               sum += (fy ? fy[l] : (l == before) * 64) * (rows[l] / 64);
            /* one direction or none: the whole-sample one is exact */
            out[j * w + i] = fx ? rows[before] >> (bd - 8) : sum >> (bd - 8);
         }
      }
}

#define KERNELS(bd, pel) \
static void motion_##bd(rh265_dec *d) \
{ \
   static const int8_t wide_w[] = { 4, 8, 12, 16, 24, 64 }; \
   static const int8_t slim_w[] = { 2, 4, 6, 8, 12, 32 }; \
   enum { PW = 96, PH = 80 }; \
   uint16_t *ref = (uint16_t*)need(PW * PH * 2); \
   pel *pic      = (pel*)need(PW * PH * sizeof(pel)); \
   int *e0       = (int*)need(64 * 64 * sizeof(int)); \
   int *e1       = (int*)need(64 * 64 * sizeof(int)); \
   int n, i, j; \
   for (n = 0; n < 1500; n++) \
   { \
      int taps = n & 1 ? 4 : 8, max = (1 << bd) - 1; \
      int w    = taps == 8 ? wide_w[rnd() % 6] : slim_w[rnd() % 6]; \
      int h    = 2 * (1 + (int)rnd() % 16); \
      int px = (int)rnd() % taps, py = (int)rnd() % taps; \
      const int8_t *fx = taps == 8 ? rh265_qpel_filt[px & 3] : rh265_epel_filt[px]; \
      const int8_t *fy = taps == 8 ? rh265_qpel_filt[py & 3] : rh265_epel_filt[py]; \
      int x = (int)rnd() % (PW + 20) - 10, y = (int)rnd() % (PH + 20) - 10; \
      int two = (n >> 1) & 1, weighted = (n >> 2) & 1; \
      int denom = (int)rnd() % 8, w0 = (int)rnd() % 256 - 128, w1 = (int)rnd() % 256 - 128; \
      int o0 = (int)rnd() % 256 - 128, o1 = (int)rnd() % 256 - 128; \
      int stride = w + 3; \
      pel *dst  = (pel*)need((size_t)stride * h * sizeof(pel)); \
      int extreme = n % 3; \
      if (!(taps == 8 ? px & 3 : px)) fx = NULL; \
      if (!(taps == 8 ? py & 3 : py)) fy = NULL; \
      for (j = 0; j < PH; j++) \
         for (i = 0; i < PW; i++) \
         { \
            int v = (int)rnd() & max; \
            if (extreme == 1) \
               v = rnd() & 1 ? max : 0; \
            else if (extreme == 2) \
               /* the signs of the filters themselves, for some sample */ \
               v = ((fx ? fx[(i - x + 64) & (taps - 1)] : 1) < 0) \
                != ((fy ? fy[(j - y + 64) & (taps - 1)] : 1) < 0) ? 0 : max; \
            ref[j * PW + i] = (uint16_t)v; \
            pic[j * PW + i] = (pel)v; \
         } \
      predict(ref, PW, PH, x, y, fx, fy, taps, bd, e0, w, h); \
      rh265_mc_interp_##bd(d, pic, PW, PW, PH, x, y, fx, fy, taps, d->mc_val0.s, w, h); \
      for (i = 0; i < w * h; i++) \
         if (d->mc_val0.s[i] + 8192 != e0[i]) \
         { \
            FAIL("%d-bit %d-tap block %dx%d at %d,%d: %d, not %d", bd, taps, w, h, \
                  x, y, d->mc_val0.s[i] + 8192, e0[i]); \
            break; \
         } \
      if (two) \
      { \
         /* the other extreme, or the same */ \
         for (i = 0; i < PW * PH; i++) \
            if (n & 8) \
            { \
               ref[i] = (uint16_t)(max - ref[i]); \
               pic[i] = (pel)ref[i]; \
            } \
         predict(ref, PW, PH, x, y, fx, fy, taps, bd, e1, w, h); \
         rh265_mc_interp_##bd(d, pic, PW, PW, PH, x, y, fx, fy, taps, d->mc_val1.s, w, h); \
      } \
      for (i = 0; i < stride * h; i++) \
         dst[i] = (pel)77; \
      rh265_mc_write_##bd(dst, stride, d->mc_val0.s, two ? d->mc_val1.s : NULL, \
            w, h, weighted, denom, w0, o0, w1, o1); \
      for (j = 0; j < h; j++) \
         for (i = 0; i < stride; i++) \
         { \
            int f = 14 - bd, s = 1 << (bd - 8); \
            int64_t a = e0[j * w + (i < w ? i : 0)], b = e1[j * w + (i < w ? i : 0)], v; \
            if (i >= w) \
               v = 77; \
            else if (!two && !weighted) \
               v = (a + (1 << (f - 1))) >> f; \
            else if (!two) \
               v = ((a * w0 + (1 << (denom + f - 1))) >> (denom + f)) + o0 * s; \
            else if (!weighted) \
               v = (a + b + (1 << f)) >> (f + 1); \
            else \
               v = (a * w0 + b * w1 + ((o0 + o1) * s + 1) * (1 << (denom + f))) >> (denom + f + 1); \
            if (dst[j * stride + i] != (i >= w ? 77 : clip(v, 0, max))) \
            { \
               FAIL("%d-bit write %dx%d, two %d weighted %d, at %d,%d", bd, w, h, \
                     two, weighted, i, j); \
               j = h; \
               break; \
            } \
         } \
      free(dst); \
   } \
   /* residuals, and edge offset on what they leave */ \
   for (n = 0; n < 300; n++) \
   { \
      int size = 4 << (n & 3), max = (1 << bd) - 1, class_ = (int)rnd() % 4; \
      int32_t *res = (int32_t*)need((size_t)size * size * 4); \
      pel *dst = (pel*)need((size_t)size * size * sizeof(pel)); \
      pel *was = (pel*)need((size_t)size * size * sizeof(pel)); \
      pel *out = (pel*)need((size_t)size * size * sizeof(pel)); \
      int dx = rh265_sao_eo_dx[class_], dy = rh265_sao_eo_dy[class_]; \
      int next = dy * size + dx; \
      int16_t off[4]; \
      for (i = 0; i < size * size; i++) \
      { \
         was[i] = dst[i] = (pel)(n % 4 == 1 ? max : n % 4 == 2 ? 0 : (int)rnd() & max); \
         res[i] = n % 5 == 0 ? (rnd() & 1 ? 92160 : -92160) \
            : n % 5 == 1 ? (int)(rnd() % 5) - 2 : (int)(rnd() % (2 * max + 1)) - max; \
      } \
      d->pl[0]   = (uint8_t*)dst; \
      d->strd[0] = size; \
      rh265_add_residual_##bd(d, 0, 0, 0, res, size); \
      for (i = 0; i < size * size; i++) \
         if (dst[i] != clip((int64_t)was[i] + res[i], 0, max)) \
         { \
            FAIL("%d-bit residual %dx%d at %d", bd, size, size, i); \
            break; \
         } \
      for (i = 0; i < 4; i++) \
         off[i] = (int16_t)(((int)(rnd() % 32)) * (i < 2 ? 1 : -1)); \
      memcpy(out, dst, (size_t)size * size * sizeof(pel)); \
      for (j = 1; j < size - 1; j++) \
         rh265_sao_edge_row_##bd(out + j * size + 1, dst + j * size + 1, next, off, size - 2); \
      for (j = 0; j < size; j++) \
         for (i = 0; i < size; i++) \
         { \
            int at = j * size + i, v = dst[at]; \
            if (i && j && i < size - 1 && j < size - 1) \
            { \
               int a = dst[at + next], b = dst[at - next]; \
               if (v < a && v < b) v += off[0]; \
               else if ((v < a && v == b) || (v == a && v < b)) v += off[1]; \
               else if ((v > a && v == b) || (v == a && v > b)) v += off[2]; \
               else if (v > a && v > b) v += off[3]; \
            } \
            if (out[at] != clip(v, 0, max)) \
               FAIL("%d-bit edge offset %d at %d,%d", bd, class_, i, j); \
         } \
      free(res); \
      free(dst); \
      free(was); \
      free(out); \
   } \
   free(ref); \
   free(pic); \
   free(e0); \
   free(e1); \
}

/* 8.7.2.5.3, .6 and .7 over one segment of four lines */
static void luma_segment(int *at, int xs, int ys, int beta, int tc, int max,
      int kp, int kq)
{
   int dp[2], dq[2], k, j, strong = 1;
#define P(n) at[j * ys - ((n) + 1) * xs]
#define Q(n) at[j * ys + (n) * xs]
   if (!tc)
      return;
   for (k = 0; k < 2; k++)
   {
      j     = 3 * k;
      dp[k] = abs(P(2) - 2 * P(1) + P(0));
      dq[k] = abs(Q(2) - 2 * Q(1) + Q(0));
   }
   if (dp[0] + dq[0] + dp[1] + dq[1] >= beta)
      return;
   for (k = 0; k < 2; k++)
   {
      j = 3 * k;
      if (     2 * (dp[k] + dq[k]) >= (beta >> 2)
            || abs(P(3) - P(0)) + abs(Q(0) - Q(3)) >= (beta >> 3)
            || abs(P(0) - Q(0)) >= ((5 * tc + 1) >> 1))
         strong = 0;
   }
   for (j = 0; j < 4; j++)
   {
      int p0 = P(0), p1 = P(1), p2 = P(2), p3 = P(3);
      int q0 = Q(0), q1 = Q(1), q2 = Q(2), q3 = Q(3);
      int np[3], nq[3], delta = (9 * (q0 - p0) - 3 * (q1 - p1) + 8) >> 4;
      np[0] = p0; np[1] = p1; np[2] = p2;
      nq[0] = q0; nq[1] = q1; nq[2] = q2;
      if (strong)
      {
         np[0] = clip((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3, p0 - 2 * tc, p0 + 2 * tc);
         np[1] = clip((p2 + p1 + p0 + q0 + 2) >> 2, p1 - 2 * tc, p1 + 2 * tc);
         np[2] = clip((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3, p2 - 2 * tc, p2 + 2 * tc);
         nq[0] = clip((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3, q0 - 2 * tc, q0 + 2 * tc);
         nq[1] = clip((p0 + q0 + q1 + q2 + 2) >> 2, q1 - 2 * tc, q1 + 2 * tc);
         nq[2] = clip((p0 + q0 + q1 + 3 * q2 + 2 * q3 + 4) >> 3, q2 - 2 * tc, q2 + 2 * tc);
      }
      else if (abs(delta) < tc * 10)
      {
         delta = clip(delta, -tc, tc);
         np[0] = clip(p0 + delta, 0, max);
         nq[0] = clip(q0 - delta, 0, max);
         if (dp[0] + dp[1] < ((beta + (beta >> 1)) >> 3))
            np[1] = clip(p1 + clip((((p2 + p0 + 1) >> 1) - p1 + delta) >> 1,
                     -(tc >> 1), tc >> 1), 0, max);
         if (dq[0] + dq[1] < ((beta + (beta >> 1)) >> 3))
            nq[1] = clip(q1 + clip((((q2 + q0 + 1) >> 1) - q1 - delta) >> 1,
                     -(tc >> 1), tc >> 1), 0, max);
      }
      for (k = 0; k < 3; k++)
      {
         if (!kp) P(k) = np[k];
         if (!kq) Q(k) = nq[k];
      }
   }
}

/* 8.7.2.5.8 */
static void chroma_segment(int *at, int xs, int ys, int tc, int max,
      int kp, int kq)
{
   int j;
   for (j = 0; j < 4; j++)
   {
      int p0 = P(0), q0 = Q(0);
      int delta = clip((((q0 - p0) * 4) + P(1) - Q(1) + 4) >> 3, -tc, tc);
      if (!kp) P(0) = clip(p0 + delta, 0, max);
      if (!kq) Q(0) = clip(q0 - delta, 0, max);
   }
#undef P
#undef Q
}

#define DEBLOCK(bd, pel) \
static void deblock_##bd(void) \
{ \
   int n, i; \
   for (n = 0; n < 40000; n++) \
   { \
      int max = (1 << bd) - 1, up = n & 1, kind = (int)rnd() % 6; \
      int xs = up ? 8 : 1, ys = up ? 1 : 8, s = 1 << (bd - 8); \
      int luma = n & 2, side = luma ? 4 : 2; \
      int size = luma ? 64 : 32, want[2][64], tc[2], beta; \
      int kp = rnd() % 8 == 0, kq = rnd() % 8 == 0, base = (int)rnd() & max; \
      int rise = (int)(rnd() % 17) - 8, c, off = side * xs; \
      pel *pix[2], *at[2]; \
      tc[0] = rh265_tctable[rnd() % 54] * s; \
      tc[1] = rnd() & 1 ? tc[0] : rh265_tctable[rnd() % 54] * s; \
      beta  = rh265_betatable[rnd() % 52] * s; \
      for (c = 0; c < 2; c++) \
      { \
         pix[c] = (pel*)need((size_t)size * sizeof(pel)); \
         for (i = 0; i < size; i++) \
         { \
            int across = (up ? i >> 3 : i & 7) - side, v; \
            /* flat, a step, a slope, noise, and the ends alone */ \
            v = base + (across >= 0 ? rise * s * (kind & 3) : 0) \
               + across * s * (kind == 2) \
               + (int)(rnd() % (unsigned)(kind == 0 ? 1 + s : 1 + 2 * s)) ; \
            if (kind == 4) \
               v = (int)rnd() & max; \
            if (kind == 5) \
               v = (rnd() % 16 == 0) != (across >= 0) ? max : 0; \
            want[c][i] = pix[c][i] = (pel)clip(v, 0, max); \
         } \
         at[c] = pix[c] + off; \
      } \
      if (luma) \
      { \
         rh265_luma_edge_##bd(at[0], xs, ys, beta, tc, kp, kq); \
         for (i = 0; i < 2; i++) \
            luma_segment(want[0] + off + 4 * i * ys, xs, ys, beta, tc[i], max, kp, kq); \
      } \
      else \
      { \
         rh265_chroma_edge_##bd(at, xs, ys, tc, kp, kq); \
         for (c = 0; c < 2; c++) \
            chroma_segment(want[c] + off, xs, ys, tc[c], max, kp, kq); \
      } \
      for (c = 0; c < (luma ? 1 : 2); c++) \
         for (i = 0; i < size; i++) \
            if (pix[c][i] != want[c][i]) \
            { \
               FAIL("%d-bit %s edge, %s, kind %d, tc %d %d beta %d keep %d %d, at %d: %d, not %d", \
                     bd, luma ? "luma" : "chroma", up ? "across" : "down", \
                     kind, tc[0], tc[1], beta, kp, kq, i, pix[c][i], want[c][i]); \
               break; \
            } \
      free(pix[0]); \
      free(pix[1]); \
   } \
}

DEBLOCK(8,  uint8_t)
DEBLOCK(10, uint16_t)
DEBLOCK(12, uint16_t)

/* 9.3.4.3, as it is written */
typedef struct
{
   const uint8_t *data;
   size_t bit, size;
   unsigned range, offset;
   uint8_t state[RH265_CTX_COUNT], mps[RH265_CTX_COUNT];
} plain;

static unsigned plain_bit(plain *c)
{
   size_t at = c->bit++;
   return at >> 3 < c->size ? (c->data[at >> 3] >> (7 - (at & 7))) & 1u : 0;
}

static void plain_start(plain *c, size_t pos)
{
   int i;
   c->bit    = pos * 8;
   c->range  = 510;
   c->offset = 0;
   for (i = 0; i < 9; i++)
      c->offset = c->offset * 2 + plain_bit(c);
}

static void plain_renorm(plain *c)
{
   while (c->range < 256)
   {
      c->range *= 2;
      c->offset = c->offset * 2 + plain_bit(c);
   }
}

static int plain_bypass(plain *c)
{
   c->offset = c->offset * 2 + plain_bit(c);
   if (c->offset < c->range)
      return 0;
   c->offset -= c->range;
   return 1;
}

static int plain_decode(plain *c, int ctx)
{
   int s = c->state[ctx], bin = c->mps[ctx];
   unsigned lps = rh265_rangeTabLPS[s][(c->range >> 6) & 3];
   c->range -= lps;
   if (c->offset >= c->range)
   {
      c->offset -= c->range;
      c->range   = lps;
      if (!s)
         c->mps[ctx] ^= 1;
      c->state[ctx] = rh265_transIdxLPS[s];
      bin ^= 1;
   }
   else
      c->state[ctx] = rh265_transIdxMPS[s];
   plain_renorm(c);
   return bin;
}

/* 9.3.3.11 with its escape of 32 or more refused */
static int plain_remaining(plain *c, int rice, int range)
{
   int prefix = 0, limit = range ? 32 - range : 31, k, v = 0, i;
   while (prefix < limit && plain_bypass(c))
      prefix++;
   k = prefix < 3 ? rice : range && prefix == limit ? range : prefix - 3 + rice;
   if (prefix == 31 || k > 22)
      return 0;
   for (i = 0; i < k; i++)
      v = v * 2 + plain_bypass(c);
   return ((prefix < 3 ? prefix : (1 << (prefix - 3)) + 2) << rice) + v;
}

static void cabac(void)
{
   int n, i;
   for (n = 0; n < 2000; n++)
   {
      size_t size   = 1 + rnd() % 300;
      uint8_t *data = (uint8_t*)need(size);
      rh265_cabac c;
      plain e;
      for (i = 0; i < (int)size; i++)
         /* ones in a row make long prefixes */
         data[i] = (uint8_t)(n % 3 == 0 ? (rnd() % 8 ? 0xff : rnd()) : rnd());
      if (data[0] == 0xff)
         data[0] = 0xfe;
      memset(&c, 0, sizeof(c));
      rh265_cabac_init_engine(&c, data, 0, size);
      e.data = data;
      e.size = size;
      plain_start(&e, 0);
      for (i = 0; i < RH265_CTX_COUNT; i++)
      {
         c.state[i] = e.state[i] = (uint8_t)(rnd() % 63);
         c.mps[i]   = e.mps[i]   = (uint8_t)(rnd() & 1);
      }
      /* and on, past the end */
      for (i = 0; i < 1200; i++)
      {
         int got, want = 0, k, op = (int)rnd() % 8;
         if (op < 4)
         {
            k    = (int)rnd() % RH265_CTX_COUNT;
            got  = rh265_cabac_decode(&c, k);
            want = plain_decode(&e, k);
         }
         else if (op == 4)
         {
            got  = rh265_cabac_bypass(&c);
            want = plain_bypass(&e);
         }
         else if (op == 5)
         {
            int bits = 1 + (int)rnd() % 16;
            got = (int)rh265_cabac_bypass_bits(&c, bits);
            for (k = 0; k < bits; k++)
               want = want * 2 + plain_bypass(&e);
         }
         else if (op == 6)
         {
            int rice = (int)rnd() % 5, range = rnd() % 4 ? 0 : 15 + (int)rnd() % 8;
            got  = rh265_coeff_abs_remaining(&c, rice, range);
            want = plain_remaining(&e, rice, range);
         }
         else
         {
            size_t next;
            got      = rh265_cabac_terminate(&c);
            e.range -= 2;
            want     = e.offset >= e.range;
            next     = (e.bit + 7) / 8;
            if (next > size)
               next = size;
            if (got && rh265_cabac_next_byte(&c) != next)
               FAIL("the byte after the end is %u, not %u",
                     (unsigned)rh265_cabac_next_byte(&c), (unsigned)next);
            if (got && want && next + 2 < size && data[next] != 0xff)
            {
               rh265_cabac_init_engine(&c, data, next, size);
               plain_start(&e, next);
            }
            else if (got)
               break;
            else
               plain_renorm(&e);
         }
         if (got != want)
         {
            FAIL("bin %d of stream %d, a %d: %d, not %d", i, n, op, got, want);
            break;
         }
      }
      free(data);
   }
}

KERNELS(8,  uint8_t)
KERNELS(10, uint16_t)
KERNELS(12, uint16_t)

int main(void)
{
   rh265_dec *d = (rh265_dec*)calloc(1, sizeof(*d));
   if (!d)
      return 1;
   idct();
   cabac();
   deblock_8();
   deblock_10();
   deblock_12();
   motion_8(d);
   motion_10(d);
   motion_12(d);
   free(d);
   printf("HEVC kernels: %u failures\n", failures);
   return failures ? 1 : 0;
}
