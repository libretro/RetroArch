/* Layout and bindings derived from libretro/common-overlays,
 * gamepads/neo-retropad/neo-retropad.cfg (d57cf07), CC BY 4.0.
 * https://github.com/libretro/common-overlays/tree/d57cf07/gamepads/neo-retropad
 * https://creativecommons.org/licenses/by/4.0/
 * Image filenames are replaced by editable procedural references. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <compat/msvc.h>
#include "overlay_v2_builtin.h"

#include "overlay_v2_builtin.inc"

config_file_t *overlay_v2_builtin_config(void)
{
   size_t i, used = sizeof(builtin_header) - 1;
   size_t cap = OVERLAY_V2_BUILTIN_CAPACITY;
   char *buf = (char*)malloc(cap);
   if (!buf)
      return NULL;
   memcpy(buf, builtin_header, used);
   for (i = 0; i < sizeof(builtin_rows) / sizeof(builtin_rows[0]); i++)
   {
      unsigned page = builtin_rows[i].page;
      unsigned desc = builtin_rows[i].desc;
      const char *suffix = builtin_suffixes[builtin_rows[i].suffix];
      const char *value = builtin_values[builtin_rows[i].value];
      int len;
      if (desc == 255)
         len = snprintf(buf + used, cap - used, "overlay%u%s = %s\n",
               page, suffix, value);
      else
         len = snprintf(buf + used, cap - used, "overlay%u_desc%u%s = %s\n",
               page, desc, suffix, value);
      if (len < 0 || (size_t)len >= cap - used)
      {
         free(buf);
         return NULL;
      }
      used += (size_t)len;
   }
   return config_file_new_take_string(buf, used, NULL);
}
