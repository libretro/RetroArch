#ifndef GFX_MONOCHROME_H
#define GFX_MONOCHROME_H

#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#define GFX_MONO_SIDE 256
#define GFX_MONO_BAND (GFX_MONO_SIDE / 2)
#define GFX_MONO_CROSSINGS 96
struct gfx_mono_work
{
   uint32_t pixels[GFX_MONO_SIDE * GFX_MONO_SIDE];
   uint16_t hits[GFX_MONO_BAND * 8 * GFX_MONO_CROSSINGS];
   uint8_t counts[GFX_MONO_SIDE * 8];
};

/* Collect edge crossings only on the scanlines touched by each edge.
 * Half-open intervals avoid counting a shared vertex twice. */
static bool gfx_mono_band(struct gfx_mono_work *work,
      const uint32_t *points, unsigned count, int offset, int rows, unsigned stride)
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
      y0 = (int)((a >> 13) & 8191) - offset;
      y1 = (int)((b >> 13) & 8191) - offset;
      if (y1 < 2 || y0 >= rows * 16)
         continue;
      x0 = a & 8191;
      x1 = b & 8191;
      for (row = MAX(0,y0/2); row < MIN(rows * 8,y1/2); row++)
      {
         unsigned j = work->counts[row];
         uint16_t *hits = work->hits + row*stride;
         int x = (x0*(y1-y0) + (2*row+1-y0)*(x1-x0) + (y1-y0)/2) / (y1-y0);
         if (j == stride)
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
   for (y = 0; y < (unsigned)rows; y++)
   {
      unsigned row, x;
      uint64_t blocks[GFX_MONO_SIDE/8] = {0};
      unsigned char *coverage = (unsigned char*)blocks;
      for (row = y*8; row < y*8+8; row++)
      {
         const uint16_t *hits = work->hits + row*stride;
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
               /* Each byte accumulates at most 8 * 16 units, so a
                * word addition cannot carry into an adjacent pixel.
                * Load the end masks in memory order on either endian. */
               static const unsigned char values[24] = {
                  0,0,0,0,0,0,0,0, 16,16,16,16,16,16,16,16, 0,0,0,0,0,0,0,0
               };
               uint64_t head, tail;
               coverage[x] += 16 - (start & 15);
               x++;
               memcpy(&head, values + 8 - (x & 7), sizeof(head));
               memcpy(&tail, values + 16 - (last & 7), sizeof(tail));
               if ((x >> 3) == (last >> 3))
                  blocks[x >> 3] += head & tail;
               else
               {
                  blocks[x >> 3] += head;
                  for (x = (x | 7) + 1; x + 8 <= last; x += 8)
                     blocks[x >> 3] += UINT64_C(0x1010101010101010);
                  blocks[last >> 3] += tail;
               }
               coverage[last] += end - (last << 4);
            }
         }
      }
      for (x = 0; x < GFX_MONO_SIDE; x++)
      {
         unsigned alpha = (coverage[x]*255u + 64) >> 7;
         work->pixels[(offset/16+y)*GFX_MONO_SIDE+x] = (alpha << 24) | 0xffffffu;
      }
   }
   return true;
}

/* Try the full canvas with half the crossing capacity per subrow.
 * Dense outlines retry in two bands with the original 96 crossings.
 * The first pass checks every row before writing any pixels. */
static bool gfx_mono_outline(struct gfx_mono_work *work,
      const uint32_t *points, unsigned count)
{
   int y;
   if (gfx_mono_band(work, points, count, 0, GFX_MONO_SIDE, GFX_MONO_CROSSINGS / 2))
      return true;
   for (y = 0; y < GFX_MONO_SIDE; y += GFX_MONO_BAND)
      if (!gfx_mono_band(work, points, count, y * 16, GFX_MONO_BAND, GFX_MONO_CROSSINGS))
         return false;
   return true;
}

#endif
