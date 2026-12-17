/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: MIT
 */
#include <formats/rjp2.h>
#include "../rmq.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

struct jp_bits
{
   const uint8_t *p, *end;
   unsigned remaining, byte, error;
};

static unsigned jp_bits(struct jp_bits *b, unsigned n)
{
   unsigned value = 0;
   while (n--)
   {
      if (!b->remaining)
      {
         if (b->p == b->end)
         {
            b->error = 1;
            return 0;
         }
         b->remaining = b->byte == 255 ? 7 : 8;
         b->byte = *b->p++;
      }
      value = (value << 1) | ((b->byte >> --b->remaining) & 1);
   }
   return value;
}

struct jp_node
{
   unsigned low, known;
};
/* One tree for block inclusion and one for leading zero bit planes. */
static unsigned jp_tree(struct jp_bits *bits, struct jp_node *tree, unsigned w, unsigned h,
                        unsigned x, unsigned y, unsigned limit)
{
   struct jp_node *path[16];
   unsigned n = 0, value = 0;
   for (;;)
   {
      path[n++] = tree + y * w + x;
      if (w == 1 && h == 1)
         break;
      tree += w * h;
      w = (w + 1) / 2;
      h = (h + 1) / 2;
      x /= 2;
      y /= 2;
   }
   while (n)
   {
      struct jp_node *node = path[--n];
      if (node->low < value)
         node->low = value;
      while (!node->known && node->low < limit)
      {
         if (jp_bits(bits, 1))
            node->known = 1;
         else
            node->low++;
      }
      value = node->low;
   }
   return value;
}

struct jp_sample
{
   int mag, sign, seen, refined;
};

/* Neighbour classes for the three orientations (T.800, table D.1). */
static unsigned jp_context(struct jp_sample *p, int pitch, int band)
{
   int h = !!p[-1].sign + !!p[1].sign, v = !!p[-pitch].sign + !!p[pitch].sign;
   int d = !!p[-pitch - 1].sign + !!p[-pitch + 1].sign + !!p[pitch - 1].sign +
           !!p[pitch + 1].sign;
   if (band == 3)
   {
      int hv = h + v;
      if (d >= 3)
         return 8;
      if (d == 2)
         return hv ? 7 : 6;
      if (d == 1)
         return hv >= 2 ? 5 : 3 + hv;
      return hv >= 2 ? 2 : hv;
   }
   if (band == 1)
   {
      int tmp = h;
      h = v;
      v = tmp;
   }
   if (h == 2)
      return 8;
   if (h == 1)
      return v ? 7 : 5 + !!d;
   return v ? 2 + v : (d > 2 ? 2 : d);
}

static void jp_sign(struct rmq_decoder *mq, uint8_t *ctx, struct jp_sample *p, int pitch,
                    int weight)
{
   int h = p[-1].sign + p[1].sign, v = p[-pitch].sign + p[pitch].sign;
   int flip = h < 0 || (!h && v < 0);
   unsigned i;
   h = (h > 0) - (h < 0);
   v = (v > 0) - (v < 0);
   if (flip)
   {
      h = -h;
      v = -v;
   }
   i = h ? 12 + v : 9 + v;
   p->sign = (rmq_symbol(mq, ctx + i) ^ flip) ? -1 : 1;
   p->mag = weight + weight / 2;
}

/* Decode the cleanup, significance-propagation and refinement passes in
 * stripe order. Magnitudes use one fractional bit for reconstruction. */
static int jp_block(const uint8_t *src, unsigned len, unsigned passes, int planes, int band,
                    int w, int h, float step, float *dest, unsigned stride)
{
   uint8_t contexts[19] = {4};
   struct rmq_decoder mq;
   int pitch = w + 2, pass, bitplane = planes - 1;
   struct jp_sample *grid;
   if (!len || planes < 1 || planes > 28 || passes > (unsigned)(3 * planes - 2))
      return 0;
   grid = (struct jp_sample *)calloc((h + 2) * pitch, sizeof(*grid));
   if (!grid)
      return 0;
   mq.pos = src;
   mq.end = src + len;
   mq.c = (unsigned)*src << 16;
   mq.a = 0x8000;
   rmq_byte(&mq);
   mq.c <<= 7;
   mq.bits -= 7;
   contexts[17] = 3;
   contexts[18] = 46;
   for (pass = 0; pass < (int)passes; pass++)
   {
      int kind = (pass + 2) % 3, stripe, x, y, weight = 2 << bitplane;
      for (stripe = 0; stripe < h; stripe += 4)
         for (x = 0; x < w; x++)
         {
            struct jp_sample *p = grid + (stripe + 1) * pitch + x + 1;
            int k = 0, run = 0, count = h - stripe < 4 ? h - stripe : 4;
            if (kind == 2 && count == 4)
            {
               for (y = 0; y < 4; y++)
                  if (p[y * pitch].sign || p[y * pitch].seen ||
                      jp_context(p + y * pitch, pitch, band))
                     break;
               if (y == 4)
               {
                  if (!rmq_symbol(&mq, contexts + 17))
                     continue;
                  k = rmq_symbol(&mq, contexts + 18) << 1;
                  k += rmq_symbol(&mq, contexts + 18);
                  p += k * pitch;
                  run = 1;
               }
            }
            for (; k < count; k++, p += pitch)
            {
               unsigned zc = jp_context(p, pitch, band);
               if (kind == 1)
               {
                  if (p->sign && !p->seen)
                  {
                     unsigned cx = p->refined ? 16 : 14 + !!zc;
                     p->mag += (rmq_symbol(&mq, contexts + cx) ? 1 : -1) * (weight / 2);
                     p->refined = 1;
                  }
               }
               else if (!p->sign && !p->seen && (kind == 2 || zc))
               {
                  if (run || rmq_symbol(&mq, contexts + zc))
                     jp_sign(&mq, contexts, p, pitch, weight);
                  run = 0;
                  if (!kind)
                     p->seen = 1;
               }
               if (kind == 2)
                  p->seen = 0;
            }
         }
      if (kind == 2)
         bitplane--;
   }
   {
      int x, y;
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            struct jp_sample *p = grid + (y + 1) * pitch + x + 1;
            dest[y * stride + x] = p->sign * p->mag * (0.5f * step);
         }
   }
   free(grid);
   return 1;
}

struct jp_header
{
   unsigned x, y, w, h, passes, length;
   int planes, band;
   float step;
};
struct jp_image
{
   unsigned w, h, n, levels, mct, guard, blockw, blockh;
   unsigned quant[31];
   float *plane[3];
};

static unsigned jp_passes(struct jp_bits *b)
{
   unsigned v;
   if (!jp_bits(b, 1))
      return 1;
   if (!jp_bits(b, 1))
      return 2;
   v = jp_bits(b, 2);
   if (v != 3)
      return 3 + v;
   v = jp_bits(b, 5);
   if (v != 31)
      return 6 + v;
   return 37 + jp_bits(b, 7);
}

static unsigned jp_dim(unsigned n, unsigned shift)
{
   return (n + (1u << shift) - 1) >> shift;
}

/* The one-layer profile has one header and at most one segment per block.
 * All block headers precede the compressed block bodies in this packet. */
static int jp_packet(struct jp_image *im, const uint8_t **cursor, const uint8_t *end,
                     unsigned res, unsigned comp)
{
   struct jp_bits b = {0};
   unsigned level = im->levels - res, rw = jp_dim(im->w, level), rh = jp_dim(im->h, level);
   unsigned lw = (rw + 1) / 2, lh = (rh + 1) / 2, band, count = 0;
   unsigned cap = 3 * (1 + (rw + im->blockw - 1) / im->blockw) *
                  (1 + (rh + im->blockh - 1) / im->blockh);
   struct jp_header *blocks;
   b.p = *cursor;
   b.end = end;
   if (!jp_bits(&b, 1))
   {
      *cursor = b.p;
      return !b.error;
   }
   blocks = (struct jp_header *)calloc(cap, sizeof(*blocks));
   if (!blocks)
      return 0;
   for (band = res ? 1 : 0; band <= (res ? 3u : 0u); band++)
   {
      unsigned width = res ? ((band & 1) ? rw - lw : lw) : rw;
      unsigned height = res ? ((band & 2) ? rh - lh : lh) : rh;
      unsigned nx = (width + im->blockw - 1) / im->blockw,
               ny = (height + im->blockh - 1) / im->blockh;
      unsigned nodes = 0, tw = nx, th = ny, x, y;
      unsigned q = im->quant[res ? 3 * res - 3 + band : 0], exp = q >> 11;
      float step = (float)ldexp(1.0 + (q & 2047) / 2048.0,
                                8 + (int)!!(band & 1) + (int)!!(band & 2) - (int)exp);
      struct jp_node *trees;
      if (!nx || !ny)
         continue;
      for (;;)
      {
         nodes += tw * th;
         if (tw == 1 && th == 1)
            break;
         tw = (tw + 1) / 2;
         th = (th + 1) / 2;
      }
      trees = (struct jp_node *)calloc(2 * nodes, sizeof(*trees));
      if (!trees)
         goto fail;
      for (y = 0; y < ny; y++)
         for (x = 0; x < nx; x++)
         {
            unsigned z, nbits = 3, passes;
            struct jp_header *bh;
            if (jp_tree(&b, trees, nx, ny, x, y, 1))
               continue;
            z = jp_tree(&b, trees + nodes, nx, ny, x, y, 32);
            bh = &blocks[count++];
            bh->passes = passes = jp_passes(&b);
            while (jp_bits(&b, 1) && nbits < 31)
               nbits++;
            while ((passes >>= 1))
               nbits++;
            if (nbits > 31 || b.error)
            {
               free(trees);
               goto fail;
            }
            bh->length = jp_bits(&b, nbits);
            bh->planes = (int)exp + (int)im->guard - 1 - (int)z;
            bh->x = x * im->blockw;
            bh->y = y * im->blockh;
            bh->w = width - bh->x;
            if (bh->w > im->blockw)
               bh->w = im->blockw;
            bh->h = height - bh->y;
            if (bh->h > im->blockh)
               bh->h = im->blockh;
            if (band & 1)
               bh->x += lw;
            if (band & 2)
               bh->y += lh;
            bh->band = band;
            bh->step = step;
         }
      free(trees);
   }
   if (b.byte == 255)
   {
      if (b.p == end)
         goto fail;
      b.p++;
   }
   if (b.error)
      goto fail;
   for (band = 0; band < count; band++)
   {
      struct jp_header *bh = blocks + band;
      if (bh->length > (size_t)(end - b.p) ||
          !jp_block(b.p, bh->length, bh->passes, bh->planes, bh->band, bh->w, bh->h, bh->step,
                    im->plane[comp] + bh->y * im->w + bh->x, im->w))
         goto fail;
      b.p += bh->length;
   }
   *cursor = b.p;
   free(blocks);
   return 1;
fail:
   free(blocks);
   return 0;
}

/* Inverse lifting, symmetric extension at both ends (origin zero). */
static void jp_line(float *dst, unsigned stride, unsigned n, float *tmp)
{
   static const float lifting[] = {0.443506852f, 0.882911076f, -0.052980119f, -1.586134342f};
   unsigned i, k, low = (n + 1) / 2;
   if (n < 2)
      return;
   for (i = 0; i < n; i++)
      tmp[i] = (i & 1) ? dst[(low + i / 2) * stride] / 1.230174105f
                       : dst[(i / 2) * stride] * 1.230174105f;
   for (k = 0; k < 4; k++)
      for (i = k % 2; i < n; i += 2)
         tmp[i] -= lifting[k] * (tmp[i ? i - 1 : 1] + tmp[i + 1 < n ? i + 1 : i - 1]);
   for (i = 0; i < n; i++)
      dst[i * stride] = tmp[i];
}

static unsigned jp_word(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}
static uint32_t jp_long(const uint8_t *p)
{
   return ((uint32_t)jp_word(p) << 16) | jp_word(p + 2);
}

static unsigned jp_byte(float f)
{
   if (f <= -128)
      return 0;
   if (f >= 127)
      return 255;
   return (unsigned)(128.5f + f);
}

static int jp_finish_tile(struct jp_image *im,uint32_t *out,unsigned stride)
{
   unsigned w=im->w,h=im->h,c,r,i;
   float *tmp;
   tmp = (float *)malloc((w > h ? w : h) * sizeof(float));
   if (!tmp)
      return 0;
   for (c = 0; c < im->n; c++)
      for (r = 1; r <= im->levels; r++)
      {
         unsigned rw = jp_dim(w, im->levels - r), rh = jp_dim(h, im->levels - r);
         for (i = 0; i < rh; i++)
            jp_line(im->plane[c] + i * w, 1, rw, tmp);
         for (i = 0; i < rw; i++)
            jp_line(im->plane[c] + i, w, rh, tmp);
      }
   for (i = 0; i < w * h; i++)
   {
      float a = im->plane[0][i], b = a, d = a;
      if (im->n == 3)
      {
         b = im->plane[1][i];
         d = im->plane[2][i];
         if (im->mct)
         {
            float y = a, cb = b, cr = d;
            a = y + 1.402f * cr;
            b = y - 0.344136f * cb - 0.714136f * cr;
            d = y + 1.772f * cb;
         }
      }
      out[(i/w)*stride+i%w] = (jp_byte(a) << 16) | (jp_byte(b) << 8) | jp_byte(d);
   }
   free(tmp);
   return 1;
}

static int jp_codestream(struct jp_image *im, const uint8_t *p, const uint8_t *end,uint32_t *out)
{
   int siz = 0, cod = 0, qcd = 0;
   unsigned c,width=im->w,height=im->h,tw=0,th=0,cols=0,rows=0,tile=0,done=0;
   unsigned r;
   struct tile_state { struct jp_image image; unsigned packet,part; } *tiles=NULL;
   int ok=0;
   const uint8_t *tile_end = NULL;
   if (end - p < 2 || jp_word(p) != 0xff4f)
      goto fail;
   p += 2;
   while (end - p >= 4)
   {
      unsigned marker = jp_word(p), length = jp_word(p + 2);
      const uint8_t *s = p + 4;
      if (marker == 0xff93)
      {
         struct tile_state *ts;
         unsigned total=(im->levels+1)*im->n;
         if (!tiles || !tile_end || p+2>tile_end) goto fail;
         ts=tiles+tile;
         p+=2;
         while (p<tile_end && ts->packet<total)
         {
            if (!jp_packet(&ts->image,&p,tile_end,ts->packet/im->n,ts->packet%im->n)) goto fail;
            ts->packet++;
         }
         if (p!=tile_end) goto fail;
         tile_end=NULL;
         if (ts->packet==total)
         {
            if (!jp_finish_tile(&ts->image,out+(tile/cols)*th*width+(tile%cols)*tw,width)) goto fail;
            for (c=0;c<im->n;c++) {free(ts->image.plane[c]);ts->image.plane[c]=NULL;}
            done++;
         }
         if (end-p>=2 && jp_word(p)==0xffd9) {ok=done==cols*rows;break;}
         continue;
      }
      if (length < 2 || (size_t)length + 2 > (size_t)(end - p))
         goto fail;
      if (marker == 0xff51)
      {
         if (siz || length < 41 || jp_word(s) || jp_long(s + 2) != im->w ||
             jp_long(s + 6) != im->h || jp_long(s + 10) || jp_long(s + 14) ||
             !jp_long(s + 18) || !jp_long(s + 22) || jp_long(s + 26) ||
             jp_long(s + 30))
            goto fail;
         im->n = jp_word(s + 34);
         if ((im->n != 1 && im->n != 3) || length != 38 + 3 * im->n)
            goto fail;
         for (c = 0; c < im->n; c++)
         {
            if (memcmp(s + 36 + 3 * c, "\7\1\1", 3))
               goto fail;
         }
         tw=jp_long(s+18); th=jp_long(s+22);
         if (tw>width) tw=width;
         if (th>height) th=height;
         cols=1+(width-1)/tw; rows=1+(height-1)/th;
         if (cols>65535/rows) goto fail;
         siz = 1;
      }
      else if (marker == 0xff52)
      {
         if (!siz || cod || length != 12 || s[0] || s[1]>1 || jp_word(s + 2) != 1 || s[4] > 1 ||
             (s[4] && im->n != 3) || s[5] > 10 || s[6] > 6 || s[7] > 6 || s[6] + s[7] > 8 ||
             s[8] || s[9])
            goto fail;
         im->levels = s[5];
         im->mct = s[4];
         im->blockw = 4u << s[6];
         im->blockh = 4u << s[7];
         cod = 1;
      }
      else if (marker == 0xff5c)
      {
         unsigned bands = 1 + 3 * im->levels;
         if (!cod || qcd || length != 3 + 2 * bands || (s[0] & 31) != 2)
            goto fail;
         im->guard = s[0] >> 5;
         for (r = 0; r < bands; r++)
            im->quant[r] = jp_word(s + 1 + 2 * r);
         qcd = 1;
      }
      else if (marker == 0xff90)
      {
         unsigned bytes;
         struct tile_state *ts;
         if (!siz || !cod || !qcd || tile_end || length!=10) goto fail;
         if ((cols>1 && tw%(1u<<im->levels)) || (rows>1 && th%(1u<<im->levels))) goto fail;
         if (!tiles && !(tiles=(struct tile_state*)calloc(cols*rows,sizeof(*tiles)))) goto fail;
         tile=jp_word(s);
         if (tile>=cols*rows) goto fail;
         ts=tiles+tile;
         if (ts->part!=s[6] || ts->packet==(im->levels+1)*im->n) goto fail;
         if (!ts->part++)
         {
            unsigned w=width-(tile%cols)*tw,h=height-(tile/cols)*th;
            ts->image=*im;
            ts->image.w=w<tw ? w : tw;
            ts->image.h=h<th ? h : th;
            for (c=0;c<im->n;c++)
               if (!(ts->image.plane[c]=(float*)calloc((size_t)ts->image.w*ts->image.h,sizeof(float)))) goto fail;
         }
         bytes=jp_long(s+2);
         if (bytes<14 || bytes>(size_t)(end-p)) goto fail;
         tile_end = p + bytes;

      }
      else if (marker != 0xff64)
         goto fail;
      p += length + 2;
   }
fail:
   if (tiles)
   {
      for (tile=0;tile<cols*rows;tile++)
         for (c=0;c<im->n;c++) free(tiles[tile].image.plane[c]);
      free(tiles);
   }
   return ok;
}

uint32_t *rjp2_decode(const uint8_t *src, size_t size, unsigned w, unsigned h)
{
   struct jp_image im;
   uint32_t *out = NULL;
   if (!src || size < 2 || !w || !h || w > 8192 || h > 8192 || w > 8388608 / h)
      return NULL;
   memset(&im, 0, sizeof(im));
   im.w = w;
   im.h = h;
   if (jp_word(src) != 0xff4f)
   {
      while (size >= 8)
      {
         size_t bytes = jp_long(src);
         if (!bytes)
            bytes = size;
         if (bytes < 8 || bytes > size)
            return NULL;
         if (!memcmp(src + 4, "jp2c", 4))
         {
            src += 8;
            size = bytes - 8;
            break;
         }
         src += bytes;
         size -= bytes;
      }
   }
   out=(uint32_t*)malloc((size_t)w*h*sizeof(*out));
   if (out && !jp_codestream(&im,src,src+size,out)) {free(out);out=NULL;}
   return out;
}
