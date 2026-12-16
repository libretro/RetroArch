/* Formats supported by the embedded artwork reader. */
#ifndef TASK_IMAGE_ART_PATH_H
#define TASK_IMAGE_ART_PATH_H

#include <boolean.h>
#include <string.h>

static bool task_image_art_path(const char *path)
{
   const char *ext = path ? strrchr(path, '.') : NULL;
   char suffix[6];
   size_t i, n = ext ? strlen(ext) : 0;
   if (n < 4 || n > 5) return false;
   for (i = 0; i <= n; i++) suffix[i] = ext[i] >= 'A' && ext[i] <= 'Z'
      ? (char)(ext[i] + 'a' - 'A') : ext[i];
   return !strcmp(suffix, ".flac") || !strcmp(suffix, ".mp3")
      || !strcmp(suffix, ".m4a") || !strcmp(suffix, ".m4b")
      || !strcmp(suffix, ".ogg") || !strcmp(suffix, ".oga")
      || !strcmp(suffix, ".opus");
}

#endif
