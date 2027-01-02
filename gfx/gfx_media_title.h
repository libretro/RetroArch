#ifndef GFX_MEDIA_TITLE_H
#define GFX_MEDIA_TITLE_H

#include <string.h>
#include <retro_inline.h>

/* Keep both the track name and its distinguishing number or extension.
 * Round each cut inward to a UTF-8 character boundary. */
static INLINE size_t gfx_media_title_copy(char *out, size_t capacity,
      const char *name, size_t len)
{
   size_t head, tail, ext, digits = 0;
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
   /* A suffix such as "003.mp4" can lose its number to the extension.
    * In tight captions keep the number and omit the extension instead. */
   head = (capacity - 4) / 2;
   tail = len - (capacity - 4 - head);
   for (ext = 2; ext <= 6 && ext < len; ext++)
   {
      size_t dot = len - ext;
      if (name[dot] != '.')
         continue;
      while (digits < dot && name[dot - digits - 1] >= '0'
            && name[dot - digits - 1] <= '9')
         digits++;
      if (!digits || tail <= dot - digits)
         break;
      len = dot;
      if (len < capacity)
      {
         memcpy(out, name, len);
         out[len] = 0;
         return len;
      }
      if (capacity - 4 - head < digits)
         head = digits < capacity - 4 ? capacity - 4 - digits : 0;
      tail = len - (capacity - 4 - head);
      break;
   }
   while (head && ((unsigned char)name[head] & 0xc0) == 0x80)
      head--;
   while (tail < len && ((unsigned char)name[tail] & 0xc0) == 0x80)
      tail++;
   memcpy(out, name, head);
   memcpy(out + head, "...", 3);
   memcpy(out + head + 3, name + tail, len - tail);
   out[head + 3 + len - tail] = 0;
   return head + 3 + len - tail;
}

#endif
