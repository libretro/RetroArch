/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <string.h>
#include "clipboard.h"

#ifdef HAVE_CLIPBOARD_PNG_WRITE
#include <formats/image.h>
#include <formats/rpng.h>
uint8_t *frontend_clipboard_encode_image(const struct texture_image *image, size_t *size)
{
   uint64_t bytes = 0;
   uint8_t *png;
   if (!image || !image->pixels || !image->width || !image->height
         || image->width > CLIPBOARD_MAX_PIXELS / image->height
         || image->pix10 || image->fp16)
      return NULL;
   png = rpng_save_image_xrgb_string(image->pixels, image->width, image->height,
         image->supports_rgba, &bytes);
   *size = (size_t)bytes;
   return png;
}
#endif

#if defined(HAVE_IMAGEVIEWER) && defined(HAVE_RPNG) && !defined(ANDROID) && !defined(__APPLE__) && !defined(__WINRT__)
#include <formats/image.h>
bool frontend_clipboard_decode_png(const char *data, size_t len, void *userdata)
{
   struct clipboard_image *image = (struct clipboard_image*)userdata;
   struct texture_image tex = {0};
   const unsigned char *p = (const unsigned char*)data;
   uint32_t w, h;
   if (len < 33 || len > 64u * 1024u * 1024u || memcmp(p, "\x89PNG\r\n\x1a\n", 8) || memcmp(p + 12, "IHDR", 4))
      return false;
   w = ((uint32_t)p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
   h = ((uint32_t)p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];
   if (!w || !h || w > CLIPBOARD_MAX_PIXELS / h ||
         !image_texture_load_buffer(&tex, IMAGE_TYPE_PNG, (void*)data, len))
      return false;
   image->pixels = tex.pixels;
   image->width = tex.width;
   image->height = tex.height;
   tex.pixels = NULL;
   image_texture_free(&tex);
   return image->pixels != NULL;
}

#endif

bool frontend_clipboard_take_text(char *text)
{
   return frontend_clipboard_offer_text(text, text, free);
}

#if (defined(_WIN32) && !defined(_XBOX)) || defined(__WINRT__) || defined(ANDROID) || (defined(__APPLE__) && defined(__MACH__))
bool frontend_clipboard_offer_text(const char *text, void *owner,
      frontend_clipboard_release_t release)
{
   if (!text || !release)
      return false;
   if (!frontend_clipboard_set_text(text))
      return false;
   release(owner);
   return true;
}

#if !defined(ANDROID) && !(defined(__APPLE__) && defined(__MACH__))
bool frontend_clipboard_read_text(frontend_clipboard_reader_t reader, void *userdata)
{
   if (!reader)
      return false;
   {
      char *text = frontend_clipboard_get_text();
      bool ok = text && reader(text, strlen(text), userdata);
      free(text);
      return ok;
   }
}
#endif
#endif
