/* Sorenson Video 1, QuickTime frame code 0x20. MIT license.
 * Format description: https://multimedia.cx/svq1-format.txt */
#ifndef RSVQ1_H
#define RSVQ1_H
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "rsvq1_tables.h"

typedef struct
{
   const uint8_t *data;
   size_t bit, end;
   int error;
} svq1_bits;

typedef struct
{
   int x, y;
} svq1_mv;
typedef struct
{
   unsigned w, h, stride[3], rows[3];
   size_t offset[3], size;
   svq1_mv *motion;
   uint8_t *ref, *work, *frame;
   int ready;
} svq1_t;

static void svq1_free(svq1_t *s)
{
   if (!s)
      return;
   free(s->ref);
   free(s->work);
   free(s->motion);
   free(s);
}

static svq1_t *svq1_open(unsigned w, unsigned h)
{
   unsigned i;
   svq1_t *s;
   if (!w || !h || w > 4095 || h > 4095)
      return NULL;
   s = (svq1_t *)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->w = w;
   s->h = h;
   for (i = 0; i < 3; i++)
   {
      s->stride[i] = ((i ? (w + 3) / 4 : w) + 15) & ~15u;
      s->rows[i] = ((i ? (h + 3) / 4 : h) + 15) & ~15u;
      s->offset[i] = s->size;
      s->size += s->stride[i] * s->rows[i];
   }
   s->ref = (uint8_t *)malloc(s->size);
   s->work = (uint8_t *)malloc(s->size);
   s->motion = (svq1_mv *)calloc((s->stride[0] / 8 + 2) * 3, sizeof(svq1_mv));
   if (!s->ref || !s->work || !s->motion)
   {
      svq1_free(s);
      return NULL;
   }
   return s;
}

static unsigned svq1_get(svq1_bits *b, unsigned n)
{
   unsigned r = 0;
   if (n > b->end - b->bit)
   {
      b->error = 1;
      return 0;
   }
   while (n--)
   {
      size_t p = b->bit++;
      r = 2 * r + ((b->data[p / 8] >> (7 - (p & 7))) & 1);
   }
   return r;
}

static int svq1_vlc(svq1_bits *b, unsigned table)
{
   int node = svq1_root[table];
   do
   {
      node = svq1_tree[node + svq1_get(b, 1)];
      if (!node)
      {
         b->error = 1;
         return 0;
      }
   } while (node > 0);
   return ~node;
}

/* Subdivision flags are breadth first. A level halves height then
 * width on alternating steps, down to 32 leaves of four by two. */
static int svq1_vector(svq1_bits *b, uint8_t *dst, int pitch, int inter)
{
   int level, count = 1, offsets[32] = {0};
   for (level = 5; level >= 0 && count; level--)
   {
      int i, next[32], n = 0;
      int w = 4 << (level / 2), h = 2 << ((level + 1) / 2);
      for (i = 0; i < count; i++)
      {
         int stages, mean, x, y, j;
         const int8_t *cb[6];
         uint8_t *p = dst + offsets[i];
         if (level && svq1_get(b, 1))
         {
            next[n++] = offsets[i];
            next[n++] = offsets[i] + ((level & 1) ? pitch * h / 2 : w / 2);
            continue;
         }
         stages = svq1_vlc(b, 3 + 6 * inter + level) - 1;
         if (b->error || (level >= 4 && stages > 0))
            return 0;
         if (stages < 0)
            continue;
         mean = svq1_vlc(b, 1 + inter) - inter * 256;
         for (j = 0; j < stages; j++)
            cb[j] = (inter ? svq1_inter : svq1_intra) + 96 * (w * h - 8) +
                    (16 * j + svq1_get(b, 4)) * w * h;
         for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
               int v = mean + (inter ? p[y * pitch + x] : 0);
               for (j = 0; j < stages; j++)
                  v += cb[j][y * w + x];
               p[y * pitch + x] = v < 0 ? 0 : v > 255 ? 255 : v;
            }
      }
      count = n;
      memcpy(offsets, next, n * sizeof(int));
   }
   return !b->error;
}

static int svq1_median(int a, int b, int c)
{
   return a < b ? (c < a ? a : c > b ? b : c) : (c < b ? b : c > a ? a : c);
}

static int svq1_component(svq1_bits *b, int pred)
{
   int d = svq1_vlc(b, 0);
   if (d && svq1_get(b, 1))
      d = -d;
   return ((pred + d + 32) & 63) - 32;
}

static void svq1_copy(
      uint8_t *dst, const uint8_t *ref, int w, int h, int x, int y, int n, svq1_mv mv)
{
   int i, j, fx = mv.x & 1, fy = mv.y & 1;
   x += mv.x >> 1;
   y += mv.y >> 1;
   for (j = 0; j < n; j++)
   {
      int sy = y + j < 0 ? 0 : y + j >= h ? h - 1 : y + j;
      int ty = y + j + fy < 0 ? 0 : y + j + fy >= h ? h - 1 : y + j + fy;
      for (i = 0; i < n; i++)
      {
         int sx = x + i < 0 ? 0 : x + i >= w ? w - 1 : x + i;
         int tx = x + i + fx < 0 ? 0 : x + i + fx >= w ? w - 1 : x + i + fx;
         dst[j * w + i] = (ref[sy * w + sx] + ref[sy * w + tx] + ref[ty * w + sx] +
                                ref[ty * w + tx] + 2) >>
                          2;
      }
   }
}

static int svq1_plane(svq1_t *s, svq1_bits *b, int plane, int inter)
{
   int w = s->stride[plane], h = s->rows[plane], pitch = w / 8 + 2;
   int x, y;
   uint8_t *dst = s->work + s->offset[plane];
   const uint8_t *ref = s->ref + s->offset[plane];
   memset(s->motion, 0, 3 * pitch * sizeof(svq1_mv));
   for (y = 0; y < h; y += 16)
   {
      for (x = 0; x < w; x += 16)
      {
         uint8_t *p = dst + y * w + x;
         svq1_mv *v = s->motion + pitch + 1 + x / 8;
         int k, mode = 3;
         if (inter)
            for (mode = 0; mode < 3 && !svq1_get(b, 1); mode++)
            {
            }
         if (!mode || mode == 3)
         {
            int j;
            memset(v, 0, 2 * sizeof(*v));
            memset(v + pitch, 0, 2 * sizeof(*v));
            for (j = 0; j < 16; j++)
               if (mode)
                  memset(p + j * w, 0, 16);
               else
                  memcpy(p + j * w, ref + (y + j) * w + x, 16);
            if (!mode)
               continue;
         }
         else
            for (k = 0; k < (mode == 2 ? 4 : 1); k++)
            {
               int dx = k & 1, dy = k >> 1;
               svq1_mv *m = v + dx + dy * pitch;
               svq1_mv a = m[-1], t = m[-pitch], r = v[-pitch + 2];
               if (dy)
                  r = v[1 - dx];
               if (y || dy)
               {
                  a.x = svq1_median(a.x, t.x, r.x);
                  a.y = svq1_median(a.y, t.y, r.y);
               }
               m->x = svq1_component(b, a.x);
               m->y = svq1_component(b, a.y);
               if (mode == 1)
                  v[1] = v[pitch] = v[pitch + 1] = *m;
               svq1_copy(p + 8 * dx + 8 * dy * w, ref, w, h, x + dx * 8, y + dy * 8,
                     mode == 1 ? 16 : 8, *m);
            }
         if (!svq1_vector(b, p, w, mode != 3))
            return 0;
      }
      memcpy(s->motion, s->motion + 2 * pitch, pitch * sizeof(svq1_mv));
   }
   return !b->error;
}

static int svq1_decode(svq1_t *s, const uint8_t *data, size_t size)
{
   static const unsigned dims[7][2] = {{160, 120}, {128, 96}, {176, 144}, {352, 288},
         {704, 576}, {240, 180}, {320, 240}};
   svq1_bits b;
   unsigned type, i;
   if (!data || size < 5 || size > SIZE_MAX / 8)
      return 0;
   b.data = data;
   b.bit = 0;
   b.end = size * 8;
   b.error = 0;
   if (svq1_get(&b, 22) != 0x20)
      return 0;
   svq1_get(&b, 8);
   type = svq1_get(&b, 2);
   if (type == 3 || (type && !s->ready))
      return 0;
   if (!type)
   {
      unsigned code, w, h;
      svq1_get(&b, 5);
      code = svq1_get(&b, 3);
      w = code == 7 ? svq1_get(&b, 12) : dims[code][0];
      h = code == 7 ? svq1_get(&b, 12) : dims[code][1];
      if (w != s->w || h != s->h)
         return 0;
   }
   if (svq1_get(&b, 1) && (svq1_get(&b, 4) & 3))
      return 0;
   if (svq1_get(&b, 1))
   {
      svq1_get(&b, 8);
      while (svq1_get(&b, 1))
         svq1_get(&b, 8);
   }
   for (i = 0; i < 3; i++)
      if (!svq1_plane(s, &b, i, type != 0))
         return 0;
   s->frame = s->work;
   if (type != 2)
   {
      s->work = s->ref;
      s->ref = s->frame;
      s->ready = 1;
   }
   return 1;
}
#endif
