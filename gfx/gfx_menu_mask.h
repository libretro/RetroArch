#ifndef GFX_MENU_MASK_H
#define GFX_MENU_MASK_H

#include <stdlib.h>
#include <string.h>
#include <retro_inline.h>
#include <formats/image.h>

/* Compact button masks reserve room for the ordinary load. Expand
 * backwards so a rejected upload never needs another allocation. */
static INLINE void gfx_menu_mask_expand(const struct texture_image *image)
{
   uint32_t *pixels = image->pixels;
   const uint8_t *mask = (const uint8_t*)pixels;
   unsigned j = image->width * image->height;
   while (j)
   {
      j--;
      pixels[j] = ((uint32_t)mask[j] << 24) | 0xffffffu;
   }
}

/* Immutable menu sprites only. A single channel can reproduce white
 * masks exactly, including the RGB of transparent texels at the edges.
 * Keep the caller's pixels intact for the ordinary load on any failure. */
static INLINE unsigned gfx_menu_mask_size(const struct texture_image *images,
      unsigned count)
{
   unsigned i, size;
   if (!images || !count || count > 8)
      return 0;
   size = images[0].width;
   if (!size || size > 256)
      return 0;
   for (i = 0; i < count; i++)
      if (images[i].width != size || images[i].height != size
            || !images[i].pixels || images[i].fp16 || images[i].pix10
            || images[i].planar || images[i].compressed)
         return 0;

   return size;
}

/* Size is validated by gfx_menu_mask_size(). Only commit the upload
 * if every slot is white. Pitch may include GPU row padding. */
static INLINE bool gfx_menu_mask_write(const struct texture_image *images,
      unsigned count, unsigned size, uint8_t *coverage, unsigned pitch, bool r8)
{
   unsigned i, y, j;
   unsigned rows = pitch == size ? 1 : size;
   unsigned span = pitch == size ? size * size : size;
   for (i = 0; i < count; i++)
   {
      uint32_t white = 0xffffff;
      const uint32_t *src = images[i].pixels;
      if (r8)
      {
         for (y = 0; y < rows; y++)
            memcpy(coverage + (i * size + y) * pitch,
                  (const uint8_t*)src + y * span, span);
         continue;
      }
      for (y = 0; y < rows; y++, src += span)
      {
         uint8_t *dst = coverage + (i * size + y) * pitch;
         for (j = 0; j < span; j++)
         {
            white &= src[j];
            dst[j] = (uint8_t)(src[j] >> 24);
         }
      }
      if (white != 0xffffff)
         return false;
   }
   return true;
}

static INLINE uint8_t *gfx_menu_mask_pack(const struct texture_image *images,
      unsigned count)
{
   unsigned size = gfx_menu_mask_size(images, count);
   uint8_t *coverage;
   if (!size || !(coverage = (uint8_t*)malloc(count * size * size)))
      return NULL;
   if (!gfx_menu_mask_write(images, count, size, coverage, size, false))
   {
      free(coverage);
      return NULL;
   }
   return coverage;
}

#endif
