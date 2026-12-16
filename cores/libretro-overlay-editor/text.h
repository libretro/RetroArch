#ifndef LIBRETRO_OVERLAY_EDITOR_TEXT_H
#define LIBRETRO_OVERLAY_EDITOR_TEXT_H

#include <stdint.h>

void overlay_editor_text_draw_centered(uint32_t *pixels, unsigned width, unsigned height,
      const char *text);
void overlay_editor_text_draw_centered_at(uint32_t *pixels, unsigned width, unsigned height,
      unsigned center_y, const char *text);

#endif
