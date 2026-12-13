/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Foundation,
 *  either version 3 of the License, or (at your option) any later version.
 */

#ifndef RARCH_MENU_VALUE_COLOR_H
#define RARCH_MENU_VALUE_COLOR_H

#include <boolean.h>
#include <stdint.h>
#include <retro_inline.h>

#include "menu_defines.h"

/* Input and output use the menu font's RGBA byte order. */
static INLINE uint32_t menu_value_changed_setting_color(
      uint32_t normal, unsigned color_setting)
{
   static const uint32_t light[] = {
      0xffc44d00, 0x55dfffff, 0xff78d800
   };
   static const uint32_t dark[] = {
      0x164fbb00, 0x8c225d00, 0x08694f00
   };
   const uint32_t *palette;
   unsigned r = (normal >> 24) & 0xff;
   unsigned g = (normal >> 16) & 0xff;
   unsigned b = (normal >> 8) & 0xff;
   unsigned luminance = 299 * r + 587 * g + 114 * b;
   unsigned best_distance = 0;
   unsigned best = 0;
   unsigned i;

   if (color_setting == MENU_CHANGED_SETTING_COLOR_OFF)
      return normal;

   if (color_setting != MENU_CHANGED_SETTING_COLOR_AUTO
         && color_setting <= 0xffffffu)
      return ((color_setting & 0xffffffu) << 8) | (normal & 0xff);

   palette = luminance >= 128000 ? light : dark;
   for (i = 0; i < 3; i++)
   {
      int dr = (int)r - (int)((palette[i] >> 24) & 0xff);
      int dg = (int)g - (int)((palette[i] >> 16) & 0xff);
      int db = (int)b - (int)((palette[i] >> 8) & 0xff);
      unsigned distance = (unsigned)(dr * dr + dg * dg + db * db);
      if (distance > best_distance)
      {
         best_distance = distance;
         best = i;
      }
   }
   return (palette[best] & 0xffffff00) | (normal & 0xff);
}

/* One remembered answer: the tint depends only on the colour's RGB
 * and the setting, which change with the theme, not per entry. A
 * zeroed cache matches nothing, as its input always has alpha set. */
struct menu_value_tint_cache
{
   uint32_t tint_in;
   uint32_t tint_out;
   unsigned tint_setting;
};

static INLINE uint32_t menu_value_changed_tint(
      struct menu_value_tint_cache *cache, uint32_t normal,
      unsigned color_setting)
{
   uint32_t rgb = normal | 0xff;
   if (rgb != cache->tint_in || color_setting != cache->tint_setting)
   {
      cache->tint_in      = rgb;
      cache->tint_setting = color_setting;
      cache->tint_out     = menu_value_changed_setting_color(
            rgb, color_setting) & 0xffffff00;
   }
   return cache->tint_out | (normal & 0xff);
}

#endif
