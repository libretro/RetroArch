/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Evan Manning
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __PIX16_FONT_H
#define __PIX16_FONT_H

#include <stdint.h>

#define PIX16_GLYPH_W 8
#define PIX16_GLYPH_H 8

/* 8x8 glyphs for ASCII 0x20-0x7E.
 * From font8x8_basic by Daniel Hepper (public domain),
 * based on public domain IBM VGA fonts. Bit 0 = leftmost pixel. */
static const uint8_t pix16_row_masks[] = {
   0, 1, 3, 6, 7, 8, 12, 14, 15, 22, 24, 25, 28, 30, 31, 38,
   44, 45, 48, 49, 51, 54, 56, 59, 60, 62, 63, 64, 70, 76, 96, 99,
   102, 103, 107, 110, 111, 115, 119, 120, 123, 124, 127, 255,
};

/* Each character selects eight row masks with six-bit indices. */
static const uint8_t pix16_row_indices[] = {
   0, 0, 0, 0, 0, 0, 10, 134, 41, 10, 160, 0, 85, 5, 0, 0,
   0, 0, 85, 165, 86, 106, 85, 1, 70, 38, 52, 146, 99, 0, 192, 71,
   41, 6, 248, 1, 76, 197, 140, 23, 53, 2, 195, 32, 0, 0, 0, 0,
   138, 49, 12, 131, 161, 0, 131, 161, 40, 138, 49, 0, 0, 136, 173, 24,
   8, 0, 128, 97, 104, 134, 1, 0, 0, 0, 0, 128, 97, 12, 0, 0,
   104, 0, 0, 0, 0, 0, 0, 128, 97, 0, 158, 164, 24, 131, 16, 0,
   217, 87, 162, 100, 152, 1, 198, 97, 24, 134, 161, 1, 13, 37, 49, 3,
   165, 1, 13, 37, 49, 18, 213, 0, 22, 86, 81, 170, 116, 2, 154, 224,
   72, 18, 213, 0, 204, 32, 56, 20, 213, 0, 26, 37, 41, 134, 97, 0,
   13, 69, 53, 20, 213, 0, 13, 69, 101, 146, 114, 0, 128, 97, 0, 128,
   97, 0, 128, 97, 0, 128, 97, 12, 138, 49, 8, 131, 161, 0, 0, 160,
   1, 128, 6, 0, 131, 161, 72, 138, 49, 0, 13, 37, 41, 6, 96, 0,
   217, 135, 162, 168, 208, 0, 70, 67, 81, 26, 69, 1, 26, 8, 102, 32,
   168, 1, 24, 40, 8, 2, 136, 1, 78, 5, 130, 96, 229, 0, 42, 151,
   52, 9, 167, 2, 42, 151, 52, 201, 128, 0, 24, 40, 8, 37, 152, 2,
   20, 69, 105, 20, 69, 1, 141, 97, 24, 134, 209, 0, 167, 36, 73, 20,
   213, 0, 33, 88, 53, 21, 24, 2, 200, 48, 12, 28, 168, 2, 159, 169,
   170, 226, 247, 1, 95, 72, 162, 229, 247, 1, 76, 245, 125, 95, 197, 0,
   26, 8, 102, 195, 128, 0, 13, 69, 81, 87, 99, 1, 26, 8, 102, 21,
   24, 2, 13, 69, 28, 22, 213, 0, 90, 100, 24, 134, 209, 0, 20, 69,
   81, 20, 165, 1, 20, 69, 81, 84, 99, 0, 223, 247, 137, 170, 249, 1,
   223, 87, 49, 76, 245, 1, 20, 69, 53, 134, 209, 0, 234, 55, 41, 29,
   168, 2, 205, 48, 12, 195, 208, 0, 194, 96, 40, 146, 183, 1, 141, 162,
   40, 138, 210, 0, 5, 83, 125, 0, 0, 0, 0, 0, 0, 0, 0, 172,
   134, 161, 0, 0, 0, 0, 0, 208, 72, 25, 53, 2, 196, 48, 100, 32,
   120, 1, 0, 208, 80, 2, 213, 0, 150, 36, 101, 20, 53, 2, 0, 208,
   80, 154, 208, 0, 76, 53, 32, 195, 128, 0, 0, 48, 82, 84, 38, 57,
   196, 80, 141, 32, 24, 2, 6, 112, 24, 134, 209, 0, 18, 32, 73, 18,
   69, 53, 196, 0, 86, 77, 21, 2, 135, 97, 24, 134, 209, 0, 0, 64,
   169, 170, 248, 1, 0, 224, 80, 20, 69, 1, 0, 208, 80, 20, 213, 0,
   0, 112, 129, 96, 54, 32, 0, 48, 82, 84, 38, 157, 0, 112, 141, 224,
   128, 0, 0, 144, 9, 141, 228, 0, 133, 145, 25, 6, 164, 0, 0, 64,
   81, 20, 53, 2, 0, 64, 81, 84, 99, 0, 0, 240, 137, 170, 90, 1,
   0, 240, 85, 76, 245, 1, 0, 64, 81, 84, 38, 57, 0, 160, 45, 198,
   163, 1, 150, 97, 16, 134, 97, 1, 138, 162, 0, 138, 162, 0, 132, 97,
   88, 134, 65, 0, 227, 5, 0, 0, 0, 0,
};

static void pix16_font_rows(unsigned c, uint8_t *rows)
{
   const uint8_t *p = pix16_row_indices + (c - 0x20) * 6;
   unsigned i;
   for (i = 0; i < 8; i += 4, p += 3)
   {
      rows[i]     = pix16_row_masks[p[0] & 63];
      rows[i + 1] = pix16_row_masks[(p[0] >> 6) | ((p[1] & 15) << 2)];
      rows[i + 2] = pix16_row_masks[(p[1] >> 4) | ((p[2] & 3) << 4)];
      rows[i + 3] = pix16_row_masks[p[2] >> 2];
   }
}

#endif
