#ifndef INPUT_OVERLAY_BUTTON_PRESET_H
#define INPUT_OVERLAY_BUTTON_PRESET_H

#include <stdio.h>
#include <string.h>
#include <file/config_file.h>
#include "overlay_button_style.h"

#define OVERLAY_BUTTON_STYLE_KEY "overlay_button_style"

/* Stable file tokens. Zero means inherit the global preference. */
static const char *const overlay_preset_styles[OVERLAY_BUTTONS_AUTO + 1] = {
   NULL, "retropad", "xbox", "playstation", "nintendo"
};

static unsigned overlay_preset_style(config_file_t *conf, const char *key)
{
   const struct config_entry_list *entry = conf
         ? config_get_entry(conf, key) : NULL;
   unsigned i;
   if (entry && entry->value)
      for (i = 1; i <= OVERLAY_BUTTONS_AUTO; i++)
         if (!strcmp(entry->value, overlay_preset_styles[i]))
            return i;
   return 0;
}

#define OVERLAY_CONTROL_STYLE_SUFFIX "_button_style"
#define OVERLAY_PAGE_STYLE_KEY "overlay%u_button_style"

static unsigned overlay_preset_page_style(config_file_t *conf, unsigned page)
{
   char key[64];
   snprintf(key, sizeof(key), OVERLAY_PAGE_STYLE_KEY, page);
   return overlay_preset_style(conf, key);
}

#endif
