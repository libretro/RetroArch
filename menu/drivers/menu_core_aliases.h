#ifndef MENU_CORE_ALIASES_H
#define MENU_CORE_ALIASES_H

#include <ctype.h>

static INLINE int menu_art_name_compare(const char *name, size_t len, const char *key)
{
   size_t i;
   for (i = 0; ; i++)
   {
      int ch = i < len ? (unsigned char)name[i] : 0;
      int diff = tolower(ch) - tolower((unsigned char)key[i]);
      if (diff || !ch)
         return diff;
   }
}

const char *menu_core_playlist_alias(const char *display);
const char *menu_core_family(const char *display);

#endif
