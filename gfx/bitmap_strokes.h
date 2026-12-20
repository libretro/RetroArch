/* Shared horizontal pen. A zero step draws a stem or rectangle,
 * steps of -1 and 1 draw diagonals. Bit zero is the left edge. */
#include <string.h>

#define INK(g, x, y, width) \
   ((g)[y] |= (uint16_t)(((1u << (width)) - 1u) << (x)))
#define STROKE(g, x, y, width, height, step) do { \
   int stroke_row; \
   for (stroke_row = 0; stroke_row < (height); stroke_row++) \
      INK(g, (x) + stroke_row * (step), (y) + stroke_row, width); \
} while (0)
