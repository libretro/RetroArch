#ifndef GFX_MONO_EDGE_H
#define GFX_MONO_EDGE_H

#include <stdint.h>
#include <retro_miscellaneous.h>

/* Only contour starts store absolute x and y. Short edges
 * store biased 8-bit x and 7-bit y deltas in one word. Decode directly
 * into the rasterizers' 13:13 coordinates without an unpack buffer. */
static INLINE uint32_t gfx_mono_vertex(const uint16_t **stream,
      const uint16_t **resume, uint32_t prev)
{
   unsigned word = *(*stream)++;
   if (word & 0x8000)
   {
      uint32_t y;
      /* One signed axis delta. */
      if (word > 0x9000 && word < 0xc000)
      {
         if (word < 0xac00)
            return prev + word - 0x9e00u;
         return prev + (((uint32_t)word - 0xb600u) << 13);
      }
      y = *(*stream)++;
      /* The low word of a long delta is data, even when its high
       * bits resemble a contour marker. Undo the bias modulo 2^32. */
      if (word < 0xc000)
         return prev + ((uint32_t)word << 16) + y - UINT32_C(0x84000000);
      /* A contour can borrow an earlier sequence of deltas.
       * The next contour start terminates the run in both streams. */
      if (word >= 0xe000)
      {
         /* The high three bits of the 13-bit coordinate's word
          * extend the backward distance beyond 65535 words. */
         uint32_t distance = **stream | ((y >> 13) << 16);
         y &= 8191;
         *resume = *stream + 1;
         *stream -= distance;
      }
      return (y << 13) | (word & 8191);
   }
   return prev + (word & 255) - 128 + ((uint32_t)(word >> 8) << 13) - (64u << 13);
}

/* Close each contour without reading beyond the current icon's range. */
static INLINE void gfx_mono_edge(const uint16_t **stream,
      const uint16_t **resume, unsigned remaining,
      uint32_t *first, uint32_t *next, uint32_t *a, uint32_t *b)
{
   *a = *next;
   if (remaining == 1)
      *b = *first;
   else
   {
      unsigned start = (**stream & 0xc000) == 0xc000;
      if (start && *resume)
      {
         *stream = *resume;
         *resume = NULL;
      }
      *next = gfx_mono_vertex(stream, resume, *a);
      if (start)
      {
         *b = *first;
         *first = *next;
      }
      else
         *b = *next;
   }
}
#endif
