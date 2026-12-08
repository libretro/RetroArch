/* Borrowed FLAC PICTURE payloads. The transfer owns every returned byte. */
#ifndef TASK_IMAGE_ART_H
#define TASK_IMAGE_ART_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <formats/image.h>

typedef struct task_image_art
{
   size_t cursor, offset, size;
   enum image_type_enum type;
} task_image_art_t;

static bool task_image_art_path(const char *path)
{
   const char *ext = path ? strrchr(path, '.') : NULL;
   return ext && strlen(ext) == 5 && (ext[1] | 32) == 'f'
      && (ext[2] | 32) == 'l' && (ext[3] | 32) == 'a' && (ext[4] | 32) == 'c';
}

static uint32_t task_image_art_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
      | ((uint32_t)p[2] << 8) | p[3];
}

/* One metadata block per call: 0 needs bytes, 2 has more metadata,
 * 1 has artwork, -1 has none or is malformed. Never scan audio frames. */
static int task_image_art_scan(task_image_art_t *art,
      const uint8_t *data, size_t len, size_t avail)
{
   const uint8_t *p;
   size_t at, bytes, end, n;
   unsigned block, last;
   if (!data || avail > len) return -1;
   if (!art->cursor)
   {
      if (len < 4) return -1;
      if (avail < 4) return 0;
      if (memcmp(data, "fLaC", 4)) return -1;
      art->cursor = 4;
   }
   at = art->cursor;
   if (at > len || len - at < 4) return -1;
   if (avail < at + 4) return 0;
   p = data + at;
   block = p[0] & 127; last = p[0] & 128;
   bytes = ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
   at += 4;
   if (bytes > len - at || block == 127
         || (art->cursor == 4 && (block != 0 || bytes != 34))) return -1;
   end = at + bytes;
   if (block == 6)
   {
      uint32_t kind;
      enum image_type_enum type = IMAGE_TYPE_NONE;
      if (avail < end) return 0;
      if (bytes < 32) return -1;
      p = data + at;
      kind = task_image_art_u32(p); p += 4;
      n = task_image_art_u32(p); p += 4;
      if (n > (size_t)(data + end - p)) return -1;
      p += n;
      if ((size_t)(data + end - p) < 4) return -1;
      n = task_image_art_u32(p); p += 4;
      if (n > (size_t)(data + end - p)) return -1;
      p += n;
      if ((size_t)(data + end - p) < 20) return -1;
      p += 16;
      n = task_image_art_u32(p); p += 4;
      if (n != (size_t)(data + end - p)) return -1;
      if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) type = IMAGE_TYPE_PNG;
      else if (n >= 3 && p[0] == 255 && p[1] == 216 && p[2] == 255) type = IMAGE_TYPE_JPEG;
      if (type != IMAGE_TYPE_NONE && (!art->size || kind == 3))
      {
         art->offset = (size_t)(p - data); art->size = n; art->type = type;
         if (kind == 3) return 1;
      }
   }
   art->cursor = end;
   return last ? (art->size ? 1 : -1) : 2;
}
#endif
