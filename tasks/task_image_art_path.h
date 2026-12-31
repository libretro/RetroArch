/* Formats supported by the embedded artwork reader. */
#ifndef TASK_IMAGE_ART_PATH_H
#define TASK_IMAGE_ART_PATH_H

#include <boolean.h>
#include <string.h>

static bool task_image_art_path(const char *path)
{
   const char *ext = path ? strrchr(path, '.') : NULL;
   if (!ext)
      return false;

   /* Fold ASCII letters for comparison. Match digits exactly. */
   switch (ext[1] | 0x20)
   {
      case 'x':
         return (ext[2] | 0x20) == 'e' && (ext[3] | 0x20) == 'x' && !ext[4];
      case 'f':
         return (ext[2] | 0x20) == 'l' && (ext[3] | 0x20) == 'a'
             && (ext[4] | 0x20) == 'c' && !ext[5];
      case 'm':
         return (((ext[2] | 0x20) == 'p' && ext[3] == '3')
             || (ext[2] == '4' && ((ext[3] | 0x20) == 'a'
                                || (ext[3] | 0x20) == 'b'))) && !ext[4];
      case 'o':
         if ((ext[2] | 0x20) == 'g')
            return ((ext[3] | 0x20) == 'g' || (ext[3] | 0x20) == 'a')
                && !ext[4];
         return (ext[2] | 0x20) == 'p' && (ext[3] | 0x20) == 'u'
             && (ext[4] | 0x20) == 's' && !ext[5];
   }
   return false;
}

#endif
