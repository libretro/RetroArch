#ifndef GFX_XMB_PLASTIC_H
#define GFX_XMB_PLASTIC_H

#include <string.h>
#include <boolean.h>
#include <retro_inline.h>
#include "../drivers/xmb_plastic.h"

#define XMB_STRING_IMPL(x) #x
#define XMB_STRING(x) XMB_STRING_IMPL(x)

/* MinGW can coalesce named arrays across the GL and D3D9 drivers. */
#if defined(__MINGW32__) && !defined(__cplusplus)
#define XMB_SOURCE_DATA __attribute__((selectany))
#else
#define XMB_SOURCE_DATA static
#endif

XMB_SOURCE_DATA const char xmb_plastic_sample[] = XMB_STRING(XMB_PLASTIC_SAMPLE);
XMB_SOURCE_DATA const char xmb_plastic_light[]  = XMB_STRING(XMB_PLASTIC_LIGHT);
XMB_SOURCE_DATA const char xmb_plastic_color[]  = XMB_STRING(XMB_PLASTIC_COLOR);
XMB_SOURCE_DATA const char xmb_font_sample[]    = XMB_STRING(XMB_FONT_SAMPLE);
XMB_SOURCE_DATA const char xmb_font_light[]     = XMB_STRING(XMB_FONT_LIGHT);
XMB_SOURCE_DATA const char xmb_font_color[]     = XMB_STRING(XMB_FONT_COLOR);

#undef XMB_SOURCE_DATA

static INLINE size_t xmb_plastic_source(char *dst, size_t capacity,
      const char *prefix, const char *suffix, bool font)
{
   static const char *const body[2][3] = {
      { xmb_plastic_sample, xmb_plastic_light, xmb_plastic_color },
      { xmb_font_sample, xmb_font_light, xmb_font_color }
   };
   size_t used = 0;
   unsigned i;

   for (i = 0; i < 5; i++)
   {
      const char *part = i == 0 ? prefix : (i == 4 ? suffix : body[font ? 1 : 0][i - 1]);
      size_t len = strlen(part);
      if (len >= capacity - used)
         return 0;
      memcpy(dst + used, part, len);
      used += len;
   }
   dst[used] = '\0';
   return used;
}

#undef XMB_STRING
#undef XMB_STRING_IMPL

#endif
