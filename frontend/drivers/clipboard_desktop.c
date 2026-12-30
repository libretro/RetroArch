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

#include "../clipboard.h"

#if (defined(_WIN32) && !defined(_XBOX)) || defined(__WINRT__) || defined(ANDROID) || (defined(__APPLE__) && defined(__MACH__))
/* These targets supply their native clipboard in their frontend driver. */
#else
#include <stdlib.h>
#include <string.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>

#ifdef HAVE_WAYLAND
bool wayland_clipboard_active(void);
char *wayland_clipboard_get(void);
bool wayland_clipboard_read(frontend_clipboard_reader_t reader, void *userdata);
bool wayland_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release);
#endif
#ifdef HAVE_X11
bool x11_clipboard_active(void);
bool x11_clipboard_read(frontend_clipboard_reader_t reader, void *userdata);
bool x11_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release);
#endif
#ifdef HAVE_SDL3
#include <SDL3/SDL.h>
#elif defined(HAVE_SDL2)
#include "SDL.h"
#endif

#if defined(HAVE_X11) || defined(HAVE_SDL2) || defined(HAVE_SDL3)
static bool clipboard_duplicate(const char *text, size_t length, void *userdata)
{
   char **result = (char**)userdata;
   (void)length;
   *result = strdup(text);
   return *result != NULL;
}
#endif

char *frontend_clipboard_get_text(void)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_get();
#endif
#if defined(HAVE_X11) || defined(HAVE_SDL2) || defined(HAVE_SDL3)
   {
      char *result = NULL;
      frontend_clipboard_read_text(clipboard_duplicate, &result);
      return result;
   }
#else
   return NULL;
#endif
}

#ifdef HAVE_X11
bool x11_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata);
#endif
#ifdef HAVE_WAYLAND
bool wayland_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata);
#endif

static bool clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_read_format(mime, reader, userdata);
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_read_format(mime, reader, userdata);
#endif
#ifdef HAVE_SDL3
   {
      size_t len = 0;
      void *data = SDL_GetClipboardData(mime, &len);
      bool ok = data && reader((const char*)data, len, userdata);
      SDL_free(data);
      return ok;
   }
#else
   return false;
#endif
}

#ifdef HAVE_CLIPBOARD_BINARY
#ifdef HAVE_X11
bool x11_clipboard_offer_binary(const char *mime, uint8_t *bytes, size_t size,
      frontend_clipboard_release_t release);
#endif
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
bool wayland_clipboard_offer_binary(const char *mime, uint8_t *bytes, size_t size,
      frontend_clipboard_release_t release);
#endif

bool frontend_clipboard_read_binary(const char *mime,
      frontend_clipboard_reader_t reader, void *userdata)
{
   return clipboard_read_format(mime, reader, userdata);
}

bool frontend_clipboard_set_binary(const char *mime, const void *data, size_t size)
{
   uint8_t *copy = (uint8_t*)malloc(size);
   if (!copy)
      return false;
   memcpy(copy, data, size);
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
   if (wayland_clipboard_active() && wayland_clipboard_offer_binary(mime, copy, size, free))
      return true;
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active() && x11_clipboard_offer_binary(mime, copy, size, free))
      return true;
#endif
   free(copy);
   return false;
}
#endif

/* Clipboard URI lists use CRLF and may contain comment lines. Only
 * one local file can be the target of a single Load Content operation. */
struct clipboard_uri_list
{
   char *paths;
   bool multiple;
};

static bool clipboard_read_uri(const char *data, size_t len, void *userdata)
{
   struct clipboard_uri_list *list = (struct clipboard_uri_list*)userdata;
   char *paths;
   size_t used = 0;
   if (!len || len == SIZE_MAX)
      return false;
   /* GNOME prefixes the URI list with the file manager operation. */
   if (len >= 5 && !memcmp(data, "copy\n", 5))
   {
      data += 5;
      len -= 5;
   }
   else if (len >= 4 && !memcmp(data, "cut\n", 4))
   {
      data += 4;
      len -= 4;
   }
   /* Decoding and stripping URI prefixes can only shorten the input. */
   paths = (char*)malloc(len + 1);
   if (!paths)
      return false;
   while (len)
   {
      const char *end = (const char*)memchr(data, '\n', len);
      size_t step = end ? (size_t)(end - data) + 1 : len;
      size_t n = end ? step - 1 : step;
      if (n && data[n - 1] == '\r')
         n--;
      if (n && data[0] != '#')
      {
         size_t prefix, size;
         char *path;
         int decoded;
         if (used && !list->multiple)
            goto fail;
         if (n >= 8 && !memcmp(data, "file:///", 8))
            prefix = 7;
         else if (n >= 17 && !memcmp(data, "file://localhost/", 17))
            prefix = 16;
         else
            goto fail;
         size = n - prefix;
         if (size >= PATH_MAX_LENGTH || memchr(data + prefix, 0, size))
            goto fail;
         if (used)
            paths[used++] = '\n';
         path = paths + used;
         memcpy(path, data + prefix, size);
         path[size] = 0;
         decoded = string_percent_decode(path, size + 1, path);
         if (decoded <= 0 || (size_t)decoded != strlen(path) ||
               (list->multiple && strpbrk(path, "\r\n")))
            goto fail;
         used += decoded;
      }
      len -= step;
      data += step;
   }
   if (used)
   {
      list->paths = paths;
      return true;
   }
fail:
   free(paths);
   return false;
}

static char *clipboard_read_files(bool multiple)
{
   struct clipboard_uri_list list;
   list.paths    = NULL;
   list.multiple = multiple;
   if (!clipboard_read_format("text/uri-list", clipboard_read_uri, &list))
      clipboard_read_format("x-special/gnome-copied-files", clipboard_read_uri, &list);
   return list.paths;
}

char *frontend_clipboard_get_file(void)
{
   return clipboard_read_files(false);
}

#ifdef HAVE_CLIPBOARD_FILE_LIST
char *frontend_clipboard_get_files(void)
{
   return clipboard_read_files(true);
}
#endif

#ifdef HAVE_CLIPBOARD_PNG_VISIT
struct clipboard_png_visit
{
   struct clipboard_image *image;
   bool (*visit)(const void *, size_t);
};

static bool clipboard_try_png(const char *data, size_t size, void *userdata)
{
   struct clipboard_png_visit *request = (struct clipboard_png_visit*)userdata;
   if (request->visit && request->visit(data, size))
   {
      request->image->pixels = NULL;
      return true;
   }
   return frontend_clipboard_decode_png(data, size, request->image);
}

bool frontend_clipboard_get_image_or_visit_png(struct clipboard_image *image,
      bool (*visit)(const void *, size_t))
{
   struct clipboard_png_visit request;
   request.image = image;
   request.visit = visit;
   return clipboard_read_format("image/png", clipboard_try_png, &request);
}
#endif

bool frontend_clipboard_get_image(struct clipboard_image *image)
{
#ifdef HAVE_RPNG
   return clipboard_read_format("image/png", frontend_clipboard_decode_png, image);
#else
   (void)image;
   return false;
#endif
}

#ifdef HAVE_CLIPBOARD_PNG_WRITE
#ifdef HAVE_X11
bool x11_clipboard_offer_png(uint8_t *png, size_t size, frontend_clipboard_release_t release);
#endif
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
bool wayland_clipboard_offer_png(uint8_t *png, size_t size, frontend_clipboard_release_t release);
#endif
bool frontend_clipboard_set_image(const struct texture_image *image)
{
   size_t size;
   uint8_t *png = frontend_clipboard_encode_image(image, &size);
   return png && frontend_clipboard_offer_png(png, size);
}

bool frontend_clipboard_offer_png(uint8_t *png, size_t size)
{
   return frontend_clipboard_offer_png_ref(png, size, free);
}

bool frontend_clipboard_offer_png_ref(uint8_t *png, size_t size,
      frontend_clipboard_release_t release)
{
   if (!png || !release)
      return false;
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
   if (wayland_clipboard_active() && wayland_clipboard_offer_png(png, size, release))
      return true;
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active() && x11_clipboard_offer_png(png, size, release))
      return true;
#endif
   release(png);
   return false;
}
#endif

typedef bool (*clipboard_offer_t)(const char *text, void *owner, frontend_clipboard_release_t release);

static clipboard_offer_t clipboard_deferred_writer(void)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_offer;
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_offer;
#endif
   return NULL;
}

bool frontend_clipboard_set_text(const char *text)
{
   clipboard_offer_t offer = clipboard_deferred_writer();
   if (offer)
   {
      char *copy = text ? strdup(text) : NULL;
      if (copy && offer(copy, copy, free))
         return true;
      free(copy);
      return false;
   }
#ifdef HAVE_SDL3
   return text && SDL_SetClipboardText(text);
#elif defined(HAVE_SDL2)
   return text && SDL_SetClipboardText(text) == 0;
#else
   (void)text;
   return false;
#endif
}

bool frontend_clipboard_offer_text(const char *text, void *owner,
      frontend_clipboard_release_t release)
{
   clipboard_offer_t offer = clipboard_deferred_writer();
   if (!text || !release)
      return false;
   if (offer)
      return offer(text, owner, release);
   if (!frontend_clipboard_set_text(text))
      return false;
   release(owner);
   return true;
}

bool frontend_clipboard_read_text(frontend_clipboard_reader_t reader, void *userdata)
{
   if (!reader)
      return false;
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_read(reader, userdata);
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_read(reader, userdata);
#endif
#if defined(HAVE_SDL3) || defined(HAVE_SDL2)
   {
      char *text = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
      bool ok = text && reader(text, strlen(text), userdata);
      SDL_free(text);
      return ok;
   }
#else
   (void)userdata;
   return false;
#endif
}
#endif
