/* MIT license. VC-1 Simple/Main picture syntax, SMPTE 421M sections 7 and 8.7. */
#ifndef RWMV3_H
#define RWMV3_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct
{
   const uint8_t *data;
   size_t pos, bits;
   int error;
} rwmv_bits;

static unsigned rwmv_get(rwmv_bits *b, unsigned n)
{
   unsigned x = 0;
   if (n > b->bits - b->pos)
   {
      b->error = 1;
      return 0;
   }
   while (n--)
   {
      size_t p = b->pos++;
      x = x * 2 + ((b->data[p >> 3] >> (7 - (p & 7))) & 1);
   }
   return x;
}

/* Table 81. Tiles with two set bits use the triangular ordering of bit pairs.
 * The complement escape reuses the same short codes. */
static unsigned rwmv_tile(rwmv_bits *b)
{
   static const uint8_t pairs[] = {
         3, 5, 6, 9, 10, 12, 17, 18, 20, 24, 33, 34, 36, 40, 48};
   unsigned mask = 0, code;
   if (rwmv_get(b, 1))
      return 0;
   code = rwmv_get(b, 3);
   if (code == 1)
   {
      if (!rwmv_get(b, 1))
      {
         unsigned v = rwmv_get(b, 5);
         unsigned k = v, count = 0;
         while (k)
         {
            count += k & 1;
            k >>= 1;
         }
         if (count != 2 && count != 3)
            b->error = 1;
         return v + (count == 2 ? 32 : 0);
      }
      mask = 63;
      if (rwmv_get(b, 1))
         return mask;
      code = rwmv_get(b, 3);
   }
   if (code >= 2)
      return mask ^ (1u << (code - 2));
   if (code || (code = rwmv_get(b, 4)) >= 15)
   {
      b->error = 1;
      return 0;
   }
   return mask ^ pairs[code];
}

static void rwmv_line(rwmv_bits *b, uint8_t *out, unsigned n, unsigned stride)
{
   unsigned i, present = rwmv_get(b, 1);
   for (i = 0; i < n; i++)
      out[i * stride] = present ? rwmv_get(b, 1) : 0;
}

/* Returns one for raw planes, whose bits follow in the macroblocks. */
static int rwmv_plane(rwmv_bits *b, uint8_t *out, unsigned w, unsigned h)
{
   unsigned invert = rwmv_get(b, 1);
   unsigned mode = rwmv_get(b, 2);
   unsigned i, x, y, n = w * h;
   int diff = 0;
   if (!mode)
   {
      diff = 1;
      if (rwmv_get(b, 1))
         mode = 2;
      else if (rwmv_get(b, 1))
         mode = 3;
      else
         return 1;
   }
   if (mode == 1)
   {
      if (rwmv_get(b, 1))
         for (x = 0; x < w; x++)
            rwmv_line(b, out + x, h, w);
      else
         for (y = 0; y < h; y++)
            rwmv_line(b, out + y * w, w, 1);
   }
   else if (mode == 2)
   {
      if (n & 1)
         out[0] = rwmv_get(b, 1);
      for (i = n & 1; i < n; i += 2)
      {
         unsigned a = rwmv_get(b, 1), c = a;
         if (a && !rwmv_get(b, 1))
         {
            c = rwmv_get(b, 1);
            a = !c;
         }
         out[i] = a;
         out[i + 1] = c;
      }
   }
   else
   {
      unsigned tw = h % 3 == 0 && w % 3 ? 2 : 3;
      unsigned th = 6 / tw, left = w % tw, top = h % th;
      for (y = top; y < h; y += th)
         for (x = left; x < w; x += tw)
         {
            unsigned k = rwmv_tile(b);
            for (i = 0; i < 6; i++)
               out[(y + i / tw) * w + x + i % tw] = (k >> i) & 1;
         }
      for (x = 0; x < left; x++)
         rwmv_line(b, out + x, h, w);
      if (top && w > left)
         rwmv_line(b, out + left, w - left, 1);
   }
   if (diff)
   {
      for (i = 0; i < n; i++)
      {
         unsigned pred = invert;
         if (i % w && (i < w || out[i - 1] == out[i - w]))
            pred = out[i - 1];
         else if (i && !(i % w))
            pred = out[i - w];
         out[i] ^= pred;
      }
   }
   else if (invert)
      for (i = 0; i < n; i++)
         out[i] ^= 1;
   return 0;
}

enum
{
   RWMV_ONE,
   RWMV_MIXED,
   RWMV_HALF,
   RWMV_BILINEAR
};

typedef struct
{
   unsigned inter, pqindex, pq, half, uniform, range, mv, intensity;
   unsigned scale, shift, raw_mv, raw_skip, mvtab, cbptab;
   unsigned dq, profile, edge, bilevel, altpq, ttmbf, ttfrm;
   unsigned ac, ac2, dc;
} rwmv_picture;

static unsigned rwmv_unary(rwmv_bits *b, unsigned max, unsigned stop)
{
   unsigned n = 0;
   while (n < max && rwmv_get(b, 1) != stop)
      n++;
   return n;
}

/* STRUCT_C, Annex J. Reject loop filtering, multiresolution, range
 * reduction, sync markers, B pictures and explicit quantization. */
static int rwmv_sequence(const uint8_t *seq)
{
   return !(seq[0] & 0xb0) && (seq[1] & 15) == 1 && !(seq[2] & 5) &&
          (seq[3] & 0xfd) == 1 && (seq[2] & 48) != 48;
}

/* Simple/Main, no B pictures, implicit quantization, fixed resolution.
 * Caller supplies one byte per macroblock in each plane. */
static int rwmv_header(rwmv_bits *b, const uint8_t *seq, rwmv_picture *p, unsigned w,
      unsigned h, uint8_t *skip, uint8_t *mixed)
{
   static const unsigned quant[32] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 6, 7, 8, 9, 10, 11,
         12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 27, 29, 31};
   static const unsigned modes[2][4] = {
         {RWMV_ONE, RWMV_MIXED, RWMV_HALF, RWMV_BILINEAR},
         {RWMV_BILINEAR, RWMV_ONE, RWMV_HALF, RWMV_MIXED}};
   unsigned dq = (seq[2] >> 4) & 3;
   memset(p, 0, sizeof(*p));
   rwmv_get(b, 2 + ((seq[3] >> 1) & 1));
   p->inter = rwmv_get(b, 1);
   if (!p->inter)
      rwmv_get(b, 7);
   p->pqindex = rwmv_get(b, 5);
   if (!p->pqindex)
      return 0;
   p->pq = quant[p->pqindex];
   p->uniform = p->pqindex <= 8;
   if (p->uniform)
      p->half = rwmv_get(b, 1);
   if (seq[2] & 64)
      p->range = rwmv_unary(b, 3, 0);
   if (p->inter)
   {
      unsigned m = rwmv_unary(b, 4, 1);
      if (m == 3)
      {
         p->intensity = 1;
         m = rwmv_unary(b, 3, 1);
         p->scale = rwmv_get(b, 6);
         p->shift = rwmv_get(b, 6);
      }
      p->mv = modes[p->pq > 12][m == 4 ? 3 : m];
      if (p->mv == RWMV_MIXED)
         p->raw_mv = rwmv_plane(b, mixed, w, h);
      p->raw_skip = rwmv_plane(b, skip, w, h);
      p->mvtab = rwmv_get(b, 2);
      p->cbptab = rwmv_get(b, 2);
      if (dq == 2 || (dq && rwmv_get(b, 1)))
      {
         p->dq = 1;
         if (dq == 1)
            p->profile = rwmv_get(b, 2);
         if (p->profile == 1 || p->profile == 2)
            p->edge = rwmv_get(b, 2);
         if (p->profile == 3)
            p->bilevel = rwmv_get(b, 1);
         if (p->profile != 3 || p->bilevel)
         {
            unsigned d = rwmv_get(b, 3);
            p->altpq = d == 7 ? rwmv_get(b, 5) : p->pq + d + 1;
         }
      }
      p->ttmbf = !(seq[2] & 8) || rwmv_get(b, 1);
      if (p->ttmbf && (seq[2] & 8))
         p->ttfrm = rwmv_get(b, 2);
   }
   p->ac = rwmv_get(b, 1) ? 1 + rwmv_get(b, 1) : 0;
   p->ac2 = p->inter ? p->ac : (rwmv_get(b, 1) ? 1 + rwmv_get(b, 1) : 0);
   p->dc = rwmv_get(b, 1);
   return !b->error;
}
#endif
