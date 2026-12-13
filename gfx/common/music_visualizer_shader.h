#ifndef GFX_MUSIC_DEFORM_SOURCE_H
#define GFX_MUSIC_DEFORM_SOURCE_H
#include <stdlib.h>
#include <string.h>
#include <retro_inline.h>
#include "../drivers/music_visualizer_shader.h"
#define MUSIC_DEFORM_STRING_(x) #x
#define MUSIC_DEFORM_STRING(x) MUSIC_DEFORM_STRING_(x)
/* Cold shader creation only. Individual literals fit a C89 compiler. */
static INLINE char *gfx_music_deform_source(const char *const *prefix,
      const char *const *suffix)
{
   static const char *const body[] = {
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_0),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_1),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_2),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_3),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_4),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_5),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_6),
      MUSIC_DEFORM_STRING(MUSIC_DEFORM_7), NULL };
   const char *const *sets[3];
   size_t bytes = 1, at = 0;
   unsigned i, j;
   char *out;
   sets[0] = prefix; sets[1] = body; sets[2] = suffix;
   for (i = 0; i < 3; i++)
      for (j = 0; sets[i][j]; j++) bytes += strlen(sets[i][j]) + 1;
   out = (char*)malloc(bytes);
   if (!out) return NULL;
   for (i = 0; i < 3; i++)
      for (j = 0; sets[i][j]; j++)
      {
         size_t n = strlen(sets[i][j]);
         memcpy(out + at, sets[i][j], n); at += n; out[at++] = '\n';
      }
   out[at] = 0;
   return out;
}
#undef MUSIC_DEFORM_STRING
#undef MUSIC_DEFORM_STRING_
#endif
