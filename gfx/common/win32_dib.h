#ifndef WIN32_DIB_H
#define WIN32_DIB_H

#include <formats/image.h>
#include "../../frontend/clipboard.h"

/* Fully populate the transfer block before handing ownership to the
 * clipboard or OLE. The producer writes every pixel, including alpha. */
static HGLOBAL win32_make_dib(const struct texture_image *image,
      void (*paint)(uint32_t *pixels, unsigned side))
{
   size_t pixels, i;
   HGLOBAL block;
   BITMAPINFOHEADER *header;
   uint32_t *dst;
   if ((!paint && !image->pixels) || !image->width || !image->height
         || image->width > CLIPBOARD_MAX_PIXELS / image->height
         || image->pix10 || image->fp16)
      return NULL;
   pixels = (size_t)image->width * image->height;
   block = GlobalAlloc(GHND, sizeof(*header) + pixels * sizeof(*dst));
   if (!block)
      return NULL;
   header = (BITMAPINFOHEADER*)GlobalLock(block);
   if (header)
   {
      header->biSize = sizeof(*header);
      header->biWidth = image->width;
      header->biHeight = -(LONG)image->height;
      header->biPlanes = 1;
      header->biBitCount = 32;
      header->biCompression = BI_RGB;
      dst = (uint32_t*)(header + 1);
      if (paint)
         paint(dst, image->width);
      else if (!image->supports_rgba)
         memcpy(dst, image->pixels, pixels * sizeof(*dst));
      else
         for (i = 0; i < pixels; i++)
         {
            uint32_t v = image->pixels[i];
            dst[i] = (v & 0xff00ff00u) | ((v & 0xff) << 16) | ((v >> 16) & 0xff);
         }
      GlobalUnlock(block);
      return block;
   }
   GlobalFree(block);
   return NULL;
}
#endif
