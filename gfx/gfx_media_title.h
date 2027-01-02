#ifndef GFX_MEDIA_TITLE_H
#define GFX_MEDIA_TITLE_H

#include <string.h>
#include <retro_inline.h>

/* Keep both the track name and its distinguishing number or extension.
 * Round each cut inward to a UTF-8 character boundary. */
static INLINE size_t gfx_media_title_copy(char *out, size_t capacity,
      const char *name, size_t len)
{
   size_t head, tail;
   if (len < capacity)
   {
      memcpy(out, name, len + 1);
      return len;
   }
   if (capacity < 4)
   {
      if (capacity)
         out[0] = 0;
      return 0;
   }
   head = (capacity - 4) / 2;
   tail = len - (capacity - 4 - head);
   while (head && ((unsigned char)name[head] & 0xc0) == 0x80)
      head--;
   while (tail < len && ((unsigned char)name[tail] & 0xc0) == 0x80)
      tail++;
   memcpy(out, name, head);
   memcpy(out + head, "...", 3);
   memcpy(out + head + 3, name + tail, len - tail + 1);
   return head + 3 + len - tail;
}

#endif
