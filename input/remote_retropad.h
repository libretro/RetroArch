#ifndef INPUT_REMOTE_RETROPAD_H
#define INPUT_REMOTE_RETROPAD_H

#include <stdint.h>
#include <retro_inline.h>
#include <boolean.h>

#define REMOTE_PAD_NAME_SIZE 28

static INLINE bool remote_pad_name_valid(const char *name)
{
   unsigned i;
   for (i = 0; i < REMOTE_PAD_NAME_SIZE; i++)
   {
      unsigned char c = name[i];
      if (!c)
         return true;
      if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z')
            && !(c >= '0' && c <= '9') && c != ' ' && c != '-'
            && c != '_' && c != '.')
         return false;
   }
   return false;
}

/* Legacy UDP ABI, including native byte order and trailing padding.
 * The destination port selects the player. */
struct remote_message
{
   int port;
   int device;
   int index;
   int id;
   uint16_t state;
};

#define REMOTE_PAD_SETTLED 30

/* Retransmit even a release. A new change supersedes pending repeats. */
static INLINE int remote_pad_repeat(uint8_t *age)
{
   if (*age >= REMOTE_PAD_SETTLED)
      return 0;
   (*age)++;
   return *age == 5 || *age == 15 || *age == REMOTE_PAD_SETTLED;
}

#endif
