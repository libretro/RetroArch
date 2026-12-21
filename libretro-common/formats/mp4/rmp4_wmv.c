/* Native WMV3 decoder for Simple/Main progressive I and P frames.
 * MIT license. */
#include <stdlib.h>
#include "rmp4_wmv.h"
#include "rwmv3.h"
#include "rwmv3_tables.h"

typedef struct
{
   int x, y;
} rwmv_mv;

typedef struct
{
   int coded, q, dc;
   rwmv_mv motion;
   unsigned char split, nonzero;
   int row[8], col[8];
} rwmv_block;

struct rmp4_wmv
{
   unsigned w, h, cols, rows, rounding;
   uint8_t seq[4], *skip, *mixed, *buf, *dst, *ref;
   size_t capacity;
   rwmv_mv *mv;
   rwmv_block *blocks;
   rwmv_bits bits;
   rwmv_picture pic;
   unsigned level_bits, run_bits;
   int16_t *tmp;
   int ready;
};

/* Tables 168-176, 246-249, then the eight AC codebooks in
 * section 11.8, followed by tables 54-56 and 62-67. A zero child marks an unassigned prefix. */
static int vlc(rwmv_bits *b, unsigned table)
{
   int i = rwmv_roots[table];
   do
   {
      i = rwmv_tree[i + rwmv_get(b, 1)];
      if (!i)
      {
         b->error = 1;
         return 0;
      }
   } while (i > 0);
   return ~i;
}

static int dc_delta(rwmv_bits *b, int table, int q)
{
   int d = vlc(b, table);
   int n = q < 3 ? 3 - q : 0;
   if (!d)
      return 0;
   if (d == 119)
      d = rwmv_get(b, 8 + n);
   else
      d = ((d - 1) << n) + 1 + rwmv_get(b, n);
   return rwmv_get(b, 1) ? -d : d;
}

static int coefficients(
      rmp4_wmv *v, int *block, int intra, int chroma, const uint8_t *scan, unsigned limit)
{
   rwmv_bits *b = &v->bits;
   rwmv_picture *p = &v->pic;
   int set = intra && !chroma ? p->ac2 : p->ac;
   int table = 13 +
               (set == 1               ? 0
                     : set == 2        ? 4
                     : p->pqindex <= 8 ? 6
                                       : 2) +
               (!intra || chroma);
   unsigned i = intra, last;
   do
   {
      unsigned run, level, sign, mode = 0;
      int sym = vlc(b, table);
      if (!sym)
      {
         mode = 1 + rwmv_unary(b, 2, 1);
         if (mode != 3 && !(sym = vlc(b, table)))
            return 0;
      }
      if (mode == 3)
      {
         last = rwmv_get(b, 1);
         if (!v->level_bits)
         {
            if (p->pq < 8 || p->dq)
            {
               v->level_bits = rwmv_get(b, 3);
               if (!v->level_bits)
                  v->level_bits = 8 + rwmv_get(b, 2);
            }
            else
               v->level_bits = 2 + rwmv_unary(b, 6, 1);
            v->run_bits = 3 + rwmv_get(b, 2);
         }
         run = rwmv_get(b, v->run_bits);
         sign = rwmv_get(b, 1);
         level = rwmv_get(b, v->level_bits);
      }
      else
      {
         /* Packed last flag, level, run, escape level and run increments. */
         uint32_t entry = rwmv_coeff[sym];
         last = entry & 1;
         level = (entry >> 1) & 127;
         run = (entry >> 8) & 255;
         if (mode == 1)
            level += (entry >> 16) & 255;
         if (mode == 2)
            run += entry >> 24;
         sign = rwmv_get(b, 1);
      }
      i += run;
      if (i >= limit || b->error)
         return 0;
      block[scan[i++]] = sign ? -(int)level : (int)level;
   } while (!last);
   return 1;
}

static int clamp(int x, int lo, int hi)
{
   return x < lo ? lo : x > hi ? hi : x;
}

static int median(int a, int b, int c)
{
   return a < b ? clamp(c, a, b) : clamp(c, b, a);
}

static int mv_delta(rwmv_bits *b, int code, int half)
{
   static const unsigned sizes[] = {0, 2, 3, 4, 5, 8};
   unsigned val = rwmv_get(b, sizes[code] - (half && code == 5));
   int d = (1 << code) - 1 + (val >> 1);
   return val & 1 ? -d : d;
}

static rwmv_mv motion(rmp4_wmv *v, int x, int y, int k, int code)
{
   int w = v->cols * 2, h = v->rows * 2;
   int single = k < 0, border = single ? 60 : 28;
   int right = single ? (x + 2 == w ? -1 : 2)
         : k == 0 ? (x ? -1 : 1)
         : k == 1 ? (x + 1 == w ? -1 : 1)
         : k == 2 ? 1 : -1;
   rwmv_mv zero = {0, 0}, pred, *mv = v->mv + y * w + x;
   rwmv_mv a = y ? mv[-w] : zero, c = x ? mv[-1] : zero;
   rwmv_mv b = y && x + right >= 0 ? mv[-w + right] : zero;
   int kx = 9 + v->pic.range + (v->pic.range > 1);
   int ky = 8 + v->pic.range;
   int dx, dy, half = v->pic.mv >= RWMV_HALF;
   if (code == 35)
   {
      dx = rwmv_get(&v->bits, kx - half);
      dy = rwmv_get(&v->bits, ky - half);
   }
   else
   {
      dx = mv_delta(&v->bits, code % 6, half);
      dy = mv_delta(&v->bits, code / 6, half);
   }
   dx *= 1 + half;
   dy *= 1 + half;
   pred.x = !y ? c.x : w == 2 && single ? a.x : median(a.x, b.x, c.x);
   pred.y = !y ? c.y : w == 2 && single ? a.y : median(a.y, b.y, c.y);
   pred.x = clamp(pred.x, -border - x * 32, (w - x) * 32 - 4);
   pred.y = clamp(pred.y, -border - y * 32, (h - y) * 32 - 4);
   if (x && y &&
         (abs(pred.x - a.x) + abs(pred.y - a.y) > 32 ||
               abs(pred.x - c.x) + abs(pred.y - c.y) > 32))
      pred = rwmv_get(&v->bits, 1) ? a : c;
   pred.x = ((pred.x + dx + (1 << (kx - 1))) & ((1 << kx) - 1)) - (1 << (kx - 1));
   pred.y = ((pred.y + dy + (1 << (ky - 1))) & ((1 << ky) - 1)) - (1 << (ky - 1));
   return pred;
}

static int mb_quant(rmp4_wmv *v, int x, int y)
{
   rwmv_picture *p = &v->pic;
   if (p->dq)
   {
      if (p->profile == 3)
      {
         unsigned diff;
         if (p->bilevel)
            return rwmv_get(&v->bits, 1) ? p->altpq : p->pq;
         diff = rwmv_get(&v->bits, 3);
         return diff == 7 ? rwmv_get(&v->bits, 5) : p->pq + diff;
      }
      else
      {
         unsigned edges = !p->profile ? 15 : (p->profile == 1 ? 3 : 1) << p->edge;
         if ((!x && (edges & 17)) || (!y && (edges & 2)) ||
               (x + 1 == (int)v->cols && (edges & 4)) ||
               (y + 1 == (int)v->rows && (edges & 8)))
            return p->altpq;
      }
   }
   return p->pq;
}

/* Annex A, separable 8-point inverse integer transform. */
static void transform(int *p, int s)
{
   int a = 12 * (p[0] + p[4 * s]), b = 12 * (p[0] - p[4 * s]);
   int c = 16 * p[2 * s] + 6 * p[6 * s], d = 6 * p[2 * s] - 16 * p[6 * s];
   int x = p[s], y = p[3 * s], z = p[5 * s], t = p[7 * s];
   int u = 16 * x + 15 * y + 9 * z + 4 * t;
   int v = 15 * x - 4 * y - 16 * z - 9 * t;
   int w = 9 * x - 16 * y + 4 * z + 15 * t;
   int r = 4 * x - 9 * y + 15 * z - 16 * t;
   int bias = s == 1 ? 4 : 64;
   int shift = s == 1 ? 3 : 7;
   a += bias;
   b += bias;
   p[0] = (a + c + u) >> shift;
   p[s] = (b + d + v) >> shift;
   p[2 * s] = (b - d + w) >> shift;
   p[3 * s] = (a - c + r) >> shift;
   a += s != 1;
   b += s != 1;
   p[4 * s] = (a - c - r) >> shift;
   p[5 * s] = (b - d - w) >> shift;
   p[6 * s] = (b + d - v) >> shift;
   p[7 * s] = (a + c - u) >> shift;
}

static int filter(int a, int b, int c, int d, int f)
{
   if (f == 2)
      return 9 * (b + c) - a - d;
   return f == 1 ? -4 * a + 53 * b + 18 * c - 3 * d
                 : -3 * a + 18 * b + 53 * c - 4 * d;
}

static rwmv_mv chroma_motion(rwmv_mv mv, int fast)
{
   mv.x = (mv.x + ((mv.x & 3) == 3)) >> 1;
   mv.y = (mv.y + ((mv.y & 3) == 3)) >> 1;
   if (fast)
   {
      mv.x = mv.x / 2 * 2;
      mv.y = mv.y / 2 * 2;
   }
   return mv;
}

static void predict(uint8_t *dst, const uint8_t *src, int w, int h, int x, int y,
      rwmv_mv mv, int rnd, int bilinear, int n)
{
   int i, j, fx, fy;
   int line[19];
   uint8_t edge[19 * 19];
   int stride = w;
   fx = mv.x & 3;
   fy = mv.y & 3;
   x += mv.x >> 2;
   y += mv.y >> 2;
   if (!fx && !fy && x >= 0 && y >= 0 && x + n <= w && y + n <= h)
   {
      src += y * w + x;
      for (j = 0; j < n; j++)
         memcpy(dst + j * w, src + j * w, n);
      return;
   }
   if (x < 1 || y < 1 || x + n + 2 > w || y + n + 2 > h)
   {
      for (j = 0; j < n + 3; j++)
         for (i = 0; i < n + 3; i++)
            edge[j * 19 + i] =
                  src[clamp(y + j - 1, 0, h - 1) * w + clamp(x + i - 1, 0, w - 1)];
      src = edge + 20;
      stride = 19;
   }
   else
      src += y * w + x;
   if (bilinear)
   {
      for (j = 0; j < n; j++, src += stride)
         for (i = 0; i < n; i++)
         {
            int a = src[i] * (4 - fx) + src[i + 1] * fx;
            int b = src[i + stride] * (4 - fx) + src[i + stride + 1] * fx;
            dst[j * w + i] = (a * (4 - fy) + b * fy + 8 - rnd) >> 4;
         }
   }
   else if (fx && fy)
   {
      int shift = 5 - 2 * (fx == 2) - 2 * (fy == 2);
      int bias = (1 << (shift - 1)) - 1 + rnd;
      for (j = 0; j < n; j++, src += stride)
      {
         for (i = -1; i < n + 2; i++)
            line[i + 1] = (filter(src[i - stride], src[i], src[i + stride],
                                 src[i + 2 * stride], fy) +
                                bias) >>
                          shift;
         for (i = 0; i < n; i++)
            dst[j * w + i] =
                  clamp((filter(line[i], line[i + 1], line[i + 2], line[i + 3], fx) +
                              64 - rnd) >>
                              7,
                        0, 255);
      }
   }
   else
   {
      int f = fx + fy, step = fx ? 1 : stride;
      int shift = f == 2 ? 4 : 6;
      int bias = (1 << (shift - 1)) - (fx ? rnd : 1 - rnd);
      for (j = 0; j < n; j++, src += stride)
         for (i = 0; i < n; i++)
            dst[j * w + i] = !f ? src[i]
                                : clamp((filter(src[i - step], src[i], src[i + step],
                                               src[i + 2 * step], f) +
                                              bias) >>
                                              shift,
                                        0, 255);
   }
}

static void smooth(int16_t *p, int step, int stride)
{
   int i;
   for (i = 0; i < 8; i++, p += stride)
   {
      int a = p[-2 * step], b = p[-step], c = p[0], d = p[step];
      int r = 4 - (i & 1);
      int f = (a - d + 7 - r) >> 3, g = (a + b - c - d + r) >> 3;
      p[-2 * step] -= f;
      p[-step] -= g;
      p[0] += g;
      p[step] += f;
   }
}

static int dcstep(int q)
{
   return q < 3 ? 2 * q : q < 5 ? 8 : q / 2 + 6;
}

static int scale_pred(int val, int src, int dst)
{
   if (src == dst)
      return val;
   return (int)(((int64_t)val * src * ((262144 + dst / 2) / dst) + 131072) >> 18);
}

static void transform4(int *p, int s)
{
   int shift = s == 1 ? 3 : 7;
   int bias = 1 << (shift - 1);
   int a = 17 * (p[0] + p[2*s]) + bias;
   int b = 17 * (p[0] - p[2*s]) + bias;
   int c = 22 * p[s] + 10 * p[3*s];
   int d = 10 * p[s] - 22 * p[3*s];
   p[0] = (a + c) >> shift;
   p[s] = (b + d) >> shift;
   p[2*s] = (b - d) >> shift;
   p[3*s] = (a - c) >> shift;
}

/* Tables 54-56 encode both scope and the first subblock pattern.
 * Keep the macroblock type for subsequent blocks, or read TTBLK. */
static int residual(rmp4_wmv *v, int *block, int *type, int chroma, rwmv_block *cur)
{
   rwmv_picture *p = &v->pic;
   rwmv_bits *b = &v->bits;
   unsigned rate = (p->pq >= 5) + (p->pq >= 13);
   int t = *type, mask, k;
   /* 8..23 holds a fresh TTMB, 0..7 a repeated type, -1 selects TTBLK. */
   if (t >= 8)
   {
      int mb = t - 8;
      t = mb & 7;
      *type = mb & 8 ? t : -1;
   }
   else if (t == -1)
      t = vlc(b, 24 + rate);
   else if (t && t != 7)
      t = (t <= 3 ? 0 : 3) + (rwmv_get(b, 1) ? 1 + rwmv_get(b, 1) : 3);
   cur->split = 0;
   cur->nonzero = 15;
   if (!t)
      return coefficients(v, block, 0, chroma, rwmv_scan236, 64) ? 8 : 0;
   if (t == 7)
   {
      mask = vlc(b, 27 + rate);
      cur->split = 3;
      cur->nonzero = mask;
      for (k = 0; k < 4; k++)
         if ((mask & (8 >> k)) && !coefficients(v,
                  block + (k & 1) * 4 + (k >> 1) * 32, 0, chroma, rwmv_scan239, 16))
            return 0;
   }
   else
   {
      mask = t <= 3 ? t : t - 3;
      cur->split = t <= 3 ? 1 : 2;
      if (mask != 3)
         cur->nonzero = t > 3 ? mask * 5 : mask == 1 ? 3 : 12;
      for (k = 0; k < 2; k++)
         if ((mask & (2 >> k)) && !coefficients(v,
                  block + k * (t <= 3 ? 32 : 4), 0, chroma,
                  t <= 3 ? rwmv_scan237 : rwmv_scan238, 32))
            return 0;
   }
   return t;
}

static int decode_block(rmp4_wmv *v, rwmv_block *cur, int pitch, int q, int intra,
      int chroma, int acpred, int coded, int offset, int stride, int overlap, int *type)
{
   int i, j, shape = 8, left = 0, block[64] = {0};
   rwmv_picture *p = &v->pic;
   int step = q * 2 + (q == (int)p->pq ? p->half : 0);
   int scale = p->uniform ? 0 : q;
   const uint8_t *scan = rwmv_scan236;
   rwmv_block *pred = NULL;
   if (intra)
   {
      int d = dcstep(q);
      int def = p->inter || overlap ? 0 : (1024 + d / 2) / d;
      rwmv_block *a = cur - pitch, *b = a - 1, *c = cur - 1;
      int top = a->q ? scale_pred(a->dc, dcstep(a->q), d) : def;
      int diag = b->q ? scale_pred(b->dc, dcstep(b->q), d) : def;
      int side = c->q ? scale_pred(c->dc, dcstep(c->q), d) : def;
      left = abs(diag - top) <= abs(diag - side);
      if (p->inter && (!a->q || !c->q))
         left = !!c->q;
      pred = left ? c : a;
      cur->dc = (left ? side : top) + dc_delta(&v->bits, 5 + p->dc * 2 + chroma, q);
      if (cur->dc < -2048 || cur->dc > 2047)
         return 0;
      block[0] = cur->dc * d;
      if (!p->inter)
         scan = !acpred ? rwmv_scan233 : left ? rwmv_scan235 : rwmv_scan234;
   }
   if (!intra)
   {
      shape = residual(v, block, type, chroma, cur);
      if (!shape)
         return 0;
   }
   else if (coded && !coefficients(v, block, intra, chroma, scan, 64))
      return 0;
   if (intra)
   {
      if (acpred && pred->q)
      {
         int prev = pred->q * 2 + (pred->q == (int)p->pq ? p->half : 0);
         for (i = 1; i < 8; i++)
            block[left ? i * 8 : i] +=
                  scale_pred(left ? pred->col[i] : pred->row[i], prev, step);
      }
      for (i = 1; i < 8; i++)
      {
         cur->row[i] = clamp(block[i], -2048, 2047);
         cur->col[i] = clamp(block[i * 8], -2048, 2047);
      }
   }
   for (i = intra; i < 64; i++)
      block[i] = clamp(block[i] * step + (block[i] < 0    ? -scale
                                               : block[i] ? scale
                                                          : 0),
            -2048, 2047);
   for (i = 0; i < 8; i++)
      if (shape >= 4 && shape <= 7)
      {
         transform4(block + i * 8, 1);
         transform4(block + i * 8 + 4, 1);
      }
      else
         transform(block + i * 8, 1);
   for (i = 0; i < 8; i++)
      if (shape <= 3 || shape == 7)
      {
         transform4(block + i, 8);
         transform4(block + i + 32, 8);
      }
      else
         transform(block + i, 8);
   for (j = 0; j < 8; j++, offset += stride)
      for (i = 0; i < 8; i++)
      {
         int px = block[j * 8 + i];
         if (intra && overlap)
            v->tmp[offset + i] = px;
         else
            v->dst[offset + i] = clamp(
                  px + (intra ? (p->inter ? 128 : 0) : v->dst[offset + i]), 0, 255);
      }
   return 1;
}

static void finish_plane(rmp4_wmv *v, int plane, int offset)
{
   int x, y, j, i, w = v->w >> !!plane, h = v->h >> !!plane;
   int pitch = v->cols * 2 + 2;
   rwmv_block *base = v->blocks + (plane ? (v->rows + 1) * pitch * (plane + 1) : 0);
   for (i = 0; i < 3; i++)
      for (y = 0; y < h; y += 8)
         for (x = 0; x < w; x += 8)
         {
            rwmv_block *cur = base + (y / 8 + 1) * pitch + x / 8 + 1;
            int idx = offset + y * w + x;
            if (!cur->q)
               continue;
            if (!i && cur[-1].q)
               smooth(v->tmp + idx, 1, w);
            if (i == 1 && cur[-pitch].q)
               smooth(v->tmp + idx, w, 1);
            if (i == 2)
               for (j = 0; j < 64; j++)
               {
                  int k = idx + j / 8 * w + j % 8;
                  v->dst[k] = clamp(v->tmp[k] + 128, 0, 255);
               }
         }
}

/* Section 8.3.5.4.4: derive chroma motion from the inter luma blocks. */
static int chroma_component(const int *m, int n)
{
   if (n == 3)
      return median(m[0], m[1], m[2]);
   if (n == 4)
   {
      int i, lo = m[0], hi = m[0];
      for (i = 1; i < 4; i++)
      {
         if (m[i] < lo) lo = m[i];
         if (m[i] > hi) hi = m[i];
      }
      return (m[0] + m[1] + m[2] + m[3] - lo - hi) / 2;
   }
   return (m[0] + m[1]) / 2;
}

/* Section 8.6.4. The third pair gates the other three in a segment. */
static int edge_strength(const uint8_t *p, int s)
{
   return (2 * (p[-2*s] - p[s]) - 5 * (p[-s] - p[0]) + 4) >> 3;
}

static int filter_pair(uint8_t *p, int s, int pq)
{
   int a = edge_strength(p, s);
   int left, right, d, clip;
   if (!a || abs(a) >= pq)
      return 0;
   left = abs(edge_strength(p - 2*s, s));
   right = abs(edge_strength(p + 2*s, s));
   d = abs(a) - (left < right ? left : right);
   clip = (p[-s] - p[0]) / 2;
   if (d <= 0 || !clip)
      return 0;
   d = (a < 0 ? 5 : -5) * d / 8;
   d = clip < 0 ? clamp(d, clip, 0) : clamp(d, 0, clip);
   p[-s] -= d;
   p[0] += d;
   return 1;
}

static void deblock(rmp4_wmv *v, uint8_t *dst, int plane)
{
   int pitch = v->cols * 2 + 2;
   int w = v->w >> !!plane, h = v->h >> !!plane;
   int dir, x, y;
   rwmv_block *base = v->blocks + (plane ? (v->rows + 1) * pitch * (plane + 1) : 0);
   for (dir = 0; dir < 2; dir++)
   {
      int step = dir ? 1 : w, along = dir ? w : 1;
      for (y = dir ? 0 : 4; y < h; y += 4)
         for (x = dir ? 4 : 0; x < w; x += 4)
         {
            int inside = (dir ? x : y) & 4;
            int pq = v->pic.pq;
            uint8_t *p = dst + y*w + x;
            if (!v->pic.inter)
            {
               if (inside)
                  continue;
            }
            else
            {
               rwmv_block *cur = base + (y/8 + 1)*pitch + x/8 + 1;
               rwmv_block *prev = inside ? cur : cur - (dir ? 1 : pitch);
               int bit = 8 >> ((y & 4)/2 + (x & 4)/4);
               int other = inside ? bit << (dir ? 1 : 2) : bit >> (dir ? 1 : 2);
               if (inside && !(cur->split & (1 << dir)))
                  continue;
               if (!cur->q && !prev->q && !(cur->nonzero & bit) &&
                     !(prev->nonzero & other) && cur->motion.x == prev->motion.x &&
                     cur->motion.y == prev->motion.y)
                  continue;
            }
            if (filter_pair(p + 2*along, step, pq))
            {
               filter_pair(p, step, pq);
               filter_pair(p + along, step, pq);
               filter_pair(p + 3*along, step, pq);
            }
         }
   }
}

/* Keep a zero border around each plane for missing predictors.
 * The luma grid occupies two rows per MB and each chroma grid one.
 * The output buffer stores V before U, unlike coded block order. */
static int picture(rmp4_wmv *v)
{
   rwmv_bits *b = &v->bits;
   rwmv_picture *p = &v->pic;
   int x, y, w = v->cols, h = v->rows;
   int pitch = w * 2 + 2;
   int overlap, pixels = v->w * v->h;
   v->level_bits = 0;
   if (!rwmv_header(b, v->seq, p, w, h, v->skip, v->mixed) || p->intensity)
      return 0;
   overlap = (v->seq[2] & 2) && p->pq >= 9;
   v->rounding = p->inter ? !v->rounding : 1;
   if (p->inter && !v->ready)
      return 0;
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         static const int shapes[] = {0, 3, 6, 7};
         int type = p->ttmbf ? shapes[p->ttfrm] : -1;
         int mb = y * w + x, k, cbp = 0, acpred = 0, intra = !p->inter, q = p->pq;
         int four = p->inter && p->mv == RWMV_MIXED &&
               (p->raw_mv ? rwmv_get(b, 1) : v->mixed[mb]);
         rwmv_mv uv = {0, 0};
         int mask = 0;
         rwmv_mv *grid = v->mv + y * 4 * w + x * 2;
         if (intra)
         {
            cbp = vlc(b, 0);
            acpred = rwmv_get(b, 1);
         }
         else
         {
            int skip = p->raw_skip ? rwmv_get(b, 1) : v->skip[mb];
            if (four)
            {
               int mx[4], my[4], count = 0, pred = 0;
               int pattern = skip ? 0 : vlc(b, 1 + p->cbptab);
               cbp = pattern & 3;
               for (k = 0; k < 4; k++)
               {
                  int bx = 2*x + (k & 1), by = 2*y + (k >> 1);
                  int flag = 32 >> k;
                  int code = pattern & flag ? vlc(b, 9 + p->mvtab) + 1 : 0;
                  rwmv_mv *mv = grid + (k & 1) + (k >> 1) * 2*w;
                  if (code >= 37)
                  {
                     code -= 37;
                     cbp |= flag;
                  }
                  if (code == 36)
                  {
                     rwmv_block *cur = v->blocks + (by + 1) * pitch + bx + 1;
                     pred |= (k & 1 ? mask & (flag << 1) : cur[-1].q)
                           | (k >= 2 ? mask & (flag << 2) : cur[-pitch].q);
                     mask |= flag;
                     mv->x = mv->y = 0;
                  }
                  else
                  {
                     *mv = motion(v, bx, by, k, code);
                     mx[count] = mv->x;
                     my[count++] = mv->y;
                     predict(v->dst + by * 8 * v->w + bx * 8, v->ref,
                           v->w, v->h, bx * 8, by * 8, *mv, v->rounding, 0, 8);
                  }
               }
               if (count < 2)
               {
                  rwmv_block *cur = v->blocks + (h + 1) * pitch * 2 +
                        (y + 1) * pitch + x + 1;
                  mask |= 3;
                  pred |= cur[-1].q | cur[-pitch].q;
               }
               else
               {
                  rwmv_mv mv;
                  mv.x = chroma_component(mx, count);
                  mv.y = chroma_component(my, count);
                  uv = chroma_motion(mv, v->seq[2] & 128);
                  for (k = 0; k < 2; k++)
                  {
                     int off = pixels + k * pixels / 4;
                     predict(v->dst + off + y * 8 * w * 8 + x * 8, v->ref + off,
                           w * 8, h * 8, x * 8, y * 8, uv, v->rounding, 1, 8);
                  }
               }
               if (mask || cbp)
                  q = mb_quant(v, x, y);
               if (pred)
                  acpred = rwmv_get(b, 1);
            }
            else
            {
               int code = skip ? 0 : vlc(b, 9 + p->mvtab) + 1;
               int more = code >= 37;
               rwmv_mv mv = {0, 0};
               code -= more * 37;
               intra = code == 36;
               if (!intra)
                  mv = motion(v, x * 2, y * 2, -1, code);
               uv = chroma_motion(mv, v->seq[2] & 128);
               grid[0] = grid[1] = grid[2*w] = grid[2*w+1] = mv;
               if (!intra)
               {
                  int z;
                  for (z = 0; z < 3; z++)
                  {
                     int n = z ? 8 : 16, stride = w * n;
                     int off = z ? pixels + (z - 1) * pixels / 4 : 0;
                     predict(v->dst + off + y * n * stride + x * n, v->ref + off, stride,
                           h * n, x * n, y * n, z ? uv : mv, v->rounding,
                           z || p->mv == RWMV_BILINEAR, n);
                  }
               }
               if (more)
               {
                  if (intra)
                     acpred = rwmv_get(b, 1);
                  cbp = vlc(b, 1 + p->cbptab);
               }
               if (more || intra)
                  q = mb_quant(v, x, y);
               if (intra && !more)
                  acpred = rwmv_get(b, 1);
            }
         }
         if (!q || q > 31 || b->error)
            return 0;
         /* TTMB precedes even the intra blocks of mixed macroblocks. */
         if (!p->ttmbf && p->inter && !intra && (cbp & ~mask))
            type = 8 + vlc(b, 21 + (p->pq >= 5) + (p->pq >= 13));
         for (k = 0; k < 6; k++)
         {
            int chroma = k >= 4, coded = cbp >> (5 - k) & 1;
            int stride = v->w >> chroma;
            int base = !chroma ? 0 : k == 4 ? pixels + pixels / 4 : pixels;
            int bx = chroma ? x : x * 2 + (k & 1);
            int by = chroma ? y : y * 2 + (k >> 1);
            rwmv_block *cur = v->blocks + (by + 1) * pitch + bx + 1 +
                              (chroma ? (h + 1) * pitch * (k - 2) : 0);
            if (four)
               intra = (mask >> (5 - k)) & 1;
            if (!p->inter && !chroma)
               coded ^= cur[-pitch - 1].coded == cur[-pitch].coded
                              ? cur[-1].coded
                              : cur[-pitch].coded;
            if ((v->seq[1] & 8) && p->inter)
            {
               cur->motion = chroma ? uv : grid[(k & 1) + (k >> 1) * 2*w];
               cur->split = cur->nonzero = 0;
            }
            cur->coded = coded;
            cur->q = intra ? q : 0;
            if ((intra || coded) &&
                  !decode_block(v, cur, pitch, q, intra, chroma, acpred, coded,
                        base + by * 8 * stride + bx * 8, stride, overlap, &type))
               return 0;
         }
      }
   if (overlap)
   {
      finish_plane(v, 0, 0);
      finish_plane(v, 1, pixels + pixels / 4);
      finish_plane(v, 2, pixels);
   }
   if (v->seq[1] & 8)
   {
      deblock(v, v->dst, 0);
      deblock(v, v->dst + pixels + pixels/4, 1);
      deblock(v, v->dst + pixels, 2);
   }
   return !b->error;
}

void rmp4_wmv_free(rmp4_wmv *v)
{
   if (!v)
      return;
   free(v->skip);
   free(v->mixed);
   free(v->blocks);
   free(v->mv);
   free(v->tmp);
   free(v->buf);
   free(v->dst);
   free(v->ref);
   free(v);
}

rmp4_wmv *rmp4_wmv_open(unsigned w, unsigned h, const uint8_t *config, size_t len)
{
   rmp4_wmv *v;
   size_t n;
   if (!w || !h || (w & 15) || (h & 1) || w > 4096 || h > 4096 || !config || len != 4 ||
         !rwmv_sequence(config))
      return NULL;
   /* Keep complete macroblock rows for reference prediction. */
   h = (h + 15) & ~15u;
   n = w * h / 256;
   v = (rmp4_wmv *)calloc(1, sizeof(*v));
   if (!v)
      return NULL;
   v->w = w;
   v->h = h;
   v->cols = w / 16;
   v->rows = h / 16;
   memcpy(v->seq, config, 4);
   v->skip = (uint8_t *)malloc(n);
   v->mixed = (uint8_t *)malloc(n);
   v->blocks =
         (rwmv_block *)calloc((v->cols + 1) * (v->rows + 1) * 8, sizeof(rwmv_block));
   v->mv = (rwmv_mv *)malloc(4 * n * sizeof(rwmv_mv));
   v->dst = (uint8_t *)malloc(n * 384);
   v->ref = (uint8_t *)malloc(n * 384);
   v->tmp = (int16_t *)malloc(n * 384 * sizeof(int16_t));
   if (!v->skip || !v->mixed || !v->blocks || !v->mv || !v->dst || !v->ref || !v->tmp)
   {
      rmp4_wmv_free(v);
      return NULL;
   }
   return v;
}

int rmp4_wmv_decode(rmp4_wmv *v, const rmp4_track *track, const uint8_t *data,
      size_t size, const uint8_t **frame)
{
   size_t n;
   uint8_t *swap;

   if (!v || !frame || !size || size > SIZE_MAX / 8)
      return -1;
   if (size > v->capacity)
   {
      uint8_t *buf = (uint8_t *)realloc(v->buf, size);
      if (!buf)
         return -1;
      v->buf = buf;
      v->capacity = size;
   }
   n = rmp4_asf_object(track, data, size, v->buf, size);
   v->bits.data = v->buf;
   v->bits.bits = n * 8;
   v->bits.error = 0;
   v->bits.pos = 0;
   if (!n || !picture(v))
   {
      v->ready = 0;
      return -1;
   }
   swap = v->ref;
   *frame = v->ref = v->dst;
   v->dst = swap;
   v->ready = 1;
   return 1;
}
