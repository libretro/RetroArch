#ifndef MENU_SETTINGS_ICONS_H
#define MENU_SETTINGS_ICONS_H

#include "menu_core_platform.h"

enum menu_settings_glyph
{
   MENU_GLYPH_SPEAKER,
   MENU_GLYPH_MIC,
   MENU_GLYPH_RESIZE,
   MENU_GLYPH_HAPTIC,
   MENU_GLYPH_STEREO,
   MENU_GLYPH_PALETTE,
   MENU_GLYPH_VISIBILITY,
   MENU_GLYPH_STATE_STACK,
   MENU_GLYPH_REPLAY,
   MENU_GLYPH_FILE_BROWSER,
   /* The remaining symbols are for XMB's appearance controls. */
   MENU_GLYPH_COMMON_COUNT,
   MENU_GLYPH_OPACITY = MENU_GLYPH_COMMON_COUNT,
   MENU_GLYPH_SPARKLES,
   MENU_GLYPH_COUNT
};

/* Return the resolved side in the driver's MENU_ART_SIZE square canvas. */
unsigned menu_settings_icon_render(uint32_t *pixels, unsigned glyph, unsigned limit);

#endif
