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

#include "bitmap_strokes.h"

void bitmapfont_generate_builtin(uint8_t *rows)
{
   uint8_t *g;
   memset(rows, 0, 256 * 10);

   /* code 0021 ! */
   g = rows + 33 * 10;
   STROKE(g, 2, 1, 1, 5, 0);
   INK(g, 2, 7, 1);

   /* code 0022 " */
   g = rows + 34 * 10;
   STROKE(g, 1, 0, 1, 3, 0);
   STROKE(g, 3, 0, 1, 3, 0);

   /* code 0023 # */
   g = rows + 35 * 10;
   STROKE(g, 1, 2, 1, 6, 0);
   STROKE(g, 3, 2, 1, 6, 0);
   INK(g, 0, 3, 5);
   INK(g, 0, 6, 5);

   /* code 0024 $ */
   g = rows + 36 * 10;
   STROKE(g, 2, 1, 1, 7, 0);
   INK(g, 0, 6, 4);
   INK(g, 1, 2, 4);
   INK(g, 1, 4, 3);
   INK(g, 0, 3, 1);
   INK(g, 4, 5, 1);

   /* code 0025 % */
   g = rows + 37 * 10;
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 0, 1, 2, 2, 0);
   STROKE(g, 3, 6, 2, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 1, 1, 2, 0);

   /* code 0026 & */
   g = rows + 38 * 10;
   STROKE(g, 0, 3, 1, 5, 1);
   STROKE(g, 0, 5, 1, 2, 0);
   INK(g, 1, 1, 2);
   INK(g, 1, 7, 2);
   STROKE(g, 3, 2, 1, 2, 0);
   STROKE(g, 0, 2, 1, 2, 0);
   INK(g, 1, 4, 2);
   INK(g, 4, 5, 1);

   /* code 0027 ' */
   g = rows + 39 * 10;
   STROKE(g, 2, 0, 1, 3, 0);

   /* code 0028 ( */
   g = rows + 40 * 10;
   STROKE(g, 1, 2, 1, 5, 0);
   STROKE(g, 1, 6, 1, 3, 1);
   STROKE(g, 3, 0, 1, 3, -1);

   /* code 0029 ) */
   g = rows + 41 * 10;
   STROKE(g, 3, 2, 1, 5, 0);
   STROKE(g, 1, 0, 1, 3, 1);
   STROKE(g, 3, 6, 1, 3, -1);

   /* code 002A * */
   g = rows + 42 * 10;
   STROKE(g, 2, 2, 1, 5, 0);
   INK(g, 1, 4, 3);
   INK(g, 0, 3, 1);
   INK(g, 0, 5, 1);
   INK(g, 4, 3, 1);
   INK(g, 4, 5, 1);

   /* code 002B + */
   g = rows + 43 * 10;
   INK(g, 0, 4, 5);
   STROKE(g, 2, 2, 1, 5, 0);

   /* code 002C , */
   g = rows + 44 * 10;
   STROKE(g, 2, 7, 1, 2, -1);

   /* code 002D - */
   g = rows + 45 * 10;
   INK(g, 0, 4, 5);

   /* code 002E . */
   g = rows + 46 * 10;
   INK(g, 2, 7, 1);

   /* code 002F / */
   g = rows + 47 * 10;
   STROKE(g, 1, 6, 1, 2, 0);
   STROKE(g, 2, 4, 1, 2, 0);
   STROKE(g, 3, 2, 1, 2, 0);
   STROKE(g, 4, 0, 1, 2, 0);
   INK(g, 0, 8, 1);

   /* code 0030 0 */
   g = rows + 48 * 10;
   STROKE(g, 0, 2, 1, 5, 0);
   STROKE(g, 4, 2, 1, 5, 0);
   INK(g, 1, 1, 3);
   INK(g, 1, 7, 3);
   INK(g, 2, 4, 1);

   /* code 0031 1 */
   g = rows + 49 * 10;
   STROKE(g, 2, 1, 1, 7, 0);
   INK(g, 1, 7, 3);
   INK(g, 1, 2, 2);

   /* code 0032 2 */
   g = rows + 50 * 10;
   INK(g, 0, 7, 5);
   INK(g, 1, 1, 3);
   STROKE(g, 2, 4, 1, 3, -1);
   STROKE(g, 4, 2, 1, 2, 0);
   INK(g, 2, 4, 2);
   INK(g, 0, 2, 1);

   /* code 0033 3 */
   g = rows + 51 * 10;
   INK(g, 1, 1, 3);
   INK(g, 1, 7, 3);
   INK(g, 2, 4, 2);
   STROKE(g, 4, 2, 1, 2, 0);
   STROKE(g, 4, 5, 1, 2, 0);
   INK(g, 0, 2, 1);
   INK(g, 0, 6, 1);

   /* code 0034 4 */
   g = rows + 52 * 10;
   STROKE(g, 3, 1, 1, 7, 0);
   INK(g, 0, 5, 5);
   STROKE(g, 3, 1, 1, 4, -1);

   /* code 0035 5 */
   g = rows + 53 * 10;
   INK(g, 0, 1, 5);
   INK(g, 0, 4, 4);
   INK(g, 1, 7, 3);
   STROKE(g, 0, 1, 1, 4, 0);
   STROKE(g, 4, 5, 1, 2, 0);
   INK(g, 0, 6, 1);

   /* code 0036 6 */
   g = rows + 54 * 10;
   STROKE(g, 0, 3, 1, 4, 0);
   INK(g, 0, 4, 4);
   INK(g, 1, 7, 3);
   INK(g, 2, 1, 2);
   STROKE(g, 4, 5, 1, 2, 0);
   INK(g, 1, 2, 1);

   /* code 0037 7 */
   g = rows + 55 * 10;
   INK(g, 0, 1, 5);
   STROKE(g, 2, 5, 1, 2, 0);
   STROKE(g, 3, 3, 1, 2, 0);
   STROKE(g, 4, 1, 1, 2, 0);
   INK(g, 1, 7, 1);

   /* code 0038 8 */
   g = rows + 56 * 10;
   memcpy(g, rows + 51 * 10, 10);
   STROKE(g, 0, 3, 1, 2, 1);
   STROKE(g, 0, 5, 1, 2, 0);

   /* code 0039 9 */
   g = rows + 57 * 10;
   INK(g, 1, 4, 4);
   STROKE(g, 4, 2, 1, 4, 0);
   INK(g, 1, 1, 3);
   STROKE(g, 0, 2, 1, 2, 0);
   INK(g, 1, 7, 2);
   INK(g, 3, 6, 1);

   /* code 003A : */
   g = rows + 58 * 10;
   INK(g, 2, 3, 1);
   INK(g, 2, 6, 1);

   /* code 003B ; */
   g = rows + 59 * 10;
   STROKE(g, 2, 6, 1, 2, -1);
   INK(g, 2, 3, 1);

   /* code 003C < */
   g = rows + 60 * 10;
   INK(g, 0, 4, 2);
   INK(g, 2, 3, 2);
   INK(g, 2, 5, 2);
   INK(g, 4, 2, 1);
   INK(g, 4, 6, 1);

   /* code 003D = */
   g = rows + 61 * 10;
   INK(g, 0, 3, 5);
   INK(g, 0, 5, 5);

   /* code 003E > */
   g = rows + 62 * 10;
   INK(g, 1, 3, 2);
   INK(g, 1, 5, 2);
   INK(g, 3, 4, 2);
   INK(g, 0, 2, 1);
   INK(g, 0, 6, 1);

   /* code 003F ? */
   g = rows + 63 * 10;
   INK(g, 1, 1, 3);
   STROKE(g, 4, 3, 1, 3, -1);
   STROKE(g, 4, 2, 1, 2, 0);
   INK(g, 0, 2, 1);
   INK(g, 2, 7, 1);

   /* code 0040 @ */
   g = rows + 64 * 10;
   STROKE(g, 0, 2, 1, 5, 0);
   INK(g, 1, 7, 4);
   STROKE(g, 4, 2, 1, 4, 0);
   INK(g, 1, 1, 3);
   STROKE(g, 2, 3, 1, 3, 0);
   INK(g, 2, 5, 3);

   /* code 0041 A */
   g = rows + 65 * 10;
   STROKE(g, 1, 3, 1, 3, 0);
   STROKE(g, 3, 3, 1, 3, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 2, 1, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   INK(g, 1, 5, 3);

   /* code 0042 B */
   g = rows + 66 * 10;
   memcpy(g, rows + 56 * 10, 10);
   STROKE(g, 0, 1, 1, 7, 0);

   /* code 0043 C */
   g = rows + 67 * 10;
   STROKE(g, 0, 2, 1, 5, 0);
   INK(g, 1, 1, 3);
   INK(g, 1, 7, 3);
   INK(g, 4, 2, 1);
   INK(g, 4, 6, 1);

   /* code 0044 D */
   g = rows + 68 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   STROKE(g, 4, 3, 1, 3, 0);
   INK(g, 0, 1, 3);
   INK(g, 0, 7, 3);
   INK(g, 3, 2, 1);
   INK(g, 3, 6, 1);

   /* code 0045 E */
   g = rows + 69 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   INK(g, 0, 1, 5);
   INK(g, 0, 7, 5);
   INK(g, 0, 4, 4);

   /* code 0046 F */
   g = rows + 70 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   INK(g, 0, 1, 5);
   INK(g, 0, 4, 4);

   /* code 0047 G */
   g = rows + 71 * 10;
   memcpy(g, rows + 67 * 10, 10);
   STROKE(g, 4, 4, 1, 4, 0);
   INK(g, 3, 4, 2);

   /* code 0048 H */
   g = rows + 72 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   STROKE(g, 4, 1, 1, 7, 0);
   INK(g, 0, 4, 5);

   /* code 0049 I */
   g = rows + 73 * 10;
   STROKE(g, 2, 1, 1, 7, 0);
   INK(g, 1, 1, 3);
   INK(g, 1, 7, 3);

   /* code 004A J */
   g = rows + 74 * 10;
   STROKE(g, 4, 1, 1, 6, 0);
   INK(g, 0, 7, 4);
   INK(g, 2, 1, 3);

   /* code 004B K */
   g = rows + 75 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   STROKE(g, 0, 3, 1, 5, 1);
   STROKE(g, 4, 1, 1, 5, -1);

   /* code 004C L */
   g = rows + 76 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   INK(g, 0, 7, 5);

   /* code 004D M */
   g = rows + 77 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   STROKE(g, 4, 1, 1, 7, 0);
   STROKE(g, 0, 3, 2, 2, 0);
   STROKE(g, 3, 3, 2, 2, 0);
   STROKE(g, 2, 5, 1, 2, 0);

   /* code 004E N */
   g = rows + 78 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   STROKE(g, 4, 1, 1, 7, 0);
   STROKE(g, 2, 3, 1, 3, 0);
   STROKE(g, 0, 1, 2, 2, 0);
   STROKE(g, 3, 6, 2, 2, 0);

   /* code 004F O */
   g = rows + 79 * 10;
   memcpy(g, rows + 67 * 10, 10);
   STROKE(g, 4, 2, 1, 5, 0);

   /* code 0050 P */
   g = rows + 80 * 10;
   STROKE(g, 0, 1, 1, 7, 0);
   INK(g, 0, 1, 4);
   INK(g, 0, 4, 4);
   STROKE(g, 4, 2, 1, 2, 0);

   /* code 0051 Q */
   g = rows + 81 * 10;
   memcpy(g, rows + 79 * 10, 10);
   STROKE(g, 3, 6, 2, 2, 0);

   /* code 0052 R */
   g = rows + 82 * 10;
   memcpy(g, rows + 80 * 10, 10);
   STROKE(g, 4, 5, 1, 3, 0);

   /* code 0053 S */
   g = rows + 83 * 10;
   INK(g, 1, 1, 3);
   INK(g, 1, 4, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 0, 2, 1, 2, 0);
   STROKE(g, 4, 5, 1, 2, 0);
   INK(g, 0, 6, 1);
   INK(g, 4, 2, 1);

   /* code 0054 T */
   g = rows + 84 * 10;
   STROKE(g, 2, 1, 1, 7, 0);
   INK(g, 0, 1, 5);

   /* code 0055 U */
   g = rows + 85 * 10;
   STROKE(g, 0, 1, 1, 6, 0);
   STROKE(g, 4, 1, 1, 6, 0);
   INK(g, 1, 7, 3);

   /* code 0056 V */
   g = rows + 86 * 10;
   STROKE(g, 0, 1, 1, 3, 0);
   STROKE(g, 4, 1, 1, 3, 0);
   STROKE(g, 1, 4, 1, 2, 0);
   STROKE(g, 2, 6, 1, 2, 0);
   STROKE(g, 3, 4, 1, 2, 0);

   /* code 0057 W */
   g = rows + 87 * 10;
   STROKE(g, 0, 1, 1, 4, 0);
   STROKE(g, 4, 1, 1, 4, 0);
   STROKE(g, 1, 5, 1, 3, 0);
   STROKE(g, 2, 2, 1, 3, 0);
   STROKE(g, 3, 5, 1, 3, 0);

   /* code 0058 X */
   g = rows + 88 * 10;
   STROKE(g, 0, 2, 1, 5, 1);
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 0, 1, 1, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 1, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);

   /* code 0059 Y */
   g = rows + 89 * 10;
   STROKE(g, 2, 4, 1, 4, 0);
   STROKE(g, 0, 1, 1, 3, 0);
   STROKE(g, 4, 1, 1, 3, 0);
   INK(g, 1, 4, 3);

   /* code 005A Z */
   g = rows + 90 * 10;
   INK(g, 0, 1, 5);
   INK(g, 0, 7, 5);
   STROKE(g, 4, 2, 1, 5, -1);

   /* code 005B [ */
   g = rows + 91 * 10;
   STROKE(g, 1, 0, 1, 9, 0);
   INK(g, 1, 0, 3);
   INK(g, 1, 8, 3);

   /* code 005C \ */
   g = rows + 92 * 10;
   STROKE(g, 0, 0, 1, 2, 0);
   STROKE(g, 1, 2, 1, 2, 0);
   STROKE(g, 2, 4, 1, 2, 0);
   STROKE(g, 3, 6, 1, 2, 0);
   INK(g, 4, 8, 1);

   /* code 005D ] */
   g = rows + 93 * 10;
   STROKE(g, 3, 0, 1, 9, 0);
   INK(g, 1, 0, 3);
   INK(g, 1, 8, 3);

   /* code 005E ^ */
   g = rows + 94 * 10;
   STROKE(g, 2, 1, 1, 3, -1);
   STROKE(g, 2, 1, 1, 3, 1);

   /* code 005F _ */
   g = rows + 95 * 10;
   INK(g, 0, 8, 5);

   /* code 0060 ` */
   g = rows + 96 * 10;
   STROKE(g, 2, 1, 1, 2, 1);

   /* code 0061 a */
   g = rows + 97 * 10;
   INK(g, 1, 5, 4);
   INK(g, 1, 7, 4);
   INK(g, 1, 3, 3);
   STROKE(g, 4, 4, 1, 4, 0);
   INK(g, 0, 6, 1);

   /* code 0062 b */
   g = rows + 98 * 10;
   STROKE(g, 0, 0, 1, 8, 0);
   INK(g, 0, 3, 4);
   INK(g, 0, 7, 4);
   STROKE(g, 4, 4, 1, 3, 0);

   /* code 0063 c */
   g = rows + 99 * 10;
   INK(g, 1, 3, 4);
   INK(g, 1, 7, 4);
   STROKE(g, 0, 4, 1, 3, 0);

   /* code 0064 d */
   g = rows + 100 * 10;
   STROKE(g, 4, 0, 1, 8, 0);
   INK(g, 1, 3, 4);
   INK(g, 1, 7, 4);
   STROKE(g, 0, 4, 1, 3, 0);

   /* code 0065 e */
   g = rows + 101 * 10;
   INK(g, 0, 5, 5);
   INK(g, 1, 7, 4);
   INK(g, 1, 3, 3);
   STROKE(g, 0, 4, 1, 3, 0);
   STROKE(g, 4, 4, 1, 2, 0);

   /* code 0066 f */
   g = rows + 102 * 10;
   STROKE(g, 1, 1, 1, 7, 0);
   INK(g, 0, 3, 4);
   INK(g, 2, 0, 3);

   /* code 0067 g */
   g = rows + 103 * 10;
   STROKE(g, 4, 4, 1, 5, 0);
   INK(g, 1, 7, 4);
   STROKE(g, 0, 4, 1, 3, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 9, 3);

   /* code 0068 h */
   g = rows + 104 * 10;
   STROKE(g, 0, 0, 1, 8, 0);
   STROKE(g, 4, 4, 1, 4, 0);
   INK(g, 0, 3, 4);

   /* code 0069 i */
   g = rows + 105 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 2);
   INK(g, 2, 1, 1);

   /* code 006A j */
   g = rows + 106 * 10;
   STROKE(g, 3, 3, 1, 6, 0);
   INK(g, 0, 9, 3);
   INK(g, 2, 3, 2);
   INK(g, 3, 1, 1);

   /* code 006B k */
   g = rows + 107 * 10;
   STROKE(g, 1, 0, 1, 8, 0);
   STROKE(g, 1, 4, 1, 4, 1);
   STROKE(g, 4, 3, 1, 4, -1);

   /* code 006C l */
   g = rows + 108 * 10;
   memcpy(g, rows + 33 * 10, 10);
   STROKE(g, 2, 0, 1, 8, 0);
   INK(g, 1, 0, 2);

   /* code 006D m */
   g = rows + 109 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   STROKE(g, 2, 4, 1, 4, 0);
   STROKE(g, 4, 4, 1, 4, 0);
   INK(g, 0, 3, 2);
   INK(g, 3, 3, 1);

   /* code 006E n */
   g = rows + 110 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   STROKE(g, 4, 4, 1, 4, 0);
   INK(g, 0, 3, 4);

   /* code 006F o */
   g = rows + 111 * 10;
   STROKE(g, 0, 4, 1, 3, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 4, 4, 1, 3, 0);

   /* code 0070 p */
   g = rows + 112 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 0, 3, 1, 7, 0);

   /* code 0071 q */
   g = rows + 113 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 4, 3, 1, 7, 0);

   /* code 0072 r */
   g = rows + 114 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   INK(g, 2, 3, 2);
   INK(g, 0, 4, 2);
   INK(g, 4, 4, 1);

   /* code 0073 s */
   g = rows + 115 * 10;
   INK(g, 0, 7, 4);
   INK(g, 1, 3, 4);
   INK(g, 1, 5, 3);
   INK(g, 0, 4, 1);
   INK(g, 4, 6, 1);

   /* code 0074 t */
   g = rows + 116 * 10;
   STROKE(g, 1, 1, 1, 6, 0);
   INK(g, 2, 7, 3);
   INK(g, 1, 3, 3);

   /* code 0075 u */
   g = rows + 117 * 10;
   STROKE(g, 4, 3, 1, 5, 0);
   STROKE(g, 0, 3, 1, 4, 0);
   INK(g, 1, 7, 4);

   /* code 0076 v */
   g = rows + 118 * 10;
   STROKE(g, 0, 3, 1, 2, 0);
   STROKE(g, 1, 5, 1, 2, 0);
   STROKE(g, 3, 5, 1, 2, 0);
   STROKE(g, 4, 3, 1, 2, 0);
   INK(g, 2, 7, 1);

   /* code 0077 w */
   g = rows + 119 * 10;
   STROKE(g, 0, 3, 1, 3, 0);
   STROKE(g, 4, 3, 1, 3, 0);
   STROKE(g, 1, 6, 1, 2, 0);
   STROKE(g, 2, 4, 1, 2, 0);
   STROKE(g, 3, 6, 1, 2, 0);

   /* code 0078 x */
   g = rows + 120 * 10;
   STROKE(g, 0, 3, 1, 5, 1);
   STROKE(g, 4, 3, 1, 5, -1);

   /* code 0079 y */
   g = rows + 121 * 10;
   memcpy(g, rows + 117 * 10, 10);
   INK(g, 1, 9, 3);
   STROKE(g, 4, 3, 1, 6, 0);

   /* code 007A z */
   g = rows + 122 * 10;
   INK(g, 0, 3, 5);
   INK(g, 0, 7, 5);
   STROKE(g, 4, 3, 1, 5, -1);

   /* code 007B { */
   g = rows + 123 * 10;
   STROKE(g, 2, 1, 1, 3, 0);
   STROKE(g, 2, 5, 1, 3, 0);
   INK(g, 1, 4, 1);
   INK(g, 3, 0, 1);
   INK(g, 3, 8, 1);

   /* code 007C | */
   g = rows + 124 * 10;
   memcpy(g, rows + 33 * 10, 10);
   STROKE(g, 2, 0, 1, 9, 0);

   /* code 007D } */
   g = rows + 125 * 10;
   STROKE(g, 2, 1, 1, 3, 0);
   STROKE(g, 2, 5, 1, 3, 0);
   INK(g, 1, 0, 1);
   INK(g, 1, 8, 1);
   INK(g, 3, 4, 1);

   /* code 007E ~ */
   g = rows + 126 * 10;
   STROKE(g, 1, 4, 2, 2, 1);
   INK(g, 0, 5, 1);
   INK(g, 4, 4, 1);

   /* code 0080 */
   g = rows + 128 * 10;
   STROKE(g, 0, 0, 1, 10, 0);
   STROKE(g, 4, 0, 1, 10, 0);
   INK(g, 0, 0, 5);
   INK(g, 0, 9, 5);

   /* code 0082 */
   g = rows + 130 * 10;
   STROKE(g, 3, 7, 1, 2, -1);

   /* code 0083 */
   g = rows + 131 * 10;
   STROKE(g, 2, 1, 1, 8, 0);
   INK(g, 1, 3, 3);
   INK(g, 3, 0, 2);
   INK(g, 1, 9, 1);

   /* code 0084 */
   g = rows + 132 * 10;
   STROKE(g, 1, 7, 1, 2, 0);
   STROKE(g, 3, 7, 1, 2, 0);

   /* code 0085 */
   g = rows + 133 * 10;
   INK(g, 0, 7, 1);
   INK(g, 2, 7, 1);
   INK(g, 4, 7, 1);

   /* code 0086 */
   g = rows + 134 * 10;
   memcpy(g, rows + 124 * 10, 10);
   INK(g, 0, 2, 5);

   /* code 0087 */
   g = rows + 135 * 10;
   memcpy(g, rows + 134 * 10, 10);
   INK(g, 0, 4, 5);

   /* code 0088 */
   g = rows + 136 * 10;
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 0089 */
   g = rows + 137 * 10;
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 0, 1, 2, 2, 0);
   STROKE(g, 2, 6, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 1, 1, 2, 0);

   /* code 008A */
   g = rows + 138 * 10;
   memcpy(g, rows + 115 * 10, 10);
   INK(g, 0, 5, 5);
   STROKE(g, 1, 0, 1, 2, 1);
   INK(g, 3, 0, 1);

   /* code 008B */
   g = rows + 139 * 10;
   STROKE(g, 1, 5, 1, 3, 1);
   STROKE(g, 3, 3, 1, 3, -1);

   /* code 008C */
   g = rows + 140 * 10;
   STROKE(g, 0, 2, 1, 5, 0);
   STROKE(g, 2, 2, 1, 5, 0);
   INK(g, 3, 1, 2);
   INK(g, 3, 7, 2);
   INK(g, 2, 4, 2);
   INK(g, 1, 1, 1);
   INK(g, 1, 7, 1);

   /* code 008E */
   g = rows + 142 * 10;
   memcpy(g, rows + 122 * 10, 10);
   STROKE(g, 1, 0, 1, 2, 1);
   INK(g, 3, 0, 1);

   /* code 0091 */
   g = rows + 145 * 10;
   STROKE(g, 2, 0, 1, 2, 0);
   INK(g, 3, 2, 1);

   /* code 0092 */
   g = rows + 146 * 10;
   STROKE(g, 3, 0, 1, 2, 0);
   INK(g, 2, 2, 1);

   /* code 0093 */
   g = rows + 147 * 10;
   STROKE(g, 1, 0, 1, 2, 0);
   STROKE(g, 3, 0, 1, 2, 0);
   INK(g, 2, 2, 1);
   INK(g, 4, 2, 1);

   /* code 0094 */
   g = rows + 148 * 10;
   STROKE(g, 2, 0, 1, 2, 0);
   STROKE(g, 4, 0, 1, 2, 0);
   INK(g, 1, 2, 1);
   INK(g, 3, 2, 1);

   /* code 0095 */
   g = rows + 149 * 10;
   STROKE(g, 2, 4, 2, 2, 0);

   /* code 0096 */
   g = rows + 150 * 10;
   INK(g, 0, 5, 5);

   /* code 0097 */
   g = rows + 151 * 10;
   memcpy(g, rows + 150 * 10, 10);

   /* code 0098 */
   g = rows + 152 * 10;
   STROKE(g, 2, 4, 1, 2, -1);
   STROKE(g, 4, 4, 1, 2, -1);

   /* code 0099 */
   g = rows + 153 * 10;
   STROKE(g, 3, 3, 2, 4, 0);
   STROKE(g, 1, 3, 1, 4, 0);
   INK(g, 0, 3, 5);

   /* code 009A */
   g = rows + 154 * 10;
   memcpy(g, rows + 115 * 10, 10);
   STROKE(g, 1, 0, 1, 2, 1);
   INK(g, 3, 0, 1);

   /* code 009B */
   g = rows + 155 * 10;
   STROKE(g, 2, 3, 1, 3, 1);
   STROKE(g, 4, 5, 1, 3, -1);

   /* code 009C */
   g = rows + 156 * 10;
   STROKE(g, 0, 4, 1, 3, 0);
   STROKE(g, 2, 4, 1, 3, 0);
   INK(g, 3, 3, 2);
   INK(g, 3, 7, 2);
   STROKE(g, 1, 3, 1, 3, 1);
   INK(g, 1, 7, 1);

   /* code 009E */
   g = rows + 158 * 10;
   memcpy(g, rows + 142 * 10, 10);

   /* code 009F */
   g = rows + 159 * 10;
   STROKE(g, 0, 2, 1, 3, 0);
   INK(g, 1, 5, 3);
   STROKE(g, 4, 2, 1, 3, 0);
   STROKE(g, 2, 5, 1, 3, 0);
   INK(g, 1, 0, 1);
   INK(g, 3, 0, 1);

   /* code 00A1 */
   g = rows + 161 * 10;
   STROKE(g, 2, 5, 1, 5, 0);
   INK(g, 2, 3, 1);

   /* code 00A2 */
   g = rows + 162 * 10;
   STROKE(g, 3, 2, 1, 6, 0);
   INK(g, 2, 3, 3);
   INK(g, 2, 6, 3);
   STROKE(g, 1, 4, 1, 2, 0);

   /* code 00A3 */
   g = rows + 163 * 10;
   INK(g, 0, 7, 5);
   INK(g, 1, 3, 4);
   STROKE(g, 2, 1, 1, 4, 0);
   INK(g, 3, 0, 2);
   STROKE(g, 3, 3, 1, 4, -1);

   /* code 00A4 */
   g = rows + 164 * 10;
   STROKE(g, 1, 3, 1, 3, 0);
   STROKE(g, 3, 3, 1, 3, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 5, 3);
   INK(g, 0, 2, 1);
   INK(g, 0, 6, 1);
   INK(g, 4, 2, 1);
   INK(g, 4, 6, 1);

   /* code 00A5 */
   g = rows + 165 * 10;
   INK(g, 0, 5, 5);
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 3);
   STROKE(g, 0, 1, 1, 2, 0);
   STROKE(g, 4, 1, 1, 2, 0);

   /* code 00A6 */
   g = rows + 166 * 10;
   STROKE(g, 2, 0, 1, 4, 0);
   STROKE(g, 2, 5, 1, 4, 0);

   /* code 00A7 */
   g = rows + 167 * 10;
   INK(g, 1, 3, 3);
   INK(g, 1, 6, 3);
   STROKE(g, 2, 1, 1, 3, 0);
   STROKE(g, 2, 6, 1, 3, 0);
   STROKE(g, 0, 4, 1, 2, 0);
   INK(g, 0, 9, 2);
   INK(g, 3, 0, 2);
   STROKE(g, 4, 4, 1, 2, 0);

   /* code 00A8 */
   g = rows + 168 * 10;
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00A9 */
   g = rows + 169 * 10;
   memcpy(g, rows + 79 * 10, 10);
   STROKE(g, 0, 3, 2, 3, 0);
   INK(g, 0, 3, 3);
   INK(g, 0, 5, 3);

   /* code 00AA */
   g = rows + 170 * 10;
   STROKE(g, 3, 1, 1, 4, 0);
   STROKE(g, 3, 1, 1, 3, -1);
   INK(g, 2, 4, 2);
   INK(g, 2, 0, 1);

   /* code 00AB */
   g = rows + 171 * 10;
   STROKE(g, 1, 4, 1, 4, 1);
   STROKE(g, 4, 3, 1, 4, -1);
   STROKE(g, 0, 5, 1, 3, 1);
   INK(g, 2, 3, 1);

   /* code 00AC */
   g = rows + 172 * 10;
   INK(g, 1, 4, 4);
   STROKE(g, 4, 4, 1, 4, 0);

   /* code 00AE */
   g = rows + 174 * 10;
   memcpy(g, rows + 79 * 10, 10);
   STROKE(g, 0, 4, 2, 2, 0);
   INK(g, 2, 3, 1);

   /* code 00AF */
   g = rows + 175 * 10;
   INK(g, 0, 1, 5);

   /* code 00B0 */
   g = rows + 176 * 10;
   INK(g, 1, 2, 3);
   STROKE(g, 2, 1, 1, 3, 0);

   /* code 00B1 */
   g = rows + 177 * 10;
   STROKE(g, 2, 2, 1, 6, 0);
   INK(g, 0, 4, 5);
   INK(g, 0, 7, 5);

   /* code 00B2 */
   g = rows + 178 * 10;
   INK(g, 1, 4, 3);
   STROKE(g, 3, 1, 1, 3, -1);
   INK(g, 1, 0, 2);

   /* code 00B3 */
   g = rows + 179 * 10;
   INK(g, 1, 0, 2);
   INK(g, 1, 2, 2);
   INK(g, 1, 4, 2);
   INK(g, 3, 1, 1);
   INK(g, 3, 3, 1);

   /* code 00B4 */
   g = rows + 180 * 10;
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00B5 */
   g = rows + 181 * 10;
   STROKE(g, 0, 3, 1, 7, 0);
   STROKE(g, 3, 3, 1, 4, 0);
   INK(g, 0, 7, 3);
   INK(g, 4, 7, 1);

   /* code 00B6 */
   g = rows + 182 * 10;
   STROKE(g, 2, 1, 1, 9, 0);
   STROKE(g, 4, 1, 1, 9, 0);
   STROKE(g, 1, 1, 2, 4, 0);
   STROKE(g, 0, 2, 3, 2, 0);
   INK(g, 1, 1, 4);

   /* code 00B7 */
   g = rows + 183 * 10;
   INK(g, 2, 4, 1);

   /* code 00B8 */
   g = rows + 184 * 10;
   INK(g, 2, 7, 2);
   STROKE(g, 3, 8, 1, 2, -1);

   /* code 00B9 */
   g = rows + 185 * 10;
   STROKE(g, 2, 0, 1, 5, 0);
   INK(g, 1, 4, 3);
   INK(g, 1, 1, 2);

   /* code 00BA */
   g = rows + 186 * 10;
   STROKE(g, 1, 1, 1, 2, 0);
   STROKE(g, 3, 1, 1, 2, 0);
   INK(g, 2, 0, 1);
   INK(g, 2, 3, 1);

   /* code 00BB */
   g = rows + 187 * 10;
   STROKE(g, 0, 3, 1, 4, 1);
   STROKE(g, 3, 4, 1, 4, -1);
   STROKE(g, 2, 3, 1, 3, 1);
   INK(g, 2, 7, 1);

   /* code 00BC */
   g = rows + 188 * 10;
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 3, 5, 2, 2, 0);
   STROKE(g, 0, 1, 1, 3, 0);
   STROKE(g, 4, 4, 1, 4, 0);
   STROKE(g, 0, 6, 1, 3, 0);
   STROKE(g, 4, 0, 1, 3, 0);
   INK(g, 2, 6, 3);

   /* code 00BD */
   g = rows + 189 * 10;
   STROKE(g, 4, 1, 1, 5, -1);
   STROKE(g, 0, 5, 1, 4, 0);
   STROKE(g, 0, 1, 1, 3, 0);
   INK(g, 3, 4, 2);
   STROKE(g, 3, 6, 1, 2, 0);
   INK(g, 3, 7, 2);
   STROKE(g, 4, 0, 1, 2, 0);
   STROKE(g, 4, 4, 1, 2, 0);

   /* code 00BE */
   g = rows + 190 * 10;
   STROKE(g, 0, 2, 1, 5, 1);
   STROKE(g, 4, 2, 1, 5, -1);
   STROKE(g, 4, 4, 1, 4, 0);
   STROKE(g, 0, 6, 1, 3, 0);
   STROKE(g, 1, 1, 1, 3, 0);
   INK(g, 2, 6, 3);
   STROKE(g, 4, 0, 1, 3, 0);
   INK(g, 0, 0, 1);
   INK(g, 0, 4, 1);

   /* code 00BF */
   g = rows + 191 * 10;
   INK(g, 1, 9, 3);
   STROKE(g, 2, 5, 1, 3, -1);
   STROKE(g, 0, 7, 1, 2, 0);
   INK(g, 2, 3, 1);
   INK(g, 4, 8, 1);

   /* code 00C0 */
   g = rows + 192 * 10;
   STROKE(g, 1, 4, 3, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   STROKE(g, 1, 0, 1, 2, 1);
   STROKE(g, 2, 3, 1, 3, 0);

   /* code 00C1 */
   g = rows + 193 * 10;
   STROKE(g, 1, 4, 3, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   STROKE(g, 3, 0, 1, 2, -1);
   STROKE(g, 2, 3, 1, 3, 0);

   /* code 00C2 */
   g = rows + 194 * 10;
   STROKE(g, 1, 4, 3, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   STROKE(g, 2, 0, 1, 2, -1);
   STROKE(g, 2, 3, 1, 3, 0);
   INK(g, 3, 1, 1);

   /* code 00C3 */
   g = rows + 195 * 10;
   memcpy(g, rows + 194 * 10, 10);
   INK(g, 4, 0, 1);

   /* code 00C4 */
   g = rows + 196 * 10;
   STROKE(g, 1, 4, 3, 2, 0);
   STROKE(g, 0, 6, 1, 2, 0);
   STROKE(g, 4, 6, 1, 2, 0);
   STROKE(g, 2, 3, 1, 3, 0);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00C5 */
   g = rows + 197 * 10;
   memcpy(g, rows + 194 * 10, 10);
   STROKE(g, 2, 0, 1, 6, 0);

   /* code 00C6 */
   g = rows + 198 * 10;
   STROKE(g, 1, 1, 2, 4, 0);
   STROKE(g, 2, 1, 1, 7, 0);
   STROKE(g, 0, 5, 1, 3, 0);
   INK(g, 1, 1, 4);
   INK(g, 2, 7, 3);
   INK(g, 1, 4, 3);

   /* code 00C7 */
   g = rows + 199 * 10;
   memcpy(g, rows + 67 * 10, 10);
   STROKE(g, 4, 6, 1, 4, -1);

   /* code 00C8 */
   g = rows + 200 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   INK(g, 0, 3, 5);
   INK(g, 0, 7, 5);
   INK(g, 0, 5, 4);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00C9 */
   g = rows + 201 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   INK(g, 0, 3, 5);
   INK(g, 0, 7, 5);
   INK(g, 0, 5, 4);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00CA */
   g = rows + 202 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   INK(g, 0, 3, 5);
   INK(g, 0, 7, 5);
   INK(g, 0, 5, 4);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00CB */
   g = rows + 203 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   INK(g, 0, 3, 5);
   INK(g, 0, 7, 5);
   INK(g, 0, 5, 4);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00CC */
   g = rows + 204 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00CD */
   g = rows + 205 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00CE */
   g = rows + 206 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00CF */
   g = rows + 207 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 7, 3);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00D0 */
   g = rows + 208 * 10;
   STROKE(g, 1, 1, 1, 7, 0);
   STROKE(g, 4, 3, 1, 3, 0);
   INK(g, 0, 4, 3);
   STROKE(g, 2, 1, 1, 3, 1);
   STROKE(g, 4, 5, 1, 3, -1);

   /* code 00D1 */
   g = rows + 209 * 10;
   STROKE(g, 0, 3, 1, 5, 0);
   STROKE(g, 4, 3, 1, 5, 0);
   STROKE(g, 3, 6, 2, 2, 0);
   STROKE(g, 2, 4, 1, 2, 0);
   STROKE(g, 2, 0, 1, 2, -1);
   STROKE(g, 4, 0, 1, 2, -1);
   INK(g, 0, 3, 2);

   /* code 00D2 */
   g = rows + 210 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00D3 */
   g = rows + 211 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00D4 */
   g = rows + 212 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00D5 */
   g = rows + 213 * 10;
   memcpy(g, rows + 212 * 10, 10);
   INK(g, 4, 0, 1);

   /* code 00D6 */
   g = rows + 214 * 10;
   memcpy(g, rows + 111 * 10, 10);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00D7 */
   g = rows + 215 * 10;
   STROKE(g, 0, 2, 1, 5, 1);
   STROKE(g, 4, 2, 1, 5, -1);

   /* code 00D8 */
   g = rows + 216 * 10;
   memcpy(g, rows + 48 * 10, 10);
   STROKE(g, 4, 2, 1, 5, -1);

   /* code 00D9 */
   g = rows + 217 * 10;
   STROKE(g, 0, 3, 1, 4, 0);
   STROKE(g, 4, 3, 1, 4, 0);
   INK(g, 1, 7, 3);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00DA */
   g = rows + 218 * 10;
   STROKE(g, 0, 3, 1, 4, 0);
   STROKE(g, 4, 3, 1, 4, 0);
   INK(g, 1, 7, 3);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00DB */
   g = rows + 219 * 10;
   STROKE(g, 0, 3, 1, 4, 0);
   STROKE(g, 4, 3, 1, 4, 0);
   INK(g, 1, 7, 3);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00DC */
   g = rows + 220 * 10;
   STROKE(g, 0, 3, 1, 4, 0);
   STROKE(g, 4, 3, 1, 4, 0);
   INK(g, 1, 7, 3);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00DD */
   g = rows + 221 * 10;
   STROKE(g, 0, 2, 1, 3, 0);
   INK(g, 1, 5, 3);
   STROKE(g, 4, 2, 1, 3, 0);
   STROKE(g, 2, 5, 1, 3, 0);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00DE */
   g = rows + 222 * 10;
   STROKE(g, 1, 1, 1, 8, 0);
   INK(g, 1, 3, 3);
   INK(g, 1, 6, 3);
   STROKE(g, 4, 4, 1, 2, 0);

   /* code 00DF */
   g = rows + 223 * 10;
   STROKE(g, 1, 1, 1, 7, 0);
   INK(g, 1, 1, 3);
   INK(g, 1, 4, 3);
   INK(g, 1, 7, 3);
   STROKE(g, 4, 2, 1, 2, 0);
   STROKE(g, 4, 5, 1, 2, 0);
   INK(g, 0, 8, 1);

   /* code 00E0 */
   g = rows + 224 * 10;
   memcpy(g, rows + 97 * 10, 10);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00E1 */
   g = rows + 225 * 10;
   memcpy(g, rows + 97 * 10, 10);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00E2 */
   g = rows + 226 * 10;
   memcpy(g, rows + 97 * 10, 10);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00E3 */
   g = rows + 227 * 10;
   memcpy(g, rows + 226 * 10, 10);
   INK(g, 4, 0, 1);

   /* code 00E4 */
   g = rows + 228 * 10;
   memcpy(g, rows + 97 * 10, 10);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00E5 */
   g = rows + 229 * 10;
   memcpy(g, rows + 226 * 10, 10);
   STROKE(g, 2, 0, 1, 4, 0);

   /* code 00E6 */
   g = rows + 230 * 10;
   STROKE(g, 3, 3, 1, 4, -1);
   STROKE(g, 4, 4, 1, 4, -1);
   INK(g, 3, 7, 2);
   INK(g, 1, 5, 3);
   INK(g, 1, 3, 1);

   /* code 00E7 */
   g = rows + 231 * 10;
   memcpy(g, rows + 99 * 10, 10);
   STROKE(g, 3, 7, 1, 3, -1);

   /* code 00E8 */
   g = rows + 232 * 10;
   memcpy(g, rows + 101 * 10, 10);
   STROKE(g, 1, 0, 1, 2, 1);

   /* code 00E9 */
   g = rows + 233 * 10;
   memcpy(g, rows + 101 * 10, 10);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00EA */
   g = rows + 234 * 10;
   memcpy(g, rows + 101 * 10, 10);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 3, 1, 1);

   /* code 00EB */
   g = rows + 235 * 10;
   memcpy(g, rows + 101 * 10, 10);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00EC */
   g = rows + 236 * 10;
   memcpy(g, rows + 105 * 10, 10);
   INK(g, 1, 0, 1);

   /* code 00ED */
   g = rows + 237 * 10;
   memcpy(g, rows + 105 * 10, 10);
   INK(g, 3, 0, 1);

   /* code 00EE */
   g = rows + 238 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   STROKE(g, 2, 0, 1, 2, -1);
   INK(g, 1, 3, 2);
   INK(g, 3, 1, 1);

   /* code 00EF */
   g = rows + 239 * 10;
   STROKE(g, 2, 3, 1, 5, 0);
   INK(g, 1, 3, 2);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);

   /* code 00F0 */
   g = rows + 240 * 10;
   INK(g, 1, 4, 4);
   STROKE(g, 4, 3, 1, 4, 0);
   INK(g, 1, 7, 3);
   STROKE(g, 0, 5, 1, 2, 0);
   INK(g, 1, 1, 2);
   STROKE(g, 4, 1, 1, 2, -1);

   /* code 00F1 */
   g = rows + 241 * 10;
   memcpy(g, rows + 110 * 10, 10);
   STROKE(g, 2, 0, 1, 2, -1);
   STROKE(g, 4, 0, 1, 2, -1);

   /* code 00F2 */
   g = rows + 242 * 10;
   memcpy(g, rows + 210 * 10, 10);

   /* code 00F3 */
   g = rows + 243 * 10;
   memcpy(g, rows + 211 * 10, 10);

   /* code 00F4 */
   g = rows + 244 * 10;
   memcpy(g, rows + 212 * 10, 10);

   /* code 00F5 */
   g = rows + 245 * 10;
   memcpy(g, rows + 210 * 10, 10);
   INK(g, 0, 1, 1);
   INK(g, 3, 0, 1);

   /* code 00F6 */
   g = rows + 246 * 10;
   memcpy(g, rows + 214 * 10, 10);

   /* code 00F7 */
   g = rows + 247 * 10;
   memcpy(g, rows + 45 * 10, 10);
   INK(g, 2, 2, 1);
   INK(g, 2, 6, 1);

   /* code 00F8 */
   g = rows + 248 * 10;
   memcpy(g, rows + 111 * 10, 10);
   STROKE(g, 3, 4, 1, 3, -1);

   /* code 00F9 */
   g = rows + 249 * 10;
   memcpy(g, rows + 217 * 10, 10);
   STROKE(g, 4, 3, 1, 5, 0);

   /* code 00FA */
   g = rows + 250 * 10;
   memcpy(g, rows + 218 * 10, 10);
   STROKE(g, 4, 3, 1, 5, 0);

   /* code 00FB */
   g = rows + 251 * 10;
   memcpy(g, rows + 219 * 10, 10);
   STROKE(g, 4, 3, 1, 5, 0);

   /* code 00FC */
   g = rows + 252 * 10;
   memcpy(g, rows + 220 * 10, 10);
   STROKE(g, 4, 3, 1, 5, 0);

   /* code 00FD */
   g = rows + 253 * 10;
   memcpy(g, rows + 121 * 10, 10);
   STROKE(g, 3, 0, 1, 2, -1);

   /* code 00FE */
   g = rows + 254 * 10;
   memcpy(g, rows + 112 * 10, 10);
   STROKE(g, 0, 1, 1, 9, 0);

   /* code 00FF */
   g = rows + 255 * 10;
   memcpy(g, rows + 121 * 10, 10);
   INK(g, 1, 1, 1);
   INK(g, 3, 1, 1);
}

#undef STROKE
#undef INK

void bitmapfont_widen_rows(uint16_t *rows, unsigned i)
{
   uint8_t *bytes = (uint8_t*)rows;
   /* Widen backwards in the existing row allocation. */
   while (i)
   {
      i--;
      rows[i] = bytes[i];
   }
}

void bitmapfont_generate_builtin16(uint16_t *rows)
{
   bitmapfont_generate_builtin((uint8_t*)rows);
   bitmapfont_widen_rows(rows, BITMAPFONT_ROWS);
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
   font->glyph_max = BITMAPFONT_GLYPHS - 1;

   /* Note: Need to use a calloc() here, otherwise
    * we'll get undefined behaviour when calling
    * bitmapfont_free_lut() if the following loop fails */
   font->lut = (bool**)calloc(1, BITMAPFONT_GLYPHS * sizeof(bool*));
   if (!font->lut)
      goto error;

   font->rows = (uint16_t*)malloc(BITMAPFONT_ROWS * sizeof(uint16_t));
   if (!font->rows)
      goto error;
   bitmapfont_generate_builtin16(font->rows);

   /* Loop over all possible characters */
   for (symbol_index = 0; symbol_index < BITMAPFONT_GLYPHS; symbol_index++)
   {
      /* Allocate memory for current symbol */
      font->lut[symbol_index] = (bool*)malloc(FONT_WIDTH *
            FONT_HEIGHT * sizeof(bool));
      if (!font->lut[symbol_index])
         goto error;

      for (j = 0; j < FONT_HEIGHT; j++)
      {
         for (i = 0; i < FONT_WIDTH; i++)
         {
            font->lut[symbol_index][i + j * FONT_WIDTH] =
                  (font->rows[symbol_index * FONT_HEIGHT + j] & (1u << i)) != 0;
         }
      }
   }

   return font;

error:
   if (font)
      bitmapfont_free_lut(font);

   return NULL;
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
