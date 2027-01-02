#ifndef MATERIALUI_BUILTIN_H
#define MATERIALUI_BUILTIN_H

#include <math.h>
#include "menu_icon_size.h"
#include "menu_pointer.h"

/* Fixed MaterialUI textures. Most are 192px white alpha masks tinted
 * by the menu. Optimize these setup functions for size where supported.
 * Old preprocessors must skip the attribute probes entirely. */
#if defined(__has_attribute)
#if defined(__clang__) && __has_attribute(__minsize__) && __has_attribute(__noinline__)
/* Attribute support predates pragma support. Keep one attribute per
 * push so this also works with parsers that reject attribute lists. */
#if __clang_major__ >= 15
#define MUI_ICON_CLANG_PUSHED
#pragma clang attribute push(__attribute__((__minsize__)), apply_to = function)
#pragma clang attribute push(__attribute__((__noinline__)), apply_to = function)
#else
#define MUI_ICON_ATTR __attribute__((__minsize__, __noinline__))
#endif
#endif
#endif
#ifndef MUI_ICON_ATTR
#define MUI_ICON_ATTR MENU_ICON_GCC_SIZE
#endif

#define MUI_ICON_SIDE 192

static MUI_ICON_ATTR void mui_icon_trapezoid(uint32_t *out, int x, int y, int width, int h,
                               int left, int right)
{
   int i, j, end = x + width;
   for (j = 0; j < h; j++, x += left, end += right)
      for (i = x; i < end; i++)
         out[(y + j) * MUI_ICON_SIDE + i] = 0xffffffffu;
}
#define MUI_ICON_BOX(x, y, w, h) mui_icon_trapezoid(out, x, y, w, h, 0, 0)

static MUI_ICON_ATTR void mui_icon_tick(uint32_t *out, int x, int y)
{
   mui_icon_trapezoid(out, x + 79, y, 2, 12, -1, 1);
   mui_icon_trapezoid(out, x + 67, y + 12, 25, 31, -1, -1);
   mui_icon_trapezoid(out, x + 11, y + 20, 2, 12, -1, 1);
   mui_icon_trapezoid(out, x, y + 32, 25, 11, 1, 1);
   mui_icon_trapezoid(out, x + 11, y + 43, 50, 25, 1, -1);
}

static MUI_ICON_ATTR void mui_icon_list(uint32_t *out, int x, int y, int size, int length)
{
   int i;
   for (i = 0; i < 3; i++, y += size + 8)
   {
      MUI_ICON_BOX(x, y, size, size);
      MUI_ICON_BOX(x + size + 8, y, length, size);
   }
}
#define MUI_ICON_CLEAR 0x00ffffffu
#define MUI_ICON_SOLID 0xffffffffu

/* Seed the first 64 transparent white pixels, then double the
 * initialized area with non-overlapping copies. */
static MUI_ICON_ATTR void mui_icon_clear(uint32_t *out, unsigned count)
{
   unsigned i;
   for (i = 0; i < 64; i++)
      out[i] = MUI_ICON_CLEAR;
   for (i = 64; i < count; i *= 2)
      memmove(out + i, out, MIN(i, count - i) * sizeof(*out));
}

static MUI_ICON_ATTR void mui_icon_band(uint32_t *out, int y, int x, int end, unsigned color)
{
   for (; x < end; x++)
      out[y * MUI_ICON_SIDE + x] = color;
}

static MUI_ICON_ATTR void mui_icon_rounded(uint32_t *out, int x, int y, int w, int h, int radius,
                             unsigned color)
{
   int i, dx = 0, d = radius * 2 + 1;
   for (i = 0; i < radius; i++)
   {
      int dy = 2 * (radius - i) - 1;
      int left;
      while (dx < radius && (2 * dx + 1) * (2 * dx + 1) + dy * dy <= d * d + 1)
         dx++;
      left = radius - dx;
      mui_icon_band(out, y + i, x + left, x + w - left, color);
      mui_icon_band(out, y + h - i - 1, x + left, x + w - left, color);
   }
   for (i = radius; i < h - radius; i++)
      mui_icon_band(out, y + i, x, x + w, color);
}

static MUI_ICON_ATTR void mui_icon_frame(uint32_t *out, int cx, int cy, int radius, long limit)
{
   int i, half = 0;
   for (i = 0; i < radius; i++)
   {
      int y = 2 * (radius - i) - 1;
      while (half < radius)
      {
         int x = 2 * half + 1;
         if ((long)x * x + (long)y * y + (x > y ? x - y : y - x) > limit)
            break;
         half++;
      }
      mui_icon_band(out, cy - radius + i, cx - half, cx + half, MUI_ICON_SOLID);
      mui_icon_band(out, cy - 1 + radius - i, cx - half, cx + half, MUI_ICON_SOLID);
   }
}

static MUI_ICON_ATTR void mui_icon_hole(uint32_t *out, int x, int y, int radius, int limit)
{
   int i, half = 0;
   for (i = radius - 1; i >= 0; i--)
   {
      int dy = 2 * i + 1;
      while ((2 * half + 1) * (2 * half + 1) + dy * dy <= limit)
         half++;
      mui_icon_band(out, y + i, x - half, x + half, MUI_ICON_CLEAR);
      mui_icon_band(out, y - i - 1, x - half, x + half, MUI_ICON_CLEAR);
   }
}

static MUI_ICON_ATTR bool mui_icon_draw(uint32_t *out, int id)
{
   int i;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   switch (id)
   {
      case MUI_TEXTURE_ADD:
         MUI_ICON_BOX(88, 40, 16, 112);
         MUI_ICON_BOX(40, 88, 112, 16);
         break;
      case MUI_TEXTURE_CHECKMARK:
         mui_icon_tick(out, 52, 68);
         break;
      case MUI_TEXTURE_PARENT_DIRECTORY:
         /* The 45-degree edges bisect their boundary pixels. Mirror
          * each span to keep the point centred over the shaft. */
         for (i = 32; i < 116; i++)
         {
            int left  = i < 96 ? 127 - i : i - 64;
            int right = i < 88 ? 96 : 168 - i;
            uint32_t *row = out + i * MUI_ICON_SIDE;
            mui_icon_band(out, i, left, right, MUI_ICON_SOLID);
            mui_icon_band(out, i, 192 - right, 192 - left, MUI_ICON_SOLID);
            row[left] = row[191 - left] = 0x80ffffffu;
            if (i >= 88)
               row[right - 1] = row[192 - right] = 0x80ffffffu;
         }
         MUI_ICON_BOX(80, 88, 32, 72);
         break;
      case MUI_TEXTURE_PLAYLIST:
         mui_icon_list(out, 32, 40, 32, 96);
         break;
      case MUI_TEXTURE_TAB_PLAYLISTS:
         mui_icon_list(out, 60, 76, 8, 56);
         break;
      case MUI_TEXTURE_RENAME:
         for (i = 0; i < 3; i++)
            MUI_ICON_BOX(16, 48 + 32 * i, i == 2 ? 64 : 96, 16);
         mui_icon_tick(out, 92, 92);
         break;
      case MUI_TEXTURE_SETTINGS:
         for (i = 0; i < 3; i++)
            MUI_ICON_BOX(24, 48 + 40 * i, 144, 16);
         break;
      case MUI_TEXTURE_SWITCH_VIEW:
         MUI_ICON_BOX(76, 64, 40, 60);
         MUI_ICON_BOX(56, 72, 16, 44);
         MUI_ICON_BOX(120, 72, 16, 44);
         break;
      case MUI_TEXTURE_TAKE_SCREENSHOT:
         for (i = 0; i < 4; i++)
         {
            MUI_ICON_BOX(i & 1 ? 112 : 40, i & 2 ? 136 : 40, 40, 16);
            MUI_ICON_BOX(i & 1 ? 136 : 40, i & 2 ? 112 : 56, 16, 24);
         }
         break;
      case MUI_TEXTURE_EJECT:
         MUI_ICON_BOX(40, 136, 112, 16);
         for (i = 0; i < 80; i++)
         {
            int half = (2 * i + 4) / 3;
            mui_icon_band(out, 40 + i, 96 - half, 96 + half, MUI_ICON_SOLID);
         }
         break;
      case MUI_TEXTURE_FILE_BROWSER_SETTINGS:
      case MUI_TEXTURE_FOLDER:
         MUI_ICON_BOX(16, 48, 160, 112);
         /* The tab raises just the top left corner by 16 pixels.
          * Reuse the same quarter circle for all four corners. */
         for (i = 0; i < 16; i++)
         {
            int x;
            int dy = 31 - 2 * i;
            mui_icon_band(out, 32 + i, 32, 80 + i, MUI_ICON_SOLID);
            out[(32 + i) * MUI_ICON_SIDE + 80 + i] = 0x80ffffffu;
            for (x = 0; x < 16; x++)
            {
               int dx = 31 - 2 * x;
               int d  = dx * dx + dy * dy;
               uint32_t color = MUI_ICON_SOLID;
               if (d >= 33 * 33)
                  color = MUI_ICON_CLEAR;
               else if (d > 31 * 31)
                  color = MUI_ICON_CLEAR |
                        ((uint32_t)((33 - sqrt((double)d)) * 127.5 + 0.5) << 24);
               out[(32 + i) * MUI_ICON_SIDE + 16 + x] =
               out[(48 + i) * MUI_ICON_SIDE + 175 - x] =
               out[(159 - i) * MUI_ICON_SIDE + 16 + x] =
               out[(159 - i) * MUI_ICON_SIDE + 175 - x] = color;
            }
         }
         if (id == MUI_TEXTURE_FILE_BROWSER_SETTINGS)
         {
            /* Cut two adjustment sliders into the folder face. */
            for (i = 0; i < 2; i++)
            {
               int y = 84 + 40 * i;
               mui_icon_rounded(out, 40, y - 6, 112, 12, 6, MUI_ICON_CLEAR);
               mui_icon_rounded(out, 58 + 48 * i, y - 14, 28, 28, 14, MUI_ICON_CLEAR);
            }
         }
         break;
      case MUI_TEXTURE_FILE:
      case MUI_TEXTURE_CONFIGURATIONS:
         mui_icon_rounded(out, 32, 16, 128, 160, 16, MUI_ICON_SOLID);
         for (i = 0; i < 47; i++)
            mui_icon_band(out, 16 + i, 113 + i, 160, MUI_ICON_CLEAR);
         for (i = 0; i < 43; i++)
            mui_icon_band(out, 29 + i, 104, 105 + i, MUI_ICON_CLEAR);
         if (id == MUI_TEXTURE_CONFIGURATIONS)
            for (i = 32; i < 160; i++)
               mui_icon_band(out, i, 48, i < 88 ? 88 : 144, MUI_ICON_CLEAR);
         break;
      case MUI_TEXTURE_ARCHIVE:
         MUI_ICON_BOX(24, 24, 144, 32);
         MUI_ICON_BOX(32, 64, 128, 104);
         mui_icon_rounded(out, 72, 88, 48, 16, 8, MUI_ICON_CLEAR);
         for (i = 96; i < 104; i++)
            mui_icon_band(out, i, 72, 120, MUI_ICON_CLEAR);
         break;
      case MUI_TEXTURE_VIDEO:
         mui_icon_rounded(out, 24, 48, 112, 96, 8, MUI_ICON_SOLID);
         mui_icon_trapezoid(out, 167, 52, 1, 32, -1, 0);
         MUI_ICON_BOX(136, 84, 32, 24);
         mui_icon_trapezoid(out, 136, 108, 32, 32, 1, 0);
         break;
      case MUI_TEXTURE_SCAN:
         mui_icon_rounded(out, 32, 32, 128, 128, 16, MUI_ICON_SOLID);
         for (i = 48; i < 144; i++)
            mui_icon_band(out, i, i >= 72 && i < 120 ? 32 : 48, 144, MUI_ICON_CLEAR);
         MUI_ICON_BOX(16, 88, 64, 16);
         mui_icon_trapezoid(out, 80, 64, 1, 32, 0, 1);
         mui_icon_trapezoid(out, 80, 96, 32, 32, 0, -1);
         break;
      case MUI_TEXTURE_LOAD_CONTENT:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 0; i < 3; i++)
         {
            int row;
            for (row = 0; row < 16; row++)
               mui_icon_band(out, 56 + 32 * i + row, 56, i == 2 ? 112 : 136,
                             MUI_ICON_CLEAR);
         }
         break;
      case MUI_TEXTURE_REMOVE:
         for (i = 0; i < 3; i++)
            MUI_ICON_BOX(16, 48 + 32 * i, i ? 64 : 96, 16);
         for (i = 0; i < 34; i++)
         {
            int left = i < 10 ? 112 - i : (i > 12 ? 90 + i : 102);
            int right = 115 + i;
            mui_icon_band(out, 86 + i, left, right, MUI_ICON_SOLID);
            mui_icon_band(out, 86 + i, 272 - right, 272 - left, MUI_ICON_SOLID);
            mui_icon_band(out, 153 - i, left, right, MUI_ICON_SOLID);
            mui_icon_band(out, 153 - i, 272 - right, 272 - left, MUI_ICON_SOLID);
         }
         break;
      case MUI_TEXTURE_INFO:
         mui_icon_frame(out, 96, 96, 80, 26046L);
         for (i = 56; i < 136; i++)
            if (i < 72 || i >= 88)
               mui_icon_band(out, i, 88, 104, MUI_ICON_CLEAR);
         break;
      case MUI_TEXTURE_RESUME:
         /* Mirror one quadrant. Only the rim needs a square root. */
         for (i = 0; i < 80; i++)
         {
            int x, dy = 2 * i + 1;
            uint32_t *top = out + (95 - i) * MUI_ICON_SIDE;
            uint32_t *bottom = out + (96 + i) * MUI_ICON_SIDE;
            for (x = 0; x < 80; x++)
            {
               int dx = 2 * x + 1;
               long d = (long)dx * dx + (long)dy * dy;
               uint32_t color = MUI_ICON_SOLID;
               if (d >= 161L * 161)
                  break;
               if (d > 159L * 159)
                  color = MUI_ICON_CLEAR |
                        ((uint32_t)((161 - sqrt((double)d)) * 127.5 + 0.5) << 24);
               top[95 - x] = bottom[95 - x] =
                     top[96 + x] = bottom[96 + x] = color;
            }
            if (i < 35)
            {
               /* The triangle narrows by four pixels every three rows. */
               int end = 126 - (4 * i + 2) / 3;
               uint32_t ink = ((4 * i + 2) % 3) * 85;
               mui_icon_band(out, 95 - i, 80, end, MUI_ICON_CLEAR);
               mui_icon_band(out, 96 + i, 80, end, MUI_ICON_CLEAR);
               top[end] = bottom[end] = MUI_ICON_CLEAR | (ink << 24);
            }
         }
         break;
      case MUI_TEXTURE_CLOSE:
         mui_icon_frame(out, 96, 96, 80, 26046L);
         for (i = 0; i < 39; i++)
         {
            int left = 57 + (i < 10 ? 10 - i : i - 10);
            int right = 68 + i;
            mui_icon_band(out, 57 + i, left, right, MUI_ICON_CLEAR);
            mui_icon_band(out, 57 + i, 192 - right, 192 - left, MUI_ICON_CLEAR);
            mui_icon_band(out, 134 - i, left, right, MUI_ICON_CLEAR);
            mui_icon_band(out, 134 - i, 192 - right, 192 - left, MUI_ICON_CLEAR);
         }
         break;
      case MUI_TEXTURE_DISK:
         mui_icon_frame(out, 96, 96, 64, 16762L);
         mui_icon_hole(out, 96, 96, 15, 922);
         break;
      case MUI_TEXTURE_MUSIC:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 56; i < 116; i++)
            mui_icon_band(out, i, 96, i < 72 ? 128 : 104, MUI_ICON_CLEAR);
         mui_icon_hole(out, 84, 116, 19, 1490);
         break;
      case MUI_TEXTURE_START_CORE:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         MUI_ICON_BOX(112, 24, 56, 16);
         MUI_ICON_BOX(152, 40, 16, 16);
         for (i = 24; i < 40; i++)
            mui_icon_band(out, i, 96, 112, MUI_ICON_CLEAR);
         for (i = 40; i < 152; i++)
            mui_icon_band(out, i, 40, i >= 80 && i < 96 ? 168 : 152, MUI_ICON_CLEAR);
         mui_icon_trapezoid(out, 139, 40, 13, 13, -1, 0);
         mui_icon_trapezoid(out, 126, 53, 25, 65, -1, -1);
         for (i = 0; i < 12; i++)
            mui_icon_band(out, 118 + i, i ? 61 + i : 62, 86 - i, MUI_ICON_SOLID);
         break;
      case MUI_TEXTURE_SAVE_STATE:
         mui_icon_rounded(out, 24, 16, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 16; i < 47; i++)
            mui_icon_band(out, i, 121 + i, 168, MUI_ICON_CLEAR);
         for (i = 32; i < 64; i++)
            mui_icon_band(out, i, 40, 120, MUI_ICON_CLEAR);
         mui_icon_hole(out, 96, 120, 23, 2178);
         for (i = 0; i < 3; i++)
            MUI_ICON_BOX(56 + 32 * i, 176, 16, 16);
         break;

      case MUI_TEXTURE_STATE_SLOT:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 48; i < 144; i++)
         {
            int width = i < 64 || i >= 128 ? 32 : 16;
            mui_icon_band(out, i, 48, 48 + width, MUI_ICON_CLEAR);
            mui_icon_band(out, i, 144 - width, 144, MUI_ICON_CLEAR);
         }
         break;
      case MUI_TEXTURE_IMAGE:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 0; i < 46; i++)
         {
            mui_icon_band(out, 98 + i, 116 - 7 * (i + 2) / 9, 116 + 3 * (i + 2) / 4,
                          MUI_ICON_CLEAR);
            if (i >= 12)
               mui_icon_band(out, 98 + i, 68 - 7 * (i - 10) / 9,
                             68 + 5 * (i - 10) / 6, MUI_ICON_CLEAR);
         }
         break;
      case MUI_TEXTURE_CORE_CHEAT_OPTIONS:
         mui_icon_rounded(out, 16, 16, 160, 128, 16, MUI_ICON_SOLID);
         mui_icon_trapezoid(out, 64, 144, 64, 32, 1, -1);
         for (i = 37; i < 96; i++)
         {
            int right = i < 52 ? 71 + i : (i < 56 ? 123 : 178 - i);
            mui_icon_band(out, i, i < 93 ? 141 - i : 48, right, MUI_ICON_CLEAR);
         }
         for (i = 0; i < 16; i++)
         {
            mui_icon_band(out, 96 + i, 48, 83 - i, MUI_ICON_CLEAR);
            mui_icon_band(out, 96 + i, 100 - i, 144, MUI_ICON_CLEAR);
         }
         break;
      case MUI_TEXTURE_CONTROLS:
         mui_icon_frame(out, 56, 96, 48, 9492L);
         mui_icon_frame(out, 136, 96, 48, 9492L);
         MUI_ICON_BOX(56, 48, 80, 80);
         for (i = 72; i < 120; i++)
         {
            int half = i >= 88 && i < 104 ? 24 : 8;
            mui_icon_band(out, i, 56 - half, 56 + half, MUI_ICON_CLEAR);
         }
         mui_icon_hole(out, 148, 84, 11, 490);
         mui_icon_hole(out, 124, 108, 11, 490);
         break;
      case MUI_TEXTURE_RUN:
         for (i = 0; i < 3; i++)
            MUI_ICON_BOX(16, 40 + 32 * i, i == 2 ? 104 : 136, 16);
         for (i = 0; i < 24; i++)
         {
            int end = 136 + (5 * i + 7) / 3;
            mui_icon_band(out, 104 + i, 136, end, MUI_ICON_SOLID);
            mui_icon_band(out, 151 - i, 136, end, MUI_ICON_SOLID);
            if (i % 3 == 0)
            {
               out[(104 + i) * MUI_ICON_SIDE + end - 1] = 0xb3ffffffu;
               out[(151 - i) * MUI_ICON_SIDE + end - 1] = 0xb3ffffffu;
            }
         }
         break;
      case MUI_TEXTURE_ADD_TO_MIXER:
         mui_icon_frame(out, 44, 140, 28, 3290L);
         mui_icon_frame(out, 140, 124, 28, 3290L);
         MUI_ICON_BOX(56, 48, 16, 92);
         MUI_ICON_BOX(152, 48, 16, 76);
         for (i = 0; i < 24; i++)
            mui_icon_band(out, 24 + i, 168 - (14 * i + 16) / 3, 168, MUI_ICON_SOLID);
         MUI_ICON_BOX(72, 48, 80, 4);
         for (i = 0; i < 17; i++)
            mui_icon_band(out, 52 + i, 72, 152 - (47 * i + 11) / 10, MUI_ICON_SOLID);
         break;
      case MUI_TEXTURE_QUIT:
         mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
         for (i = 40; i < 152; i++)
            mui_icon_band(out, i, i >= 72 && i < 120 ? 24 : 40, 152, MUI_ICON_CLEAR);
         MUI_ICON_BOX(24, 88, 88, 16);
         for (i = 0; i < 40; i++)
         {
            int left = i < 12 ? 91 - i : 69 + i;
            mui_icon_band(out, 56 + i, left, 93 + i, MUI_ICON_SOLID);
            mui_icon_band(out, 135 - i, left, 93 + i, MUI_ICON_SOLID);
         }
         break;
      default:
         return false;
   }
   return true;
}
#define MUI_WHITE(a) (0x00ffffffu | ((unsigned)(a) << 24))

static MUI_ICON_ATTR int mui_icon_positive_square(int x)
{
   return x > 0 ? x * x : 0;
}

static MUI_ICON_ATTR void mui_icon_battery(uint32_t *out, int fill, int symbol)
{
   int x, y;
   unsigned top = fill == 8 ? MUI_ICON_SOLID : MUI_WHITE(75);
   for (y = 0; y < 96; y++)
   {
      unsigned color = y >= fill ? MUI_ICON_SOLID : top;
      int left = y >= 16 && y < 88 ? 28 : (y >= 8 && y < 16 ? 40 : 48);
      uint32_t *line = out + 96 * y;
      for (x = 0; x < left; x++)
         line[x] = MUI_ICON_CLEAR;
      for (; x < 96 - left; x++)
         line[x] = color;
      for (; x < 96; x++)
         line[x] = MUI_ICON_CLEAR;
   }
   /* Signed distance approximation at pixel centers, radius 5.4. */
   for (y = 0; y < 5; y++)
      for (x = y; x < 5; x++)
      {
         int dx = 49 - 10 * x, dy = 49 - 10 * y;
         long alpha = 128 + (2916L - dx * dx - dy * dy) * 255 / 1080;
         unsigned light, dark;
         int j;
         if (alpha >= 255)
            break;
         if (alpha < 0)
            alpha = 0;
         light = MUI_WHITE(alpha);
         dark = fill == 8 ? light : MUI_WHITE((alpha * 75 + 127) / 255);
         for (j = 0; j < 2; j++)
         {
            int u = 28 + (j ? y : x), v = j ? x : y;
            uint32_t *a = out + (16 + v) * 96, *b = out + (87 - v) * 96;
            a[u] = a[95 - u] = dark;
            b[u] = b[95 - u] = light;
         }
      }
   if (symbol == 1)
   {
      for (y = 36; y < 72; y++)
         if (y < 56 || y >= 64)
            for (x = 44; x < 52; x++)
               out[96 * y + x] = MUI_ICON_CLEAR;
   }
   else if (symbol == 2)
   {
      /* Integrate the two sloped edges of a 16 by 30 triangle. */
      for (y = 0; y < 30; y++)
         for (x = 0; x < 16; x++)
         {
            int d = 8 * y - 15 * x;
            int area;
            unsigned color;
            if (d <= -8)
               break;
            area = d >= 15 ? 240
                           : mui_icon_positive_square(d + 8) -
                                   mui_icon_positive_square(d) -
                                   mui_icon_positive_square(d - 7) +
                                   mui_icon_positive_square(d - 15);
            color = MUI_WHITE(255 - (area * 255L + 120) / 240);
            out[(28 + y) * 96 + 51 - x] = color;
            out[(79 - y) * 96 + 44 + x] = color;
         }
   }
}

/* Coverage of a pixel intersected by a sloping edge. */

static MUI_ICON_ATTR int mui_icon_coverage(int d, int rise, int unit)
{
   int area;
   if (d >= unit)
      return 255;
   if (d <= -rise)
      return 0;
   area = mui_icon_positive_square(d + rise) - mui_icon_positive_square(d) -
          mui_icon_positive_square(d + rise - unit) +
          mui_icon_positive_square(d - unit);
   return (int)((255L * area + rise * unit) / (2 * rise * unit));
}

#if defined(_MSC_VER) && _MSC_VER == 1400
/* VC8's /O2 backend crashes on the resume icon in Griffin builds. */
#pragma optimize("", off)
#endif
static MUI_ICON_ATTR void mui_icon_nav(uint32_t *out, int id)
{
   int i, j;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   if (id == MUI_TEXTURE_BACK)
   {
      for (i = 0; i < 32; i++)
      {
         int left = 95 - i, end = i < 6 ? 96 + i : 106 - i;
         int alpha = i < 5 ? 128 : (i == 5 ? 97 : 196);
         uint32_t *a = out + (64 + i) * MUI_ICON_SIDE,
                  *b = out + (127 - i) * MUI_ICON_SIDE;
         a[left] = b[left] = MUI_WHITE(128);
         for (j = left + 1; j < (i >= 28 ? 128 : end); j++)
            a[j] = b[j] = MUI_ICON_SOLID;
         if (i < 28)
            a[end] = b[end] = MUI_WHITE(alpha);
      }
   }
   if (id == MUI_TEXTURE_TAB_BACK)
   {
      for (i = 0; i < 40; i++)
         for (j = 0; j < 64; j++)
         {
            int v = mui_icon_coverage(8 * i - 5 * j, 8, 5);
            if (j >= 8)
               v -= mui_icon_coverage(40 * i - 25 * j - 378, 40, 25);
            out[(56 + i) * MUI_ICON_SIDE + 127 - j] =
                  out[(135 - i) * MUI_ICON_SIDE + 127 - j] = MUI_WHITE(v);
         }
   }
   if (id == MUI_TEXTURE_TAB_MAIN)
   {
      for (i = 0; i < 36; i++)
         for (j = 0; j < 40; j++)
         {
            unsigned c = MUI_WHITE(mui_icon_coverage(10 * i - 9 * j, 10, 9));
            out[(60 + i) * MUI_ICON_SIDE + 95 - j] =
                  out[(60 + i) * MUI_ICON_SIDE + 96 + j] = c;
         }
      MUI_ICON_BOX(68, 96, 56, 8);
      MUI_ICON_BOX(68, 104, 20, 24);
      MUI_ICON_BOX(104, 104, 20, 24);
   }
   if (id == MUI_TEXTURE_TAB_RESUME)
   {
      int half = 0;
      for (i = 0; i < 40; i++)
      {
         int first = 0, k;
         for (k = 0; k < 2; k++)
         {
            int y = 159 - 4 * i - 2 * k;
            while (half < 80)
            {
               int x = 2 * half + 1;
               if ((long)x * x + (long)y * y + (x > y ? x - y : y - x) > 26046L)
                  break;
               half++;
            }
            if (!k)
               first = half;
         }
         mui_icon_band(out, 56 + i, 96 - first / 2, 96 + first / 2, MUI_ICON_SOLID);
         mui_icon_band(out, 135 - i, 96 - first / 2, 96 + first / 2, MUI_ICON_SOLID);
         for (j = first / 2; j < (half + 1) / 2; j++)
         {
            int a = first - 2 * j, b = half - 2 * j;
            int count = (a > 0 ? a : 0) + (b > 2 ? 2 : b);
            out[(56 + i) * MUI_ICON_SIDE + 95 - j] =
                  out[(56 + i) * MUI_ICON_SIDE + 96 + j] =
                        out[(135 - i) * MUI_ICON_SIDE + 95 - j] =
                              out[(135 - i) * MUI_ICON_SIDE + 96 + j] =
                                    MUI_WHITE((255 * count + 2) / 4);
         }
      }
      for (i = 0; i < 18; i++)
      {
         int width = 4 * i / 3, alpha = (3 - i % 3) * 255 / 4;
         mui_icon_band(out, 78 + i, 88, 88 + width, MUI_ICON_CLEAR);
         mui_icon_band(out, 113 - i, 88, 88 + width, MUI_ICON_CLEAR);
         out[(78 + i) * MUI_ICON_SIDE + 88 + width] =
               out[(113 - i) * MUI_ICON_SIDE + 88 + width] = MUI_WHITE(alpha);
      }
   }
}
#if defined(_MSC_VER) && _MSC_VER == 1400
#pragma optimize("", on)
#endif

static MUI_ICON_ATTR unsigned mui_icon_edge(double v)
{
   return v <= 0 ? 0 : (v >= 255 ? 255 : (unsigned)(v + 0.5));
}

static MUI_ICON_ATTR void mui_icon_switch_icon(uint32_t *out, int state)
{
   int x, y;
   mui_icon_clear(out, 96 * 96);
   if (!state)
   {
      for (y = 33; y < 62; y++)
         for (x = 11; x < 85; x++)
         {
            double dx = fabs(x - 47.293) - 22.104, dy = y - 47.28;
            double d;
            if (dx < 0)
               dx = 0;
            d = dx * dx + dy * dy;
            if (dx == 0)
               out[y * 96 + x] =
                     MUI_WHITE(mui_icon_edge(127.5 + 255 * (14 - fabs(y - 47.3))));
            else if (d < 169)
               out[y * 96 + x] = MUI_ICON_SOLID;
            else if (d < 225)
            {
               double radius = sqrt(d), delta = 13.994 - radius;
               double hi = (dx > fabs(dy) ? dx : fabs(dy)) / radius;
               double lo = (dx > fabs(dy) ? fabs(dy) : dx) / radius;
               double gap = (hi + lo) / 2 - fabs(delta);
               double v;
               if (gap <= 0)
                  v = 0;
               else if (gap < lo)
                  v = gap * gap / (2 * lo * hi);
               else
                  v = 0.5 - fabs(delta) / hi;
               out[y * 96 + x] =
                     MUI_WHITE(mui_icon_edge(255 * (delta > 0 ? 1 - v : v)));
            }
         }
      return;
   }
   for (y = 19; y < 79; y++)
      for (x = 3; x < 63; x++)
      {
         int pos = 96 * y + (state == 1 ? x : 95 - x);
         double dx = x - 31.54, dy = y - 47.666;
         double d = dx * dx + dy * dy;
         if (d < 392.04)
            out[pos] = MUI_ICON_SOLID;
         else if (d < 900)
         {
            double radius = sqrt(d);
            double t = (radius - 20.52) * 0.206;
            double q = fabs(t);
            double f =
                  1 + q * (0.278393 + q * (0.230389 + q * (0.000972 + q * 0.078108)));
            double shadow, cover = 127.5 + 264 * (20.285 - radius);
            unsigned alpha, gray;
            f *= f;
            shadow = 110 / (f * f);
            if (t < 0)
               shadow = 220 - shadow;
            if (cover < 0)
               cover = 0;
            if (cover > 255)
               cover = 255;
            alpha = mui_icon_edge(cover + shadow * (1 - cover / 255));
            gray = alpha ? mui_icon_edge(255 * cover / alpha) : 255;
            out[pos] = (alpha << 24) | gray * 0x010101u;
         }
      }
}
/* Integer conics fitted to the original 192-pixel database outline. */

static MUI_ICON_ATTR int mui_icon_oval(int row, int inside)
{
   long y = 2 * row + 1;
   long limit =
         inside ? 561900L - y * (141 * y + 33) : 1164552L - y * (279 * y - 251);
   int lo = 0, hi = 64;
   while (lo < hi)
   {
      int mid = (lo + hi) / 2;
      long x = 2 * mid + 1;
      long value = inside ? x * (35 * x - 4 + y) : x * (70 * x - 1);
      if (value <= limit)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

static MUI_ICON_ATTR void mui_icon_symbols(uint32_t *out, int id)
{
   int i, j;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   if (id == MUI_TEXTURE_NETPLAY)
   {
      mui_icon_rounded(out, 40, 24, 112, 112, 16, MUI_ICON_SOLID);
      MUI_ICON_BOX(88, 136, 16, 16);
      mui_icon_rounded(out, 72, 152, 48, 32, 8, MUI_ICON_SOLID);
      MUI_ICON_BOX(16, 160, 160, 16);
   }
   if (id == MUI_TEXTURE_ADD_TO_FAVORITES)
   {
      mui_icon_frame(out, 96, 96, 80, 26046L);
      for (i = 43; i < 142; i++)
      {
         int w, gap = i < 123 ? 0 : (4 + 5 * (i - 123)) / 3;
         if (i < 77)
            w = (8 + 3 * (i - 43)) / 7;
         else if (i < 80)
            w = 12 * (i - 75);
         else if (i == 80)
            w = 53;
         else if (i < 106)
            w = (676 - 15 * (i - 81)) / 13;
         else
            w = (750 + 7 * (i - 106)) / 30;
         mui_icon_band(out, i, 96 - w, 96 - gap, MUI_ICON_CLEAR);
         mui_icon_band(out, i, 96 + gap, 96 + w, MUI_ICON_CLEAR);
      }
   }
   if (id == MUI_TEXTURE_DATABASE)
   {
      for (i = 0; i < 32; i++)
      {
         int w = mui_icon_oval(i, 0);
         mui_icon_band(out, 55 - i, 96 - w, 96 + w, MUI_ICON_SOLID);
         mui_icon_band(out, 136 + i, 96 - w, 96 + w, MUI_ICON_SOLID);
      }
      MUI_ICON_BOX(32, 72, 128, 32);
      MUI_ICON_BOX(32, 112, 128, 24);
      for (i = 0; i < 16; i++)
      {
         int w = mui_icon_oval(i, 0);
         mui_icon_band(out, 56 + i, 96 - w, 96 + w, MUI_ICON_SOLID);
         mui_icon_band(out, 96 + i, 96 - w, 96 + w, MUI_ICON_SOLID);
      }
      for (i = 0; i < 32; i++)
      {
         int w = mui_icon_oval(i, 1);
         int top = i < 16 ? mui_icon_oval(i + 16, 0) : 0;
         int outer = i >= 24 ? mui_icon_oval(i - 24, 0) : 64;
         for (j = 72 + i; j <= 112 + i; j += 40)
         {
            mui_icon_band(out, j, 32, 96 - outer, MUI_ICON_CLEAR);
            mui_icon_band(out, j, 96 + outer, 160, MUI_ICON_CLEAR);
            mui_icon_band(out, j, 96 - w, 96 - top, MUI_ICON_CLEAR);
            mui_icon_band(out, j, 96 + top, 96 + w, MUI_ICON_CLEAR);
         }
      }
   }
}

/* Advance the edge of a circle at pixel centres.
 * Doubled coordinates let us sample half pixels with integer arithmetic.
 * The implicit circle is scale*(x*x+y*y) + ax*x + ay*y + c <= 0. */

static MUI_ICON_ATTR int mui_icon_arc_extent(int previous, int row, long scale, long ax, long ay,
                               long c)
{
   long y = 2 * row + 1;
   long limit = -c - y * (scale * y + ay);
   long x = 2 * previous + 1;
   while (x * (scale * x + ax) <= limit)
      x += 2;
   return (int)(x / 2);
}

static MUI_ICON_ATTR void mui_icon_undo_symbol(uint32_t *out, int save)
{
   int y, outer = 0, inner = 0;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   if (save)
   {
      for (y = 20; y < 56; y++)
      {
         int end = y < 32 ? 57 + y : 119 - y;
         mui_icon_band(out, y, 95 - y, end, MUI_ICON_SOLID);
         mui_icon_band(out, 127 - y, 95 - y, end, MUI_ICON_SOLID);
      }
      mui_icon_trapezoid(out, 39, 56, 69, 8, -1, 0);
      mui_icon_trapezoid(out, 32, 64, 76, 8, 1, 0);
      MUI_ICON_BOX(48, 144, 16, 16);
      MUI_ICON_BOX(80, 144, 28, 16);
      for (y = 56; y < 108; y++)
      {
         outer = mui_icon_arc_extent(outer, y - 56, 7, -38, -1418, -395);
         if (y >= 72)
            inner = mui_icon_arc_extent(inner, y - 72, 16, 21, -2323, 2274);
         mui_icon_band(out, y, 108 + inner, 108 + outer, MUI_ICON_SOLID);
         mui_icon_band(out, 215 - y, 108 + inner, 108 + outer, MUI_ICON_SOLID);
      }
   }
   else
   {
      for (y = 64; y < 128; y++)
      {
         int right;
         if (y < 122)
            outer = mui_icon_arc_extent(outer, y - 64, 11, -26, -3666, -2572);
         if (y >= 85)
            inner = mui_icon_arc_extent(inner, y - 85, 32, 27, -8085, -6633);
         right = y < 122 ? 100 + outer : 179 - 3 * (y - 122);
         if (y < 100)
            mui_icon_band(out, y, 100 - outer, 100 - inner, MUI_ICON_SOLID);
         mui_icon_band(out, y, 100 + inner, right, MUI_ICON_SOLID);
      }
      mui_icon_trapezoid(out, 16, 56, 1, 72, 0, 1);
   }
}

static MUI_ICON_ATTR void mui_icon_history_symbol(uint32_t *out)
{
   int y, outer = 0, inner = 0;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   for (y = 16; y < 92; y++)
   {
      outer = mui_icon_arc_extent(outer, y - 16, 25, -45, -7558, -6605);
      if (y >= 32)
      {
         long dy = 2 * (y - 32) + 1, dx = 2 * inner + 1;
         long limit = dy * (415281L - 1736L * dy) - 407223L;
         while (dx * (1735L * dx + 2877L - 34L * dy) <= limit)
            dx += 2;
         inner = (int)(dx / 2);
      }
      mui_icon_band(out, y, 100 + inner, 100 + outer, MUI_ICON_SOLID);
      mui_icon_band(out, 183 - y, 100 + inner, 100 + outer, MUI_ICON_SOLID);
      if (y < 88)
         mui_icon_band(out, y, 100 - outer, 100 - inner, MUI_ICON_SOLID);
      if (y < 72)
         mui_icon_band(out, 183 - y, 100 - outer, 100 - inner, MUI_ICON_SOLID);
   }
   mui_icon_trapezoid(out, 16, 36, 1, 52, 0, 1);
   MUI_ICON_BOX(88, 56, 12, 34);
   for (y = 90; y < 120; y++)
   {
      int x = y < 98 ? 88 : (1439 + 27 * (y - 98)) / 16;
      int end = y < 109 ? (308 + 5 * (y - 90)) / 3 : (1063 - 5 * (y - 109)) / 8;
      mui_icon_band(out, y, x, end, MUI_ICON_SOLID);
   }
}

static MUI_ICON_ATTR void mui_icon_restart_symbol(uint32_t *out)
{
   int y, outer = 0, inner = 0;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   for (y = 32; y < 96; y++)
   {
      outer = mui_icon_arc_extent(outer, y - 32, 66, -320, -16585, -5877);
      if (y >= 49)
         inner = mui_icon_arc_extent(inner, y - 49, 2, 0, -377, -204);
      mui_icon_band(out, y, 88 + inner, 88 + outer, MUI_ICON_SOLID);
      mui_icon_band(out, 191 - y, 88 + inner, 88 + outer, MUI_ICON_SOLID);
      mui_icon_band(out, 191 - y, 88 - outer, 88 - inner, MUI_ICON_SOLID);
      if (y >= 63)
      {
         int end = 88 - inner;
         if (end > y - 29)
            end = y - 29;
         mui_icon_band(out, y, 88 - outer, end, MUI_ICON_SOLID);
      }
   }
   for (y = 139; y < 160; y++)
   {
      int x = (896 - 3 * (y - 139)) / 13;
      int end = (918 - 3 * (y - 143)) / 11;
      mui_icon_band(out, y, x, end, MUI_ICON_CLEAR);
   }
   mui_icon_trapezoid(out, 87, 5, 1, 40, -1, 0);
   mui_icon_trapezoid(out, 48, 45, 40, 40, 1, 0);
}

static MUI_ICON_ATTR void mui_icon_paired_band(uint32_t *out, int y, int left, int right,
                                 unsigned color)
{
   mui_icon_band(out, y, left, right, color);
   mui_icon_band(out, 191 - y, left, right, color);
}

static MUI_ICON_ATTR void mui_icon_cog(uint32_t *out, int compact)
{
   int y, center = 0, gap = 0;
   int top = compact ? 40 : 16, shoulder = compact ? 57 : 40;
   int neck = compact ? 63 : 48;
   unsigned color = compact ? MUI_ICON_CLEAR : MUI_ICON_SOLID;

   if (compact)
      mui_icon_rounded(out, 24, 24, 144, 144, 16, MUI_ICON_SOLID);
   for (y = top; y < 96; y++)
   {
      int width;
      int dy = y - top, t = y - shoulder;
      if (t < 0)
      {
         width = (compact ? 14 : 21) + (dy - 3) / 7;
         if (dy < 3)
            width -= dy ? 1 : (compact ? 3 : 2);
      }
      else if (compact)
      {
         width = t ? (299 + 4 * (t - 1)) / 7 : 41;
         if (y >= 80)
            width = (377 - 9 * (y - 80)) / 7;
         if (y >= 91)
            width = 41;
      }
      else
      {
         width = (1169 + 11 * t) / 19;
         if (width > 78)
            width = 78;
         if (y >= 75)
            width = (540 - 9 * (y - 75)) / 7;
         if (y >= 89)
            width = 60;
      }
      if (t >= 0 && y < neck)
      {
         int inner = ((compact ? 81 : 110) - 5 * t) / 2;
         int h = 191 - 2 * y;
         while ((2 * center + 1) * (2 * center + 1) + h * h <=
                (compact ? 6786 : 14690))
            center++;

         mui_icon_paired_band(out, y, 96 - width, 96 - inner, color);
         mui_icon_paired_band(out, y, 96 + inner, 96 + width, color);
         width = center;
      }
      if (compact && y >= 80)
         gap = mui_icon_arc_extent(gap, y - 80, 23, 0, -1471, -1532);
      if (!compact && y >= 69)
         gap = mui_icon_arc_extent(gap, y - 69, 9, 0, -980, -560);
      mui_icon_paired_band(out, y, 96 - width, 96 - gap, color);
      mui_icon_paired_band(out, y, 96 + gap, 96 + width, color);
   }
}

static MUI_ICON_ATTR void mui_icon_detail(uint32_t *out, int id)
{
   int y, outer = 0, iris = 0, pupil = 0;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   if (id != MUI_TEXTURE_SHADERS)
   {
      mui_icon_cog(out, id == MUI_TEXTURE_QUICKMENU);
      return;
   }
   for (y = 36; y < 96; y++)
   {
      outer = mui_icon_arc_extent(outer, y - 36, 89, -221, -33377, -25640);
      if (y >= 57)
         iris = mui_icon_arc_extent(iris, y - 57, 7, 0, -1094, -594);
      if (y >= 72)
         pupil = mui_icon_arc_extent(pupil, y - 72, 6, 0, -574, -679);
      mui_icon_paired_band(out, y, 96 - outer, 96 - iris, MUI_ICON_SOLID);
      mui_icon_paired_band(out, y, 96 + iris, 96 + outer, MUI_ICON_SOLID);
      mui_icon_paired_band(out, y, 96 - pupil, 96 + pupil, MUI_ICON_SOLID);
   }
}

/* Smooth edge using the same falloff as the switch shadow. */

static MUI_ICON_ATTR double mui_icon_lens_edge(double t)
{
   double q, f;
   if (t >= 3)
      return 1;
   if (t <= -3)
      return 0;
   q = fabs(t);
   f = 1 + q * (0.278393 + q * (0.230389 + q * (0.000972 + q * 0.078108)));
   f *= f;
   return t < 0 ? 0.5 / (f * f) : 1 - 0.5 / (f * f);
}

static MUI_ICON_ATTR void mui_icon_magnifier(uint32_t *out)
{
   int x, y;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   for (y = 52; y < 137; y++)
      for (x = 52; x <= y; x++)
      {
         double dx = x - 84.04, dy = y - 84.04;
         double d = dx * dx + dy * dy;
         double v = 0;
         if (d > 18 * 18 && d < 32 * 32)
         {
            if (d > 23 * 23 && d < 28 * 28)
               v = 1;
            else if (d <= 23 * 23)
               v = mui_icon_lens_edge((sqrt(d) - 20.609) * 1.888);
            else
               v = mui_icon_lens_edge((29.769 - sqrt(d - 0.02 * (dx + dy) + 0.0002)) *
                                      1.783);
         }
         if (x >= 100 && y - x <= 9)
         {
            double h = mui_icon_lens_edge((6.82 - (y - x)) * 1.26) *
                       mui_icon_lens_edge((262 - x - y) * 1.26);
            double clip = mui_icon_lens_edge((x - 104.675) * 2.1);
            double neck = mui_icon_lens_edge((3.33 - (y - x)) * 1.26) *
                          mui_icon_lens_edge((x + y - 205) * 1.26);
            if (clip < neck)
               clip = neck;
            if (h > clip)
               h = clip;
            v += (1 - v) * h;
         }
         out[y * 192 + x] = out[x * 192 + y] = MUI_WHITE(mui_icon_edge(255 * v));
      }
}

static MUI_ICON_ATTR double mui_icon_cap_coverage(double x, double y, double radius)
{
   double d = x * x + y * y, delta, hi, lo, gap, v;
   if (d <= (radius - 0.71) * (radius - 0.71))
      return 1;
   if (d >= (radius + 0.71) * (radius + 0.71))
      return 0;
   d = sqrt(d);
   delta = radius - d;
   hi = (x > y ? x : y) / d;
   lo = (x > y ? y : x) / d;
   gap = (hi + lo) / 2 - fabs(delta);
   if (gap <= 0)
      v = 0;
   else if (gap < lo)
      v = gap * gap / (2 * lo * hi);
   else
      v = 0.5 - fabs(delta) / hi;
   return delta > 0 ? 1 - v : v;
}

static MUI_ICON_ATTR unsigned mui_icon_cap_mix(unsigned a, unsigned b, double t)
{
   unsigned i, result = 0xff000000u;
   if (t <= 0)
      return a;
   if (t >= 1)
      return b;
   for (i = 0; i < 24; i += 8)
      result |= mui_icon_edge(((a >> i) & 255) * (1 - t) + ((b >> i) & 255) * t) << i;
   return result;
}

static MUI_ICON_ATTR unsigned mui_icon_swap_rb(unsigned c)
{
   return (c & 0xff00ff00u) | ((c & 255) << 16) | ((c >> 16) & 255);
}

static MUI_ICON_ATTR void mui_icon_keyboard_cap(uint32_t *out, int hover, bool rgba)
{
   int x, y;
   unsigned base = hover ? 0xff524f45u : 0xff36342eu;
   unsigned rim = hover ? MUI_ICON_SOLID : 0xff1f1f1cu;
   unsigned shine = hover ? 0xff686458u : 0xff4f4d43u;
   unsigned lower = hover ? 0xff656156u : 0xff4d4b41u;
   /* Blending treats each channel independently. Convert the palette
    * once instead of swapping every pixel after drawing. */
   if (!rgba)
   {
      base  = mui_icon_swap_rb(base);
      rim   = mui_icon_swap_rb(rim);
      shine = mui_icon_swap_rb(shine);
      lower = mui_icon_swap_rb(lower);
   }
   for (y = 0; y < 256; y++)
   {
      int row = y < 128 ? y : 255 - y;
      uint32_t *p = out + y * 256;
      unsigned c = row < 15   ? MUI_ICON_CLEAR
                   : row < 17 ? rim
                   : y == 17  ? shine
                   : y == 18  ? lower
                              : base;
      /* Copy the straight sides before rounding the corners below. */
      if (y > 19 && y < 239)
      {
         memcpy(p, out + 19 * 256, 256 * sizeof(*p));
         continue;
      }
      for (x = 0; x < 15; x++)
         p[x] = p[255 - x] = MUI_ICON_CLEAR;
      for (x = 15; x < 17; x++)
         p[x] = p[255 - x] = row < 15 ? MUI_ICON_CLEAR : rim;
      for (x = 17; x < 239; x++)
         p[x] = c;
   }
   for (y = 15; y < 32; y++)
   {
      double f = (32 - y) / 15.0;
      unsigned lit = y < 19 ? out[y * 256 + 128]
                            : mui_icon_cap_mix(base, shine, hover ? f : 1);
      for (x = 15; x < 32; x++)
      {
         double dx = 31.5 - x, dy = 31.5 - y;
         unsigned alpha = mui_icon_edge(
               255 * mui_icon_cap_coverage(dx + 0.036, dy + 0.036, 17.029));
         unsigned top, bottom;
         if (alpha < 255)
            top = bottom = alpha ? (alpha << 24) | (rim & 0xffffffu) : MUI_ICON_CLEAR;
         else
         {
            double face = mui_icon_cap_coverage(dx + 0.013, dy + 0.013, 14.999);
            bottom = mui_icon_cap_mix(rim, base, face);
            top = mui_icon_cap_mix(
                  bottom, lit,
                  (face - mui_icon_cap_coverage(dx + 0.013, dy + 2.013, 14.999)) * f);
         }
         out[y * 256 + x] = out[y * 256 + 255 - x] = top;
         out[(255 - y) * 256 + x] = out[(255 - y) * 256 + 255 - x] = bottom;
      }
   }
}

static MUI_ICON_ATTR void mui_icon_last_arrows(uint32_t *out, int update)
{
   int y, outer = 0, inner = 0;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   if (!update)
   {
      for (y = 32; y < 96; y++)
      {
         outer = mui_icon_arc_extent(outer, y - 32, 17, -72, -4284, -1724);
         if (y >= 48)
            inner = mui_icon_arc_extent(inner, y - 48, 13, 14, -2497, 2327);
         mui_icon_band(out, y, 88 - outer, 88 - inner, MUI_ICON_SOLID);
         mui_icon_band(out, y, 88 + inner, 88 + outer, MUI_ICON_SOLID);
         mui_icon_band(out, 191 - y, 88 - outer, 88 - inner, MUI_ICON_SOLID);
         if (y <= 52)
         {
            int end = 162 - y;
            if (end > 88 + outer)
               end = 88 + outer;
            mui_icon_band(out, 191 - y, 88 + inner, end, MUI_ICON_SOLID);
         }
      }
      mui_icon_trapezoid(out, 99, 96, 80, 40, 1, -1);
      return;
   }
   for (y = 25; y < 96; y++)
   {
      long dy = 2 * (y - 25) + 1, dx = 2 * outer + 1;
      long limit = dy * (33349L - 118L * dy);
      while (dx * (112L * dx + 52) <= limit)
         dx += 2;
      outer = (int)(dx / 2);
      if (y >= 42)
         inner = mui_icon_arc_extent(inner, y - 42, 7, 0, -1553, 701);
      mui_icon_band(out, y, 96 - outer, 96 - inner, MUI_ICON_SOLID);
      if (y <= 58)
         mui_icon_band(out, y, 96 + inner, 96 + outer, MUI_ICON_SOLID);
   }
   mui_icon_trapezoid(out, 167, 24, 1, 34, -1, 0);
   mui_icon_trapezoid(out, 135, 58, 33, 23, -1, 0);
   inner = outer = 0;
   for (y = 167; y >= 96; y--)
   {
      outer = mui_icon_arc_extent(outer, 167 - y, 17, -92, -4804, -2095);
      if (y <= 151)
         inner = mui_icon_arc_extent(inner, 151 - y, 13, 0, -2879, 1722);
      mui_icon_band(out, y, 96 - outer, 96 - inner, MUI_ICON_SOLID);
      mui_icon_band(out, y, 96 + inner, 96 + outer, MUI_ICON_SOLID);
   }
   MUI_ICON_BOX(88, 64, 12, 34);
   for (y = 98; y < 125; y++)
   {
      int x = y < 105 ? 88 : (1165 + 22 * (y - 105)) / 13;
      int end = y < 115 ? (1333 + 22 * (y - 98)) / 13 : (643 - 3 * (y - 115)) / 5;
      if (end > 128)
         end = 128;
      mui_icon_band(out, y, x, end, MUI_ICON_SOLID);
   }
}

static MUI_ICON_ATTR int mui_icon_gear_tooth(double x, double y)
{
   double u;
   if (y < 26 || y > 39.985)
      return 0;
   if (y < 38.3)
      return x < 15.34 - 0.1395 * y;
   u = x - 7.94;
   return u <= 0 || u * u + (y - 38) * (y - 38) < 4;
}
/* Only supersample pixels intersecting the boundary. */

static MUI_ICON_ATTR int mui_icon_tooth_region(double x, double y)
{
   double d = x + 0.1395 * y - 15.34;
   if (y < 25.25 || y > 40.7 || d > 0.75)
      return -1;
   if (y < 37.5 && y > 26.75 && d < -0.75)
      return 1;
   if (y >= 37.5 && y < 39.25 && x < 7)
      return 1;
   return 0;
}

static MUI_ICON_ATTR void mui_icon_tabgear(uint32_t *out)
{
   int i, j;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   for (i = 0; i < 40; i++)
      for (j = 0; j < 40; j++)
      {
         int sx, sy, hits = 0;
         double d = (i + 0.5) * (i + 0.5) + (j + 0.5) * (j + 0.5);
         double x0 = j + 0.5, y0 = i + 0.5;
         int first, second;
         unsigned c;
         if (d < 169 || d > 1681)
            continue;
         first = mui_icon_tooth_region(x0, y0);
         second = mui_icon_tooth_region(fabs(x0 * 0.5 - y0 * 0.866025403784),
                                        x0 * 0.866025403784 + y0 * 0.5);
         if (d > 961 && first < 0 && second < 0)
            continue;
         if (d > 225 && (d < 841 || first == 1 || second == 1))
            hits = 64;
         else
            for (sy = 0; sy < 8; sy++)
               for (sx = 0; sx < 8; sx++)
               {
                  double x = j + (sx + 0.5) / 8, y = i + (sy + 0.5) / 8;
                  double r = x * x + y * y;
                  if (r >= 196 &&
                      (r <= 900 || mui_icon_gear_tooth(x, y) ||
                       mui_icon_gear_tooth(fabs(x * 0.5 - y * 0.866025403784),
                                           x * 0.866025403784 + y * 0.5)))
                     hits++;
               }
         c = MUI_WHITE((hits * 255L + 32) / 64);
         out[(95 - i) * 192 + 95 - j] = out[(95 - i) * 192 + 96 + j] =
               out[(96 + i) * 192 + 95 - j] = out[(96 + i) * 192 + 96 + j] = c;
      }
}

/* Left half of the silhouette, with the eye as a second contour.
 * Each vertex trims the adjacent segments for a quadratic fillet. */
struct mui_icon_logo_pt
{
   double x, y;
};

static MUI_ICON_ATTR void mui_icon_logo_cross(double *edges, int *count, double h,
                                struct mui_icon_logo_pt a, struct mui_icon_logo_pt b)
{
   if ((a.y > h) != (b.y > h))
   {
      double x = a.x + (h - a.y) * (b.x - a.x) / (b.y - a.y);
      int i = (*count)++;
      while (i && edges[i - 1] > x)
      {
         edges[i] = edges[i - 1];
         i--;
      }
      edges[i] = x;
   }
}

static MUI_ICON_ATTR void mui_icon_logo_shape(uint32_t *out)
{
   static const int path[][3] = {
         {96, 68, 0},  {85, 68, 2},  {75, 56, 2},  {66, 56, 3},  {76, 68, 2},
         {53, 68, 3},  {48, 87, 2},  {32, 87, 2},  {37, 68, 3},  {28, 68, 3},
         {23, 87, 0},  {20, 103, 3}, {44, 103, 2}, {41, 115, 3}, {65, 115, 2},
         {49, 134, 3}, {62, 134, 2}, {78, 115, 2}, {96, 115, 0}, {62, 77, 2},
         {78, 77, 2},  {78, 94, 2},  {62, 94, 2}};
   struct mui_icon_logo_pt start[23], end[23];
   int i, j, x, y, k;
   for (i = 0; i < 23; i++)
      for (j = 0; j < 2; j++)
      {
         int n = j ? (i == 18   ? 0
                      : i == 22 ? 19
                                : i + 1)
                   : (i == 0    ? 18
                      : i == 19 ? 22
                                : i - 1);
         double dx = path[n][0] - path[i][0], dy = path[n][1] - path[i][1];
         double s = path[i][2] / sqrt(dx * dx + dy * dy);
         struct mui_icon_logo_pt *p = j ? end + i : start + i;
         p->x = path[i][0] + s * dx;
         p->y = path[i][1] + s * dy;
      }
   for (y = 56; y < 134; y++)
   {
      double area[96] = {0};
      for (k = 0; k < 8; k++)
      {
         double h = y + (k + .5) / 8, edges[46];
         int count = 0;
         for (i = 0; i < 23; i++)
         {
            struct mui_icon_logo_pt a = start[i];
            int next = i == 18 ? 0 : i == 22 ? 19 : i + 1;
            mui_icon_logo_cross(edges, &count, h, end[i], start[next]);
            if (h < path[i][1] - path[i][2] || h > path[i][1] + path[i][2])
               continue;
            for (j = 1; j <= 6; j++)
            {
               double t = j / 6.0, u = 1 - t;
               struct mui_icon_logo_pt b;
               b.x = u * u * start[i].x + 2 * u * t * path[i][0] + t * t * end[i].x;
               b.y = u * u * start[i].y + 2 * u * t * path[i][1] + t * t * end[i].y;
               mui_icon_logo_cross(edges, &count, h, a, b);
               a = b;
            }
         }
         for (i = 0; i < count; i += 2)
            for (x = (int)edges[i]; x < 96 && x < edges[i + 1]; x++)
               area[x] += (edges[i + 1] < x + 1 ? edges[i + 1] : x + 1) -
                          (edges[i] > x ? edges[i] : x);
      }
      for (x = 20; x < 96; x++)
         out[y * 192 + x] = out[y * 192 + 191 - x] =
               MUI_ICON_CLEAR | ((255u - (unsigned)(area[x] * 255 / 8 + .5)) << 24);
   }
}

static MUI_ICON_ATTR void mui_icon_cores_icon(uint32_t *out)
{
   int y, x;
   mui_icon_clear(out, MUI_ICON_SIDE * MUI_ICON_SIDE);
   for (y = 12; y < 96; y++)
   {
      int mui_icon_edge = 12;
      if (y < 36)
      {
         int dy = 71 - 2 * y;
         for (x = 12; x < 36; x++)
         {
            int dx = 71 - 2 * x;
            int d = dx * dx + dy * dy;
            unsigned c;
            if (d <= 47 * 47)
               break;
            if (d >= 49 * 49)
               continue;
            c = MUI_ICON_CLEAR |
                ((unsigned)((49 - sqrt((double)d)) * 127.5 + .5) << 24);
            out[y * 192 + x] = out[y * 192 + 191 - x] = c;
            out[(191 - y) * 192 + x] = out[(191 - y) * 192 + 191 - x] = c;
         }
         mui_icon_edge = x;
      }
      mui_icon_band(out, y, mui_icon_edge, 192 - mui_icon_edge, MUI_ICON_SOLID);
      mui_icon_band(out, 191 - y, mui_icon_edge, 192 - mui_icon_edge, MUI_ICON_SOLID);
   }
   mui_icon_logo_shape(out);
}

#undef MUI_ICON_CLEAR
#undef MUI_ICON_BOX
#undef MUI_ICON_SIDE
#undef MUI_ICON_SOLID
#undef MUI_WHITE

static MUI_ICON_ATTR unsigned mui_icon_size(unsigned i)
{
   switch (i)
   {
      case MUI_TEXTURE_BLUETOOTH:
      case MUI_TEXTURE_RECORDING:
#if defined(HAVE_ONLINE_UPDATER) || defined(HAVE_CHEEVOS)
      case MUI_TEXTURE_EXPERIMENTAL:
#endif
#if HAVE_CLOUDSYNC
      case MUI_TEXTURE_CLOUD:
#endif
#ifdef HAVE_CHEEVOS
      case MUI_TEXTURE_PODIUM:
#endif
      case MUI_TEXTURE_SORT:
      case MUI_TEXTURE_LOCATION:
      case MUI_TEXTURE_QUALITY:
      case MUI_TEXTURE_CAMERA:
#ifdef HAVE_TRANSLATE
      case MUI_TEXTURE_AI_SERVICE:
#endif
#ifdef HAVE_NETWORKING
      case MUI_TEXTURE_SERVER:
      case MUI_TEXTURE_NETWORK:
#endif
#ifdef HAVE_OVERLAY
      case MUI_TEXTURE_TOUCH_TWO:
      case MUI_TEXTURE_TOUCH_THREE:
      case MUI_TEXTURE_TOUCH_FOUR:
      case MUI_TEXTURE_LIGHTGUN:
#endif
      case MUI_TEXTURE_KEYBOARD:
      case MUI_TEXTURE_MOUSE:
      case MUI_TEXTURE_DPAD:
      case MUI_TEXTURE_PULSE:
      case MUI_TEXTURE_AXIS_THRESHOLD:
      case MUI_TEXTURE_TRIGGER_RANGE:
      case MUI_TEXTURE_TRIGGER_ZONE:
      case MUI_TEXTURE_ANTI_ZONE:
      case MUI_TEXTURE_SENSITIVITY:
      case MUI_TEXTURE_OUTER_ZONE:
      case MUI_TEXTURE_RESPONSE_CURVE:
      case MUI_TEXTURE_TAP:
      case MUI_TEXTURE_SWAP:
      case MUI_TEXTURE_LEFT_STICK:
      case MUI_TEXTURE_RIGHT_STICK:
      case MUI_TEXTURE_HEADPHONES:
      case MUI_TEXTURE_MIDI_INPUT:
      case MUI_TEXTURE_MIDI_OUTPUT:
#ifdef HAVE_AUDIOMIXER
      case MUI_TEXTURE_STOP:
      case MUI_TEXTURE_PLAY_NEXT:
#endif
      case MUI_TEXTURE_PRIORITY:
      case MUI_TEXTURE_WAVEFORM:
      case MUI_TEXTURE_MUTE:
      case MUI_TEXTURE_MIXER_MUTE:
      case MUI_TEXTURE_REWIND:
      case MUI_TEXTURE_SLOW_MOTION:
      case MUI_TEXTURE_REWIND_MUTE:
      case MUI_TEXTURE_FAST_FORWARD_MUTE:
      case MUI_TEXTURE_SPEAKER:
      case MUI_TEXTURE_MICROPHONE:
      case MUI_TEXTURE_MIXER:
      case MUI_TEXTURE_BRIGHTNESS:
      case MUI_TEXTURE_OPACITY:
      case MUI_TEXTURE_AXIS_X:
      case MUI_TEXTURE_AXIS_Y:
      case MUI_TEXTURE_MONITOR:
      case MUI_TEXTURE_SCALING:
      case MUI_TEXTURE_GAME_SCREENS:
      case MUI_TEXTURE_STEREO:
      case MUI_TEXTURE_PAUSE:
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
      case MUI_TEXTURE_PASSPHRASE:
#endif
      case MUI_TEXTURE_LOCK:
      case MUI_TEXTURE_FONT:
      case MUI_TEXTURE_SCALE:
      case MUI_TEXTURE_APPEARANCE:
      case MUI_TEXTURE_VISIBILITY:
      case MUI_TEXTURE_USER_INTERFACE:
      case MUI_TEXTURE_ONSCREEN_DISPLAY:
      case MUI_TEXTURE_ONSCREEN_NOTIFICATIONS:
      case MUI_TEXTURE_ONSCREEN_OVERLAY:
      case MUI_TEXTURE_DIRECTORY:
      case MUI_TEXTURE_DRIVERS:
      case MUI_TEXTURE_LATENCY:
      case MUI_TEXTURE_LOGGING:
      case MUI_TEXTURE_POWER_MANAGEMENT:
#ifdef HAVE_CHEEVOS
      case MUI_TEXTURE_ACHIEVEMENTS:
#endif
      case MUI_TEXTURE_ACCESSIBILITY:
      case MUI_TEXTURE_USER:
      case MUI_TEXTURE_FAST_FORWARD:
         return 64;
      case MUI_TEXTURE_POINTER:
         return MENU_POINTER_SIZE;
      case MUI_TEXTURE_SWITCH_ON:
      case MUI_TEXTURE_SWITCH_OFF:
      case MUI_TEXTURE_SWITCH_BG:
      case MUI_TEXTURE_BATTERY_CRITICAL:
      case MUI_TEXTURE_BATTERY_20:
      case MUI_TEXTURE_BATTERY_30:
      case MUI_TEXTURE_BATTERY_50:
      case MUI_TEXTURE_BATTERY_60:
      case MUI_TEXTURE_BATTERY_80:
      case MUI_TEXTURE_BATTERY_90:
      case MUI_TEXTURE_BATTERY_100:
      case MUI_TEXTURE_BATTERY_CHARGING:
         return 96;
      case MUI_TEXTURE_KEY:
      case MUI_TEXTURE_KEY_HOVER:
         return 256;

      default:
         return 192;
   }
}

static MUI_ICON_ATTR void mui_icon_category_clear(uint32_t *pixels)
{
   mui_icon_clear(pixels, 64 * 64);
}

/* Draw a six-pixel frame on a cleared 64x64 category mask. */
static MUI_ICON_ATTR void mui_icon_category_frame(uint32_t *pixels,
      int left, int top, int width, int height)
{
   int y;
   for (y = 0; y < height; y++)
   {
      uint32_t *row = pixels + (top + y) * 64 + left;
      if (y < 6 || y >= height - 6)
         memset(row, 0xff, width * sizeof(*row));
      else
      {
         memset(row, 0xff, 6 * sizeof(*row));
         memset(row + width - 6, 0xff, 6 * sizeof(*row));
      }
   }
}

/* Draw a centred half ellipse. Radii are in quarter pixels.
 * A vertical weight of two flattens the shoulders of the user icon. */
static MUI_ICON_ATTR void mui_icon_category_arc(uint32_t *pixels,
      int centre, int direction, int radius, int weight)
{
   int x, y;
   int radius2 = radius * radius;
   int extent = (radius + 3) / 4;
   for (y = 0; y * 4 < radius; y++)
   {
      int dy = 4 * y + 1;
      uint32_t *row = pixels + (direction > 0 ? centre + y : centre - 1 - y) * 64;
      if (weight * dy * dy >= radius2)
         break;
      /* Each row is no wider than the last. Sample the edge until
       * the farthest sample is inside, then fill the solid centre. */
      for (x = extent - 1; x >= 0; x--)
      {
         int dx = 4 * x + 1;
         int near2 = dx * dx + weight * dy * dy;
         int step_x = 4 * (dx + 1);
         int step_y = 4 * (dy + 1) * weight;
         unsigned coverage;
         if (near2 >= radius2)
         {
            extent = x;
            continue;
         }
         if (near2 + step_x + step_y < radius2)
         {
            memset(row + 31 - x, 0xff, 2 * (x + 1) * sizeof(*row));
            break;
         }
         coverage = 1 + (near2 + step_x < radius2) + (near2 + step_y < radius2);
         row[31 - x] = row[32 + x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
      }
   }
}

/* Right-hand mute mark shared by speaker, mixer and transport icons. */
static MUI_ICON_ATTR void mui_icon_mute_mark(uint32_t *pixels)
{
   int x, y;
   for (y = 0; y < 12; y++)
      for (x = MAX(0, y - 4); x <= MIN(11, y + 4); x++)
      {
         uint32_t color = abs(x - y) == 4 ? 0x7fffffffu : 0xffffffffu;
         pixels[(31 - y) * 64 + 48 - x] = pixels[(31 - y) * 64 + 49 + x] =
               pixels[(32 + y) * 64 + 48 - x] = pixels[(32 + y) * 64 + 49 + x] = color;
      }
}

/* Four coverage samples per pixel, written directly to the upload mask.
 * Coordinates are quarter pixels relative to the centre of the icon. */
static MUI_ICON_ATTR void mui_icon_category(uint32_t *pixels, unsigned id)
{
   int x, y;
   enum { inset = 4, limit = 64 - inset };

   if (id == MUI_TEXTURE_DRIVERS)
   {
      /* The chip is symmetric on both axes. Its package and die are
       * pixel aligned. Only the edges of the three pins per side have half
       * coverage, giving alpha 127 with four samples per pixel. */
      for (y = 0; y < 32; y++)
         for (x = 0; x < 32; x++)
         {
            int outer = MAX(x, y);
            int inner = x + y - outer;
            uint32_t color = 0x00ffffffu;
            if (outer < 8 || (outer >= 13 && outer < 19))
               color = 0xffffffffu;
            else if (outer >= 19 && outer < 26)
            {
               if (inner < 2 || (inner >= 9 && inner < 13))
                  color = 0xffffffffu;
               else if (inner == 2 || inner == 8 || inner == 13)
                  color = 0x7fffffffu;
            }
            pixels[(31 - y) * 64 + 31 - x] =
                  pixels[(31 - y) * 64 + 32 + x] = color;
            pixels[(32 + y) * 64 + 31 - x] =
                  pixels[(32 + y) * 64 + 32 + x] = color;

         }
      return;
   }

#ifdef HAVE_TRANSLATE
   if (id == MUI_TEXTURE_AI_SERVICE)
   {
      /* Mirror the bubble and waveform around y = 28. Each diagonal
       * edge covers one sample and each half-pixel bar edge covers two. */
      for (x = 0; x < 9 * 64; x++)
         pixels[x] = 0x00ffffffu;
      for (x = 47 * 64; x < 64 * 64; x++)
         pixels[x] = 0x00ffffffu;
      for (y = 9; y < 28; y++)
      {
         uint32_t *row = pixels + y * 64;
         int start = 6 + MAX(0, 12 - y);
         for (x = 0; x < start; x++)
            row[x] = row[63 - x] = 0x00ffffffu;
         memset(row + start, 0xff, (64 - 2 * start) * sizeof(*row));
         if (start > 6)
            row[start - 1] = row[64 - start] = 0x3fffffffu;
         if (y >= 16)
         {
            row[29] = row[34] = 0x7fffffffu;
            for (x = 30; x < 34; x++)
               row[x] = 0x00ffffffu;
         }
         if (y >= 20)
            for (x = 21; x < 26; x++)
               row[x] = row[63 - x] = 0x00ffffffu;
         if (y >= 24)
         {
            row[12] = row[17] = row[46] = row[51] = 0x7fffffffu;
            for (x = 13; x < 17; x++)
               row[x] = row[63 - x] = 0x00ffffffu;
         }
         memcpy(pixels + (55 - y) * 64, row, 64 * sizeof(*row));
      }
      /* The tail narrows by one pixel per row. */
      for (y = 47; y <= 58; y++)
      {
         uint32_t *row = pixels + y * 64;
         memset(row + 12, 0xff, (58 - y) * sizeof(*row));
         row[70 - y] = 0x3fffffffu;
      }
      return;
   }
#endif

   /* The terminal has square corners. The other frames have
    * three diagonal pixels per corner with one covered sample each. */
   if (id == MUI_TEXTURE_USER_INTERFACE || id == MUI_TEXTURE_ONSCREEN_DISPLAY
         || id == MUI_TEXTURE_ONSCREEN_OVERLAY || id == MUI_TEXTURE_LOGGING)
   {
      bool window = id == MUI_TEXTURE_USER_INTERFACE;
      bool terminal = id == MUI_TEXTURE_LOGGING;
      int side = (window || terminal) ? 5 : 4;
      int top = window ? 9 : 11;
      int header = window ? 21 : (terminal ? 18 : 16);
      mui_icon_category_clear(pixels);
      for (y = top; y < 64 - top; y++)
      {
         uint32_t *row = pixels + y * 64;
         int cut = top + 3 - MIN(y, 63 - y);
         if (!terminal && cut > 0)
         {
            int start = side + cut;
            row[start - 1] = row[64 - start] = 0x3fffffffu;
            memset(row + start, 0xff, (64 - 2 * start) * sizeof(*row));
         }
         else if (y < header || y >= 64 - top - 5)
            memset(row + side, 0xff, (64 - 2 * side) * sizeof(*row));
         else
         {
            memset(row + side, 0xff, 5 * sizeof(*row));
            memset(row + 64 - side - 5, 0xff, 5 * sizeof(*row));
            if (window)
               memset(row + 20, 0xff, 5 * sizeof(*row));
            else if (id == MUI_TEXTURE_ONSCREEN_DISPLAY && y >= 34 && y < 43)
               memset(row + 14, 0xff, 36 * sizeof(*row));
         }
      }
      if (terminal)
      {
         /* Each prompt row has six opaque pixels and one quarter-
          * covered pixel at each end. Mirror it across the centre. */
         for (y = 23; y < 41; y++)
         {
            uint32_t *prompt = pixels + y * 64 + MIN(y, 63 - y) - 8;
            prompt[0] = prompt[7] = 0x3fffffffu;
            memset(prompt + 1, 0xff, 6 * sizeof(*prompt));
         }
         for (y = 37; y < 42; y++)
            memset(pixels + y * 64 + 33, 0xff, 15 * sizeof(*pixels));
      }
      if (id == MUI_TEXTURE_ONSCREEN_OVERLAY)
      {
         /* Each arm is five pixels wide, with half-covered edges
          * and three-quarter coverage where the arms meet. */
         for (y = 0; y < 8; y++)
            for (x = 0; x < 8; x++)
            {
               uint32_t *top = pixels + (33 - y) * 64 + 21;
               uint32_t *bottom = pixels + (34 + y) * 64 + 21;
               uint32_t color = 0xffffffffu;
               if (x >= 2 && y >= 2)
               {
                  if (x > 2 && y > 2)
                     break;
                  color = x == y ? 0xbfffffffu : 0x7fffffffu;
               }
               top[-1 - x] = top[x] = bottom[-1 - x] = bottom[x] = color;
            }

         /* Both round buttons use the same coverage. */
         for (y = -4; y < 4; y++)
            for (x = -4; x < 4; x++)
            {
               unsigned coverage = 0;
               int sx, sy;
               for (sy = 1; sy < 4; sy += 2)
                  for (sx = 1; sx < 4; sx += 2)
                  {
                     int dx = 4 * x + sx;
                     int dy = 4 * y + sy;
                     coverage += dx * dx + dy * dy < 16 * 16;
                  }
               pixels[(38 + y) * 64 + 39 + x] = pixels[(30 + y) * 64 + 47 + x] =
                     0x00ffffffu | ((coverage * 255 / 4) << 24);
            }
      }
      return;
   }

#ifdef HAVE_OVERLAY
   /* Stamp the same antialiased fingertip at each contact point. */
   if (id == MUI_TEXTURE_TOUCH_TWO || id == MUI_TEXTURE_TOUCH_THREE
         || id == MUI_TEXTURE_TOUCH_FOUR)
   {
      int top = id == MUI_TEXTURE_TOUCH_TWO ? 32 : 19;
      mui_icon_category_clear(pixels);

      /* Compute a single quadrant, then mirror each completed row. */
      for (y = 0; y < 9; y++)
      {
         uint32_t *row = pixels + (top + y) * 64 + 10;
         int dy = 2 * y + 1;
         for (x = 0; x < 9; x++)
         {
            int dx = 2 * x + 1;
            int r2 = dx * dx + dy * dy;
            row[8 - x] = row[9 + x] = r2 < 16 * 16 ? 0xffffffffu :
                  (r2 < 18 * 18 ? 0x7fffffffu : 0x00ffffffu);
         }
         memmove(row + 26, row, 18 * sizeof(*row));
         memcpy(pixels + (top - 1 - y) * 64 + 10, row, 44 * sizeof(*row));
         if (id == MUI_TEXTURE_TOUCH_THREE)
         {
            memcpy(pixels + (45 + y) * 64 + 23, row, 18 * sizeof(*row));
            memcpy(pixels + (44 - y) * 64 + 23, row, 18 * sizeof(*row));
         }
      }
      if (id == MUI_TEXTURE_TOUCH_FOUR)
         memmove(pixels + 36 * 64, pixels + 10 * 64, 18 * 64 * sizeof(*pixels));
      return;
   }

#endif

   /* The sticks pair a disc with a ring. Opacity uses one half of
    * each. Both coverages come from the same quadrant samples. */
   if (id == MUI_TEXTURE_LEFT_STICK || id == MUI_TEXTURE_RIGHT_STICK
         || id == MUI_TEXTURE_OPACITY)
   {
      bool opacity = id == MUI_TEXTURE_OPACITY;
      int radius = opacity ? 24 : 12;
      int outer = opacity ? 96 * 96 : 48 * 48;
      int inner = opacity ? 74 * 74 : 30 * 30;
      int active = opacity ? 32 : (id == MUI_TEXTURE_LEFT_STICK ? 18 : 46);
      int inactive = 64 - active;
      mui_icon_category_clear(pixels);
      for (y = 0; y < radius; y++)
      {
         uint32_t *row = pixels + (32 + y) * 64;
         for (x = 0; x < radius; x++)
         {
            int dx = 4 * x + 1;
            int dy = 4 * y + 1;
            int near2 = dx * dx + dy * dy;
            int edge = near2 < inner ? inner : outer;
            unsigned coverage = 4;
            unsigned disc, ring;
            if (near2 >= outer)
               break;
            /* Only one circle can cross a pixel. Test the intermediate
             * samples when the farthest one lies outside that circle. */
            if (near2 + 4 * (dx + dy + 2) >= edge)
               coverage = 1 + (near2 + 4 * (dx + 1) < edge)
                     + (near2 + 4 * (dy + 1) < edge);
            disc = edge == inner ? 4 : coverage;
            ring = edge == inner ? 4 - coverage : coverage;
            row[active - 1 - x] =
                  0x00ffffffu | ((disc * 255 / 4) << 24);
            row[inactive + x] =
                  0x00ffffffu | ((ring * 255 / 4) << 24);
            if (!opacity)
            {
               row[active + x] = row[active - 1 - x];
               row[inactive - 1 - x] = row[inactive + x];
            }
         }
         memcpy(pixels + (31 - y) * 64, row, 64 * sizeof(*row));
      }
      return;
   }

   if (id == MUI_TEXTURE_USER || id == MUI_TEXTURE_ACCESSIBILITY)
   {
      bool user = id == MUI_TEXTURE_USER;
      int centre = user ? 20 : 11;
      int radius = user ? 40 : 24;
      mui_icon_category_clear(pixels);
      mui_icon_category_arc(pixels, centre, -1, radius, 1);
      mui_icon_category_arc(pixels, centre, 1, radius, 1);
      if (user)
      {
         mui_icon_category_arc(pixels, 54, -1, 96, 2);
         return;
      }

      /* Legs advance half a pixel per row. The two edge pixels
       * alternate between one and three covered samples. */
      for (y = 0; y < 22; y++)
      {
         uint32_t *row = pixels + (36 + y) * 64;
         int offset = (y + 1) / 2;
         row[31 + offset] = row[32 - offset] =
               (y & 1) ? 0xbfffffffu : 0x3fffffffu;
         row[38 + offset] = row[25 - offset] =
               (y & 1) ? 0x3fffffffu : 0xbfffffffu;
         memset(row + 32 + offset, 0xff, 6 * sizeof(*row));
         memset(row + 26 - offset, 0xff, 6 * sizeof(*row));
      }
      /* The torso overlaps the first two rows of the legs. */
      for (y = 20; y < 26; y++)
         memset(pixels + y * 64 + 7, 0xff, 50 * sizeof(*pixels));
      for (y = 26; y < 38; y++)
         memset(pixels + y * 64 + 26, 0xff, 12 * sizeof(*pixels));
      return;
   }

#ifdef HAVE_CHEEVOS
   if (id == MUI_TEXTURE_ACHIEVEMENTS)
   {
      mui_icon_category_clear(pixels);
      /* Straight cup walls and the tops of the two handles. */
      for (y = 8; y < 25; y++)
      {
         uint32_t *row = pixels + y * 64;
         int start = y >= 12 && y < 17 ? 5 : 17;
         memset(row + start, 0xff, (64 - 2 * start) * sizeof(*row));
         if (y >= 17 && y < 20)
         {
            memset(row + 5, 0xff, 5 * sizeof(*row));
            memset(row + 54, 0xff, 5 * sizeof(*row));
         }
      }

      mui_icon_category_arc(pixels, 25, 1, 60, 1);

      /* Sample the handles with the bowl where their edges overlap. */
      for (y = 20; y < 35; y++)
      {
         uint32_t *row = pixels + y * 64;
         for (x = 12; x < 27; x++)
         {
            unsigned coverage = 0;
            int sx, sy;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx;
                  int cy = 4 * (y - 25) + sy;
                  int hx = dx - 48;
                  int hy = cy + 20;
                  int handle = hx * hx + hy * hy;
                  coverage += (dx < 60 && (cy < 0 || dx * dx + cy * cy < 60 * 60))
                        || (handle >= 40 * 40 && handle < 60 * 60);
               }
            row[31 - x] = row[32 + x] =
                  0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
      }

      /* At the last bowl row the stem fills one additional sample
       * on each edge. Below it the stem has half-covered edges. */
      for (y = 39; y < 57; y++)
      {
         uint32_t *row = pixels + y * 64;
         int width = y < 48 ? 3 : (y < 52 ? 10 : 15);
         memset(row + 32 - width, 0xff, 2 * width * sizeof(*row));
         if (y < 48)
            row[28] = row[35] = y == 39 ? 0xbfffffffu : 0x7fffffffu;
      }
      return;
   }
#endif

#if defined(HAVE_ONLINE_UPDATER) || defined(HAVE_CHEEVOS)
   if (id == MUI_TEXTURE_EXPERIMENTAL)
   {
      /* Flask with a hollow neck and a solid fill below the meniscus.
       * The sloped walls widen by half a pixel per row. */
      mui_icon_category_clear(pixels);
      for (y = 5; y < 58; y++)
      {
         uint32_t *row = pixels + y * 64;
         int slope = MAX(0, y - 23);
         int outer = y < 11 ? 14 : 10 + slope / 2;
         int inner = y < 11 || y >= 41 ? 0 : 4 + slope / 2;
         if (y >= 53)
            outer = 25 - (y - 53) * (y - 53) / 4;
         memset(row + 32 - outer, 0xff, (outer - inner) * sizeof(*row));
         memset(row + 32 + inner, 0xff, (outer - inner) * sizeof(*row));
         if (y >= 23 && y < 53)
         {
            uint32_t edge = (slope & 1) ? 0xbfffffffu : 0x3fffffffu;
            row[31 - outer] = row[32 + outer] = edge;
            if (inner)
               row[31 - inner] = row[32 + inner] = edge ^ 0xff000000u;
         }
      }
      return;
   }
#endif

#if HAVE_CLOUDSYNC
   if (id == MUI_TEXTURE_CLOUD)
   {
      /* Mirror the cloud about its centre. Above the base, use the
       * union of the two circular outlines at each sample. */
      mui_icon_category_clear(pixels);
      for (y = 12; y < 52; y++)
         for (x = 0; x < 28; x++)
         {
            unsigned hits = 16;
            uint32_t color;
            if (y < 39 || x >= 15)
            {
               int dx, dy;
               int ay = y < 29 ? 28 - y : y - 29;
               int by = y < 39 ? 38 - y : y - 39;
               int bx = x < 15 ? 14 - x : x - 15;
               int head = x * x + ay * ay;
               int side = bx * bx + by * by;
               /* Sample only pixels straddling a circular boundary. */
               if (head >= 17 * 17 && side >= 13 * 13)
                  continue;
               if (head + 2 * (x + ay + 1) <= 17 * 17
                     || side + 2 * (bx + by + 1) <= 13 * 13)
               {
                  pixels[y * 64 + 31 - x] = pixels[y * 64 + 32 + x] = 0xffffffffu;
                  continue;
               }
               hits = 0;
               for (dy = 8 * y + 1; dy < 8 * (y + 1); dy += 2)
                  for (dx = 8 * x + 1; dx < 8 * (x + 1); dx += 2)
                  {
                     int a = dy - 8 * 29;
                     int b = dy - 8 * 39;
                     int c = dx - 8 * 15;
                     hits += dx * dx + a * a < 136 * 136
                           || c * c + b * b < 104 * 104;
                  }
            }
            if (!hits)
               continue;
            color = 0x00ffffffu | (((hits * 255 + 8) / 16) << 24);
            pixels[y * 64 + 31 - x] = pixels[y * 64 + 32 + x] = color;
         }
      return;
   }
#endif

#ifdef HAVE_NETWORKING
   if (id == MUI_TEXTURE_SERVER)
   {
      /* Two rack units with transparent status lights and vents. */
      mui_icon_category_clear(pixels);
      for (y = 9; y < 55; y++)
      {
         int line = (y - 9) % 26;
         uint32_t *row = pixels + y * 64;
         if (line >= 20)
            continue;
         if (line < 7 || line >= 13)
         {
            int edge = line == 0 || line == 19 ? 7 : 5;
            memset(row + edge, 0xff, (64 - 2 * edge) * sizeof(*row));
         }
         else
         {
            memset(row + 5, 0xff, 7 * sizeof(*row));
            memset(row + 18, 0xff, 16 * sizeof(*row));
            memset(row + 52, 0xff, 7 * sizeof(*row));
         }
      }
      return;
   }
#endif

#ifdef HAVE_CHEEVOS
   if (id == MUI_TEXTURE_PODIUM)
   {
      /* Second, first and third place share a baseline. */
      mui_icon_category_clear(pixels);
      for (y = 10; y < 54; y++)
      {
         uint32_t *row = pixels + y * 64;
         memset(row + 24, 0xff, 16 * sizeof(*row));
         if (y >= 24)
            memset(row + 4, 0xff, 16 * sizeof(*row));
         if (y >= 34)
            memset(row + 44, 0xff, 16 * sizeof(*row));
      }
      return;
   }
#endif

   if (id == MUI_TEXTURE_SORT)
   {
      /* Shortening rows beside a downward arrow. */
      mui_icon_category_clear(pixels);
      for (y = 10; y < 54; y++)
      {
         uint32_t *row = pixels + y * 64;
         int offset = y - 10;
         if (offset % 18 < 8)
            memset(row + 5, 0xff, (31 - 8 * (offset / 18)) * sizeof(*row));
         if (y < 41)
            memset(row + 44, 0xff, 6 * sizeof(*row));
         else
         {
            int half = 53 - y;
            memset(row + 47 - half, 0xff, 2 * half * sizeof(*row));
            row[46 - half] = row[47 + half] = 0x7fffffffu;
         }
      }
      return;
   }

   if (id == MUI_TEXTURE_LOCATION)
   {
      /* Mirror a pin about its vertical axis. The straight sides meet
       * the circular head at the tangent (16, 12) on a 20px radius. */
      mui_icon_category_clear(pixels);
      for (y = 5; y < 59; y++)
         for (x = 0; x < 20; x++)
         {
            int dx, dy;
            int y0 = y < 25 ? 24 - y : y - 25;
            int near2 = x * x + y0 * y0;
            int far2 = near2 + 2 * (x + y0 + 1);
            int line = 4 * x + 3 * (y - 25);
            unsigned hits = 16;
            uint32_t color;
            /* Reject empty pixels and sample only the outline and hole. */
            if (y < 37 ? near2 >= 400 : line >= 100)
               break;
            if (far2 <= 64)
               continue;
            if (y < 37 ? (near2 < 64 || far2 > 400) : line + 7 > 100)
            {
               hits = 0;
               for (dy = 8 * y0 + 1; dy < 8 * y0 + 8; dy += 2)
                  for (dx = 8 * x + 1; dx < 8 * x + 8; dx += 2)
                  {
                     int r2 = dx * dx + dy * dy;
                     if (y < 37 ? (r2 < 160 * 160 && r2 >= 64 * 64)
                           : 4 * dx + 3 * dy <= 800)
                        hits++;
                  }
            }
            if (!hits)
               continue;
            color = 0x00ffffffu | (((hits * 255 + 8) / 16) << 24);
            pixels[y * 64 + 31 - x] = pixels[y * 64 + 32 + x] = color;
         }
      return;
   }

   if (id == MUI_TEXTURE_QUALITY)
   {
      /* Four ascending bars on a common baseline. */
      mui_icon_category_clear(pixels);
      for (x = 0; x < 4; x++)
         for (y = 42 - x * 11; y < 55; y++)
            memset(pixels + y * 64 + 6 + x * 14, 0xff, 10 * sizeof(*pixels));
      return;
   }

   if (id == MUI_TEXTURE_CAMERA)
   {
      mui_icon_category_clear(pixels);
      /* The rounded body and lens share a centre at (32, 35). */
      for (y = 0; y < 19; y++)
      {
         uint32_t *row = pixels + (35 + y) * 64;
         for (x = 0; x < 25; x++)
         {
            unsigned coverage = 4;
            int sx, sy;
            if (x < 13 && y < 13)
            {
               coverage = 0;
               for (sy = 1; sy < 4; sy += 2)
                  for (sx = 1; sx < 4; sx += 2)
                  {
                     int dx = 4 * x + sx;
                     int dy = 4 * y + sy;
                     int r2 = dx * dx + dy * dy;
                     coverage += r2 <= 32 * 32 || r2 >= 52 * 52;
                  }
            }
            else if (x >= 21 && y >= 15)
            {
               coverage = 0;
               for (sy = 1; sy < 4; sy += 2)
                  for (sx = 1; sx < 4; sx += 2)
                  {
                     int dx = 4 * (x - 21) + sx;
                     int dy = 4 * (y - 15) + sy;
                     coverage += dx * dx + dy * dy <= 16 * 16;
                  }
            }
            row[31 - x] = row[32 + x] =
                  0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
         memcpy(pixels + (34 - y) * 64 + 7, row + 7, 50 * sizeof(*row));
      }
      /* The raised viewfinder widens by one pixel per side per row.
       * Its sloping edges include three of the four samples. */
      for (y = 10; y < 16; y++)
      {
         uint32_t *row = pixels + y * 64;
         int width = y - 2;
         memset(row + 32 - width, 0xff, 2 * width * sizeof(*row));
         row[31 - width] = row[32 + width] = 0xbfffffffu;
      }
      return;
   }

   if (id == MUI_TEXTURE_VISIBILITY)
   {
      int extent = 30;
      mui_icon_category_clear(pixels);
      /* The pupil and its transparent ring lie entirely inside the
       * eyelids. In each quadrant only the farther lid clips the eye. */
      for (y = 0; y < 18; y++)
      {
         uint32_t *row = pixels + (32 + y) * 64;
         int dy = 4 * y + 1;
         int arc = dy + 60;
         for (x = 0; x < extent; x++)
         {
            int dx = 4 * x + 1;
            int r2 = dx * dx + dy * dy;
            int step_x = 4 * (dx + 1);
            int step_y = 4 * (dy + 1);
            int radius2 = 24 * 24;
            unsigned coverage;
            if (r2 >= 46 * 46)
            {
               r2 = dx * dx + arc * arc;
               radius2 = 132 * 132;
               step_y = 4 * (arc + 1);
               if (r2 >= radius2)
               {
                  extent = x;
                  break;
               }
            }
            else if (r2 >= radius2)
               radius2 = 46 * 46;
            coverage = 1 + (r2 + step_x < radius2) + (r2 + step_y < radius2)
                  + (r2 + step_x + step_y < radius2);
            if (radius2 == 46 * 46)
               coverage = 4 - coverage;
            row[31 - x] = row[32 + x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
         memcpy(pixels + (31 - y) * 64, row, 64 * sizeof(*row));
      }
      return;
   }

   if (id == MUI_TEXTURE_POWER_MANAGEMENT)
   {
      mui_icon_category_clear(pixels);
      /* The ring is centred at (32, 34). Only the upper half has
       * a gap, so both halves share the same radius tests. */
      for (y = 0; y < 23; y++)
      {
         uint32_t *upper = pixels + (33 - y) * 64;
         uint32_t *lower = pixels + (34 + y) * 64;
         for (x = 0; x < 23; x++)
         {
            unsigned ring = 0, arc = 0;
            int sx, sy;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx;
                  int dy = 4 * y + sy;
                  int r2 = dx * dx + dy * dy;
                  if (r2 >= 64 * 64 && r2 <= 92 * 92)
                  {
                     ring++;
                     arc += 3 * dx >= 2 * dy;
                  }
               }
            if (!ring)
               continue;
            lower[31 - x] = lower[32 + x] =
                  0x00ffffffu | ((ring * 255 / 4) << 24);
            upper[31 - x] = upper[32 + x] =
                  0x00ffffffu | ((arc * 255 / 4) << 24);
         }
      }
      /* The vertical stroke has half-covered edges. */
      for (y = 6; y < 33; y++)
      {
         uint32_t *row = pixels + y * 64;
         row[28] = row[35] = 0x7fffffffu;
         memset(row + 29, 0xff, 6 * sizeof(*row));
      }
      return;
   }

   if (id == MUI_TEXTURE_ONSCREEN_NOTIFICATIONS)
   {
      mui_icon_category_clear(pixels);
      mui_icon_category_arc(pixels, 27, -1, 68, 1);
      mui_icon_category_arc(pixels, 52, 1, 26, 1);
      /* Top tab, straight sides and flared lip. Each diagonal
       * edge of the lip covers one of the four samples. */
      for (y = 6; y < 13; y++)
         memset(pixels + y * 64 + 28, 0xff, 8 * sizeof(*pixels));
      for (y = 27; y < 48; y++)
      {
         uint32_t *row = pixels + y * 64;
         int width = 17 + MIN(6, MAX(0, y - 40));
         memset(row + 32 - width, 0xff, 2 * width * sizeof(*row));
         if (y >= 40 && y < 46)
            row[31 - width] = row[32 + width] = 0x3fffffffu;
      }
      return;
   }

   if (id == MUI_TEXTURE_LATENCY)
   {
      mui_icon_category_clear(pixels);
      /* The crown has half-pixel edges and quarter-covered corners. */
      for (y = 5; y <= 10; y++)
      {
         uint32_t *row = pixels + y * 64;
         row[23] = row[40] = y == 10 ? 0x3fffffffu : 0x7fffffffu;
         for (x = 24; x < 40; x++)
            row[x] = y == 10 ? 0x7fffffffu : 0xffffffffu;
      }

      /* Mirror the dial about (32, 36). Only the upper right quadrant
       * adds the button and the part of the hand outside the pivot. */
      for (y = 0; y < 22; y++)
         for (x = 0; x <= y; x++)
         {
            unsigned dial = 0, detail = 0;
            int sx, sy;
            uint32_t face, hand;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx;
                  int dy = 4 * y + sy;
                  int r2 = dx * dx + dy * dy;
                  if ((r2 >= 64 * 64 && r2 < 88 * 88) || r2 < 15 * 15)
                     dial++;
                  else if ((abs(dx - dy) < 22 && dx + dy >= 112 && dx + dy < 150)
                        || (abs(dx - dy) < 15 && dx + dy < 70))
                     detail++;
               }
            if (!dial && !detail)
               continue;
            face = 0x00ffffffu | ((dial * 255 / 4) << 24);
            hand = 0x00ffffffu | (((dial + detail) * 255 / 4) << 24);
            pixels[(35 - y) * 64 + 31 - x] =
                  pixels[(36 + y) * 64 + 31 - x] =
                  pixels[(36 + y) * 64 + 32 + x] = face;
            pixels[(35 - y) * 64 + 32 + x] = hand;

            /* The hand and button also reflect across the diagonal. */
            if (x != y)
            {
               pixels[(35 - x) * 64 + 31 - y] =
                     pixels[(36 + x) * 64 + 31 - y] =
                     pixels[(36 + x) * 64 + 32 + y] = face;
               pixels[(35 - x) * 64 + 32 + y] = hand;
            }
         }
      return;
   }

   if (id == MUI_TEXTURE_APPEARANCE)
   {
      mui_icon_category_clear(pixels);
      mui_icon_category_arc(pixels, 32, -1, 100, 1);
      mui_icon_category_arc(pixels, 32, 1, 100, 1);

      /* The four identical wells lie entirely inside the disc. */
      for (y = -4; y < 4; y++)
         for (x = -4; x < 4; x++)
         {
            int offset = y * 64 + x;
            unsigned coverage = 0;
            int sx, sy;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx;
                  int dy = 4 * y + sy;
                  coverage += dx * dx + dy * dy >= 16 * 16;
               }
            pixels[18 * 64 + 25 + offset] = pixels[18 * 64 + 39 + offset] =
                  pixels[32 * 64 + 16 + offset] = pixels[32 * 64 + 48 + offset] =
                  0x00ffffffu | ((coverage * 255 / 4) << 24);
         }

      /* Only the thumb notch overlaps the rim. Sample both boundaries
       * together inside the notch's bounding box. */
      for (y = 8; y < 25; y++)
         for (x = 3; x < 25; x++)
         {
            unsigned coverage = 0;
            int sx, sy;
            if (pixels[(32 + y) * 64 + 32 + x] == 0x00ffffffu)
               break;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx;
                  int dy = 4 * y + sy;
                  coverage += dx * dx + dy * dy < 100 * 100
                        && (dx - 56) * (dx - 56) + (dy - 76) * (dy - 76) >= 44 * 44;
               }
            pixels[(32 + y) * 64 + 32 + x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
      return;
   }

   if (id == MUI_TEXTURE_DPAD)
   {
      mui_icon_category_clear(pixels);
      for (y = 6; y < 58; y++)
      {
         int inset = (y >= 22 && y < 42) ? 6 : 22;
         memset(pixels + y * 64 + inset, 0xff, (64 - 2 * inset) * sizeof(*pixels));
      }
      /* Cut a directional notch in each arm. */
      for (y = 0; y < 6; y++)
         for (x = 31 - y; x <= 32 + y; x++)
         {
            pixels[(10 + y) * 64 + x] = pixels[(53 - y) * 64 + x] = 0;
            pixels[x * 64 + 10 + y] = pixels[x * 64 + 53 - y] = 0;
         }
      return;
   }

   if (id == MUI_TEXTURE_PULSE)
   {
      mui_icon_category_clear(pixels);
      for (y = 12; y < 20; y++)
         memset(pixels + y * 64 + 16, 0xff, 32 * sizeof(*pixels));
      for (; y < 52; y++)
      {
         uint32_t *row = pixels + y * 64;
         int left = y < 44 ? 16 : 4;
         memset(row + left, 0xff, (24 - left) * sizeof(*row));
         memset(row + 40, 0xff, (24 - left) * sizeof(*row));
      }
      return;
   }

   if (id == MUI_TEXTURE_AXIS_THRESHOLD)
   {
      /* Low and high states meet at the activation point. */
      mui_icon_category_clear(pixels);
      for (y = 12; y < 52; y++)
      {
         int left = y >= 44 ? 5 : 28;
         int end  = y < 20 ? 59 : 36;
         memset(pixels + y * 64 + left, 0xff, (end - left) * sizeof(*pixels));
      }
      return;
   }

   if (id == MUI_TEXTURE_TRIGGER_RANGE || id == MUI_TEXTURE_TRIGGER_ZONE)
   {
      /* A shoulder button above the travel arrow. The deadzone
       * version stops early at a separate threshold line. */
      static const uint8_t inset[] = { 17, 13, 10, 8, 6, 5, 4, 3, 2, 1, 1 };
      int head = id == MUI_TEXTURE_TRIGGER_RANGE ? 43 : 33;
      mui_icon_category_clear(pixels);
      for (y = 0; y < 15; y++)
      {
         int left = 7 + (y < 11 ? inset[y] : 0);
         uint32_t *row = pixels + (6 + y) * 64;
         memset(row + left, 0xff, (64 - 2 * left) * sizeof(*row));
         row[left - 1] = row[64 - left] = 0x7fffffffu;
      }
      for (y = 25; y < head; y++)
         memset(pixels + y * 64 + 28, 0xff, 8 * sizeof(*pixels));
      for (y = 0; y < 15; y++)
      {
         uint32_t *row = pixels + (head + y) * 64;
         memset(row + 17 + y, 0xff, (30 - 2 * y) * sizeof(*row));
         row[17 + y] = row[46 - y] = 0x7fffffffu;
      }
      if (id == MUI_TEXTURE_TRIGGER_ZONE)
         for (y = 52; y < 59; y++)
            memset(pixels + y * 64 + 10, 0xff, 44 * sizeof(*pixels));
      return;
   }

   /* Sample one octant for the circular masks and the curve plot. */
   if (id == MUI_TEXTURE_TAP || id == MUI_TEXTURE_RECORDING
         || id == MUI_TEXTURE_ANTI_ZONE || id == MUI_TEXTURE_SENSITIVITY
         || id == MUI_TEXTURE_OUTER_ZONE || id == MUI_TEXTURE_RESPONSE_CURVE)
   {
      bool curve = id == MUI_TEXTURE_RESPONSE_CURVE;
      int disc, inner, outer, radius;
      int lower_extent = id == MUI_TEXTURE_SENSITIVITY ? 12 : 32;
      switch (id)
      {
         case MUI_TEXTURE_RESPONSE_CURVE:
            disc = 0;
            inner = 132 * 132;
            radius = 40;
            break;
         case MUI_TEXTURE_ANTI_ZONE:
            disc = 0;
            inner = 20 * 20;
            radius = 11;
            break;
         case MUI_TEXTURE_SENSITIVITY:
            disc = 26 * 26;
            inner = 80 * 80;
            radius = 27;
            break;
         case MUI_TEXTURE_OUTER_ZONE:
            disc = 20 * 20;
            inner = 60 * 60;
            radius = 25;
            break;
         case MUI_TEXTURE_TAP:
            disc = 38 * 38;
            inner = 68 * 68;
            radius = 22;
            break;
         default: /* Recording */
            disc = 48 * 48;
            inner = 76 * 76;
            radius = 25;
            break;
      }
      outer = 16 * radius * radius;
      mui_icon_category_clear(pixels);
      if (curve)
      {
         for (y = 6; y < 52; y++)
            memset(pixels + y * 64 + 6, 0xff, 6 * sizeof(*pixels));
         for (; y < 58; y++)
            memset(pixels + y * 64 + 6, 0xff, 52 * sizeof(*pixels));
      }
      for (y = 0; y < radius; y++)
         for (x = 0; x <= y; x++)
         {
            int dx = 4 * x + 1;
            int dy = 4 * y + 1;
            int near2 = dx * dx + dy * dy;
            int far2 = near2 + 4 * (dx + dy + 2);
            int edge;
            unsigned coverage = 4;
            uint32_t color;
            if (near2 >= outer)
               break;

            /* A pixel can cross at most one boundary. If the nearest
             * and farthest samples straddle it, test the other two. */
            edge = near2 < disc ? disc : (near2 < inner ? inner : outer);
            if (far2 >= edge)
               coverage = 1 + (near2 + 4 * (dx + 1) < edge)
                     + (near2 + 4 * (dy + 1) < edge);
            if (edge == inner)
            {
               if (coverage == 4)
                  continue;
               coverage = 4 - coverage;
            }
            color = 0x00ffffffu | ((coverage * 255 / 4) << 24);
            if (curve)
            {
               /* Reflect only along the diagonal inside the axes. */
               pixels[(6 + y) * 64 + 18 + x] =
                     pixels[(6 + x) * 64 + 18 + y] = color;
               continue;
            }
            pixels[(31 - y) * 64 + 31 - x] =
                  pixels[(31 - y) * 64 + 32 + x] = color;
            if (y < lower_extent)
               pixels[(32 + y) * 64 + 31 - x] =
                     pixels[(32 + y) * 64 + 32 + x] = color;
            if (x == y)
               continue;
            pixels[(31 - x) * 64 + 31 - y] =
                  pixels[(31 - x) * 64 + 32 + y] = color;
            if (x < lower_extent)
               pixels[(32 + x) * 64 + 31 - y] =
                     pixels[(32 + x) * 64 + 32 + y] = color;
         }
      if (id == MUI_TEXTURE_ANTI_ZONE)
      {
         /* Outward chevrons show the jump past the centre. */
         for (y = 0; y < 12; y++)
            for (x = 0; x < 8; x++)
            {
               int offset = 29 - y - x;
               uint32_t ink = x == 0 || x == 7 ? 0x7fffffffu : 0xffffffffu;
               pixels[(31 - y) * 64 + 31 - offset] =
                     pixels[(31 - y) * 64 + 32 + offset] =
                     pixels[(32 + y) * 64 + 31 - offset] =
                     pixels[(32 + y) * 64 + 32 + offset] = ink;
            }
      }
      else if (id == MUI_TEXTURE_SENSITIVITY)
      {
         /* Taper the needle towards the dial. */
         for (y = 3; y < 13; y++)
         {
            int width = (16 - y) / 3;
            uint32_t *tip = pixels + (31 - y) * 64 + 32 + y;
            memset(tip - width, 0xff, (2 * width + 1) * sizeof(*tip));
         }
      }
      return;
   }

   if (id == MUI_TEXTURE_HEADPHONES)
   {
      mui_icon_category_clear(pixels);
      /* Mirror one quarter of the headband. Sample only its edges. */
      for (y = 0; y < 26; y++)
         for (x = 0; x < 26; x++)
         {
            int dx, dy;
            int near2 = x * x + y * y;
            int far2 = near2 + 2 * (x + y + 1);
            unsigned hits = 16;
            uint32_t color;
            if (near2 >= 26 * 26 || far2 <= 20 * 20)
               continue;
            if (near2 < 20 * 20 || far2 > 26 * 26)
            {
               hits = 0;
               for (dy = 8 * y + 1; dy < 8 * (y + 1); dy += 2)
                  for (dx = 8 * x + 1; dx < 8 * (x + 1); dx += 2)
                  {
                     int r2 = dx * dx + dy * dy;
                     hits += r2 >= 160 * 160 && r2 < 208 * 208;
                  }
            }
            color = 0x00ffffffu | (((hits * 255 + 8) / 16) << 24);
            pixels[(31 - y) * 64 + 31 - x] = pixels[(31 - y) * 64 + 32 + x] = color;
         }
      for (y = 32; y < 57; y++)
      {
         int edge = y > 52 ? y - 52 : 0;
         int width = y < 35 ? 6 : 15;
         uint32_t *row = pixels + y * 64;
         memset(row + 6 + edge, 0xff, (width - edge) * sizeof(*row));
         memset(row + 58 - width, 0xff, (width - edge) * sizeof(*row));
      }
      return;
   }

   if (id == MUI_TEXTURE_MIDI_INPUT || id == MUI_TEXTURE_MIDI_OUTPUT)
   {
      /* Keep the port fixed and reverse only the direction of the arrow. */
      mui_icon_category_clear(pixels);
      for (y = 0; y < 36; y++)
      {
         int line = id == MUI_TEXTURE_MIDI_INPUT ? 41 - y : 6 + y;
         uint32_t *row = pixels + line * 64;
         int half = y < 16 ? y : 4;
         memset(row + 32 - half, 0xff, 2 * half * sizeof(*row));
         if (y < 16)
            row[31 - half] = row[32 + half] = 0x7fffffffu;
      }
      for (y = 38; y < 57; y++)
      {
         uint32_t *row = pixels + y * 64;
         if (y >= 50)
            memset(row + 8, 0xff, 48 * sizeof(*row));
         else
         {
            memset(row + 8, 0xff, 7 * sizeof(*row));
            memset(row + 49, 0xff, 7 * sizeof(*row));
         }
      }
      return;
   }

#ifdef HAVE_AUDIOMIXER
   if (id == MUI_TEXTURE_STOP)
   {
      mui_icon_category_clear(pixels);
      for (y = 12; y < 52; y++)
         memset(pixels + y * 64 + 12, 0xff, 40 * sizeof(*pixels));
      return;
   }

   if (id == MUI_TEXTURE_PLAY_NEXT)
   {
      mui_icon_category_clear(pixels);
      for (y = 0; y < 20; y++)
      {
         uint32_t *top = pixels + (31 - y) * 64;
         uint32_t *bottom = pixels + (32 + y) * 64;
         /* The 3:2 slope alternates between two edge coverage pairs. */
         int width = (3 * (19 - y)) / 2;
         memset(top + 10, 0xff, width * sizeof(*top));
         memset(bottom + 10, 0xff, width * sizeof(*bottom));
         top[10 + width] = bottom[10 + width] = (y & 1) ? 0xaaffffffu : 0xeaffffffu;
         top[11 + width] = bottom[11 + width] = (y & 1) ? 0x15ffffffu : 0x55ffffffu;
         memset(top + 45, 0xff, 8 * sizeof(*top));
         memset(bottom + 45, 0xff, 8 * sizeof(*bottom));
      }
      return;
   }
#endif

   if (id == MUI_TEXTURE_PRIORITY)
   {
      /* Two upward chevrons. The slope repeats every two columns. */
      mui_icon_category_clear(pixels);
      for (x = 0; x < 23; x++)
      {
         int start = 10 + x / 2;
         for (y = 0; y <= 11; y++)
         {
            uint32_t color = 0xffffffffu;
            uint32_t *row = pixels + (start + y) * 64;
            if (y == 0 || y == 11)
               color = ((x & 1) == (y == 0)) ? 0x3fffffffu : 0xbfffffffu;
            row[31 - x] = row[32 + x] =
                  row[21 * 64 + 31 - x] = row[21 * 64 + 32 + x] = color;
         }
      }
      return;
   }

   if (id == MUI_TEXTURE_WAVEFORM)
   {
      /* Mirror five sample bars about the horizontal centre line. */
      static const uint8_t heights[] = { 8, 18, 27, 14, 6 };
      mui_icon_category_clear(pixels);
      for (x = 0; x < 5; x++)
      {
         int height = heights[x];
         for (y = 0; y < height; y++)
         {
            uint32_t *top = pixels + (31 - y) * 64 + 5 + x * 12;
            uint32_t *bottom = pixels + (32 + y) * 64 + 5 + x * 12;
            int edge = height - y;
            uint32_t outer = edge == 1 ? 0x0fffffffU :
                  (edge == 2 ? 0x9fffffffU : 0xffffffffU);
            uint32_t inner = edge == 1 ? 0x9fffffffU : 0xffffffffU;
            top[0] = top[5] = bottom[0] = bottom[5] = outer;
            top[1] = top[4] = bottom[1] = bottom[4] = inner;
            top[2] = top[3] = bottom[2] = bottom[3] = 0xffffffffU;
         }
      }
      return;
   }

   if (id == MUI_TEXTURE_REWIND || id == MUI_TEXTURE_SLOW_MOTION)
   {
      /* Mirror the transport symbols vertically. Slow motion pairs
       * the play triangle with two narrow pause bars. */
      mui_icon_category_clear(pixels);
      for (y = 0; y < 22; y++)
      {
         uint32_t *top = pixels + (31 - y) * 64;
         uint32_t *bottom = pixels + (32 + y) * 64;
         if (id == MUI_TEXTURE_REWIND)
         {
            for (x = 0; x < 22 - y; x++)
            {
               uint32_t color = x + y == 21 ? 0x7fffffffu : 0xffffffffu;
               top[28 - x] = bottom[28 - x] = top[56 - x] = bottom[56 - x] = color;
            }
         }
         else
         {
            memset(top + 7, 0xff, 6 * sizeof(*top));
            memset(bottom + 7, 0xff, 6 * sizeof(*bottom));
            memset(top + 19, 0xff, 6 * sizeof(*top));
            memset(bottom + 19, 0xff, 6 * sizeof(*bottom));
            for (x = 0; x < 22 - y; x++)
               top[33 + x] = bottom[33 + x] = x + y == 21 ? 0x7fffffffu : 0xffffffffu;
         }
      }
      return;
   }

   if (id == MUI_TEXTURE_REWIND_MUTE || id == MUI_TEXTURE_FAST_FORWARD_MUTE)
   {
      mui_icon_category_clear(pixels);
      /* Two 45-degree triangles to the left of the mute mark. */
      for (y = 0; y < 14; y++)
         for (x = 0; x < 14 - y; x++)
         {
            int col = id == MUI_TEXTURE_REWIND_MUTE ? 16 - x : 3 + x;
            uint32_t color = x + y == 13 ? 0x7fffffffu : 0xffffffffu;
            pixels[(31 - y) * 64 + col] = pixels[(31 - y) * 64 + col + 16] =
                  pixels[(32 + y) * 64 + col] = pixels[(32 + y) * 64 + col + 16] = color;
         }
      mui_icon_mute_mark(pixels);
      return;
   }

   if (id == MUI_TEXTURE_MIXER || id == MUI_TEXTURE_MIXER_MUTE)
   {
      /* Leave room for the mute mark by using two narrower faders. */
      bool muted = id == MUI_TEXTURE_MIXER_MUTE;
      int knob = muted ? 6 : 8;
      mui_icon_category_clear(pixels);
      for (x = 0; x < (muted ? 2 : 3); x++)
         for (y = 7; y < 57; y++)
         {
            int pos = muted ? 10 + x * 16 : 12 + x * 20;
            int centre = x == 0 ? 22 : (x == 1 ? 41 : 29);
            int width = y >= centre - 5 && y < centre + 5 ? knob : 2;
            memset(pixels + y * 64 + pos - width, 0xff, 2 * width * sizeof(*pixels));
         }
      if (muted)
         mui_icon_mute_mark(pixels);
      return;
   }

   if (id == MUI_TEXTURE_SPEAKER || id == MUI_TEXTURE_MUTE || id == MUI_TEXTURE_MICROPHONE)
   {
      bool speaker = id != MUI_TEXTURE_MICROPHONE;
      /* Squared radii in eighth-pixel units, from the centre out. */
      static const int waves[] = {112 * 112, 152 * 152, 208 * 208, 248 * 248};
      static const int mic[] = {80 * 80, 128 * 128, 168 * 168};
      const int *edges = speaker ? waves : mic;
      int radius = speaker ? 31 : 21;
      int outer2 = speaker ? waves[sizeof(waves) / sizeof(*waves) - 1]
                           : mic[sizeof(mic) / sizeof(*mic) - 1];
      mui_icon_category_clear(pixels);
      if (speaker)
      {
         /* The cone's diagonal covers six of sixteen samples. */
         for (y = 0; y < 24; y++)
         {
            uint32_t *row = pixels + (32 + y) * 64;
            uint32_t *mirror = pixels + (31 - y) * 64;
            int start = y < 9 ? 4 : y + 6;
            if (y >= 9)
               mirror[start - 1] = row[start - 1] = 0x60ffffffu;
            memset(mirror + start, 0xff, (29 - start) * sizeof(*mirror));
            memset(row + start, 0xff, (29 - start) * sizeof(*row));
         }
         if (id == MUI_TEXTURE_MUTE)
         {
            mui_icon_mute_mark(pixels);
            return;
         }
      }
      else
      {
         /* Straight capsule walls and cradle arms. */
         for (y = 14; y < 29; y++)
         {
            uint32_t *row = pixels + y * 64;
            memset(row + 22, 0xff, 20 * sizeof(*row));
            if (y >= 24)
            {
               memset(row + 11, 0xff, 5 * sizeof(*row));
               memset(row + 48, 0xff, 5 * sizeof(*row));
            }
         }
      }

      /* Sample the curved parts in eighth-pixel units. */
      for (y = 0; y < radius; y++)
      {
         unsigned band = 0;
         for (x = speaker ? y : 0; x < radius; x++)
         {
            int x0 = 8 * x + 1;
            int y0 = 8 * y + 1;
            int near2 = x0 * x0 + y0 * y0;
            int far2 = near2 + 12 * (x0 + y0 + 6);
            unsigned hits = 16;
            uint32_t color;
            bool hole;
            if (near2 >= outer2)
               break;

            /* Each row moves outwards. The bands alternate between
             * transparent and solid, starting inside the mic capsule
             * or in the gap before the first sound wave. */
            while (near2 >= edges[band])
               band++;
            hole = (band & 1) != speaker;
            /* The sample grid can cross at most one boundary. */
            if (far2 >= edges[band])
            {
               int dx, dy;
               hits = 0;
               for (dy = y0; dy <= y0 + 6; dy += 2)
                  for (dx = x0; dx <= x0 + 6; dx += 2)
                  {
                     bool inside = dx * dx + dy * dy < edges[band];
                     hits += (inside != hole) && (!speaker || dx > dy);
                  }
            }
            else if (hole)
               continue;
            else if (speaker && x == y)
               hits = 6;
            if (!hits)
               continue;
            color = 0x00ffffffu | (((hits * 255 + 8) / 16) << 24);
            if (speaker)
               pixels[(31 - y) * 64 + 27 + x] =
                     pixels[(32 + y) * 64 + 27 + x] = color;
            else
            {
               if (y < 10 && x < 10)
                  pixels[(13 - y) * 64 + 31 - x] =
                        pixels[(13 - y) * 64 + 32 + x] = color;
               pixels[(29 + y) * 64 + 31 - x] =
                     pixels[(29 + y) * 64 + 32 + x] = color;
            }
         }
      }
      if (!speaker)
         for (y = 49; y < 60; y++)
         {
            int width = y < 55 ? 3 : 12;
            memset(pixels + y * 64 + 32 - width, 0xff, 2 * width * sizeof(*pixels));
         }
      return;
   }

   if (id == MUI_TEXTURE_BRIGHTNESS)
   {
      /* Sample one octant at 8x8 coverage when creating the mask.
       * Coordinates use sixteenths of a pixel. Each ray is a capsule
       * with a 2.5 px radius and endpoints at 21.5 and 26.5 px. */
      mui_icon_category_clear(pixels);
      for (y = 0; y < 29; y++)
         for (x = 0; x <= y; x++)
         {
            int dx, dy;
            int x0 = 16 * x + 1, x1 = x0 + 14;
            int y0 = 16 * y + 1, y1 = y0 + 14;
            unsigned coverage = 0;
            uint32_t color;

            /* The disc and the two rays have disjoint bounds in this
             * octant. Only sample the shape that can reach the pixel. */
            if (x1 * x1 + y1 * y1 < 224 * 224)
               coverage = 64;
            else if (x0 * x0 + y0 * y0 < 224 * 224)
            {
               for (dy = y0; dy <= y1; dy += 2)
                  for (dx = x0; dx <= x1; dx += 2)
                     coverage += dx * dx + dy * dy < 224 * 224;
            }
            /* Between the caps the axial ray covers two full pixels
             * and half of the third on each side. */
            else if (x0 < 40 && y0 >= 344 && y1 <= 424)
               coverage = x < 2 ? 64 : 32;
            else if (x0 < 40 && y1 > 344 - 40 && y0 < 424 + 40)
            {
               for (dy = y0; dy <= y1; dy += 2)
               {
                  int along = dy < 344 ? 344 - dy : (dy > 424 ? dy - 424 : 0);
                  for (dx = x0; dx <= x1; dx += 2)
                     coverage += dx * dx + along * along < 40 * 40;
               }
            }
            /* Between the diagonal caps, dy - dx can be at most 56.
             * At pixel offsets 3 and 4 the 8x8 grid excludes a corner
             * of 1+2+3 samples or includes only 1+2+3+4, respectively. */
            else if (y0 - x1 < 57 && x0 + y0 >= 486 && x1 + y1 <= 600)
            {
               int d = y - x;
               coverage = d < 3 ? 64 : (d == 3 ? 58 : 10);
            }
            /* Diagonal coordinates scale distances by sqrt(2).
             * Round the radius up to 57 for the bounds test only. */
            else if (y0 - x1 < 57 && x1 + y1 > 486 - 57 && x0 + y0 < 600 + 57)
            {
               for (dy = y0; dy <= y1; dy += 2)
                  for (dx = x0; dx <= x1; dx += 2)
                  {
                     int u = dx + dy;
                     int v = dy - dx;
                     int diag = u < 486 ? 486 - u : (u > 600 ? u - 600 : 0);
                     coverage += v * v + diag * diag < 2 * 40 * 40;
                  }
            }
            if (!coverage)
               continue;
            color = 0x00ffffffu | (((coverage * 255 + 32) / 64) << 24);
            pixels[(31 - y) * 64 + 31 - x] =
                  pixels[(31 - y) * 64 + 32 + x] = color;
            pixels[(32 + y) * 64 + 31 - x] =
                  pixels[(32 + y) * 64 + 32 + x] = color;

            if (x == y)
               continue;
            pixels[(31 - x) * 64 + 31 - y] =
                  pixels[(31 - x) * 64 + 32 + y] = color;
            pixels[(32 + x) * 64 + 31 - y] =
                  pixels[(32 + x) * 64 + 32 + y] = color;

         }
      return;
   }

#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
   if (id == MUI_TEXTURE_PASSPHRASE)
   {
      mui_icon_category_clear(pixels);
      /* Mirror the ring, then join the shaft and two teeth. */
      for (y = 17; y < 32; y++)
         for (x = 4; x < 34; x++)
         {
            unsigned coverage = 0;
            int sx, sy;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx - 76;
                  int dy = 4 * y + sy - 128;
                  int r2 = dx * dx + dy * dy;
                  coverage += r2 >= 26 * 26 && r2 < 60 * 60;
               }
            pixels[y * 64 + x] = pixels[(63 - y) * 64 + x] =
                  0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
      for (y = 28; y < 36; y++)
         memset(pixels + y * 64 + 30, 0xff, 30 * sizeof(*pixels));
      for (; y < 44; y++)
      {
         memset(pixels + y * 64 + 40, 0xff, 7 * sizeof(*pixels));
         memset(pixels + y * 64 + 53, 0xff, 7 * sizeof(*pixels));
      }
      return;
   }
#endif

   if (id == MUI_TEXTURE_LOCK)
   {
      mui_icon_category_clear(pixels);
      /* Mirror the shackle and keyhole. The rectangular body only
       * needs coverage sampling where it intersects the keyhole. */
      for (y = 6; y < 57; y++)
      {
         bool arch = y < 27;
         uint32_t *row = pixels + y * 64;
         if (!arch)
         {
            memset(row + 12, 0xff, 40 * sizeof(*row));
            if (y < 35 || y >= 50)
               continue;
         }
         for (x = arch ? 18 : 27; x < 32; x++)
         {
            unsigned coverage = 0;
            int sx, sy;
            for (sy = 1; sy < 4; sy += 2)
               for (sx = 1; sx < 4; sx += 2)
               {
                  int dx = 4 * x + sx - 128;
                  int dy = arch ? MAX(80 - 4 * y - sy, 0) : 4 * y + sy - 160;
                  int r2 = dx * dx + dy * dy;
                  coverage += arch ? (r2 >= 32 * 32 && r2 < 56 * 56)
                        : (r2 >= 20 * 20 && !(dx > -10 && dy >= 0));
               }
            row[x] = row[63 - x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
      }
      return;
   }

   /* Transpose the same double-ended arrow for vertical adjustments. */
   if (id == MUI_TEXTURE_AXIS_X || id == MUI_TEXTURE_AXIS_Y)
   {
      int step = id == MUI_TEXTURE_AXIS_X ? 1 : 64;
      int stride = id == MUI_TEXTURE_AXIS_X ? 64 : 1;
      mui_icon_category_clear(pixels);
      for (y = 0; y < 14; y++)
      {
         int offset = (32 + y) * stride;
         int mirror = (31 - y) * stride;
         for (x = 4 + y; x < (y < 3 ? 32 : 18); x++)
         {
            int left = x * step;
            int right = (63 - x) * step;
            pixels[offset + left] = pixels[offset + right] =
                  pixels[mirror + left] = pixels[mirror + right] = 0xffffffffu;
         }
      }
      return;
   }

   /* Pixel-aligned display symbols, drawn directly in the upload mask. */
   if (id == MUI_TEXTURE_MONITOR || id == MUI_TEXTURE_SCALING
         || id == MUI_TEXTURE_GAME_SCREENS || id == MUI_TEXTURE_STEREO)
   {
      mui_icon_category_clear(pixels);
      if (id == MUI_TEXTURE_MONITOR)
      {
         mui_icon_category_frame(pixels, 4, 8, 56, 40);
         for (y = 48; y < 58; y++)
         {
            int start = y < 52 ? 28 : 18;
            memset(pixels + y * 64 + start, 0xff, (64 - 2 * start) * sizeof(*pixels));
         }
      }
      else if (id == MUI_TEXTURE_SCALING)
      {
         mui_icon_category_frame(pixels, 4, 8, 56, 48);
         for (y = 29; y < 45; y++)
            memset(pixels + y * 64 + 15, 0xff, 22 * sizeof(*pixels));
      }
      else if (id == MUI_TEXTURE_GAME_SCREENS)
      {
         mui_icon_category_frame(pixels, 12, 5, 40, 24);
         mui_icon_category_frame(pixels, 12, 35, 40, 24);
      }
      else
      {
         mui_icon_category_frame(pixels, 3, 19, 26, 26);
         mui_icon_category_frame(pixels, 35, 19, 26, 26);
         for (y = 23; y < 29; y++)
            memset(pixels + y * 64 + 29, 0xff, 6 * sizeof(*pixels));
      }
      return;
   }

   if (id == MUI_TEXTURE_PAUSE)
   {
      mui_icon_category_clear(pixels);
      for (y = 9; y < 55; y++)
      {
         uint32_t *row = pixels + y * 64;
         memset(row + 12, 0xff, 14 * sizeof(*row));
         memset(row + 38, 0xff, 14 * sizeof(*row));
      }
      return;
   }

   /* Draw one row per horizontal band of these pixel-aligned symbols. */
   if (id == MUI_TEXTURE_FONT || id == MUI_TEXTURE_SCALE
         || id == MUI_TEXTURE_KEYBOARD)
   {
      static const uint8_t font_ends[]  = {8, 16, 56, 64};
      static const uint8_t scale_ends[] = {8, 15, 26, 38, 49, 56, 64};
      const uint8_t *ends = id == MUI_TEXTURE_FONT ? font_ends : scale_ends;
      static const uint8_t key_ends[] = {12, 18, 24, 28, 34, 39, 45, 52, 64};
      if (id == MUI_TEXTURE_KEYBOARD)
         ends = key_ends;
      for (y = 0; y < 64; ends++)
      {
         uint32_t *row = pixels + y * 64;
         int edge = MIN(y, 63 - y);
         for (x = 0; x < 64; x++)
            row[x] = 0x00ffffffu;
         if (id == MUI_TEXTURE_KEYBOARD && edge >= 12)
         {
            memset(row + 4, 0xff, 56 * sizeof(*row));
            /* The first row supplies transparent pixels for the keys. */
            if (y == 18 || y == 28)
               for (x = 9; x < 55; x += 10)
                  memcpy(row + x, pixels, 6 * sizeof(*row));
            else if (y == 39)
               memcpy(row + 16, pixels, 32 * sizeof(*row));
         }
         if (id == MUI_TEXTURE_FONT && edge >= 8)
         {
            int start = y < 16 ? 10 : 28;
            memset(row + start, 0xff, (64 - 2 * start) * sizeof(*row));
         }
         if (id == MUI_TEXTURE_SCALE && edge >= 8 && edge < 26)
         {
            int width = edge < 15 ? 18 : 7;
            memset(row + 8, 0xff, width * sizeof(*row));
            memset(row + 56 - width, 0xff, width * sizeof(*row));
         }
         while (++y < *ends)
            memcpy(pixels + y * 64, row, 64 * sizeof(*row));
      }
      return;
   }

   /* The arrows are related by a half turn. Each row has a solid
    * span and one pixel with quarter coverage at the diagonal edge. */
   if (id == MUI_TEXTURE_SWAP)
   {
      mui_icon_category_clear(pixels);
      for (y = 8; y < 32; y++)
      {
         int distance = MIN(y - 8, 31 - y);
         int start = distance >= 9 ? 8 : 45;
         int tip = 45 + distance;
         uint32_t *upper = pixels + y * 64;
         uint32_t *lower = pixels + (63 - y) * 64;
         for (x = start; x < tip; x++)
            upper[x] = lower[63 - x] = 0xffffffffu;
         upper[tip] = lower[63 - tip] = 0x3fffffffu;
      }
      return;
   }

   /* The directory tree has pixel-aligned edges. Fill its trunk,
    * branches and two tabbed folders without supersampling. */
   if (id == MUI_TEXTURE_DIRECTORY)
   {
      mui_icon_category_clear(pixels);
      for (y = 8; y < 49; y++)
         memset(pixels + y * 64 + 7, 0xff, 6 * sizeof(*pixels));
      for (y = 8; y <= 34; y += 26)
      {
         uint32_t *folder = pixels + y * 64;
         int line;
         for (line = 0; line < 22; line++)
         {
            int width = line < 4 ? 11 : 29;
            memset(folder + line * 64 + 29, 0xff, width * sizeof(*pixels));
         }
         for (line = 9; line < 15; line++)
            memset(folder + line * 64 + 13, 0xff, 16 * sizeof(*pixels));
      }
      return;
   }

   if (id == MUI_TEXTURE_MOUSE)
   {
      mui_icon_category_clear(pixels);
      mui_icon_category_arc(pixels, 24, -1, 72, 1);
      mui_icon_category_arc(pixels, 40, 1, 72, 1);
      /* Leave rows 26 to 29 clear below the buttons. */
      for (y = 24; y < 40; y++)
         if (y < 26 || y >= 30)
            memset(pixels + y * 64 + 14, 0xff, 36 * sizeof(*pixels));
      for (y = 6; y < 32; y++)
         for (x = 30; x < 34; x++)
            pixels[y * 64 + x] = 0x00ffffffu;
      return;
   }

#ifdef HAVE_NETWORKING
   if (id == MUI_TEXTURE_NETWORK)
   {
      mui_icon_category_clear(pixels);
      /* The globe and meridian share both axes. Sample one quadrant
       * within the globe's 25-pixel radius. */
      for (y = 0; y < 25; y++)
      {
         uint32_t *row = pixels + (32 + y) * 64;
         int dy = 4 * y + 1;
         for (x = 0; x < 25; x++)
         {
            int dx = 4 * x + 1;
            int sx, sy;
            unsigned coverage = 0;
            for (sy = dy; sy <= dy + 2; sy += 2)
               for (sx = dx; sx <= dx + 2; sx += 2)
               {
                  int r2 = sx * sx + sy * sy;
                  int meridian = 4 * sx * sx + sy * sy;
                  coverage += r2 < 100 * 100 && (r2 >= 80 * 80
                        || sy < 10
                        || (meridian >= 64 * 64 && meridian < 100 * 100));
               }
            row[31 - x] = row[32 + x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
         }
         memcpy(pixels + (31 - y) * 64, row, 64 * sizeof(*row));
      }
      return;
   }
#endif

#ifdef HAVE_OVERLAY
   if (id == MUI_TEXTURE_LIGHTGUN)
   {
      mui_icon_category_clear(pixels);
      /* The reticle is symmetric across both axes and the diagonal.
       * Its pixel-aligned crosshairs need no edge sampling. */
      /* The 21-pixel outer circle ends before (15, 15). */
      for (y = 0; y < 15; y++)
         for (x = y; x < 28; x++)
         {
            uint32_t *row = pixels + (32 + y) * 64;
            uint32_t *column = pixels + (32 + x) * 64;
            uint32_t color = 0xffffffffu;
            if (y >= 3 || x < 10)
            {
               int dx = 4 * x + 1;
               int dy = 4 * y + 1;
               int r2 = dx * dx + dy * dy;
               int step_x = 4 * (dx + 1);
               int step_y = 4 * (dy + 1);
               int radius2 = r2 < 16 * 16 ? 16 * 16 :
                     (r2 < 64 * 64 ? 64 * 64 : 84 * 84);
               unsigned coverage;
               if (r2 >= 84 * 84)
                  break;
               coverage = 1 + (r2 + step_x < radius2) + (r2 + step_y < radius2)
                     + (r2 + step_x + step_y < radius2);
               if (radius2 == 64 * 64)
                  coverage = 4 - coverage;
               color = 0x00ffffffu | ((coverage * 255 / 4) << 24);
            }
            row[32 + x] = row[31 - x] = color;
            pixels[(31 - y) * 64 + 32 + x] = pixels[(31 - y) * 64 + 31 - x] = color;
            if (x != y)
            {
               column[32 + y] = column[31 - y] = color;
               pixels[(31 - x) * 64 + 32 + y] = pixels[(31 - x) * 64 + 31 - y] = color;
            }
         }
      return;
   }
#endif

   /* Transparent mask texels still carry white RGB. */
   for (x = 0; x < inset * 64; x++)
      pixels[x] = pixels[limit * 64 + x] = 0x00ffffffu;

   for (y = inset; y < limit; y++)
   {
      uint32_t *row = pixels + y * 64;
      memcpy(row, pixels, inset * sizeof(*row));
      memcpy(row + limit, pixels, inset * sizeof(*row));
      for (x = inset; x < limit; x++)
      {
         unsigned coverage = 0;
         int sx, sy;
         for (sy = 1; sy < 4; sy += 2)
            for (sx = 1; sx < 4; sx += 2)
            {
               int dx = 4 * x + sx - 128;
               int dy = 4 * y + sy - 128;
               if (id == MUI_TEXTURE_BLUETOOTH)
               {
                  int ax = abs(dx), ay = abs(dy);
                  /* Spine, crossed strokes and folded right tips. */
                  coverage += (ax < 12 && ay < 108)
                        || (abs(ax - ay) < 16 && ax + ay <= (dx < 0 ? 132 : 108))
                        || (dx >= 0 && dx <= ay && abs(dx + ay - 96) < 16);
               }
            }
         row[x] = 0x00ffffffu | ((coverage * 255 / 4) << 24);
      }
   }
}

static MUI_ICON_ATTR bool mui_icon_render(uint32_t *pixels, unsigned i, bool rgba)
{
   switch (i)
   {
      case MUI_TEXTURE_BACK:
      case MUI_TEXTURE_TAB_BACK:
      case MUI_TEXTURE_TAB_MAIN:
      case MUI_TEXTURE_TAB_RESUME:
         mui_icon_nav(pixels, i);
         break;
      case MUI_TEXTURE_SWITCH_BG:
         mui_icon_switch_icon(pixels, 0);
         break;
      case MUI_TEXTURE_SWITCH_OFF:
         mui_icon_switch_icon(pixels, 1);
         break;
      case MUI_TEXTURE_SWITCH_ON:
         mui_icon_switch_icon(pixels, 2);
         break;
      case MUI_TEXTURE_NETPLAY:
      case MUI_TEXTURE_ADD_TO_FAVORITES:
      case MUI_TEXTURE_DATABASE:
         mui_icon_symbols(pixels, i);
         break;
      case MUI_TEXTURE_UNDO_LOAD_STATE:
         mui_icon_undo_symbol(pixels, 0);
         break;
      case MUI_TEXTURE_UNDO_SAVE_STATE:
         mui_icon_undo_symbol(pixels, 1);
         break;
      case MUI_TEXTURE_SHADERS:
      case MUI_TEXTURE_CORE_OPTIONS:
      case MUI_TEXTURE_QUICKMENU:
         mui_icon_detail(pixels, i);
         break;
      case MUI_TEXTURE_KEY:
      case MUI_TEXTURE_KEY_HOVER:
         mui_icon_keyboard_cap(pixels, i == MUI_TEXTURE_KEY_HOVER, rgba);
         break;
      case MUI_TEXTURE_LOAD_STATE:
         mui_icon_last_arrows(pixels, 0);
         break;
      case MUI_TEXTURE_UPDATER:
         mui_icon_last_arrows(pixels, 1);
         break;
      case MUI_TEXTURE_BLUETOOTH:
      case MUI_TEXTURE_RECORDING:
#if defined(HAVE_ONLINE_UPDATER) || defined(HAVE_CHEEVOS)
      case MUI_TEXTURE_EXPERIMENTAL:
#endif
#if HAVE_CLOUDSYNC
      case MUI_TEXTURE_CLOUD:
#endif
#ifdef HAVE_CHEEVOS
      case MUI_TEXTURE_PODIUM:
#endif
      case MUI_TEXTURE_SORT:
      case MUI_TEXTURE_LOCATION:
      case MUI_TEXTURE_QUALITY:
      case MUI_TEXTURE_CAMERA:
#ifdef HAVE_TRANSLATE
      case MUI_TEXTURE_AI_SERVICE:
#endif
#ifdef HAVE_NETWORKING
      case MUI_TEXTURE_SERVER:
      case MUI_TEXTURE_NETWORK:
#endif
#ifdef HAVE_OVERLAY
      case MUI_TEXTURE_TOUCH_TWO:
      case MUI_TEXTURE_TOUCH_THREE:
      case MUI_TEXTURE_TOUCH_FOUR:
      case MUI_TEXTURE_LIGHTGUN:
#endif
      case MUI_TEXTURE_KEYBOARD:
      case MUI_TEXTURE_MOUSE:
      case MUI_TEXTURE_DPAD:
      case MUI_TEXTURE_PULSE:
      case MUI_TEXTURE_AXIS_THRESHOLD:
      case MUI_TEXTURE_TRIGGER_RANGE:
      case MUI_TEXTURE_TRIGGER_ZONE:
      case MUI_TEXTURE_ANTI_ZONE:
      case MUI_TEXTURE_SENSITIVITY:
      case MUI_TEXTURE_OUTER_ZONE:
      case MUI_TEXTURE_RESPONSE_CURVE:
      case MUI_TEXTURE_TAP:
      case MUI_TEXTURE_SWAP:
      case MUI_TEXTURE_LEFT_STICK:
      case MUI_TEXTURE_RIGHT_STICK:
      case MUI_TEXTURE_HEADPHONES:
      case MUI_TEXTURE_MIDI_INPUT:
      case MUI_TEXTURE_MIDI_OUTPUT:
#ifdef HAVE_AUDIOMIXER
      case MUI_TEXTURE_STOP:
      case MUI_TEXTURE_PLAY_NEXT:
#endif
      case MUI_TEXTURE_PRIORITY:
      case MUI_TEXTURE_WAVEFORM:
      case MUI_TEXTURE_MUTE:
      case MUI_TEXTURE_MIXER_MUTE:
      case MUI_TEXTURE_REWIND:
      case MUI_TEXTURE_SLOW_MOTION:
      case MUI_TEXTURE_REWIND_MUTE:
      case MUI_TEXTURE_FAST_FORWARD_MUTE:
      case MUI_TEXTURE_SPEAKER:
      case MUI_TEXTURE_MICROPHONE:
      case MUI_TEXTURE_MIXER:
      case MUI_TEXTURE_BRIGHTNESS:
      case MUI_TEXTURE_OPACITY:
      case MUI_TEXTURE_AXIS_X:
      case MUI_TEXTURE_AXIS_Y:
      case MUI_TEXTURE_MONITOR:
      case MUI_TEXTURE_SCALING:
      case MUI_TEXTURE_GAME_SCREENS:
      case MUI_TEXTURE_STEREO:
      case MUI_TEXTURE_PAUSE:
#if defined(HAVE_KEYCHAIN) && defined(HAVE_CRYPTO) && defined(HAVE_CONFIGFILE)
      case MUI_TEXTURE_PASSPHRASE:
#endif
      case MUI_TEXTURE_LOCK:
      case MUI_TEXTURE_FONT:
      case MUI_TEXTURE_SCALE:
      case MUI_TEXTURE_APPEARANCE:
      case MUI_TEXTURE_VISIBILITY:
      case MUI_TEXTURE_USER_INTERFACE:
      case MUI_TEXTURE_ONSCREEN_DISPLAY:
      case MUI_TEXTURE_ONSCREEN_NOTIFICATIONS:
      case MUI_TEXTURE_ONSCREEN_OVERLAY:
      case MUI_TEXTURE_DIRECTORY:
      case MUI_TEXTURE_DRIVERS:
      case MUI_TEXTURE_LATENCY:
      case MUI_TEXTURE_LOGGING:
      case MUI_TEXTURE_POWER_MANAGEMENT:
#ifdef HAVE_CHEEVOS
      case MUI_TEXTURE_ACHIEVEMENTS:
#endif
      case MUI_TEXTURE_ACCESSIBILITY:
      case MUI_TEXTURE_USER:
         mui_icon_category(pixels, i);
         break;
      case MUI_TEXTURE_FAST_FORWARD:
         {
            /* Two play triangles with a one-pixel alpha ramp on the slopes. */
            unsigned x, y;
            for (y = 0; y < 64; y++)
            {
               int dy = y < 32 ? 31 - y : y - 32;
               for (x = 0; x < 64; x++)
               {
                  int dx = (int)x - (x < 32 ? 6 : 32);
                  int edge = 120 - 6 * dy - 5 * dx;
                  unsigned a = dx < 0 || edge <= 0 ? 0
                        : edge >= 6 ? 255 : (unsigned)edge * 255 / 6;
                  pixels[y * 64 + x] = 0x00ffffffu | (a << 24);
               }
            }
         }
         break;
      case MUI_TEXTURE_HISTORY:
         mui_icon_history_symbol(pixels);
         break;
      case MUI_TEXTURE_RESTART:
         mui_icon_restart_symbol(pixels);
         break;
      case MUI_TEXTURE_SEARCH:
         mui_icon_magnifier(pixels);
         break;
      case MUI_TEXTURE_TAB_SETTINGS:
         mui_icon_tabgear(pixels);
         break;
      case MUI_TEXTURE_CORES:
         mui_icon_cores_icon(pixels);
         break;
      case MUI_TEXTURE_POINTER:
         menu_pointer_render(pixels);
         break;
      case MUI_TEXTURE_BATTERY_20:
         mui_icon_battery(pixels, 68, 0);
         break;
      case MUI_TEXTURE_BATTERY_30:
         mui_icon_battery(pixels, 60, 0);
         break;
      case MUI_TEXTURE_BATTERY_50:
         mui_icon_battery(pixels, 52, 0);
         break;
      case MUI_TEXTURE_BATTERY_60:
         mui_icon_battery(pixels, 44, 0);
         break;
      case MUI_TEXTURE_BATTERY_80:
         mui_icon_battery(pixels, 36, 0);
         break;
      case MUI_TEXTURE_BATTERY_90:
         mui_icon_battery(pixels, 32, 0);
         break;
      case MUI_TEXTURE_BATTERY_100:
         mui_icon_battery(pixels, 8, 0);
         break;
      case MUI_TEXTURE_BATTERY_CRITICAL:
         mui_icon_battery(pixels, 8, 1);
         break;
      case MUI_TEXTURE_BATTERY_CHARGING:
         mui_icon_battery(pixels, 8, 2);
         break;

      default:
         return mui_icon_draw(pixels, i);
   }
   return true;
}

/* One reference for the builder and one for each pending upload.
 * Surface completion releases payloads on the main thread. */
struct mui_icon_block
{
   unsigned refs;
   unsigned used;
   unsigned capacity;
};

static void mui_icon_block_release(void *data)
{
   struct mui_icon_block *block = (struct mui_icon_block*)data;
   if (block && !--block->refs)
      free(block);
}

static struct mui_icon_block *mui_icon_block_new(materialui_handle_t *mui,
      unsigned first)
{
   struct mui_icon_block *block;
   unsigned i, capacity = 0;
   /* Bound the reservation by the remaining missing icons. Stop at
    * the first whole icon that reaches a keyboard cap's footprint. */
   for (i = first; i < MUI_TEXTURE_QR_FIRST
         && capacity < MUI_BUILTIN_ICON_SIZE * MUI_BUILTIN_ICON_SIZE; i++)
   {
      gfx_surface_t *s = mui->textures.list[i];
      unsigned side;
      if (s && (s->handle || s->inflight))
         continue;
      side = mui_icon_size(i);
      capacity += side * side;
   }
   block = (struct mui_icon_block*)malloc(sizeof(*block)
         + capacity * sizeof(uint32_t));
   if (block)
   {
      block->refs = 1;
      block->used = 0;
      block->capacity = capacity;
   }
   return block;
}

static MUI_ICON_ATTR void materialui_builtin_icons(materialui_handle_t *mui,
                                     enum texture_filter_type filter, bool rgba,
                                     bool threaded, uint32_t *scratch)
{
   struct mui_icon_block *block = NULL;
   menu_icon_batch_t *categories = NULL;
   unsigned i;
   /* The 64px category masks fit eight at a time in 128 KiB.
    * Threaded video groups queued masks without borrowing scratch. */
   if (!threaded && video_state_get_ptr()->poke
         && video_state_get_ptr()->poke->load_menu_masks)
      categories = menu_icon_batch_begin(64 * 64, false, true);
   for (i = 0; i < MUI_TEXTURE_QR_FIRST; i++)
   {
      struct texture_image img = {0};
      gfx_surface_t **slot = &mui->textures.list[i];
      uint32_t *pixels;
      unsigned size;
      bool category;

      /* A custom image may still be on its way to the video thread. */
      if (*slot && ((*slot)->handle || (*slot)->inflight))
         continue;
      size = mui_icon_size(i);
      /* The D-pad has transparent black edges. Preserve their RGB. */
      category = categories && size == 64 && i != MUI_TEXTURE_DPAD;
      /* Render into the unused tail. In-place reduction leaves the
       * rest of that space available to the following icons. */
      if (threaded)
      {
         if (!block || block->capacity - block->used < size * size)
         {
            mui_icon_block_release(block);
            block = mui_icon_block_new(mui, i);
         }
         pixels = block ? (uint32_t*)(block + 1) + block->used
                        : (uint32_t*)malloc(size * size * sizeof(*pixels));
      }
      else if (category)
         pixels = menu_icon_batch_pixels(categories, NULL);
      else
      {
         if (!scratch)
            scratch = (uint32_t *)malloc(MUI_BUILTIN_ICON_SIZE
                  * MUI_BUILTIN_ICON_SIZE * sizeof(*scratch));
         pixels = scratch;
      }
      if (!pixels)
         break;
      if (!mui_icon_render(pixels, i, rgba))
      {
         if (threaded && !block)
            free(pixels);
         continue;
      }
      img.width = img.height = size;
      img.pixels = pixels;
      img.supports_rgba = rgba;
      if (threaded)
      {
         gfx_surface_t *surface = gfx_surface_still(slot, filter);
         if (surface && i != MUI_TEXTURE_KEY && i != MUI_TEXTURE_KEY_HOVER
               && i != MUI_TEXTURE_POINTER && i != MUI_TEXTURE_DPAD
               && i != MUI_TEXTURE_SWITCH_ON && i != MUI_TEXTURE_SWITCH_OFF)
            surface->menu_mask = 1;
         menu_icon_reduce(&img, menu_icon_limit(0));
         if (block)
         {
            block->refs++;
            if (gfx_surface_submit_image_borrowed(surface,
                     &img, block, mui_icon_block_release))
               block->used += img.width * img.height;
            else
               mui_icon_block_release(block);
         }
         else if (!gfx_surface_take_image(surface, &img))
            image_texture_free(&img);
      }
      else if (category)
         menu_icon_batch_submit(categories, gfx_surface_still(slot, filter), &img, 64);
      else
         menu_icon_submit(gfx_surface_still(slot, filter), &img, 0);
   }
   menu_icon_batch_end(categories);
   mui_icon_block_release(block);
   free(scratch);
}

#ifdef MUI_ICON_CLANG_PUSHED
#pragma clang attribute pop
#pragma clang attribute pop
#undef MUI_ICON_CLANG_PUSHED
#endif
#undef MUI_ICON_ATTR
#endif
