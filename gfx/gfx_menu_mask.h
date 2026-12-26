#ifndef GFX_MENU_MASK_H
#define GFX_MENU_MASK_H

#include <stdlib.h>
#include <formats/image.h>

/* Immutable menu sprites only. A single channel can reproduce white
 * masks exactly, including the RGB of transparent texels at the edges.
 * Keep the caller's pixels intact for the ordinary load on any failure. */
static unsigned gfx_menu_mask_size(const struct texture_image *images,
      unsigned count)
{
   unsigned i, size;
   if (!images || count < 2 || count > 8)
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

static uint8_t *gfx_menu_mask_pack(const struct texture_image *images,
      unsigned count)
{
   unsigned i, j, pixels, size;
   uint8_t *coverage;
   if (!(size = gfx_menu_mask_size(images, count)))
      return NULL;
   pixels = size * size;
   coverage = (uint8_t*)malloc(count * pixels);
   if (!coverage)
      return NULL;
   for (i = 0; i < count; i++)
   {
      uint32_t white = 0xffffff;
      const uint32_t *src = images[i].pixels;
      uint8_t *dst = coverage + i * pixels;
      for (j = 0; j < pixels; j++)
      {
         white &= src[j];
         dst[j] = (uint8_t)(src[j] >> 24);
      }
      if (white != 0xffffff)
      {
         free(coverage);
         return NULL;
      }
   }
   return coverage;
}

#endif
