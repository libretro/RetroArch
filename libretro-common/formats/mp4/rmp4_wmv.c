/* Native WMV3 decoder for Simple/Main progressive I and 1-MV P frames.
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
 * section 11.8. A zero child marks an unassigned prefix. */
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
      rmp4_wmv *v, int *block, int intra, int chroma, const uint8_t *scan)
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
      if (i >= 64 || b->error)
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

static int mv_delta(rwmv_bits *b, int code)
{
   static const unsigned sizes[] = {0, 2, 3, 4, 5, 8};
   unsigned val = rwmv_get(b, sizes[code]);
   int d = (1 << code) - 1 + (val >> 1);
   return val & 1 ? -d : d;
}

static rwmv_mv motion(rmp4_wmv *v, int x, int y, int code)
{
   int w = v->cols, h = v->rows;
   rwmv_mv zero = {0, 0}, pred, *mv = v->mv + y * w + x;
   rwmv_mv a = y ? mv[-w] : zero, c = x ? mv[-1] : zero;
   rwmv_mv b = y && w > 1 ? mv[-w + (x == w - 1 ? -1 : 1)] : zero;
   int kx = 9 + v->pic.range + (v->pic.range > 1);
   int ky = 8 + v->pic.range;
   int dx, dy;
   if (code == 35)
   {
      dx = rwmv_get(&v->bits, kx);
      dy = rwmv_get(&v->bits, ky);
   }
   else
   {
      dx = mv_delta(&v->bits, code % 6);
      dy = mv_delta(&v->bits, code / 6);
   }
   pred.x = !y ? c.x : w == 1 ? a.x : median(a.x, b.x, c.x);
   pred.y = !y ? c.y : w == 1 ? a.y : median(a.y, b.y, c.y);
   pred.x = clamp(pred.x, -60 - x * 64, (w - x) * 64 - 4);
   pred.y = clamp(pred.y, -60 - y * 64, (h - y) * 64 - 4);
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

static void predict(uint8_t *dst, const uint8_t *src, int w, int h, int x, int y,
      rwmv_mv mv, int chroma, int rnd, int fast)
{
   int i, j, fx, fy, n = chroma ? 8 : 16;
   int line[19];
   uint8_t edge[19 * 19];
   int stride = w;
   if (chroma)
   {
      mv.x = (mv.x + ((mv.x & 3) == 3)) >> 1;
      mv.y = (mv.y + ((mv.y & 3) == 3)) >> 1;
      if (fast)
      {
         mv.x = mv.x / 2 * 2;
         mv.y = mv.y / 2 * 2;
      }
   }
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
   if (chroma)
   {
      for (j = 0; j < 8; j++, src += stride)
         for (i = 0; i < 8; i++)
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
      for (j = 0; j < 16; j++, src += stride)
      {
         for (i = -1; i < 18; i++)
            line[i + 1] = (filter(src[i - stride], src[i], src[i + stride],
                                 src[i + 2 * stride], fy) +
                                bias) >>
                          shift;
         for (i = 0; i < 16; i++)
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
      for (j = 0; j < 16; j++, src += stride)
         for (i = 0; i < 16; i++)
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

static int decode_block(rmp4_wmv *v, rwmv_block *cur, int pitch, int q, int intra,
      int chroma, int acpred, int coded, int offset, int stride, int overlap)
{
   int i, j, left = 0, block[64] = {0};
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
   if (coded && !coefficients(v, block, intra, chroma, scan))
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
      transform(block + i * 8, 1);
   for (i = 0; i < 8; i++)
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
   if (!rwmv_header(b, v->seq, p, w, h, v->skip, v->mixed) || p->mv || p->intensity ||
         p->ttfrm || (p->inter && !p->ttmbf))
      return 0;
   overlap = (v->seq[2] & 2) && p->pq >= 9;
   v->rounding = p->inter ? !v->rounding : 1;
   if (p->inter && !v->ready)
      return 0;
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         int mb = y * w + x, k, cbp = 0, acpred = 0, intra = !p->inter, q = p->pq;
         if (intra)
         {
            cbp = vlc(b, 0);
            acpred = rwmv_get(b, 1);
         }
         else
         {
            int skip = p->raw_skip ? rwmv_get(b, 1) : v->skip[mb];
            int code = skip ? 0 : vlc(b, 9 + p->mvtab) + 1;
            int more = code >= 37;
            rwmv_mv mv = {0, 0};
            code -= more * 37;
            intra = code == 36;
            if (!intra)
               mv = motion(v, x, y, code);
            v->mv[mb] = mv;
            if (!intra)
            {
               int z;
               for (z = 0; z < 3; z++)
               {
                  int n = z ? 8 : 16, stride = w * n;
                  int off = z ? pixels + (z - 1) * pixels / 4 : 0;
                  predict(v->dst + off + y * n * stride + x * n, v->ref + off, stride,
                        h * n, x * n, y * n, mv, z, v->rounding, v->seq[2] & 128);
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
         if (!q || q > 31 || b->error)
            return 0;
         for (k = 0; k < 6; k++)
         {
            int chroma = k >= 4, coded = cbp >> (5 - k) & 1;
            int stride = v->w >> chroma;
            int base = !chroma ? 0 : k == 4 ? pixels + pixels / 4 : pixels;
            int bx = chroma ? x : x * 2 + (k & 1);
            int by = chroma ? y : y * 2 + (k >> 1);
            rwmv_block *cur = v->blocks + (by + 1) * pitch + bx + 1 +
                              (chroma ? (h + 1) * pitch * (k - 2) : 0);
            if (!p->inter && !chroma)
               coded ^= cur[-pitch - 1].coded == cur[-pitch].coded
                              ? cur[-1].coded
                              : cur[-pitch].coded;
            cur->coded = coded;
            cur->q = intra ? q : 0;
            if ((intra || coded) &&
                  !decode_block(v, cur, pitch, q, intra, chroma, acpred, coded,
                        base + by * 8 * stride + bx * 8, stride, overlap))
               return 0;
         }
      }
   if (overlap)
   {
      finish_plane(v, 0, 0);
      finish_plane(v, 1, pixels + pixels / 4);
      finish_plane(v, 2, pixels);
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
   size_t n = w * h / 256;
   if (!w || !h || ((w | h) & 15) || w > 4096 || h > 4096 || !config || len != 4 ||
         !rwmv_sequence(config))
      return NULL;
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
   v->mv = (rwmv_mv *)malloc(n * sizeof(rwmv_mv));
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
