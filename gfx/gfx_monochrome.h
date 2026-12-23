#ifndef GFX_MONOCHROME_H
#define GFX_MONOCHROME_H

#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include <retro_endianness.h>

#define GFX_MONO_SIDE 256
#define GFX_MONO_BAND (GFX_MONO_SIDE / 2)
#define GFX_MONO_CROSSINGS 96
#define GFX_MONO_STRIDE 56
struct gfx_mono_work
{
   /* Keep first. xmb_monochrome_image transfers ownership via pixels. */
   uint32_t pixels[GFX_MONO_SIDE * GFX_MONO_SIDE];
   uint8_t counts[GFX_MONO_SIDE * 8];
};

/* Use byte access to store crossings in the output without aliasing
 * uint32_t pixels as uint16_t values. */
static INLINE uint16_t gfx_mono_hit(const unsigned char *p, unsigned i)
{
   uint16_t x;
   memcpy(&x, p + 2*i, sizeof(x));
   return x;
}

static INLINE void gfx_mono_set_hit(unsigned char *p, unsigned i, uint16_t x)
{
   const unsigned char *src = (const unsigned char*)&x;
   p[2*i] = src[0];
   p[2*i+1] = src[1];
}

#include "gfx_mono_edge.h"

/* Collect edge crossings only on the scanlines touched by each edge.
 * Half-open intervals avoid counting a shared vertex twice. */
static bool gfx_mono_band(struct gfx_mono_work *work,
      const uint16_t *points, unsigned count, int offset, int rows, unsigned stride, unsigned step)
{
   struct gfx_mono_resume resume = {0};
   uint32_t first, next;
   unsigned i, y;
   unsigned char *data = (unsigned char*)work->pixels;
   unsigned char *saved = data + 3 * GFX_MONO_SIDE * GFX_MONO_SIDE;
   if (rows == GFX_MONO_SIDE)
      data += sizeof(work->pixels) - GFX_MONO_SIDE * 8 * GFX_MONO_STRIDE * sizeof(uint16_t);
   memset(work->counts, 0, sizeof(work->counts));
   first = next = gfx_mono_vertex(&points, &resume, 0);
   for (i = 0; i < count; i++)
   {
      uint32_t a, b;
      int x0, y0, x1, y1, row, numerator, dx, dy;
      gfx_mono_edge(&points, &resume, count - i, &first, &next, &a, &b);
      if ((a >> 13) > (b >> 13))
      {
         uint32_t temp = a;
         a = b;
         b = temp;
      }
      y0 = (int)((a >> 13) & 8191) - offset;
      y1 = (int)((b >> 13) & 8191) - offset;
      if (y1 < 2 || y0 >= rows * 16)
         continue;
      x0 = a & 8191;
      x1 = b & 8191;
      dx = x1 - x0;
      dy = y1 - y0;
      row = MAX(0,y0/2);
      /* Each subrow advances two units. Carry the rounded numerator
       * forward and skip division altogether for vertical edges. */
      numerator = x0 * dy + (2 * row + 1 - y0) * dx + dy / 2;
      for (; row < MIN(rows * 8,y1/2); row++, numerator += 2 * dx)
      {
         unsigned j = work->counts[row];
         unsigned char *hits = data + row*stride*2;
         int x = dx ? numerator / dy : x0;
         if (j == stride)
            return false;
         work->counts[row]++;
         while (j && gfx_mono_hit(hits, j-1) > x)
         {
            gfx_mono_set_hit(hits, j, gfx_mono_hit(hits, j-1));
            j--;
         }
         gfx_mono_set_hit(hits, j, (uint16_t)x);
      }
   }

   /* Even-odd fill preserves holes. Sum 16 horizontal coverage units
    * on each of eight subrows, keeping transparent texels white. */
   for (y = 0; y < (unsigned)rows; y++)
   {
      unsigned row, x;
      uint64_t blocks[GFX_MONO_SIDE/8];
      unsigned char *coverage = (unsigned char*)blocks;
      uint64_t active;
      /* No crossings in any of the eight subrows means the whole
       * row is transparent white. */
      memcpy(&active, work->counts + y*8, sizeof(active));
      if (!active && step == 1)
      {
         if (rows == GFX_MONO_SIDE)
            for (x = 0; x < GFX_MONO_SIDE; x++)
               work->pixels[y*GFX_MONO_SIDE+x] = 0xffffffu;
         else
            memset(saved + (offset/16+y)*GFX_MONO_SIDE, 0, GFX_MONO_SIDE);
         continue;
      }
      memset(blocks, 0, sizeof(blocks));
      for (row = y*8; row < y*8+8; row++)
      {
         const unsigned char *hits = data + row*stride*2;
         for (i = 1; i < work->counts[row]; i += 2)
         {
            unsigned start = gfx_mono_hit(hits, i-1);
            unsigned end = gfx_mono_hit(hits, i);
            unsigned last;
            if (start == end)
               continue;
            last = (end - 1) >> 4;
            x = start >> 4;
            {
               /* Each byte holds at most 8 * 16 coverage units. Subtract
                * two suffixes to include both partial endpoints without
                * carrying or borrowing between adjacent bytes. */
               uint64_t full = UINT64_C(0x1010101010101010);
               uint64_t head = (full - (start & 15)) << ((x & 7) * 8);
               uint64_t tail = (full - (((end - 1) & 15) + 1)) << ((last & 7) * 8);
               if ((x >> 3) == (last >> 3))
                  blocks[x >> 3] += head - tail;
               else
               {
                  blocks[x >> 3] += head;
                  for (x = (x | 7) + 1; x + 8 <= last; x += 8)
                     blocks[x >> 3] += full;
                  blocks[last >> 3] += full - tail;
               }
            }
         }
      }
#ifdef MSB_FIRST
      for (x = 0; x < ARRAY_SIZE(blocks); x++)
         blocks[x] = retro_cpu_to_le64(blocks[x]);
#endif
      if (step > 1)
      {
         /* Accumulate in the destination row. Round each native
          * sample before averaging, exactly like menu_icon_reduce. */
         unsigned shift = step == 2 ? 1 : 2;
         unsigned side = GFX_MONO_SIDE >> shift;
         uint32_t *dst = work->pixels + (y >> shift) * side;
         if (!(y & (step - 1)))
            memset(dst, 0, side * sizeof(*dst));
         for (x = 0; x < GFX_MONO_SIDE; x++)
            coverage[x] = (coverage[x] * 255u + 64) >> 7;
         if (step == 2)
            for (x = 0; x < GFX_MONO_SIDE; x += 2)
               dst[x / 2] += coverage[x] + coverage[x + 1];
         else
            for (x = 0; x < GFX_MONO_SIDE; x += 4)
               dst[x / 4] += coverage[x] + coverage[x + 1]
                           + coverage[x + 2] + coverage[x + 3];
         if (!((y + 1) & (step - 1)))
            for (x = 0; x < side; x++)
            {
               unsigned a = (dst[x] + step * step / 2) >> (2 * shift);
               dst[x] = (a << 24) | 0xffffffu;
            }
      }
      else if (rows == GFX_MONO_SIDE)
         for (x = 0; x < GFX_MONO_SIDE; x++)
         {
            unsigned a = (coverage[x]*255u + 64) >> 7;
            work->pixels[y*GFX_MONO_SIDE+x] = (a << 24) | 0xffffffu;
         }
      else
         memcpy(saved + (offset/16+y)*GFX_MONO_SIDE, coverage, sizeof(blocks));
   }
   return true;
}

/* Keep crossings at the end of the output so completed rows can be
 * written without overwriting unread hits. A stride of 56 avoids a
 * power-of-two pitch between subrows. Denser outlines use the
 * first three quarters of the buffer for 96 crossings per subrow in
 * two bands, leaving the last quarter for one coverage byte per pixel. */
static unsigned gfx_mono_outline_size(struct gfx_mono_work *work,
      const uint16_t *points, unsigned count, unsigned side)
{
   unsigned i;
   const unsigned size = GFX_MONO_SIDE * GFX_MONO_SIDE;
   const unsigned char *coverage = (const unsigned char*)work->pixels + 3*size;
   if (side != 64 && side != 128)
      side = GFX_MONO_SIDE;
   if (gfx_mono_band(work, points, count, 0, GFX_MONO_SIDE, GFX_MONO_STRIDE,
            GFX_MONO_SIDE / side))
      return side;
   /* Dense outlines need the output space for crossings. Let the
    * uploader reduce their full-size result as usual. */
   for (i = 0; i < GFX_MONO_SIDE; i += GFX_MONO_BAND)
      if (!gfx_mono_band(work, points, count, i * 16, GFX_MONO_BAND,
               GFX_MONO_CROSSINGS, 1))
         return 0;
   /* Expanding forwards never overwrites an unread coverage byte. */
   for (i = 0; i < size; i++)
   {
      unsigned a = (coverage[i]*255u + 64) >> 7;
      work->pixels[i] = (a << 24) | 0xffffffu;
   }
   return GFX_MONO_SIDE;
}

static INLINE bool gfx_mono_outline(struct gfx_mono_work *work,
      const uint16_t *points, unsigned count)
{
   return gfx_mono_outline_size(work, points, count, GFX_MONO_SIDE) != 0;
}

#endif
