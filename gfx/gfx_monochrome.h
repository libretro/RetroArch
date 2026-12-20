#ifndef GFX_MONOCHROME_H
#define GFX_MONOCHROME_H

#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#define GFX_MONO_SIDE 256
struct gfx_mono_work
{
   uint32_t pixels[GFX_MONO_SIDE * GFX_MONO_SIDE];
   uint16_t hits[GFX_MONO_SIDE * 8][96];
   uint8_t counts[GFX_MONO_SIDE * 8];
};

/* Collect edge crossings only on the scanlines touched by each edge.
 * Half-open intervals avoid counting a shared vertex twice. */
static bool gfx_mono_outline(struct gfx_mono_work *work,
      const uint32_t *points, unsigned count)
{
   unsigned i, first = 0, y;
   memset(work->counts, 0, sizeof(work->counts));
   for (i = 0; i < count; i++)
   {
      uint32_t a = points[i], b;
      int x0, y0, x1, y1, row;
      if (a & (1u << 26))
         first = i;
      b = i+1 == count || (points[i+1] & (1u << 26))
            ? points[first] : points[i+1];
      if ((a & 0x3ffe000u) > (b & 0x3ffe000u))
      {
         uint32_t temp = a;
         a = b;
         b = temp;
      }
      x0 = a & 8191;
      x1 = b & 8191;
      y0 = (a >> 13) & 8191;
      y1 = (b >> 13) & 8191;
      for (row = y0/2; row < y1/2; row++)
      {
         unsigned j = work->counts[row];
         uint16_t *hits = work->hits[row];
         int x = (x0*(y1-y0) + (2*row+1-y0)*(x1-x0) + (y1-y0)/2) / (y1-y0);
         if (j == ARRAY_SIZE(work->hits[0]))
            return false;
         work->counts[row]++;
         while (j && hits[j-1] > x)
         {
            hits[j] = hits[j-1];
            j--;
         }
         hits[j] = (uint16_t)x;
      }
   }

   /* Even-odd fill preserves holes. Sum 16 horizontal coverage units
    * on each of eight subrows, keeping transparent texels white. */
   for (y = 0; y < GFX_MONO_SIDE; y++)
   {
      unsigned row, x;
      uint8_t coverage[GFX_MONO_SIDE] = {0};
      for (row = y*8; row < y*8+8; row++)
      {
         const uint16_t *hits = work->hits[row];
         for (i = 1; i < work->counts[row]; i += 2)
         {
            unsigned start = hits[i-1], end = hits[i];
            unsigned last;
            if (start == end)
               continue;
            last = (end - 1) >> 4;
            x = start >> 4;
            if (x == last)
               coverage[x] += end - start;
            else
            {
               /* Only the endpoints can have partial coverage. */
               coverage[x] += 16 - (start & 15);
               for (x++; x < last; x++)
                  coverage[x] += 16;
               coverage[last] += end - (last << 4);
            }
         }
      }
      for (x = 0; x < GFX_MONO_SIDE; x++)
      {
         unsigned alpha = (coverage[x]*255u + 64) >> 7;
         work->pixels[y*GFX_MONO_SIDE+x] = (alpha << 24) | 0xffffffu;
      }
   }
   return true;
}

#endif
