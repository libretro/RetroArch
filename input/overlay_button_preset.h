#ifndef INPUT_OVERLAY_BUTTON_PRESET_H
#define INPUT_OVERLAY_BUTTON_PRESET_H

#include <string.h>
#include <file/config_file.h>
#include "overlay_button_style.h"

#define OVERLAY_BUTTON_STYLE_KEY "overlay_button_style"

/* Stable file tokens. Zero means inherit the global preference. */
static const char *const overlay_preset_styles[OVERLAY_BUTTONS_AUTO + 1] = {
   NULL, "retropad", "xbox", "playstation", "nintendo"
};

static unsigned overlay_preset_style(config_file_t *conf)
{
   const struct config_entry_list *entry = conf
         ? config_get_entry(conf, OVERLAY_BUTTON_STYLE_KEY) : NULL;
   unsigned i;
   if (entry && entry->value)
      for (i = 1; i <= OVERLAY_BUTTONS_AUTO; i++)
         if (!strcmp(entry->value, overlay_preset_styles[i]))
            return i;
   return 0;
}

#endif
