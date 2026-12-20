/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <stdlib.h>

#include "bitmapfont.h"

/* The built-in glyphs are laid out as a 16x16 grid, so the LUT
 * below carries one entry per code point in 0x00-0xFF. */
#define BMP_ATLAS_COLS 16
#define BMP_ATLAS_ROWS 16
#define BMP_ATLAS_SIZE (BMP_ATLAS_COLS * BMP_ATLAS_ROWS)

/* Regenerate with tools/bitmapfont_convert.py import tools/bitmapfont.bmp --carray FILE.
 * Points are numbered across the 5x10 grid. Bit 6 starts a stroke.
 * A final 128,code pair adds an earlier glyph (e.g. under an accent). */
static const uint16_t bitmapfont_offsets[] = {
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0, 0, 3, 7, 15, 25, 37, 48, 50, 55, 60, 68, 72, 74, 76, 77,
   79, 88, 93, 102, 113, 119, 129, 140, 144, 149, 159, 161, 164, 168, 172, 176,
   183, 194, 199, 204, 212, 221, 228, 234, 240, 246, 252, 258, 264, 267, 274, 280,
   284, 292, 296, 300, 311, 315, 321, 326, 332, 340, 348, 354, 359, 362, 367, 371,
   373, 375, 384, 391, 397, 403, 412, 418, 428, 434, 438, 444, 450, 453, 461, 467,
   475, 480, 485, 490, 498, 504, 510, 514, 520, 524, 529, 534, 541, 543, 550, 555,
   555, 562, 562, 564, 571, 575, 578, 582, 588, 591, 602, 609, 613, 624, 624, 629,
   629, 629, 632, 634, 639, 643, 647, 649, 651, 655, 662, 667, 671, 681, 681, 683,
   693, 693, 696, 703, 711, 718, 727, 731, 742, 744, 750, 755, 762, 766, 766, 771,
   773, 777, 781, 787, 793, 795, 801, 809, 810, 813, 818, 823, 829, 842, 853, 865,
   872, 880, 888, 896, 899, 907, 911, 920, 924, 932, 940, 949, 957, 963, 969, 977,
   985, 994, 1003, 1007, 1011, 1016, 1019, 1023, 1027, 1031, 1039, 1047, 1055, 1063, 1073, 1079,
   1090, 1094, 1098, 1103, 1106, 1110, 1114, 1122, 1126, 1130, 1134, 1139, 1143, 1146, 1149, 1154,
   1159, 1171, 1177, 1179, 1181, 1183, 1187, 1189, 1193, 1197, 1200, 1203, 1206, 1209, 1213, 1217,
   1221,
};

static const uint8_t bitmapfont_strokes[] = {
   71, 27, 101, 67, 13, 65, 11, 77, 38, 75, 36, 94, 34, 79, 19, 71,
   37, 94, 33, 75, 29, 79, 33, 77, 14, 78, 30, 102, 39, 97, 34, 74,
   11, 69, 6, 73, 99, 79, 39, 94, 37, 82, 25, 71, 18, 70, 10, 93,
   66, 12, 75, 31, 43, 67, 11, 77, 33, 41, 65, 13, 76, 32, 87, 29,
   85, 25, 79, 83, 84, 24, 76, 32, 101, 41, 84, 24, 101, 68, 40, 78,
   34, 74, 30, 100, 38, 70, 8, 86, 71, 37, 100, 38, 75, 99, 39, 83,
   26, 70, 8, 74, 78, 94, 100, 38, 87, 34, 72, 19, 70, 10, 71, 86,
   94, 72, 38, 89, 29, 76, 20, 69, 9, 84, 23, 100, 38, 29, 74, 20,
   94, 84, 23, 100, 38, 79, 30, 93, 38, 71, 15, 72, 73, 36, 69, 9,
   85, 25, 79, 128, 51, 85, 24, 97, 36, 78, 29, 70, 8, 74, 15, 81,
   96, 96, 36, 81, 78, 20, 85, 34, 89, 29, 79, 19, 74, 24, 87, 30,
   83, 27, 70, 8, 74, 78, 101, 74, 30, 100, 39, 78, 29, 81, 27, 70,
   8, 92, 71, 39, 80, 35, 91, 69, 84, 99, 128, 56, 74, 30, 100, 38,
   70, 8, 78, 98, 69, 35, 97, 36, 83, 29, 71, 19, 70, 69, 35, 39,
   70, 9, 85, 23, 69, 35, 70, 9, 85, 23, 88, 29, 87, 103, 128, 67,
   73, 39, 69, 35, 85, 24, 71, 37, 100, 38, 70, 8, 73, 34, 99, 38,
   71, 9, 69, 35, 85, 39, 73, 25, 69, 35, 39, 73, 39, 69, 35, 82,
   32, 16, 73, 39, 70, 38, 69, 35, 83, 29, 128, 67, 69, 35, 85, 23,
   72, 19, 70, 8, 97, 39, 128, 79, 93, 39, 128, 80, 100, 38, 87, 34,
   79, 22, 70, 8, 74, 78, 94, 71, 37, 69, 9, 73, 34, 69, 30, 100,
   38, 78, 37, 10, 69, 73, 73, 38, 76, 36, 69, 20, 78, 30, 74, 34,
   69, 73, 99, 103, 86, 37, 78, 23, 69, 15, 73, 85, 99, 39, 78, 30,
   69, 9, 65, 41, 43, 66, 3, 69, 44, 64, 67, 43, 41, 65, 3, 71,
   19, 75, 15, 104, 44, 71, 13, 100, 39, 90, 29, 80, 18, 88, 39, 94,
   64, 35, 38, 88, 34, 80, 18, 100, 39, 80, 19, 84, 30, 88, 34, 68,
   14, 128, 99, 89, 29, 100, 39, 80, 18, 84, 30, 88, 70, 36, 79, 18,
   66, 4, 88, 44, 110, 48, 100, 39, 84, 30, 80, 18, 64, 35, 88, 39,
   80, 18, 81, 37, 71, 80, 82, 43, 109, 47, 72, 81, 65, 36, 91, 39,
   83, 31, 66, 37, 65, 79, 35, 88, 39, 86, 37, 80, 82, 79, 35, 88,
   39, 80, 18, 100, 38, 88, 34, 84, 30, 80, 18, 99, 45, 79, 128, 111,
   103, 49, 83, 128, 111, 79, 35, 82, 20, 88, 99, 38, 80, 19, 90, 28,
   84, 98, 70, 31, 101, 39, 81, 18, 83, 39, 79, 30, 100, 39, 83, 37,
   79, 31, 83, 38, 86, 36, 79, 25, 83, 35, 79, 39, 110, 48, 108, 128,
   117, 99, 39, 79, 19, 35, 91, 37, 76, 21, 67, 7, 107, 66, 42, 96,
   41, 71, 17, 87, 27, 65, 88, 27, 85, 25, 86, 68, 49, 64, 45, 49,
   65, 4, 102, 42, 71, 42, 80, 18, 67, 4, 110, 102, 43, 100, 41, 99,
   101, 103, 66, 42, 74, 14, 66, 42, 84, 24, 74, 14, 66, 8, 70, 78,
   30, 74, 11, 69, 6, 73, 96, 98, 128, 133, 67, 7, 65, 89, 93, 128,
   115, 90, 38, 82, 26, 76, 32, 74, 30, 102, 39, 87, 36, 72, 9, 70,
   67, 7, 65, 128, 122, 71, 13, 66, 67, 12, 67, 12, 65, 6, 78, 68,
   13, 66, 11, 91, 28, 86, 23, 89, 29, 89, 29, 88, 28, 86, 26, 79,
   19, 34, 87, 33, 85, 31, 67, 7, 65, 128, 115, 93, 37, 81, 29, 96,
   39, 84, 30, 80, 28, 91, 36, 82, 19, 128, 142, 91, 37, 83, 28, 74,
   20, 65, 67, 78, 90, 91, 47, 81, 77, 38, 26, 81, 34, 83, 85, 99,
   39, 82, 30, 67, 16, 19, 68, 87, 30, 78, 21, 34, 74, 27, 89, 29,
   81, 37, 73, 18, 74, 28, 69, 91, 42, 66, 17, 67, 20, 97, 46, 89,
   32, 82, 29, 68, 81, 109, 70, 72, 80, 26, 81, 91, 128, 79, 72, 23,
   16, 66, 76, 85, 39, 89, 37, 83, 31, 81, 88, 39, 85, 24, 85, 26,
   81, 128, 79, 69, 9, 75, 13, 71, 17, 99, 39, 128, 43, 85, 23, 72,
   16, 65, 2, 82, 21, 72, 11, 65, 2, 67, 7, 79, 45, 82, 33, 40,
   103, 73, 49, 71, 47, 6, 74, 15, 72, 86, 102, 47, 101, 66, 22, 85,
   23, 70, 72, 17, 70, 11, 66, 91, 35, 79, 27, 128, 155, 78, 30, 88,
   39, 69, 15, 99, 40, 96, 34, 68, 14, 92, 73, 25, 88, 38, 94, 40,
   69, 15, 68, 87, 103, 84, 39, 74, 34, 94, 40, 82, 29, 68, 14, 64,
   11, 110, 48, 91, 35, 81, 104, 108, 81, 39, 85, 35, 86, 27, 65, 7,
   81, 39, 85, 35, 86, 27, 67, 7, 81, 39, 85, 35, 86, 27, 128, 136,
   68, 128, 194, 81, 39, 85, 35, 86, 27, 70, 72, 71, 12, 128, 194, 71,
   37, 70, 35, 102, 39, 73, 11, 87, 106, 46, 128, 67, 90, 28, 65, 7,
   79, 99, 128, 99, 90, 28, 67, 7, 79, 99, 128, 99, 90, 28, 66, 8,
   70, 79, 99, 128, 99, 90, 28, 70, 72, 79, 99, 128, 99, 65, 82, 100,
   102, 128, 105, 67, 82, 100, 102, 128, 105, 81, 37, 100, 38, 80, 18, 128,
   136, 81, 37, 100, 38, 80, 18, 70, 72, 70, 36, 93, 37, 77, 24, 84,
   22, 71, 83, 39, 80, 38, 79, 35, 68, 128, 136, 65, 7, 128, 111, 67,
   7, 128, 111, 66, 8, 70, 128, 111, 68, 128, 212, 70, 72, 128, 111, 78,
   30, 74, 34, 82, 90, 128, 48, 83, 34, 79, 30, 100, 38, 65, 7, 83,
   34, 79, 30, 100, 38, 67, 7, 83, 34, 79, 30, 100, 38, 128, 136, 83,
   34, 79, 30, 100, 38, 70, 72, 91, 37, 83, 28, 74, 20, 67, 7, 78,
   90, 70, 41, 93, 36, 75, 24, 70, 36, 98, 37, 83, 26, 72, 19, 71,
   93, 104, 65, 7, 128, 97, 67, 7, 128, 97, 66, 8, 70, 128, 97, 68,
   128, 226, 70, 72, 128, 97, 71, 12, 128, 226, 88, 36, 82, 30, 102, 39,
   80, 27, 106, 46, 128, 99, 65, 7, 128, 101, 67, 7, 128, 101, 66, 8,
   70, 128, 101, 70, 72, 128, 101, 65, 128, 105, 67, 128, 105, 81, 37, 80,
   128, 136, 81, 37, 70, 72, 80, 85, 24, 100, 38, 83, 34, 89, 30, 73,
   13, 70, 7, 68, 8, 66, 6, 128, 110, 128, 210, 128, 211, 128, 212, 67,
   69, 128, 210, 128, 214, 84, 24, 76, 96, 87, 31, 128, 111, 103, 128, 217,
   103, 128, 218, 103, 128, 219, 103, 128, 220, 67, 7, 128, 121, 69, 10, 128,
   112, 70, 72, 128, 121,
};

void bitmapfont_get_rows(uint8_t code, uint16_t *rows)
{
   unsigned i, end, x = 0, y = 0;
   for (i = 0; i < FONT_HEIGHT; i++)
      rows[i] = 0;

   i   = bitmapfont_offsets[code];
   end = bitmapfont_offsets[code + 1];
   while (i < end)
   {
      unsigned op = bitmapfont_strokes[i++];
      unsigned u, v, dx, dy, n, j;
      if (op == 128)
      {
         code = bitmapfont_strokes[i];
         i    = bitmapfont_offsets[code];
         end  = bitmapfont_offsets[code + 1];
         continue;
      }

      u = (op & 63) % FONT_WIDTH;
      v = (op & 63) / FONT_WIDTH;
      if (op & 64)
         rows[v] |= 1u << u;
      else
      {
         dx = u > x ? u - x : x - u;
         dy = v > y ? v - y : y - v;
         n  = dx > dy ? dx : dy;
         for (j = 1; j <= n; j++)
         {
            unsigned col = (x * (n - j) + u * j + n / 2) / n;
            unsigned row = (y * (n - j) + v * j + n / 2) / n;
            rows[row] |= 1u << col;
         }
      }
      x = u;
      y = v;
   }
}

/* Generates a boolean LUT:
 *   lut[num_glyphs][glyph_width * glyph_height]
 * LUT value is 'true' if glyph pixel has a
 * non-zero value.
 * Returned object must be freed using
 * bitmapfont_free_lut().
 * Returns NULL in the event of an error. */
bitmapfont_lut_t *bitmapfont_get_lut(void)
{
   bitmapfont_lut_t *font = NULL;
   size_t symbol_index;
   size_t i, j;

   /* Initialise font struct */
   if (!(font = (bitmapfont_lut_t*)calloc(1, sizeof(bitmapfont_lut_t))))
      goto error;

   font->glyph_min = 0;
   font->glyph_max = BMP_ATLAS_SIZE - 1;

   /* Note: Need to use a calloc() here, otherwise
    * we'll get undefined behaviour when calling
    * bitmapfont_free_lut() if the following loop fails */
   font->lut = (bool**)calloc(1, BMP_ATLAS_SIZE * sizeof(bool*));
   if (!font->lut)
      goto error;

   /* Loop over all possible characters */
   for (symbol_index = 0; symbol_index < BMP_ATLAS_SIZE; symbol_index++)
   {
      uint16_t rows[FONT_HEIGHT];
      /* Allocate memory for current symbol */
      font->lut[symbol_index] = (bool*)malloc(FONT_WIDTH *
            FONT_HEIGHT * sizeof(bool));
      if (!font->lut[symbol_index])
         goto error;

      bitmapfont_get_rows((uint8_t)symbol_index, rows);
      for (j = 0; j < FONT_HEIGHT; j++)
         for (i = 0; i < FONT_WIDTH; i++)
            font->lut[symbol_index][i + j * FONT_WIDTH] =
                  (rows[j] & (1u << i)) != 0;
   }

   if (!bitmapfont_build_rows(font, FONT_WIDTH, FONT_HEIGHT))
      goto error;

   return font;

error:
   if (font)
      bitmapfont_free_lut(font);

   return NULL;
}

bool bitmapfont_build_rows(bitmapfont_lut_t *font,
      unsigned glyph_width, unsigned glyph_height)
{
   size_t symbol_index;
   size_t num_glyphs = (font->glyph_max - font->glyph_min) + 1;
   uint16_t *rows    = (uint16_t*)malloc(
         num_glyphs * glyph_height * sizeof(uint16_t));

   if (!rows)
      return false;

   free(font->rows);
   font->rows = rows;

   for (symbol_index = 0; symbol_index < num_glyphs; symbol_index++)
   {
      const bool *symbol_lut = font->lut[symbol_index];
      unsigned i, j;

      for (j = 0; j < glyph_height; j++)
      {
         unsigned mask = 0;

         for (i = 0; i < glyph_width; i++)
            if (symbol_lut[i + (j * glyph_width)])
               mask |= 1u << i;

         *rows++ = (uint16_t)mask;
      }
   }

   return true;
}

void bitmapfont_free_lut(bitmapfont_lut_t *font)
{
   if (!font)
      return;

   free(font->rows);

   if (font->lut)
   {
      size_t i;
      size_t num_glyphs = (font->glyph_max - font->glyph_min) + 1;

      for (i = 0; i < num_glyphs; i++)
      {
         if (font->lut[i])
            free(font->lut[i]);
         font->lut[i] = NULL;
      }

      free(font->lut);
   }

   free(font);
}
