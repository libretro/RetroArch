#ifndef TEXT_H
#define TEXT_H

#include <stdint.h>

void text_draw_centered(uint32_t *pixels, unsigned width, unsigned height,
      const char *text);
void text_draw_centered_at(uint32_t *pixels, unsigned width, unsigned height,
      unsigned center_y, const char *text);

#endif
