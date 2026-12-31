/* RAP1 records, shared with the Android packer. All integers are big-endian.
 * Names use modified UTF-8. The native packer leaves non-BMP names loose. */
#ifndef INPUT_GAMEPAD_DB_H
#define INPUT_GAMEPAD_DB_H

#include <boolean.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GAMEPAD_DB_FILE "gamepads.bin"
#define GAMEPAD_DB_LIMIT (16 * 1024 * 1024)

static unsigned gamepad_db_u16(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

static uint32_t gamepad_db_u32(const uint8_t *p)
{
   return ((uint32_t)gamepad_db_u16(p) << 16) | gamepad_db_u16(p + 2);
}

/* Visit each candidate once in filename order. A profile can match by
 * name or hardware IDs, including any of its nine alternate identities.
 * The caller discards tentative matches if the database is malformed. */
static bool gamepad_db_visit(uint8_t *data, size_t size, const char *name,
      unsigned vid, unsigned pid, void (*visit)(void *, char *, size_t),
      void *userdata)
{
   size_t name_len = strlen(name);
   uint8_t *p      = data;
   uint8_t *end;
   uint32_t count;
   if (size < 8 || size > GAMEPAD_DB_LIMIT || memcmp(p, "RAP1", 4))
      return false;
   end   = p + size;
   count = gamepad_db_u32(p + 4);
   if (count > 65535)
      return false;
   p += 8;
   while (count--)
   {
      unsigned keys;
      uint32_t len;
      bool match = false;
      if (p == end || (keys = *p++) > 10)
         return false;
      while (keys--)
      {
         if (end - p < 2)
            return false;
         len = gamepad_db_u16(p);
         p += 2;
         if ((size_t)(end - p) < len + 4)
            return false;
         if (len && len == name_len && !memcmp(p, name, len))
            match = true;
         p += len;
         if (vid && pid && gamepad_db_u16(p) == vid && gamepad_db_u16(p + 2) == pid)
            match = true;
         p += 4;
      }
      if (end - p < 4)
         return false;
      len = gamepad_db_u32(p);
      p += 4;
      if (!len || len > 1048576 || (size_t)(end - p) < len)
         return false;
      if (match)
      {
         char *copy = (char*)malloc(len + 1);
         if (!copy)
            return false;
         memcpy(copy, p, len);
         copy[len] = '\0';
         visit(userdata, copy, len);
         free(copy);
      }
      p += len;
   }
   return p == end;
}

#endif
