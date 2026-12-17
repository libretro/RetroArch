#include "text.h"

#include <stddef.h>
#include <string.h>

static const uint8_t overlay_editor_letters[26][7] = {
   {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30},
   {14,17,16,16,16,17,14}, {30,17,17,17,17,17,30},
   {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
   {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17},
   {14,4,4,4,4,4,14}, {7,2,2,2,18,18,12},
   {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
   {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17},
   {14,17,17,17,17,17,14}, {30,17,17,30,16,16,16},
   {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
   {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4},
   {17,17,17,17,17,17,14}, {17,17,17,17,17,10,4},
   {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
   {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31}
};

static const uint8_t overlay_editor_digits[10][7] = {
   {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14},
   {14,17,1,2,4,8,31}, {30,1,1,14,1,1,30},
   {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
   {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8},
   {14,17,17,14,17,17,14}, {14,17,17,15,1,1,14}
};

static uint8_t overlay_editor_glyph_row(unsigned char c, unsigned row)
{
   static const uint8_t unknown[7] = {14,17,1,2,4,0,4};
   if (c >= 'a' && c <= 'z')
      c = (unsigned char)(c - 'a' + 'A');
   if (c >= 'A' && c <= 'Z')
      return overlay_editor_letters[c - 'A'][row];
   if (c >= '0' && c <= '9')
      return overlay_editor_digits[c - '0'][row];
   switch (c)
   {
      case ' ': return 0;
      case '_': return row == 6 ? 31 : 0;
      case '|': return 4;
      case '-': return row == 3 ? 31 : 0;
      case '+': return row == 3 ? 31 : (row >= 1 && row <= 5 ? 4 : 0);
      case '.': return row == 6 ? 4 : 0;
      case '/': return (uint8_t)(1u << (row < 5 ? row : 4));
      case ':': return row == 2 || row == 5 ? 4 : 0;
      default: return unknown[row];
   }
}

void overlay_editor_text_draw_centered_at(uint32_t *pixels, unsigned width, unsigned height,
      unsigned center_y, const char *text)
{
   size_t length, columns, rows, visible, row, col;
   unsigned scale, box_width, box_height, left, top, y, x;
   if (!pixels || !text || !*text || width < 6 || height < 7)
      return;
   length = strlen(text);
   scale = width >= 240 && height >= 120 ? 3 : 1;
   columns = width / (6 * scale);
   rows = (length + columns - 1) / columns;
   if (rows * 8 * scale > height)
   {
      scale = 1;
      columns = width / 6;
      rows = (length + columns - 1) / columns;
   }
   if (rows > height / 8)
      rows = height / 8;
   if (!rows)
      return;
   visible = rows * columns;
   if (visible > length)
      visible = length;
   box_width = (unsigned)((visible < columns ? visible : columns) * 6 * scale);
   box_height = (unsigned)(rows * 8 * scale);
   left = (width - box_width) / 2;
   top = center_y > box_height / 2 ? center_y - box_height / 2 : 0;
   if (top + box_height > height)
      top = height - box_height;
   for (y = top; y < top + box_height; y++)
      for (x = left; x < left + box_width; x++)
         pixels[(size_t)y * width + x] = 0;
   for (row = 0; row < rows; row++)
   {
      size_t count = visible - row * columns;
      unsigned start_x;
      if (count > columns)
         count = columns;
      start_x = (width - (unsigned)(count * 6 * scale)) / 2;
      for (col = 0; col < count; col++)
      {
         size_t index = row * columns + col;
         unsigned gy, gx, sy, sx;
         unsigned char ch = (unsigned char)text[index];
         if (visible < length && index + 3 >= visible)
            ch = '.';
         for (gy = 0; gy < 7; gy++)
         {
            uint8_t bits = overlay_editor_glyph_row(ch, gy);
            for (gx = 0; gx < 5; gx++)
               if (bits & (1u << (4 - gx)))
                  for (sy = 0; sy < scale; sy++)
                     for (sx = 0; sx < scale; sx++)
                     {
                        unsigned px = start_x + (unsigned)col * 6 * scale + gx * scale + sx;
                        unsigned py = top + (unsigned)row * 8 * scale + gy * scale + sy;
                        pixels[(size_t)py * width + px] = 0x00ffffff;
                     }

         }
      }
   }
}

void overlay_editor_text_draw_centered(uint32_t *pixels, unsigned width, unsigned height,
      const char *text)
{
   overlay_editor_text_draw_centered_at(pixels, width, height, height / 2, text);
}
