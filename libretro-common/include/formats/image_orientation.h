/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_IMAGE_ORIENTATION_H
#define LIBRETRO_IMAGE_ORIENTATION_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <retro_inline.h>

/* Internal helpers: TIFF IFD0 orientation, bounded container scanning and
 * in-place pixel permutation. Source bytes remain owned by the caller. */
struct image_orientation_pixels
{
   uint8_t *seen;
   size_t count, cursor, at;
   unsigned width, height;
   uint32_t carry;
   int active;
};

static INLINE unsigned image_orientation_u16(const uint8_t *p, int le)
{
   return le ? (unsigned)p[0] | ((unsigned)p[1] << 8)
         : ((unsigned)p[0] << 8) | p[1];
}

static INLINE uint32_t image_orientation_u32(const uint8_t *p, int le)
{
   return le ? (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24)
         : ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
         | ((uint32_t)p[2] << 8) | p[3];
}

/* Zero means missing/malformed metadata; it never invalidates the image. */
static INLINE unsigned image_orientation_tiff(const uint8_t *p, size_t n)
{
   size_t at;
   unsigned count, i;
   int le;
   if (n >= 6 && !memcmp(p, "Exif\0\0", 6)) { p += 6; n -= 6; }
   if (n < 8) return 0;
   if (p[0] == 'I' && p[1] == 'I') le = 1;
   else if (p[0] == 'M' && p[1] == 'M') le = 0;
   else return 0;
   if (image_orientation_u16(p + 2, le) != 42) return 0;
   at = image_orientation_u32(p + 4, le);
   if (at < 8 || at > n || n - at < 2) return 0;
   count = image_orientation_u16(p + at, le);
   at += 2;
   if ((size_t)count > (n - at) / 12) return 0;
   for (i = 0; i < count; i++, at += 12)
      if (image_orientation_u16(p + at, le) == 0x112
            && image_orientation_u16(p + at + 2, le) == 3
            && image_orientation_u32(p + at + 4, le) == 1)
      {
         unsigned value = image_orientation_u16(p + at + 8, le);
         if (value >= 1 && value <= 8) return value;
      }
   return 0;
}

/* -1: resident-byte wall, 0: yield, 1: done. jpeg selects JPEG vs WebP.
 * Only complete metadata payloads are read; large image payloads are skipped. */
static INLINE int image_orientation_scan(const uint8_t *p, size_t len,
      size_t avail, int jpeg, size_t *cursor, unsigned *orientation)
{
   unsigned budget = 32;
   size_t at = *cursor;
   if (avail > len) avail = len;
   if (!at)
   {
      size_t header = jpeg ? 2 : 12;
      if (len < header) return 1;
      if (avail < header) return -1;
      if (jpeg ? (p[0] != 255 || p[1] != 216)
            : (memcmp(p, "RIFF", 4) || memcmp(p + 8, "WEBP", 4))) return 1;
      at = header;
   }
   while (budget--)
   {
      size_t body, bytes, next;
      int exif;
      if (at >= len) { *cursor = at; return 1; }
      if (jpeg)
      {
         unsigned marker;
         if (len - at < 2) return 1;
         if (avail < at || avail - at < 2) { *cursor = at; return -1; }
         if (p[at] != 255) return 1;
         marker = p[at + 1];
         if (marker == 255) { at++; continue; }
         if (marker == 218 || marker == 217) { *cursor = at; return 1; }
         if (marker == 216 || marker == 1 || (marker >= 208 && marker <= 215)) { at += 2; continue; }
         if (len - at < 4) return 1;
         if (avail - at < 4) { *cursor = at; return -1; }
         bytes = image_orientation_u16(p + at + 2, 0);
         if (bytes < 2 || bytes > len - at - 2) return 1;
         body = at + 4; bytes -= 2; next = body + bytes;
         exif = marker == 225;
      }
      else
      {
         if (len - at < 8) return 1;
         if (avail < at || avail - at < 8) { *cursor = at; return -1; }
         bytes = image_orientation_u32(p + at + 4, 1);
         body = at + 8;
         if (bytes > len - body) return 1;
         next = body + bytes;
         if (bytes & 1u) { if (next == len) return 1; next++; }
         exif = !memcmp(p + at, "EXIF", 4);
      }
      if (exif)
      {
         unsigned value;
         if (body > avail || bytes > avail - body) { *cursor = at; return -1; }
         value = image_orientation_tiff(p + body, bytes);
         if (value) { *orientation = value; *cursor = next; return 1; }
      }
      at = next;
   }
   *cursor = at;
   return 0;
}

static INLINE size_t image_orientation_index(size_t index, unsigned w,
      unsigned h, unsigned orientation)
{
   size_t x = index % w, y = index / w;
   switch (orientation)
   {
      case 2: return y * w + w - 1 - x;
      case 3: return (size_t)w * h - 1 - index;
      case 4: return ((size_t)h - 1 - y) * w + x;
      case 5: return x * h + y;
      case 6: return x * h + h - 1 - y;
      case 7: return ((size_t)w - 1 - x) * h + h - 1 - y;
      case 8: return ((size_t)w - 1 - x) * h + y;
      default: return index;
   }
}

/* Each write belongs to one permutation cycle. Only a pixel and one bit
 * per source pixel are retained; a long cycle may span multiple calls. */
static INLINE int image_orientation_pixels_step(struct image_orientation_pixels *s,
      uint32_t *pixels, unsigned *width, unsigned *height, unsigned orientation)
{
   unsigned budget = 16384;
   if (orientation < 2 || orientation > 8) return 1;
   if (!s->seen)
   {
      if (!pixels || !*width || !*height || (size_t)*width > (size_t)-1 / *height) return -1;
      s->count = (size_t)*width * *height;
      s->width = *width; s->height = *height;
      s->seen = (uint8_t*)calloc(s->count / 8 + (s->count % 8 != 0), 1);
      if (!s->seen) return -1;
   }
   while (budget-- && s->cursor < s->count)
   {
      size_t dest;
      uint32_t next;
      if (!s->active)
      {
         if (s->seen[s->cursor / 8] & (1u << (s->cursor % 8))) { s->cursor++; continue; }
         s->at = s->cursor; s->carry = pixels[s->at]; s->active = 1;
      }
      dest = image_orientation_index(s->at, s->width, s->height, orientation);
      next = pixels[dest]; pixels[dest] = s->carry; s->carry = next;
      s->seen[s->at / 8] |= (uint8_t)(1u << (s->at % 8));
      s->at = dest;
      if (dest == s->cursor) { s->active = 0; s->cursor++; }
   }
   if (s->cursor < s->count) return 0;
   if (orientation >= 5) { *width = s->height; *height = s->width; }
   free(s->seen); s->seen = NULL;
   return 1;
}
#endif
