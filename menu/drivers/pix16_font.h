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
#include "../../gfx/bitmap_strokes.h"

static void pix16_draw_font(uint8_t *rows)
{
   uint8_t *g;
   memset(rows, 0, 95 * 8);

   /* U+0021 ! */
   g = rows + 1 * 8;
   STROKE(g, 3, 0, 2, 5, 0);
   STROKE(g, 2, 1, 4, 2, 0);
   INK(g, 3, 6, 2);

   /* U+0022 " */
   g = rows + 2 * 8;
   STROKE(g, 1, 0, 2, 2, 0);
   STROKE(g, 4, 0, 2, 2, 0);

   /* U+0023 # */
   g = rows + 3 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 4, 0, 2, 7, 0);
   INK(g, 0, 2, 7);
   INK(g, 0, 4, 7);

   /* U+0024 $ */
   g = rows + 4 * 8;
   STROKE(g, 2, 0, 2, 3, -1);
   STROKE(g, 4, 4, 2, 3, -1);
   INK(g, 1, 3, 4);
   INK(g, 0, 5, 5);
   INK(g, 1, 1, 5);

   /* U+0025 % */
   g = rows + 5 * 8;
   STROKE(g, 5, 1, 2, 6, -1);
   STROKE(g, 0, 1, 2, 2, 0);
   STROKE(g, 5, 5, 2, 2, 0);

   /* U+0026 & */
   g = rows + 6 * 8;
   STROKE(g, 2, 3, 2, 4, 1);
   STROKE(g, 2, 2, 2, 3, -1);
   STROKE(g, 0, 5, 2, 2, 1);
   STROKE(g, 2, 0, 2, 2, -1);
   STROKE(g, 4, 0, 1, 3, 0);
   STROKE(g, 5, 3, 2, 2, -1);
   INK(g, 1, 6, 3);
   INK(g, 4, 1, 2);

   /* U+0027 ' */
   g = rows + 7 * 8;
   STROKE(g, 1, 0, 2, 2, 0);
   INK(g, 0, 2, 2);

   /* U+0028 ( */
   g = rows + 8 * 8;
   STROKE(g, 1, 2, 2, 3, 0);
   STROKE(g, 1, 4, 2, 3, 1);
   STROKE(g, 3, 0, 2, 3, -1);

   /* U+0029 ) */
   g = rows + 9 * 8;
   STROKE(g, 3, 2, 2, 3, 0);
   STROKE(g, 1, 0, 2, 3, 1);
   STROKE(g, 3, 4, 2, 3, -1);

   /* U+002A * */
   g = rows + 10 * 8;
   STROKE(g, 2, 2, 4, 3, 0);
   INK(g, 0, 3, 8);
   STROKE(g, 1, 1, 2, 5, 1);
   STROKE(g, 5, 1, 2, 5, -1);

   /* U+002B + */
   g = rows + 11 * 8;
   STROKE(g, 2, 1, 2, 5, 0);
   INK(g, 0, 3, 6);

   /* U+002C , */
   g = rows + 12 * 8;
   STROKE(g, 2, 5, 2, 2, 0);
   INK(g, 1, 7, 2);

   /* U+002D - */
   g = rows + 13 * 8;
   INK(g, 0, 3, 6);

   /* U+002E . */
   g = rows + 14 * 8;
   STROKE(g, 2, 5, 2, 2, 0);

   /* U+002F / */
   g = rows + 15 * 8;
   STROKE(g, 5, 0, 2, 6, -1);
   STROKE(g, 0, 5, 1, 2, 0);

   /* U+0030 0 */
   g = rows + 16 * 8;
   STROKE(g, 0, 1, 2, 5, 0);
   STROKE(g, 5, 1, 2, 5, 0);
   STROKE(g, 5, 1, 2, 5, -1);
   INK(g, 1, 0, 5);
   INK(g, 1, 6, 5);

   /* U+0031 1 */
   g = rows + 17 * 8;
   STROKE(g, 2, 0, 2, 7, 0);
   INK(g, 0, 6, 6);
   INK(g, 1, 1, 3);

   /* U+0032 2 */
   g = rows + 18 * 8;
   INK(g, 0, 6, 6);
   STROKE(g, 2, 3, 2, 3, -1);
   INK(g, 1, 0, 4);
   STROKE(g, 4, 1, 2, 2, 0);
   STROKE(g, 4, 5, 2, 2, 0);
   INK(g, 0, 1, 2);
   STROKE(g, 4, 0, 1, 4, 0);

   /* U+0033 3 */
   g = rows + 19 * 8;
   STROKE(g, 4, 0, 1, 7, 0);
   STROKE(g, 0, 5, 2, 2, 1);
   STROKE(g, 1, 0, 2, 2, -1);
   STROKE(g, 4, 1, 2, 2, 0);
   STROKE(g, 4, 4, 2, 2, 0);
   INK(g, 2, 3, 3);
   INK(g, 1, 0, 4);
   INK(g, 1, 6, 4);

   /* U+0034 4 */
   g = rows + 20 * 8;
   STROKE(g, 4, 0, 2, 7, 0);
   STROKE(g, 3, 0, 2, 4, -1);
   INK(g, 0, 4, 7);
   INK(g, 3, 6, 4);

   /* U+0035 5 */
   g = rows + 21 * 8;
   STROKE(g, 0, 0, 2, 3, 0);
   STROKE(g, 4, 3, 2, 3, 0);
   INK(g, 0, 0, 6);
   INK(g, 1, 6, 4);
   INK(g, 0, 2, 5);
   INK(g, 0, 5, 2);

   /* U+0036 6 */
   g = rows + 22 * 8;
   STROKE(g, 0, 2, 2, 4, 0);
   INK(g, 1, 6, 4);
   STROKE(g, 4, 4, 2, 2, 0);
   STROKE(g, 2, 0, 2, 3, -1);
   INK(g, 0, 3, 5);
   INK(g, 2, 0, 3);

   /* U+0037 7 */
   g = rows + 23 * 8;
   INK(g, 0, 0, 6);
   STROKE(g, 2, 4, 2, 3, 0);
   STROKE(g, 4, 0, 2, 3, 0);
   STROKE(g, 0, 0, 2, 2, 0);
   INK(g, 3, 3, 2);

   /* U+0038 8 */
   g = rows + 24 * 8;
   memcpy(g, rows + 19 * 8, 8);
   STROKE(g, 1, 0, 1, 7, 0);
   STROKE(g, 0, 1, 2, 2, 0);
   STROKE(g, 0, 4, 2, 2, 0);

   /* U+0039 9 */
   g = rows + 25 * 8;
   STROKE(g, 4, 1, 2, 4, 0);
   STROKE(g, 0, 1, 2, 2, 0);
   INK(g, 1, 0, 4);
   STROKE(g, 4, 4, 2, 3, -1);
   INK(g, 1, 3, 5);
   INK(g, 1, 6, 3);

   /* U+003A : */
   g = rows + 26 * 8;
   STROKE(g, 2, 1, 2, 2, 0);
   STROKE(g, 2, 5, 2, 2, 0);

   /* U+003B ; */
   g = rows + 27 * 8;
   memcpy(g, rows + 26 * 8, 8);
   INK(g, 1, 7, 2);

   /* U+003C < */
   g = rows + 28 * 8;
   STROKE(g, 0, 3, 2, 4, 1);
   STROKE(g, 3, 0, 2, 4, -1);

   /* U+003D = */
   g = rows + 29 * 8;
   INK(g, 0, 2, 6);
   INK(g, 0, 5, 6);

   /* U+003E > */
   g = rows + 30 * 8;
   STROKE(g, 1, 0, 2, 4, 1);
   STROKE(g, 4, 3, 2, 4, -1);

   /* U+003F ? */
   g = rows + 31 * 8;
   STROKE(g, 4, 2, 2, 3, -1);
   INK(g, 1, 0, 4);
   STROKE(g, 4, 1, 2, 2, 0);
   INK(g, 0, 1, 2);
   INK(g, 2, 6, 2);

   /* U+0040 @ */
   g = rows + 32 * 8;
   STROKE(g, 3, 2, 4, 3, 0);
   STROKE(g, 0, 1, 2, 5, 0);
   INK(g, 1, 0, 5);
   INK(g, 1, 6, 4);
   STROKE(g, 5, 1, 2, 4, 0);

   /* U+0041 A */
   g = rows + 33 * 8;
   STROKE(g, 0, 2, 2, 5, 0);
   STROKE(g, 4, 2, 2, 5, 0);
   INK(g, 1, 1, 4);
   INK(g, 0, 4, 6);
   STROKE(g, 2, 0, 2, 2, 0);

   /* U+0042 B */
   g = rows + 34 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 5, 0, 1, 7, 0);
   INK(g, 0, 0, 6);
   INK(g, 0, 6, 6);
   INK(g, 1, 3, 5);
   STROKE(g, 5, 1, 2, 2, 0);
   STROKE(g, 5, 4, 2, 2, 0);

   /* U+0043 C */
   g = rows + 35 * 8;
   STROKE(g, 0, 2, 2, 3, 0);
   INK(g, 2, 0, 4);
   INK(g, 2, 6, 4);
   STROKE(g, 1, 1, 1, 5, 0);
   INK(g, 5, 1, 2);
   INK(g, 5, 5, 2);
   INK(g, 1, 1, 2);
   INK(g, 1, 5, 2);

   /* U+0044 D */
   g = rows + 36 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 5, 2, 2, 3, 0);
   STROKE(g, 3, 0, 2, 3, 1);
   STROKE(g, 5, 4, 2, 3, -1);
   INK(g, 0, 0, 5);
   INK(g, 0, 6, 5);

   /* U+0045 E */
   g = rows + 37 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   INK(g, 0, 0, 7);
   INK(g, 0, 6, 7);
   STROKE(g, 4, 2, 1, 3, 0);
   INK(g, 1, 3, 4);
   STROKE(g, 6, 0, 1, 2, 0);
   STROKE(g, 6, 5, 1, 2, 0);

   /* U+0046 F */
   g = rows + 38 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   INK(g, 0, 0, 7);
   STROKE(g, 4, 2, 1, 3, 0);
   INK(g, 0, 6, 4);
   INK(g, 1, 3, 4);
   STROKE(g, 6, 0, 1, 2, 0);

   /* U+0047 G */
   g = rows + 39 * 8;
   memcpy(g, rows + 35 * 8, 8);
   STROKE(g, 5, 4, 2, 3, 0);
   INK(g, 4, 4, 3);

   /* U+0048 H */
   g = rows + 40 * 8;
   STROKE(g, 0, 0, 2, 7, 0);
   STROKE(g, 4, 0, 2, 7, 0);
   INK(g, 0, 3, 6);

   /* U+0049 I */
   g = rows + 41 * 8;
   STROKE(g, 2, 0, 2, 7, 0);
   INK(g, 1, 0, 4);
   INK(g, 1, 6, 4);

   /* U+004A J */
   g = rows + 42 * 8;
   STROKE(g, 4, 0, 2, 6, 0);
   STROKE(g, 0, 4, 2, 2, 0);
   INK(g, 1, 6, 4);
   INK(g, 3, 0, 4);

   /* U+004B K */
   g = rows + 43 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 3, 3, 2, 3, 1);
   STROKE(g, 5, 0, 2, 2, 0);
   STROKE(g, 5, 5, 2, 2, 0);
   INK(g, 4, 2, 2);
   INK(g, 0, 0, 3);
   INK(g, 0, 6, 3);

   /* U+004C L */
   g = rows + 44 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   INK(g, 0, 6, 7);
   INK(g, 0, 0, 4);
   STROKE(g, 5, 5, 2, 2, 0);
   STROKE(g, 6, 4, 1, 3, 0);

   /* U+004D M */
   g = rows + 45 * 8;
   STROKE(g, 0, 0, 2, 7, 0);
   STROKE(g, 5, 0, 2, 7, 0);
   STROKE(g, 0, 2, 7, 2, 0);
   STROKE(g, 0, 1, 3, 3, 0);
   STROKE(g, 4, 1, 3, 3, 0);
   STROKE(g, 3, 2, 1, 3, 0);

   /* U+004E N */
   g = rows + 46 * 8;
   STROKE(g, 0, 0, 2, 7, 0);
   STROKE(g, 5, 0, 2, 7, 0);
   STROKE(g, 0, 0, 2, 6, 1);

   /* U+004F O */
   g = rows + 47 * 8;
   STROKE(g, 0, 2, 2, 3, 0);
   STROKE(g, 5, 2, 2, 3, 0);
   STROKE(g, 0, 4, 2, 3, 1);
   STROKE(g, 2, 0, 2, 3, -1);
   STROKE(g, 3, 0, 2, 3, 1);
   STROKE(g, 5, 4, 2, 3, -1);

   /* U+0050 P */
   g = rows + 48 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   INK(g, 0, 0, 6);
   STROKE(g, 5, 1, 2, 2, 0);
   INK(g, 1, 3, 5);
   INK(g, 0, 6, 4);

   /* U+0051 Q */
   g = rows + 49 * 8;
   STROKE(g, 0, 1, 2, 4, 0);
   STROKE(g, 4, 1, 2, 4, 0);
   STROKE(g, 2, 5, 3, 2, 1);
   INK(g, 1, 0, 4);
   STROKE(g, 1, 0, 1, 6, 0);
   STROKE(g, 3, 4, 2, 3, 0);

   /* U+0052 R */
   g = rows + 50 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 5, 0, 1, 7, 0);
   STROKE(g, 0, 0, 1, 7, 1);
   INK(g, 0, 0, 6);
   STROKE(g, 5, 1, 2, 2, 0);
   STROKE(g, 3, 3, 2, 3, 1);
   INK(g, 0, 6, 3);

   /* U+0053 S */
   g = rows + 51 * 8;
   STROKE(g, 0, 1, 2, 5, 1);
   INK(g, 1, 0, 4);
   INK(g, 1, 6, 4);
   INK(g, 0, 5, 2);
   INK(g, 4, 1, 2);
   STROKE(g, 0, 2, 3, 2, 1);
   STROKE(g, 4, 4, 2, 2, 0);

   /* U+0054 T */
   g = rows + 52 * 8;
   memcpy(g, rows + 41 * 8, 8);
   INK(g, 0, 0, 6);
   STROKE(g, 0, 0, 1, 2, 0);
   STROKE(g, 5, 0, 1, 2, 0);

   /* U+0055 U */
   g = rows + 53 * 8;
   STROKE(g, 0, 0, 2, 7, 0);
   STROKE(g, 4, 0, 2, 7, 0);
   INK(g, 0, 6, 6);

   /* U+0056 V */
   g = rows + 54 * 8;
   STROKE(g, 0, 0, 2, 5, 0);
   STROKE(g, 4, 0, 2, 5, 0);
   INK(g, 1, 5, 4);
   STROKE(g, 2, 5, 2, 2, 0);

   /* U+0057 W */
   g = rows + 55 * 8;
   STROKE(g, 0, 0, 2, 7, 0);
   STROKE(g, 5, 0, 2, 7, 0);
   INK(g, 0, 4, 7);
   STROKE(g, 0, 4, 3, 2, 0);
   STROKE(g, 4, 4, 3, 2, 0);
   STROKE(g, 3, 3, 1, 2, 0);

   /* U+0058 X */
   g = rows + 56 * 8;
   STROKE(g, 0, 1, 2, 6, 1);
   STROKE(g, 5, 1, 2, 6, -1);
   STROKE(g, 0, 0, 2, 2, 0);
   STROKE(g, 5, 0, 2, 2, 0);

   /* U+0059 Y */
   g = rows + 57 * 8;
   STROKE(g, 2, 3, 2, 4, 0);
   STROKE(g, 0, 0, 2, 3, 0);
   STROKE(g, 4, 0, 2, 3, 0);
   INK(g, 1, 3, 4);
   INK(g, 1, 6, 4);

   /* U+005A Z */
   g = rows + 58 * 8;
   STROKE(g, 5, 1, 2, 6, -1);
   INK(g, 0, 0, 7);
   INK(g, 0, 6, 7);
   STROKE(g, 0, 0, 2, 2, 0);
   STROKE(g, 5, 5, 2, 2, 0);
   STROKE(g, 0, 0, 1, 3, 0);
   STROKE(g, 6, 4, 1, 3, 0);

   /* U+005B [ */
   g = rows + 59 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   INK(g, 1, 0, 4);
   INK(g, 1, 6, 4);

   /* U+005C \ */
   g = rows + 60 * 8;
   STROKE(g, 0, 0, 2, 6, 1);
   STROKE(g, 6, 5, 1, 2, 0);

   /* U+005D ] */
   g = rows + 61 * 8;
   STROKE(g, 3, 0, 2, 7, 0);
   INK(g, 1, 0, 4);
   INK(g, 1, 6, 4);

   /* U+005E ^ */
   g = rows + 62 * 8;
   STROKE(g, 2, 1, 2, 3, -1);
   STROKE(g, 3, 1, 2, 3, 1);
   STROKE(g, 3, 0, 1, 2, 0);

   /* U+005F _ */
   g = rows + 63 * 8;
   INK(g, 0, 7, 8);

   /* U+0060 ` */
   g = rows + 64 * 8;
   STROKE(g, 2, 0, 2, 2, 0);
   INK(g, 3, 2, 2);

   /* U+0061 a */
   g = rows + 65 * 8;
   STROKE(g, 4, 3, 2, 3, 0);
   INK(g, 1, 2, 4);
   STROKE(g, 0, 5, 2, 2, 1);
   INK(g, 1, 4, 5);
   INK(g, 5, 6, 2);
   INK(g, 1, 6, 3);

   /* U+0062 b */
   g = rows + 66 * 8;
   STROKE(g, 1, 0, 2, 6, 0);
   STROKE(g, 5, 3, 1, 4, 0);
   INK(g, 1, 3, 5);
   STROKE(g, 5, 4, 2, 2, 0);
   INK(g, 3, 6, 3);
   INK(g, 0, 6, 2);
   INK(g, 0, 0, 3);

   /* U+0063 c */
   g = rows + 67 * 8;
   STROKE(g, 0, 3, 2, 3, 0);
   INK(g, 1, 2, 4);
   INK(g, 1, 6, 4);
   INK(g, 4, 3, 2);
   INK(g, 4, 5, 2);

   /* U+0064 d */
   g = rows + 68 * 8;
   STROKE(g, 4, 0, 2, 6, 0);
   STROKE(g, 0, 4, 2, 2, 0);
   INK(g, 1, 3, 5);
   INK(g, 1, 6, 3);
   INK(g, 5, 6, 2);
   INK(g, 3, 0, 3);

   /* U+0065 e */
   g = rows + 69 * 8;
   STROKE(g, 0, 3, 2, 3, 0);
   INK(g, 0, 4, 6);
   INK(g, 1, 2, 4);
   INK(g, 1, 6, 4);
   STROKE(g, 4, 3, 2, 2, 0);

   /* U+0066 f */
   g = rows + 70 * 8;
   STROKE(g, 1, 1, 2, 6, 0);
   STROKE(g, 3, 0, 2, 2, 1);
   INK(g, 0, 3, 4);
   INK(g, 0, 6, 4);
   STROKE(g, 2, 0, 1, 7, 0);

   /* U+0067 g */
   g = rows + 71 * 8;
   STROKE(g, 4, 3, 2, 4, 0);
   INK(g, 0, 7, 5);
   STROKE(g, 0, 3, 2, 2, 0);
   INK(g, 1, 5, 5);
   INK(g, 1, 2, 3);
   INK(g, 5, 2, 2);

   /* U+0068 h */
   g = rows + 72 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 5, 3, 2, 4, 0);
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 5, 2, 1, 5, 0);
   INK(g, 0, 0, 3);

   /* U+0069 i */
   g = rows + 73 * 8;
   STROKE(g, 2, 2, 2, 5, 0);
   INK(g, 1, 6, 4);
   INK(g, 2, 0, 2);
   INK(g, 1, 2, 3);

   /* U+006A j */
   g = rows + 74 * 8;
   STROKE(g, 4, 2, 2, 5, 0);
   STROKE(g, 0, 5, 2, 2, 0);
   INK(g, 1, 7, 4);
   INK(g, 4, 0, 2);

   /* U+006B k */
   g = rows + 75 * 8;
   STROKE(g, 1, 0, 2, 7, 0);
   STROKE(g, 3, 4, 2, 3, 1);
   STROKE(g, 5, 2, 2, 3, -1);
   INK(g, 0, 0, 3);
   INK(g, 0, 6, 3);

   /* U+006C l */
   g = rows + 76 * 8;
   STROKE(g, 2, 0, 2, 7, 0);
   INK(g, 1, 6, 4);
   INK(g, 1, 0, 3);

   /* U+006D m */
   g = rows + 77 * 8;
   STROKE(g, 0, 3, 7, 2, 0);
   STROKE(g, 0, 2, 2, 5, 0);
   STROKE(g, 5, 3, 2, 4, 0);
   STROKE(g, 4, 2, 2, 3, 0);
   STROKE(g, 3, 3, 1, 3, 0);

   /* U+006E n */
   g = rows + 78 * 8;
   STROKE(g, 0, 2, 2, 5, 0);
   STROKE(g, 4, 3, 2, 4, 0);
   INK(g, 0, 2, 5);

   /* U+006F o */
   g = rows + 79 * 8;
   memcpy(g, rows + 67 * 8, 8);
   STROKE(g, 4, 3, 2, 3, 0);

   /* U+0070 p */
   g = rows + 80 * 8;
   STROKE(g, 1, 3, 2, 5, 0);
   STROKE(g, 5, 2, 1, 4, 0);
   INK(g, 1, 5, 5);
   INK(g, 0, 7, 4);
   STROKE(g, 5, 3, 2, 2, 0);
   INK(g, 3, 2, 3);
   INK(g, 0, 2, 2);

   /* U+0071 q */
   g = rows + 81 * 8;
   STROKE(g, 4, 3, 2, 5, 0);
   STROKE(g, 0, 3, 2, 2, 0);
   INK(g, 1, 5, 5);
   INK(g, 1, 2, 3);
   INK(g, 3, 7, 4);
   INK(g, 5, 2, 2);

   /* U+0072 r */
   g = rows + 82 * 8;
   STROKE(g, 1, 3, 2, 4, 0);
   STROKE(g, 5, 3, 2, 2, 0);
   INK(g, 3, 2, 3);
   INK(g, 0, 6, 4);
   INK(g, 0, 2, 2);
   INK(g, 1, 3, 3);

   /* U+0073 s */
   g = rows + 83 * 8;
   INK(g, 0, 6, 5);
   INK(g, 1, 2, 5);
   INK(g, 1, 4, 4);
   INK(g, 0, 3, 2);
   INK(g, 4, 5, 2);

   /* U+0074 t */
   g = rows + 84 * 8;
   STROKE(g, 2, 1, 2, 5, 0);
   INK(g, 1, 2, 5);
   STROKE(g, 3, 0, 1, 7, 0);
   STROKE(g, 5, 5, 1, 2, -1);

   /* U+0075 u */
   g = rows + 85 * 8;
   STROKE(g, 0, 2, 2, 4, 0);
   STROKE(g, 4, 2, 2, 4, 0);
   INK(g, 1, 6, 3);
   INK(g, 5, 6, 2);

   /* U+0076 v */
   g = rows + 86 * 8;
   STROKE(g, 0, 2, 2, 3, 0);
   STROKE(g, 4, 2, 2, 3, 0);
   INK(g, 1, 5, 4);
   STROKE(g, 2, 5, 2, 2, 0);

   /* U+0077 w */
   g = rows + 87 * 8;
   STROKE(g, 0, 4, 7, 2, 0);
   STROKE(g, 0, 2, 2, 4, 0);
   STROKE(g, 5, 2, 2, 4, 0);
   STROKE(g, 1, 4, 2, 3, 0);
   STROKE(g, 4, 4, 2, 3, 0);
   STROKE(g, 3, 3, 1, 3, 0);

   /* U+0078 x */
   g = rows + 88 * 8;
   STROKE(g, 0, 2, 2, 3, 1);
   STROKE(g, 3, 4, 2, 3, 1);
   STROKE(g, 2, 4, 2, 3, -1);
   STROKE(g, 5, 2, 2, 3, -1);

   /* U+0079 y */
   g = rows + 89 * 8;
   STROKE(g, 4, 2, 2, 5, 0);
   STROKE(g, 0, 2, 2, 3, 0);
   INK(g, 0, 7, 5);
   INK(g, 1, 5, 5);

   /* U+007A z */
   g = rows + 90 * 8;
   STROKE(g, 4, 2, 2, 5, -1);
   INK(g, 0, 2, 6);
   INK(g, 0, 6, 6);
   STROKE(g, 0, 2, 1, 2, 0);
   STROKE(g, 5, 5, 1, 2, 0);

   /* U+007B { */
   g = rows + 91 * 8;
   STROKE(g, 2, 1, 1, 5, 0);
   STROKE(g, 3, 0, 1, 3, 0);
   STROKE(g, 3, 4, 1, 3, 0);
   INK(g, 0, 3, 3);
   INK(g, 3, 0, 3);
   INK(g, 3, 6, 3);

   /* U+007C | */
   g = rows + 92 * 8;
   STROKE(g, 3, 0, 2, 3, 0);
   STROKE(g, 3, 4, 2, 3, 0);

   /* U+007D } */
   g = rows + 93 * 8;
   STROKE(g, 3, 1, 1, 5, 0);
   INK(g, 0, 0, 3);
   INK(g, 0, 6, 3);
   STROKE(g, 2, 1, 2, 2, 0);
   STROKE(g, 2, 4, 2, 2, 0);
   INK(g, 3, 3, 3);

   /* U+007E ~ */
   g = rows + 94 * 8;
   STROKE(g, 1, 0, 2, 2, -1);
   STROKE(g, 5, 0, 2, 2, -1);
   STROKE(g, 3, 0, 1, 2, 0);
}

#undef STROKE
#undef INK

#endif
