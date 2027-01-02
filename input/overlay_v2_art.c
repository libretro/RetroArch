/* SPDX-License-Identifier: GPL-3.0-or-later
 * Shape rasterizer for procedural overlay controls.
 * Contour data adapted from libretro/common-overlays, neo-retropad,
 * revision d57cf07. Flat silhouettes and label outlines derived from
 * the original artwork, distributed under CC BY 4.0:
 * https://github.com/libretro/common-overlays/tree/d57cf07/gamepads/neo-retropad
 * https://creativecommons.org/licenses/by/4.0/
 */
#include "overlay_v2_builtin.h"
#include "overlay_v2_art.h"
#include "../gfx/gfx_icon_coverage.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/image.h>
#include <retro_miscellaneous.h>

/* One byte counts the vertices. Each three-byte pair packs x:y as 12:12 in
 * 1/4095 of the control's size. Recipes index shared contours; 65535 ends a layer. */
struct overlay_contour_art
{
   const char *name;
   const uint16_t *contours;
   unsigned width, height;
   bool inverted;
};

#include "overlay_v2_contours.inc"
/* Each pixel temporarily stores the crossing bits of its 4x4 samples.
 * Mark only the scanlines spanned by an edge, then resolve in place. */
static void overlay_art_edge(uint32_t *pixels, unsigned width, unsigned height,
      unsigned shift, unsigned rows, int x0, int y0, int x1, int y1)
{
   unsigned first, end, j;
   if (y0 > y1)
   {
      int tmp = x0;
      x0 = x1;
      x1 = tmp;
      tmp = y0;
      y0 = y1;
      y1 = tmp;
   }
   y0 *= height * rows * 2;
   y1 *= height * rows * 2;
   first = (y0 + 4094) / 8190;
   end   = (y1 + 4094) / 8190;
   for (j = first; j < end; j++)
   {
      float t = (float)((int)(j * 8190 + 4095) - y0) / (y1 - y0);
      float x = x0 + t * (x1 - x0);
      unsigned k = (unsigned)(x * (width * 4.0f / 4095.0f) + 0.5f);
      if (k < width * 4)
         pixels[(j >> (rows == 4 ? 2 : 1)) * width + (k >> 2)] ^=
               gfx_icon_crossing(k) << ((j & (rows - 1)) * 4 + shift);
   }
}

static const uint16_t *overlay_art_edges(const uint8_t *points,
      const uint16_t *recipe,
      uint32_t *pixels, unsigned width, unsigned height, unsigned shift)
{
   while (*recipe != 65535)
   {
      const uint8_t *p = points + *recipe++;
      unsigned n = *p++;
      const uint8_t *prev = p + (n - 1) * 3;
      for (; n; n--, p += 3)
      {
         overlay_art_edge(pixels, width, height, shift, 4,
               (prev[0] << 4) | (prev[1] >> 4), ((prev[1] & 15) << 8) | prev[2],
               (p[0] << 4) | (p[1] >> 4), ((p[1] & 15) << 8) | p[2]);
         prev = p;
      }
   }
   return recipe + 1;
}

static void overlay_art_resolve(struct texture_image *image,
      const struct overlay_v2_style *style, unsigned width, unsigned height)
{
   unsigned y;
   uint32_t fill = style->fill;
   uint32_t ink = style->stroke;
   unsigned rs = image->supports_rgba ? 0 : 16, bs = 16 - rs;
   uint32_t solid_fill = ((fill & 255) << 24) | ((fill >> 24) << rs)
         | ((fill >> 8) & 0xff00) | (((fill >> 8) & 255) << bs);
   uint32_t solid_ink = ((ink & 255) << 24) | ((ink >> 24) << rs)
         | ((ink >> 8) & 0xff00) | (((ink >> 8) & 255) << bs);
   for (y = 0; y < height; y++)
   {
      unsigned x;
      uint32_t state = 0;
      uint32_t *row = image->pixels + y * width;
      for (x = 0; x < width;)
      {
         uint32_t mask = row[x];
         unsigned f, k, a;
         /* Low half holds fill samples, high half holds ink samples.
          * Only crossings change the coverage of the following pixel. */
         if (!mask && (state == 0 || state == 0xffffu
                  || (state >> 16) == 0xffffu))
         {
            uint32_t color = !state ? 0 : state == 0xffffu ? solid_fill : solid_ink;
            do
               row[x++] = color;
            while (x < width && !row[x]);
            continue;
         }
         mask ^= state;
         state = gfx_icon_carry(mask);
         k = gfx_icon_samples(mask >> 16) * (ink & 255);
         f = gfx_icon_samples(mask & ~(mask >> 16) & 0xffffu) * (fill & 255);
         a = f + k;
         if (a)
         {
            unsigned r = (f * (fill >> 24) + k * (ink >> 24)) / a;
            unsigned g = (f * ((fill >> 16) & 255) + k * ((ink >> 16) & 255)) / a;
            unsigned b = (f * ((fill >> 8) & 255) + k * ((ink >> 8) & 255)) / a;
            row[x] = ((uint32_t)((a + 8) / 16) << 24) | (r << rs) | (g << 8) | (b << bs);
         }
         else
            row[x] = 0;
         x++;
      }
   }
   image->width  = width;
   image->height = height;
   image->pix10  = false;
}

static const char *const primitives[] = {
   "ring", "thumb", "circle", "square", "rounded-rect", "star-circle",
   "archive", "back", "add", "information", "keycap",
   "button_c", "button_z", "button_triangle", "button_square",
   "button_cross", "button_circle", "button_1", "button_2", "button_l", "button_r",
   "button_i", "button_ii", "button_c_up", "button_c_down",
   "button_c_left", "button_c_right", "button_screens", "button_iii", "button_iv",
   "button_v", "button_vi", "button_d",
   "label_SELECT", "label_RESET", "label_PAUSE", "label_TV_UP", "label_TV_DOWN",
   "label_LEFT_UP", "label_LEFT_DOWN", "label_RIGHT_UP", "label_RIGHT_DOWN", "label_FIRE", "label_BOOST", "label_TRIG",
   "label_X1", "label_X2", "label_X3", "label_X4",
   "label_Y1", "label_Y2", "label_Y3", "label_Y4", "label_POWER", "label_SHAKE",
   "round_L1", "round_R1", "round_L2", "round_R2", "round_L3", "round_R3",
   "paddle-left", "paddle-right", "diamond", "hexagon", "octagon", "capsule",
   "handlebar", "label_THROTTLE",
   "wheel", "label_GAS", "label_BRAKE", "label_GEAR_DOWN", "label_GEAR_UP",
   "label_HANDBRAKE", "knob", "fader-h", "fader-v",
   "label_ESC", "label_1", "label_2", "label_3", "label_4", "label_5",
   "label_6", "label_7", "label_8", "label_9", "label_0", "label_BS",
   "label_TAB", "label_Q", "label_W", "label_E", "label_R", "label_T",
   "label_Y", "label_U", "label_I", "label_O", "label_P", "label_DEL",
   "label_CAP", "label_A", "label_S", "label_D", "label_F", "label_G",
   "label_H", "label_J", "label_K", "label_L", "label_QUO", "label_RET",
   "label_SH", "label_Z", "label_X", "label_C", "label_V", "label_B",
   "label_N", "label_M", "label_COM", "label_DOT", "label_UP", "label_DIV",
   "label_FN", "label_CTRL", "label_ALT", "label_SPACE", "label_LEFT",
   "label_DOWN", "label_RIGHT", "label_HIDE", "label_F1", "label_F2",
   "label_F3", "label_F4", "label_F5", "label_F6", "label_F7", "label_F8",
   "label_F9", "label_F10", "label_F11", "label_F12", "label_TIL",
   "label_SUB", "label_EQ", "label_LB", "label_RB", "label_BSL", "label_SEM",
   "label_INS", "label_HOME", "label_PGU", "label_END", "label_PGD",
   "label_PRT", "label_SCR", "label_NUM", "label_MUL", "label_ADD",
   "label_RSH", "label_RCT", "label_ABC", "label_SL", "label_KB", "label_FF",
   "stick-rings", "stick-dome", "stick-cup",
   "stick-grip", "stick-rim", "stick-notched",
   "pad-classic", "pad-split", "pad-disc",
   "pad-fight", "pad-square", "pad-sectors",
   "stick-ball", "stick-socket", "pad-soft", "pad-gloss", "stick-handle", "stick-shaft",
   "label_PAD_LB", "label_PAD_RB", "label_LT", "label_RT",
   "label_ZL", "label_ZR", "label_VIEW",
   "label_MENU", "label_START", "label_L2", "label_R2",
   "label_SAVE", "label_LOAD", "label_NEXT", "label_SLOW",
   "label_LEFT_A", "label_LEFT_B", "label_LEFT_X", "label_LEFT_Y",
   "label_RIGHT_A", "label_RIGHT_B", "label_RIGHT_X", "label_RIGHT_Y",
   "label_UL", "label_UR", "label_DL", "label_DR"
};

static bool overlay_art_hex(const char *s, uint32_t *value)
{
   unsigned i;
   uint32_t color = 0;
   for (i = 0; i < 8; i++)
   {
      unsigned digit;
      char c = s[i];
      if (c >= '0' && c <= '9')
         digit = c - '0';
      else if (c >= 'a' && c <= 'f')
         digit = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F')
         digit = c - 'A' + 10;
      else
         return false;
      color = (color << 4) | digit;
   }
   *value = color;
   return s[8] == '/';
}

const char *input_overlay_v2_finish_name(unsigned finish)
{
   static const char *const names[] = {
      "Flat", "Arcade Convex", "Arcade Concave", "Gamepad", "Rubber",
      "Mechanical", "Metallic", "Glass", "Illuminated"
   };
   return finish < sizeof(names) / sizeof(*names) ? names[finish] : "";
}

const char *input_overlay_v2_gradient_name(unsigned mode)
{
   static const char *const modes[] = {
      "Off", "Edge", "Radial", "Down", "Up", "Right", "Left", "Down R", "Down L"
   };
   return mode < sizeof(modes) / sizeof(*modes) ? modes[mode] : "";
}

/* Preview and commit must preserve the same target-specific geometry. */
bool input_overlay_v2_style_apply(struct overlay_v2_style *target,
      const struct overlay_v2_style *source, bool can_change_width)
{
   unsigned width = can_change_width ? source->width : target->width;
   unsigned radius = !strcmp(source->kind, "rounded-rect") &&
         !strcmp(target->kind, "rounded-rect") ? source->radius : target->radius;
   if (target->gloss == source->gloss && target->illumination == source->illumination &&
         target->finish == source->finish && target->fill == source->fill && target->stroke == source->stroke &&
         target->gradient == source->gradient && target->strength == source->strength &&
         target->width == width && target->radius == radius)
      return false;
   target->gloss = source->gloss;
   target->illumination = source->illumination;
   target->finish = source->finish;
   target->fill = source->fill;
   target->stroke = source->stroke;
   target->gradient = source->gradient;
   target->strength = source->strength;
   target->width = width;
   target->radius = radius;
   return true;
}

static bool overlay_art_percent(const char **cursor, uint8_t *out)
{
   const char *s = *cursor;
   unsigned value = 0;
   if (*s++ != '.' || *s < '0' || *s > '9')
      return false;
   do
   {
      value = value * 10 + (*s++ - '0');
      if (value > 100)
         return false;
   } while (*s >= '0' && *s <= '9');
   *out = value;
   *cursor = s;
   return true;
}

/* A separate stationary dial surrounds the rotating pointer. Keep
 * both numbers in the artwork key so differing sweeps never alias. */
static bool overlay_art_dial(const char *s, size_t n, unsigned *angle, unsigned *steps)
{
   size_t i = 5;
   unsigned a = 0, count = 0;
   if (n < 8 || n > 11 || strncmp(s, "dial-", 5))
      return false;
   while (i < n && s[i] >= '0' && s[i] <= '9')
      a = a * 10 + (s[i++] - '0');
   if (!a || a > 360 || i >= n || s[i++] != '-')
      return false;
   while (i < n && s[i] >= '0' && s[i] <= '9')
      count = count * 10 + (s[i++] - '0');
   if (i != n || count < 2 || count > 24 || (count & 1))
      return false;
   *angle = a;
   *steps = count;
   return true;
}

bool input_overlay_v2_style_parse(const char *ref, struct overlay_v2_style *style)
{
   size_t i, n;
   const char *suffix;
   unsigned *percent, sweep, steps;
   bool inverted = false;
   if (!ref || !style)
      return false;
   if (!strncmp(ref, "@shape/", 7))
      ref += 7;
   suffix = strchr(ref, '/');
   n = suffix ? (size_t)(suffix - ref) : strlen(ref);
   for (i = 0; i < sizeof(primitives) / sizeof(primitives[0]); i++)
      if (strlen(primitives[i]) == n && !strncmp(primitives[i], ref, n))
         break;
   if (i == sizeof(primitives) / sizeof(primitives[0]) &&
         !overlay_art_dial(ref, n, &sweep, &steps))
   {
      size_t j;
      for (j = 0; j < sizeof(controls) / sizeof(controls[0]); j++)
         if (strlen(controls[j].name) == n && !strncmp(controls[j].name, ref, n))
            break;
      if (j == sizeof(controls) / sizeof(controls[0]))
         return false;
      inverted = controls[j].inverted;
   }
   memcpy(style->kind, ref, n);
   style->kind[n] = 0;
   style->fill = i == 0 ? 0 : (i == 1 ? 0x282828c4u : 0x282828ffu);
   if (inverted)
      style->fill = 0xd7d7d7ffu;
   style->stroke = inverted ? 0x3f3f3fffu : 0xc0c0c0ffu;
   style->finish = OVERLAY_FINISH_FLAT;
   style->gloss = 50;
   style->illumination = 0;
   style->gradient = OVERLAY_GRADIENT_OFF;
   style->strength = 100;
   style->radius = OVERLAY_V2_DEFAULT_RADIUS; /* Original corner spans 65 of 240 units. */
   style->width = i == 0 ? 2 : 4;
   if (!suffix)
      return true;
   if (!overlay_art_hex(suffix + 1, &style->fill)
         || !overlay_art_hex(suffix + 10, &style->stroke))
      return false;
   suffix += 19;
   percent = &style->width;
   for (;;)
   {
      if (*suffix < '0' || *suffix > '9')
         return false;
      *percent = 0;
      do
      {
         *percent = *percent * 10 + (*suffix++ - '0');
         if (*percent > 100)
            return false;
      } while (*suffix >= '0' && *suffix <= '9');
      if (!*suffix)
         break;
      if (!strncmp(suffix, "/s", 2))
      {
         if (suffix[2] < '0' || suffix[2] >= '0' + OVERLAY_FINISH_COUNT)
            return false;
         style->finish = suffix[2] - '0';
         suffix += 3;
         if (*suffix == '.')
         {
            if (!overlay_art_percent(&suffix, &style->gloss) ||
                  !overlay_art_percent(&suffix, &style->illumination))
               return false;
         }
         else if (!style->finish)
            return false;
         if (!*suffix)
            break;
         if (strncmp(suffix, "/gradient", 9))
            return false;
      }
      if (!strncmp(suffix, "/gradient", 9))
      {
         unsigned strength = 0;
         suffix += 9;
         style->gradient = OVERLAY_GRADIENT_EDGE;
         if (!*suffix)
            break;
         if (*suffix++ != '/' || *suffix < '0' || *suffix >= '0' + OVERLAY_GRADIENT_COUNT)
            return false;
         style->gradient = *suffix++ - '0';
         if (*suffix++ != '/' || *suffix < '1' || *suffix > '9')
            return false;
         while (*suffix >= '0' && *suffix <= '9')
         {
            strength = strength * 10 + (*suffix++ - '0');
            if (strength > 100)
               return false;
         }
         style->strength = strength;
         return !*suffix;
      }
      if (*suffix++ != '/' || percent == &style->radius ||
            strcmp(style->kind, "rounded-rect"))
         return false;
      percent = &style->radius;
   }
   return true;
}

bool input_overlay_v2_style_format(const struct overlay_v2_style *style,
      char *out, size_t size)
{
   struct overlay_v2_style parsed;
   int n;
   if (!style || !out || !size || style->width > 100
         || !memchr(style->kind, 0, sizeof(style->kind))
         || !input_overlay_v2_style_parse(style->kind, &parsed)
         || strcmp(style->kind, parsed.kind))
      return false;
   n = snprintf(out, size, "@shape/%s/%08lx/%08lx/%u", style->kind,
         (unsigned long)style->fill, (unsigned long)style->stroke, style->width);
   if (n < 0 || (size_t)n >= size)
      return false;
   if (!strcmp(style->kind, "rounded-rect") && style->radius != parsed.radius)
   {
      if (style->radius > 100)
         return false;
      out += n;
      size -= n;
      n = snprintf(out, size, "/%u", style->radius);
      if (n < 0 || (size_t)n >= size)
         return false;
   }
   if (style->finish || style->gloss != 50 || style->illumination)
   {
      if (style->finish >= OVERLAY_FINISH_COUNT || size - n <= 3)
         return false;
      out[n++] = '/';
      out[n++] = 's';
      out[n++] = '0' + style->finish;
      out[n] = 0;
      if (style->gloss != 50 || style->illumination)
      {
         if (style->gloss > 100 || style->illumination > 100)
            return false;
         size -= n;
         out += n;
         n = snprintf(out, size, ".%u.%u", (unsigned)style->gloss,
               (unsigned)style->illumination);
         if (n < 0 || (size_t)n >= size)
            return false;
      }
   }
   if (style->gradient >= OVERLAY_GRADIENT_COUNT || style->strength > 100)
      return false;
   if (style->gradient || (style->strength && style->strength != 100))
   {
      unsigned strength = style->strength ? style->strength : 100;
      size -= n;
      if (style->gradient == OVERLAY_GRADIENT_EDGE && strength == 100)
         n = snprintf(out + n, size, "/gradient");
      else
         n = snprintf(out + n, size, "/gradient/%u/%u", (unsigned)style->gradient, strength);
      return n >= 0 && (size_t)n < size;
   }
   return true;
}

/* A quarter-circle centreline with semicircular ends. Insetting the
 * tube keeps the stroke equally wide along the concave edge and tips.
 * Coordinates are relative to the bend centre at (188,188) on a 256 grid. */
static void overlay_art_paddle(uint32_t *pixels, unsigned width, unsigned height,
      bool mirror, float radius, unsigned layers)
{
   unsigned j;
   float outer = 120 + radius, inner = 120 - radius;
   if (radius <= 0)
      return;
   for (j = 0; j < height * 4; j++)
   {
      float y = (j + 0.5f) * 64 / height - 188;
      float left, right, cap;
      unsigned a, b, shift = (j & 3) * 4;
      uint32_t *row = pixels + (j >> 2) * width;
      if (y <= -outer || y >= radius)
         continue;
      if (y >= 0)
      {
         cap = sqrtf(radius * radius - y * y);
         left = -120 - cap;
         right = -120 + cap;
      }
      else
      {
         left = -sqrtf(outer * outer - y * y);
         if (y >= -inner)
            right = -sqrtf(inner * inner - y * y);
         else
            right = sqrtf((outer + y) * (-inner - y));
      }
      a = (unsigned)((mirror ? 68 - right : 188 + left) * width / 64 + 0.5f);
      b = (unsigned)((mirror ? 68 - left : 188 + right) * width / 64 + 0.5f);
      if (a < width * 4)
         row[a >> 2] ^= (gfx_icon_crossing(a) << shift) * layers;
      if (b < width * 4)
         row[b >> 2] ^= (gfx_icon_crossing(b) << shift) * layers;
   }
}

/* Use the shorter axis for both end caps. Offset the scanline
 * coordinates along the long axis by half the straight section. */
static void overlay_art_capsule(uint32_t *pixels, unsigned width, unsigned height,
      int extent, uint32_t layers)
{
   unsigned y, side = width < height ? width : height;
   int radius = (int)side * extent / 16;
   if (radius <= 0)
      return;
   for (y = 0; y < 2 * height; y++)
   {
      int dy = abs((int)(2 * y + 1) - (int)height * 2) - (int)(height - side) * 2;
      int lo = 0, hi = radius;
      unsigned left, right;
      uint32_t *row, mask;
      dy = dy > 0 ? dy * 8 : 0;
      if (dy > radius)
         continue;
      while (lo < hi)
      {
         int mid = (lo + hi + 1) / 2;
         if ((unsigned)mid * mid <= (unsigned)radius * radius - (unsigned)dy * dy)
            lo = mid;
         else
            hi = mid - 1;
      }
      left = (side * 16 - lo + 7) / 16;
      right = 2 * width - left;
      row = pixels + (y >> 1) * width;
      mask = layers << ((y & 1) * 8);
      row[left >> 1] ^= mask * ((left & 1) ? 0xccu : 0xffu);
      if (right < 2 * width)
         row[right >> 1] ^= mask * ((right & 1) ? 0xccu : 0xffu);
   }
}

/* Mark a rounded box on the original 2x2 grid. Duplicate each sample
 * into a 2x2 block so the contour resolver can blend both layers. */
static void overlay_art_box(uint32_t *pixels, unsigned width, unsigned height,
      int extent, int flat, uint32_t layers)
{
   unsigned y;
   if (extent <= 0)
      return;
   for (y = 0; y < 2 * height; y++)
   {
      int dy = abs((int)((2 * y + 1) * 2048 / height) - 4096);
      int x = extent;
      unsigned left, right;
      uint32_t *row;
      uint32_t mask;
      if (dy > extent)
         continue;
      if (dy > flat)
      {
         int radius = extent - flat;
         int limit = radius * radius - (dy - flat) * (dy - flat);
         int lo = 0, hi = radius;
         while (lo < hi)
         {
            int mid = (lo + hi + 1) / 2;
            if (mid * mid <= limit)
               lo = mid;
            else
               hi = mid - 1;
         }
         x = flat + lo;
      }
      /* Invert floor((2*s+1)*2048/width) for the inclusive interval
       * [4096-x,4096+x]. The first excluded sample can be off the row. */
      left  = ((4096 - x) * width + 2047) >> 12;
      right = ((4097 + x) * width + 2047) >> 12;
      if (left == right)
         continue;
      row = pixels + (y >> 1) * width;
      mask = layers << ((y & 1) * 8);
      row[left >> 1] ^= mask * ((left & 1) ? 0xccu : 0xffu);
      if (right < 2 * width)
         row[right >> 1] ^= mask * ((right & 1) ? 0xccu : 0xffu);
   }
}

/* Three or four colours share a 4x2 sample grid. Each byte holds
 * one contour so crossings and resolved pixels use the same storage. */
static void overlay_art_resolve_palette(struct texture_image *image,
      const uint32_t *colors, unsigned width, unsigned height)
{
   unsigned x, y, rs = image->supports_rgba ? 0 : 16;
   for (y = 0; y < height; y++)
   {
      uint32_t *row = image->pixels + y * width;
      uint32_t state = 0;
      for (x = 0; x < width; x++)
      {
         uint32_t mask = row[x] ^ state;
         bool uniform = !row[x];
         unsigned left = 255, a = 0, r = 0, g = 0, b = 0;
         unsigned i = OVERLAY_PATH_COLORS;
         state = gfx_icon_carry(mask);
         while (i && left && mask)
         {
            uint32_t color = colors[--i];
            unsigned bits = (mask >> (i * 8)) & left;
            unsigned weight = gfx_icon_samples(bits) * (color & 255);
            left ^= bits;
            a += weight;
            r += weight * (color >> 24);
            g += weight * ((color >> 16) & 255);
            b += weight * ((color >> 8) & 255);
         }
         row[x] = a ? (((a + 4u) / 8) << 24) | ((r / a) << rs)
               | ((g / a) << 8) | ((b / a) << (16 - rs)) : 0;
         if (uniform)
            while (x + 1 < width && !row[x + 1])
            {
               row[x + 1] = row[x];
               x++;
            }
      }
   }
   image->width = width;
   image->height = height;
   image->pix10 = false;
}

/* Read the preset directly, retaining only the first and previous
 * vertices. Even-odd coverage handles holes regardless of winding. */
static bool overlay_art_path(const char *p, uint32_t *pixels,
      unsigned width, unsigned height, uint32_t *colors, unsigned rows)
{
   static const char digits[] = OVERLAY_PATH_DIGITS;
   unsigned remaining = OVERLAY_PATH_LIMIT, shift = 0, layer = 0;
   for (;;)
   {
      unsigned n = 0;
      int first_x = 0, first_y = 0, x = 0, y = 0;
      while (*p && *p != '.' && *p != '/')
      {
         unsigned j, v = 0;
         if (remaining < 4)
            return false;
         remaining -= 4;
         for (j = 0; j < 4; j++)
         {
            const char *d;
            if (!*p || !(d = strchr(digits, *p++)))
               return false;
            v = (v << 6) | (unsigned)(d - digits);
         }
         if (n++)
            overlay_art_edge(pixels, width, height, shift, rows, x, y, v >> 12, v & 4095);
         else
         {
            first_x = v >> 12;
            first_y = v & 4095;
         }
         x = v >> 12;
         y = v & 4095;
      }
      if (n < 3)
         return false;
      overlay_art_edge(pixels, width, height, shift, rows, x, y, first_x, first_y);
      if (!*p)
         return true;
      if (*p == '/')
      {
         if (++layer >= OVERLAY_PATH_COLORS || remaining < 15
               || strncmp(p, "/path/", 6)
               || !overlay_art_hex(p + 6, colors + layer))
            return false;
         shift += rows * 4;
         remaining -= 15;
         p += 15;
         continue;
      }
      if (!remaining)
         return false;
      remaining--;
      p++;
   }
}

/* Glyph paths use a 64-unit grid. Toggle ink samples directly in the
 * round button's coverage buffer, including the holes in outlined symbols. */
static void overlay_art_button_mark(const char *kind, uint32_t *pixels,
      unsigned width, unsigned height)
{
   static const uint8_t c[] = {
      21, 44,20, 40,24, 36,21, 30,21, 26,24, 24,29, 24,35, 26,40,
      30,43, 36,43, 40,40, 44,44, 38,48, 29,48, 22,44, 18,36,
      18,28, 22,20, 29,16, 38,16, 42,18, 0 };
   static const uint8_t z[] = {
      10, 20,16, 44,16, 44,21, 27,43, 44,43, 44,48, 20,48, 20,43,
      37,21, 20,21, 0 };
   static const uint8_t triangle[] = {
      3, 32,12, 52,47, 12,47, 3, 32,21, 44,42, 20,42, 0 };
   static const uint8_t square[] = {
      4, 16,16, 48,16, 48,48, 16,48, 4, 21,21, 43,21, 43,43, 21,43, 0 };
   static const uint8_t cross[] = {
      12, 16,20, 20,16, 32,28, 44,16, 48,20, 36,32, 48,44, 44,48,
      32,36, 20,48, 16,44, 28,32, 0 };
   static const uint8_t roman_one[] = {
      4, 29,16, 35,16, 35,48, 29,48, 0 };
   static const uint8_t roman_two[] = {
      4, 22,16, 28,16, 28,48, 22,48,
      4, 36,16, 42,16, 42,48, 36,48, 0 };
   static const uint8_t roman_three[] = {
      4, 17,16, 23,16, 23,48, 17,48,
      4, 29,16, 35,16, 35,48, 29,48,
      4, 41,16, 47,16, 47,48, 41,48, 0 };
   static const uint8_t roman_four[] = {
      4, 14,16, 20,16, 20,48, 14,48,
      7, 24,16, 30,16, 38,39, 46,16, 52,16, 41,48, 35,48, 0 };
   static const uint8_t roman_five[] = {
      7, 17,16, 24,16, 32,39, 40,16, 47,16, 35,48, 29,48, 0 };
   static const uint8_t roman_six[] = {
      7, 12,16, 18,16, 26,39, 34,16, 40,16, 29,48, 23,48,
      4, 44,16, 50,16, 50,48, 44,48, 0 };
   static const uint8_t d[] = {
      8, 20,16, 32,16, 40,19, 45,26, 45,38, 40,45, 32,48, 20,48,
      8, 26,21, 32,21, 37,24, 39,29, 39,35, 37,40, 32,43, 26,43, 0 };
   static const uint8_t one[] = {
      11, 21,23, 31,16, 36,16, 36,43, 44,43, 44,48, 21,48, 21,43,
      30,43, 30,23, 24,27, 0 };
   static const uint8_t two[] = {
      23, 20,23, 24,18, 30,16, 36,16, 42,19, 44,24, 44,28, 41,33,
      29,43, 44,43, 44,48, 20,48, 20,44, 36,30, 38,27, 38,24,
      36,22, 33,21, 30,21, 27,22, 24,26, 22,25, 21,24, 0 };
   /* Narrow letters compensate for the wide shoulder buttons. */
   static const uint8_t left[] = {
      6, 26,15, 30,15, 30,43, 39,43, 39,49, 26,49, 0 };
   static const uint8_t right[] = {
      11, 25,15, 34,15, 38,20, 38,29, 35,34, 40,49, 35,49, 31,35,
      29,35, 29,49, 25,49,
      6, 29,21, 33,21, 34,23, 34,27, 33,29, 29,29, 0 };
   static const uint8_t up[] = { 3, 32,14, 50,44, 14,44, 0 };
   static const uint8_t down[] = { 3, 32,50, 50,20, 14,20, 0 };
   static const uint8_t west[] = { 3, 14,32, 44,14, 44,50, 0 };
   static const uint8_t east[] = { 3, 50,32, 20,14, 20,50, 0 };
   static const uint8_t screens[] = {
      4, 17,12, 47,12, 47,30, 17,30, 4, 21,16, 43,16, 43,26, 21,26,
      4, 17,34, 47,34, 47,52, 17,52, 4, 21,38, 43,38, 43,48, 21,48, 0 };
   const uint8_t *p = !strcmp(kind, "button_screens") ? screens :
         !strcmp(kind, "button_c_up") ? up :
         !strcmp(kind, "button_c_down") ? down :
         !strcmp(kind, "button_c_left") ? west :
         !strcmp(kind, "button_c_right") ? east :
         !strcmp(kind, "button_i") ? roman_one :
         !strcmp(kind, "button_ii") ? roman_two :
         !strcmp(kind, "button_iii") ? roman_three :
         !strcmp(kind, "button_iv") ? roman_four :
         !strcmp(kind, "button_v") ? roman_five :
         !strcmp(kind, "button_vi") ? roman_six :
         !strcmp(kind, "button_d") ? d :
         !strcmp(kind, "button_1") ? one :
         !strcmp(kind, "button_2") ? two :
         !strcmp(kind, "button_l") ? left :
         !strcmp(kind, "button_r") ? right :
         !strcmp(kind, "button_c") ? c :
         !strcmp(kind, "button_z") ? z :
         !strcmp(kind, "button_triangle") ? triangle :
         !strcmp(kind, "button_square") ? square : cross;
   if (!strcmp(kind, "button_circle"))
   {
      overlay_art_box(pixels, width, height, 2304, 0, 0x10000u);
      overlay_art_box(pixels, width, height, 1664, 0, 0x10000u);
      return;
   }
   while (*p)
   {
      unsigned n = *p++;
      const uint8_t *prev = p + (n - 1) * 2;
      for (; n; n--, p += 2)
      {
         overlay_art_edge(pixels, width, height, 16, 4,
               prev[0] * 64, prev[1] * 64, p[0] * 64, p[1] * 64);
         prev = p;
      }
   }
}

/* Use one glyph on narrow keys. The last two slots in the legend
 * alphabet (~ and !) draw Backspace and Shift. */
static const char *overlay_art_key_legend(const char *text)
{
   static const struct { const char *name, *glyph; } keys[] = {
      { "LEFT_A", "<A" }, { "LEFT_B", "<B" }, { "LEFT_X", "<X" }, { "LEFT_Y", "<Y" },
      { "RIGHT_A", "A>" }, { "RIGHT_B", "B>" }, { "RIGHT_X", "X>" }, { "RIGHT_Y", "Y>" },
      { "LEFT", "<" }, { "RIGHT", ">" }, { "UP", "^" }, { "DOWN", "v" },
      { "QUO", "'" }, { "COM", "," }, { "DOT", "." }, { "SL", "/" },
      { "DIV", "/" }, { "MUL", "*" }, { "SUB", "-" }, { "ADD", "+" },
      { "PAD_LB", "LB" }, { "PAD_RB", "RB" },
      { "LB", "[" }, { "RB", "]" }, { "SEM", ";" }, { "EQ", "=" },
      { "BSL", "\\" }, { "TIL", "`" }, { "BS", "~" }, { "SH", "!" }
   };
   unsigned i;
   for (i = 0; i < sizeof(keys) / sizeof(*keys); i++)
      if (!strcmp(text, keys[i].name))
         return keys[i].glyph;
   return text;
}

/* Fixed console legends. Each column encodes seven rows, top bit first.
 * Mark the vertical edges straight into the button's ink coverage layer. */
static void overlay_art_legend(const char *name, uint32_t *pixels,
      unsigned width, unsigned height)
{
   static const char alphabet[] = "ABCEFGHILOPRSTUV^v1234XYWKDNJMQZ056789<>',./*-+[];=\\`~!";
   static const uint8_t columns[][5] = {
      {63,72,72,72,63}, {127,73,73,73,54}, {62,65,65,65,34},
      {127,73,73,73,65}, {127,72,72,72,64}, {62,65,73,73,46},
      {127,8,8,8,127}, {0,65,127,65,0}, {127,1,1,1,1}, {62,65,65,65,62},
      {127,72,72,72,48}, {127,72,76,74,49}, {49,73,73,73,70},
      {64,64,127,64,64}, {126,1,1,1,126}, {120,6,1,6,120},
      {16,32,127,32,16}, {4,2,127,2,4},
      {0,33,127,1,0}, {33,67,69,73,49}, {34,65,73,73,54}, {12,20,36,127,4},
      {99,20,8,20,99}, {96,16,15,16,96}, {126,1,14,1,126}, {127,8,20,34,65},
      {127,65,65,34,28}, {127,48,8,6,127},
      {2,1,1,126,64}, {127,32,16,32,127}, {62,65,69,66,61}, {67,69,73,81,97},
      {62,69,73,81,62}, {114,81,81,81,78}, {62,73,73,73,6},
      {64,67,68,72,112}, {54,73,73,73,54}, {48,73,73,73,62},
      {8,28,42,8,8}, {8,8,42,28,8}, {0,0,96,0,0}, {0,1,6,0,0},
      {0,6,6,0,0}, {2,4,8,16,32}, {20,8,62,8,20}, {8,8,8,8,8},
      {8,8,62,8,8}, {0,127,65,65,0}, {0,65,65,127,0}, {0,1,54,0,0},
      {20,20,20,20,20}, {32,16,8,4,2}, {0,64,32,0,0},
      {8,20,34,34,62}, {16,47,65,47,16}
   };
   const char *text = overlay_art_key_legend(name);
   const char *suffix = strchr(text, '_');
   int cells = (int)(suffix ? (size_t)(suffix - text) + 1 : strlen(text)) * 6 - 1;
   int step = cells == 5 ? 320 : cells > 20 ? 3200 / cells : cells == 11 ? 224 : 154;
   int row_step = !strcmp(text, "BRAKE") || !strcmp(text, "GAS") ||
         !strcmp(text, "THROTTLE") ? 100 :
         !strcmp(text, "HANDBRAKE") ? 216 : 300;
   int x = (4096 - cells * step) / 2;
   for (; *text; text++, x += 6 * step)
   {
      const char *letter = strchr(alphabet, text == suffix ?
            (text[1] == 'U' ? '^' : 'v') : *text);
      unsigned row, col;
      if (!letter)
         continue;
      for (row = 0; row < 7; row++)
      {
         bool inside = false;
         for (col = 0; col <= 5; col++)
         {
            bool set = col < 5 && (columns[letter - alphabet][col] & (64 >> row));
            if (inside != set)
            {
               int x0 = x + col * step;
               int y0 = 2048 - 7 * row_step / 2 + row * row_step;
               overlay_art_edge(pixels, width, height, 16, 4, x0, y0, x0, y0 + row_step);
               inside = set;
            }
         }
      }
      if (text == suffix)
         break;
   }
}

static uint32_t overlay_art_tint(uint32_t pixel, uint32_t ink, unsigned a)
{
   unsigned b = 256 - a;
   return (pixel & 0xff000000u)
      | ((((pixel & 0xff00ff) * b + (ink & 0xff00ff) * a) >> 8) & 0xff00ff)
      | ((((pixel & 0xff00) * b + (ink & 0xff00) * a) >> 8) & 0xff00);
}

/* Measure the cap profile in normalized half-widths.
 * Shade the resolved texture once. Coverage, legends and hitboxes survive. */
static float overlay_cap_band(float distance, float sharpness)
{
   float a = 1.0f - fabsf(distance) * sharpness;
   return a > 0 ? a * a : 0;
}

static void overlay_art_finish(struct texture_image *image,
      const struct overlay_v2_style *style, enum overlay_art_layer layer)
{
   const char *kind = style->kind;
   unsigned x, y, w = image->width, h = image->height;
   float sx = 2.0f / w, sy = 2.0f / h;
   float gloss = (style->gloss - 50) * 0.02f;
   float glow = style->illumination * 0.01f;
   bool knob = !strcmp(kind, "knob");
   float detail = MIN(1.0f, MAX(0.0f, (MIN(w, h) - 64.0f) / 96.0f));
   bool capsule = !strcmp(kind, "capsule");
   bool paddle = !strncmp(kind, "paddle-", 7);
   bool mirror = !strcmp(kind, "paddle-left");
   bool diamond = !strcmp(kind, "diamond");
   bool hex = !strcmp(kind, "hexagon");
   bool oct = !strcmp(kind, "octagon");
   float flat = !strcmp(kind, "square") ? 1.0f :
         !strcmp(kind, "rounded-rect") ? 1.0f - style->radius * 0.01f :
         !strncmp(kind, "label_", 6) || !strcmp(kind, "keycap") ||
         !strncmp(kind, "fader-", 6) ? 0.75f : 0;
   for (y = 0; y < h; y++)
   {
      float v = (y + 0.5f) * sy - 1.0f;
      uint32_t *p = image->pixels + y * w;
      for (x = 0; x < w; x++)
      {
         float u, a, b, r, light, shade, glint;
         if (!(p[x] >> 24))
            continue;
         u = (x + 0.5f) * sx - 1.0f;
         a = fabsf(u);
         b = fabsf(v);
         if (paddle)
         {
            float px = (mirror ? -u : u) * 128 - 60;
            float py = v * 128 - 60;
            if (py >= 0)
               r = sqrtf((px+120)*(px+120) + py*py) / 57;
            else if (px >= 0)
               r = sqrtf(px*px + (py+120)*(py+120)) / 57;
            else
               r = fabsf(sqrtf(px*px + py*py) - 120) / 57;
         }
         else if (diamond)
            r = a + b;
         else if (hex)
            r = MAX(b * 1.155f, a + b * 0.577f);
         else if (oct)
            r = MAX(MAX(a, b), (a + b) * 0.706f);
         else if (capsule)
         {
            if (w > h)
               a = MAX(0, 1 + (a - 1) * w / h);
            else
               b = MAX(0, 1 + (b - 1) * h / w);
            r = sqrtf(a*a + b*b);
         }
         else if (flat && (a <= flat || b <= flat))
            r = MAX(a, b);
         else
            r = flat + sqrtf((a-flat)*(a-flat) + (b-flat)*(b-flat));
         /* Partition the rest image at the dark seam. Each covered texel
          * belongs to exactly one layer, even on translucent buttons. */
         if ((layer == OVERLAY_ART_RIM && r <= 0.76f) ||
               (layer == OVERLAY_ART_CAP && r > 0.76f))
         {
            p[x] = 0;
            continue;
         }
         /* The painted indicator sits on top of the machined face. */
         if (knob && (style->finish == OVERLAY_FINISH_KEY ||
               style->finish == OVERLAY_FINISH_METAL) &&
               a <= 0.0625f && v >= -0.766f && v <= -0.148f)
            continue;
         light = -0.36f*u - 0.74f*v;
         glint = overlay_cap_band((u+0.29f)*(u+0.29f) +
               2.8f*(v+0.43f)*(v+0.43f), 8);
         switch (style->finish)
         {
            case OVERLAY_FINISH_FLAT:
               shade = 0;
               break;
            case OVERLAY_FINISH_CONVEX:
            case OVERLAY_FINISH_CONCAVE:
               if (r > 0.76f)
                  shade = light * 0.48f + 0.32f * overlay_cap_band(r-0.86f, 19);
               else if (style->finish == OVERLAY_FINISH_CONCAVE)
                  shade = -light * 0.47f - 0.19f + 0.37f * overlay_cap_band(r-0.65f, 12);
               else
                  shade = light * 0.29f - 0.38f*r*r + 0.75f*glint
                        + 0.32f * overlay_cap_band(r-0.64f, 27) * fabsf(light);
               shade -= 0.82f * overlay_cap_band(r-0.76f, 13);
               break;
            case OVERLAY_FINISH_GAMEPAD:
               shade = light * 0.20f + 0.34f*glint - 0.5f*r*r*r*r;
               break;
            case OVERLAY_FINISH_RUBBER:
               shade = light * 0.13f - 0.24f*r*r + 0.065f;
               break;
            case OVERLAY_FINISH_KEY:
               if (knob)
               {
                  /* A continuous lip, recessed channel and outer shoulder. */
                  shade = light * (r < 0.68f ? 0.12f : 0.54f) - 0.12f*r
                        + (0.32f + 0.29f*light) * overlay_cap_band(r-0.665f, 27)
                        - 0.89f * overlay_cap_band(r-0.695f, 21)
                        + (0.18f - 0.15f*light) * overlay_cap_band(r-0.725f, 30);
                  break;
               }
               shade = r < 0.68f ? light * 0.08f :
                     light * 0.57f - 0.22f + 0.24f * overlay_cap_band(r-0.7f, 20);
               break;
            case OVERLAY_FINISH_METAL:
               if (knob)
               {
                  /* Paired cuts and highlights follow the turning radius.
                   * Fade fine tooling below the resolution of the cap. */
                  float phase = r * 15;
                  float t = phase - floorf(phase);
                  float cut = overlay_cap_band(t-0.42f, 3.2f);
                  float ridge = overlay_cap_band(t-0.67f, 3.5f);
                  shade = 0.14f + 0.37f * (u*u-v*v) / (0.015f+u*u+v*v);
                  if (r < 0.79f)
                     shade += detail * (0.21f*ridge - 0.31f*cut);
                  shade += 0.32f * overlay_cap_band(r-0.787f, 36)
                        - 0.83f * overlay_cap_band(r-0.815f, 20)
                        + 0.22f * overlay_cap_band(r-0.851f, 38);
                  break;
               }
               shade = 0.09f + 0.42f * (u*u-v*v) / (0.01f+u*u+v*v)
                     + 0.055f * cosf(r * 104) - 0.47f * overlay_cap_band(r-0.82f, 14);
               break;
            case OVERLAY_FINISH_GLASS:
               shade = 0.48f*glint + 0.21f*v - 0.09f - 0.3f*r*r*r +
                     0.45f * MIN(1, MAX(0, 0.5f + (0.21f*u*u-0.15f-v)/sy));
               break;
            default:
               shade = 0.49f - 0.84f*r + 0.85f * overlay_cap_band(r-0.8f, 14);
               break;
         }
         /* Scale reflections separately from the housing shadow. */
         if (gloss < 0 && shade > 0)
            shade *= 1 + gloss;
         else if (gloss > 0)
            shade += gloss * (0.56f*glint + 0.29f * overlay_cap_band(r-0.86f, 16));
         if (glow > 0)
            shade += glow * (0.58f * MAX(0, 1-r*r) +
                  0.32f * overlay_cap_band(r-0.81f, 12));
         p[x] = overlay_art_tint(p[x], shade > 0 ? 0xffffff : 0,
               (unsigned)(MIN(fabsf(shade), 0.88f) * 256));
      }
   }
}

/* Fade the stroke into the face from each silhouette edge. Alpha is
 * immutable so all four sweeps can use the destination as their mask. */
static void overlay_art_gradient(struct texture_image *image, const struct overlay_v2_style *style)
{
   uint32_t stroke = style->stroke;
   unsigned w = image->width, h = image->height, pass;
   unsigned reach = (w < h ? w : h) / 4 + 1;
   unsigned rs = image->supports_rgba ? 0 : 16;
   uint32_t ink = ((stroke >> 24) << rs) | ((stroke >> 8) & 0xff00)
         | (((stroke >> 8) & 255) << (16 - rs));
   unsigned peak = (style->strength * 256u + 50) / 100;
   if (style->gradient != OVERLAY_GRADIENT_EDGE)
   {
      unsigned x, y;
      unsigned wx = w > 1 ? w - 1 : 1, hy = h > 1 ? h - 1 : 1;
      for (y = 0; y < h; y++)
      {
         uint32_t *p = image->pixels + y * w;
         for (x = 0; x < w; x++)
         {
            unsigned a;
            if (!(p[x] >> 24))
               continue;
            switch (style->gradient)
            {
               case OVERLAY_GRADIENT_RADIAL:
               {
                  float dx = w > 1 ? 2.0f * x / wx - 1 : 0;
                  float dy = h > 1 ? 2.0f * y / hy - 1 : 0;
                  float r = sqrtf(dx * dx + dy * dy);
                  a = r >= 1 ? peak : (unsigned)(r * peak);
                  break;
               }
               case OVERLAY_GRADIENT_UP: a = (hy - y) * peak / hy; break;
               case OVERLAY_GRADIENT_DOWN: a = y * peak / hy; break;
               case OVERLAY_GRADIENT_LEFT: a = (wx - x) * peak / wx; break;
               case OVERLAY_GRADIENT_DOWN_RIGHT:
                  a = (x * peak / wx + y * peak / hy) / 2;
                  break;
               case OVERLAY_GRADIENT_DOWN_LEFT:
                  a = ((wx - x) * peak / wx + y * peak / hy) / 2;
                  break;
               default: a = x * peak / wx; break;
            }
            p[x] = overlay_art_tint(p[x], ink, a);
         }
      }
      return;
   }
   for (pass = 0; pass < 4; pass++)
   {
      unsigned lines = pass < 2 ? h : w;
      unsigned length = pass < 2 ? w : h;
      unsigned stride = pass < 2 ? 1 : w;
      unsigned i;
      for (i = 0; i < lines; i++)
      {
         unsigned j, dist = 0, start = pass < 2 ? i * w : i;
         for (j = 0; j < length; j++)
         {
            unsigned k = pass & 1 ? length - 1 - j : j;
            uint32_t *p = image->pixels + start + k * stride;
            if (!(*p >> 24))
               dist = 0;
            else if (dist < reach)
            {
               unsigned a = (reach - dist++) * (peak * 3 / 4) / reach;
               *p = overlay_art_tint(*p, ink, a);
            }
         }
      }
   }
}

static float overlay_cap_unit(float v)
{
   return v < 0 ? 0 : v > 1 ? 1 : v;
}

/* Filter small relief details over at least two destination pixels. */
static float overlay_cap_coverage(float distance, float softness, float scale)
{
   float t = overlay_cap_unit(0.5f - 0.5f * distance /
         (softness * scale > 1 ? softness : 1 / scale));
   return t*t*(3 - 2*t);
}

/* Signed distance to a rounded rectangle, given offsets from its edges. */
static float overlay_cap_box(float x, float y, float corner)
{
   float a = x + corner, b = y + corner;
   if (a <= 0 || b <= 0)
      return x > y ? x : y;
   return (float)sqrt(a*a + b*b) - corner;
}

/* Fold into one octant for identical relief on all four arms. Shade
 * straight-alpha pixels directly in the destination, including borrowed tiles. */
static void overlay_art_cap(struct texture_image *image,
      const struct overlay_v2_style *s, unsigned width, unsigned height)
{
   bool pad = !strncmp(s->kind, "pad-", 4);
   const char *name = s->kind + (pad ? 4 : 6);
   bool handle = !strcmp(name, "handle"), shaft = !strcmp(name, "shaft");
   bool ball = !strcmp(name, "ball"), socket_base = !strcmp(name, "socket");
   bool soft = !strcmp(name, "soft"), gloss = !strcmp(name, "gloss");
   bool split = !strcmp(name, "split"), classic = !strcmp(name, "classic");
   bool fight = !strcmp(name, "fight"), square = !strcmp(name, "square");
   bool sectors = !strcmp(name, "sectors"), rings = !strcmp(name, "rings");
   bool dome = !strcmp(name, "dome"), grip = !strcmp(name, "grip");
   bool rim = !strcmp(name, "rim"), notched = !strcmp(name, "notched");
   float scale = (width < height ? width : height) * 0.5f;
   float bevel = 0.025f + 0.015f*s->width;
   unsigned row, col;
   image->width = width;
   image->height = height;
   image->pix10 = false;
   for (row = 0; row < height; row++)
   {
      float y = (2.0f * row + 1) / height - 1;
      for (col = 0; col < width; col++)
      {
         float x = (2.0f * col + 1) / width - 1;
         float ax = fabsf(x), ay = fabsf(y);
         float hi = ax > ay ? ax : ay, lo = ax > ay ? ay : ax;
         float r = sqrtf(x*x + y*y), light = -0.45f*x - 0.8f*y;
         float edge = r - 0.96f, tone = 0.15f + light * 0.14f;
         float ink, alpha, fill;
         unsigned k;
         uint32_t pixel;
         if (split)
         {
            /* Light each key in its own frame. Round the tip and blend
             * the diagonal into the sides at a constant bevel width. */
            float body = overlay_cap_box(hi - 0.94f, lo - 0.32f, 0.14f);
            float tip = (sqrtf(lo*lo + 0.0064f) + 0.085f - hi) * 0.707107f;
            float blend = overlay_cap_unit(1 - fabsf(body - tip) / 0.09f);
            float depth;
            edge = (body > tip ? body : tip) + 0.0225f*blend*blend;
            depth = -edge / bevel;
            light = 0;
            tone = 0.12f + 0.13f*hi - 0.65f*lo*lo
                  + 0.30f*overlay_cap_unit(1 - fabsf(depth - 0.84f)*1.6f);
         }
         else if (pad)
         {
            float arm = overlay_cap_box(hi - (fight ? 0.61f : gloss ? 0.82f : 0.94f),
                  lo - (fight ? 0.22f : 0.33f), classic ? 0.055f : 0.13f);
            if (classic || soft)
               edge = arm;
            if (square || sectors)
            {
               float key = sectors
                     ? overlay_cap_box(fabsf(hi-0.545f)-0.335f, lo-0.175f, 0.175f)
                     : overlay_cap_box(fabsf(hi-0.65f)-0.16f, lo-0.067f, 0.054f);
               float face = sectors ? 0.48f + 0.14f*hi : 0.68f;
               float inset = sectors ? 0.032f : 0.024f;
               if (square)
               {
                  float along = (hi+lo)*0.707107f;
                  float across = (hi-lo)*0.707107f;
                  float arrow = across - (0.84f-along)*0.58f;
                  float back = 0.61f-along;
                  edge = overlay_cap_box(hi-0.94f, lo-0.94f, 0.52f);
                  tone += (-0.68f-tone)*overlay_cap_coverage(
                        arrow > back ? arrow : back, 0.007f, scale);
                  tone += (0.56f + light - 7*r*r - tone) *
                        overlay_cap_coverage(r-0.35f, 0.014f, scale);
               }
               else
               {
                  float slot = overlay_cap_box(fabsf(hi-0.66f)-0.095f, lo-0.021f, 0.02f);
                  tone += 0.19f - 0.37f*light;
                  face -= 1.15f*overlay_cap_coverage(slot, 0.008f, scale);
               }
               tone += (-0.53f-tone)*overlay_cap_coverage(key-inset, 0.009f, scale);
               tone += (face-tone)*overlay_cap_coverage(key, 0.012f, scale);
               tone += 0.31f*overlay_cap_coverage(fabsf(key+0.021f)-0.009f, 0.012f, scale);
            }
            else if (arm < 0)
            {
               tone += 0.12f + (0.32f + light * 0.5f) *
                     overlay_cap_unit(1 - fabsf(arm + 0.055f) * 24);
               if (arm > -0.025f)
                  tone -= 0.56f;
            }
            else if (arm < 0.033f)
               tone -= 0.55f;
            if ((classic || fight) && hi > (fight ? 0.72f : 0.56f)
                  && lo < ((fight ? 0.86f : 0.76f) - hi) * 0.8f)
               tone = 0.94f;
            if (gloss)
               tone += arm < 0 ? 0.36f*overlay_cap_unit(1-5*y*y-2*x*x) : -0.5f;
            if (classic && r < 0.16f)
               tone = 0.12f - light * 2;
         }
         else if (shaft)
         {
            edge = overlay_cap_box(ax-0.98f, ay-0.18f, 0.17f);
            tone = 0.18f + 0.67f*overlay_cap_unit(1-10*fabsf(y+0.045f));
         }
         else if (handle)
         {
            float u = fabsf(x + 0.14f*y);
            float waist = sqrtf(y*y + 0.04f);
            float inset = overlay_cap_box(u - 0.16f, fabsf(y+0.51f) - 0.22f, 0.08f);
            edge = overlay_cap_box(u - (0.30f + 0.15f*waist), ay - 0.96f, 0.20f);
            tone = 0.28f * overlay_cap_coverage(fabsf(edge+0.12f) - 0.025f, 0.04f, scale);
            tone += (1-tone) * overlay_cap_coverage(inset, 0.022f, scale);
         }
         else if (ball)
         {
            float u = x + 0.31f, v = y + 0.45f;
            float spot = overlay_cap_unit(1 - 14*u*u - 29*v*v);
            float sheen = overlay_cap_unit(1 - 2*u*u - 3*v*v);
            tone = 0.35f*light - 0.38f*r*r + 0.36f*sheen
                  + 0.62f*spot*spot + 0.4f*overlay_cap_unit((r-0.8f)*9);
         }
         else if (socket_base)
         {
            float lip = overlay_cap_coverage(fabsf(r-0.61f) - 0.022f, 0.022f, scale);
            float rim_light = overlay_cap_coverage(fabsf(r-0.87f) - 0.016f, 0.018f, scale);
            tone = -0.76f + (0.85f + 0.13f*light) *
                  overlay_cap_coverage(0.59f-r, 0.022f, scale);
            tone += (lip + rim_light) * (0.16f + light*0.23f);
         }
         else if (rings)
         {
            /* Four recessed grooves with a narrow raised inner lip. */
            float d = r - 0.2f*floorf(5*r + 0.5f);
            tone += 0.19f - 0.19f*r*r;
            if (r > 0.10f && r < 0.90f)
            {
               tone -= 0.77f*overlay_cap_coverage(fabsf(d)-0.018f, 0.012f, scale);
               tone += 0.38f*overlay_cap_coverage(fabsf(d+0.039f)-0.011f, 0.012f, scale);
            }
         }
         else if (dome)
            tone += 0.46f - 0.78f*r*r + light*0.25f;
         else if (grip)
         {
            float u = x*9 - floorf(x*9) - 0.5f;
            float v = y*9 - floorf(y*9) - 0.5f;
            if (r < 0.84f)
               tone += (0.32f - v) * overlay_cap_unit(2 - 16*(u*u+v*v));
         }
         else if (r < 0.68f)
         {
            tone += rim ? 0.22f + light*0.32f : -0.39f*light;
            if (notched && lo < 0.019f && hi > 0.32f)
               tone = -0.65f;
         }
         else if (rim)
            tone += 0.17f + 0.19f*cosf(r*112);
         else
            tone += (0.32f+light*0.34f)*overlay_cap_unit(1-fabsf(r-0.8f)*8);
         if (edge > -bevel)
            tone -= (0.78f-light*0.4f)*overlay_cap_unit(1+edge/bevel);
         ink = overlay_cap_unit(tone)*(s->stroke & 255);
         fill = (1-overlay_cap_unit(tone))*(s->fill & 255);
         alpha = (ink+fill) * (handle || socket_base
               ? overlay_cap_coverage(edge, 0.005f, scale)
               : overlay_cap_unit(0.5f-edge*scale));
         pixel = (uint32_t)(alpha+0.5f) << 24;
         if (pixel)
            for (k = 0; k < 3; k++)
            {
               unsigned shift = 24 - k*8;
               float c = (ink*((s->stroke >> shift)&255) +
                     fill*((s->fill >> shift)&255))/(ink+fill);
               pixel |= (uint32_t)(c*overlay_cap_unit(1+tone)+0.5f)
                     << (image->supports_rgba ? k*8 : 16-k*8);
            }
         image->pixels[row*width+col] = pixel;
      }
   }
}

#include "overlay_v2_keyboard.inc"

static bool overlay_art_render(struct texture_image *image, const char *name,
      unsigned width, unsigned height, uint32_t *tile, enum overlay_art_layer layer)
{
   struct overlay_v2_style style;
   const struct overlay_contour_art *art = NULL;
   size_t i;
   if (!name || width > 4096 || height > 4096 || ((width == 0) != (height == 0)))
      return false;
   if (!strncmp(name, "@shape/", 7))
      name += 7;
   if (!strncmp(name, "keyboard/", 9))
      return layer == OVERLAY_ART_KEY_PAIR
            ? (!width && !tile && input_overlay_v2_render_keyboard(image, name + 9, true, OVERLAY_KEYBOARD_CLASSIC))
            : overlay_keyboard_render(image, name + 9, width, height, tile, false, false, OVERLAY_KEYBOARD_CLASSIC);
   if (!strncmp(name, "path/", 5))
   {
      uint32_t colors[OVERLAY_PATH_COLORS] = {0};
      const char *next;
      unsigned rows = 4;
      if (!overlay_art_hex(name + 5, colors))
         return false;
      next = strstr(name + 14, "/path/");
      if (next && strstr(next + 6, "/path/"))
         rows = 2;
      if (!width)
         width = height = 256;
      image->pixels = tile ? tile : (uint32_t*)calloc(width * height, sizeof(uint32_t));
      if (!image->pixels || !overlay_art_path(name + 14, image->pixels,
               width, height, colors, rows))
      {
         if (!tile)
            free(image->pixels);
         image->pixels = NULL;
         return false;
      }
      if (rows == 2)
         overlay_art_resolve_palette(image, colors, width, height);
      else
      {
         style.fill = colors[0];
         style.stroke = colors[1];
         overlay_art_resolve(image, &style, width, height);
      }
      return true;
   }
   if (!input_overlay_v2_style_parse(name, &style))
      return false;
   for (i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
      if (!strcmp(controls[i].name, style.kind))
      {
         art = &controls[i];
         break;
      }
   if (!width)
   {
      width  = art ? art->width  : 128;
      height = art ? art->height : 128;
   }
   image->pixels = tile ? tile : (uint32_t*)calloc(width * height, sizeof(*image->pixels));
   if (!image->pixels)
      return false;
   if (!strncmp(style.kind, "stick-", 6) || !strncmp(style.kind, "pad-", 4))
   {
      overlay_art_cap(image, &style, width, height);
      goto effects;
   }
   if (art)
   {
      const uint16_t *recipe = overlay_art_edges(contour_points, art->contours,
            image->pixels, width, height, 0);
      overlay_art_edges(contour_points, recipe, image->pixels, width, height, 16);
   }
   else if (!strncmp(style.kind, "dial-", 5))
   {
      unsigned sweep = 0, steps = 0, j;
      overlay_art_dial(style.kind, strlen(style.kind), &sweep, &steps);
      /* A sweep past a full turn revisits the same marks. */
      for (j = 0; j <= steps; j++)
      {
         unsigned prior;
         float a = ((2.0f * j / steps) - 1.0f) * sweep * 0.017453293f;
         float dx = sinf(a), dy = -cosf(a);
         float half = MIN(30.0f, 20.0f * sweep / steps);
         int px[4], py[4];
         unsigned k;
         for (prior = 0; prior < j; prior++)
            if (!((j - prior) * sweep % (180 * steps)))
               break;
         if (prior < j)
            continue;
         for (k = 0; k < 4; k++)
         {
            float r = k < 2 ? (j && j < steps && 2*j != steps ? 1790 : 1620) : 1990;
            float side = k == 0 || k == 3 ? -half : half;
            px[k] = (int)(2048.5f + dx * r - dy * side);
            py[k] = (int)(2048.5f + dy * r + dx * side);
         }
         for (k = 0; k < 4; k++)
            overlay_art_edge(image->pixels, width, height, 16, 4,
                  px[k], py[k], px[(k+1)%4], py[(k+1)%4]);
      }
   }
   else if (!strcmp(style.kind, "capsule"))
   {
      overlay_art_capsule(image->pixels, width, height, 240, 0x10000u);
      overlay_art_capsule(image->pixels, width, height,
            240 - (int)((style.width * 512 + 50) / 100), 0x10001u);
   }
   else if (!strncmp(style.kind, "paddle-", 7))
   {
      bool mirror = !strcmp(style.kind, "paddle-left");
      overlay_art_paddle(image->pixels, width, height, mirror, 57, 0x10000u);
      overlay_art_paddle(image->pixels, width, height, mirror,
            57 - style.width * 2.56f, 0x10001u);
   }
   else if (!strcmp(style.kind, "diamond") || !strcmp(style.kind, "hexagon") ||
         !strcmp(style.kind, "octagon"))
   {
      static const int8_t diamond[][2] = {{0,-120},{120,0},{0,120},{-120,0}};
      static const int8_t hexagon[][2] = {
         {-60,-104},{60,-104},{120,0},{60,104},{-60,104},{-120,0}
      };
      static const int8_t octagon[][2] = {
         {-50,-120},{50,-120},{120,-50},{120,50},
         {50,120},{-50,120},{-120,50},{-120,-50}
      };
      const int8_t (*points)[2] = !strcmp(style.kind, "diamond") ? diamond :
            !strcmp(style.kind, "hexagon") ? hexagon :
            octagon;
      unsigned count = points == diamond ? 4 : points == hexagon ? 6 : 8;
      unsigned pass;
      for (pass = 0; pass < 3; pass++)
      {
         int radius = pass ? 1920 - (int)style.width * 41 : 1920;
         unsigned j, prev = count - 1;
         if (radius <= 0)
            break;
         for (j = 0; j < count; prev = j++)
            overlay_art_edge(image->pixels, width, height, pass == 2 ? 0 : 16, 4,
                  2048 + points[prev][0] * radius / 120,
                  2048 + points[prev][1] * radius / 120,
                  2048 + points[j][0] * radius / 120,
                  2048 + points[j][1] * radius / 120);
      }
   }
   else if (!strcmp(style.kind, "keycap"))
   {
      /* 15 units of padding and a two-unit rim on a 256-unit key. */
      overlay_art_box(image->pixels, width, height, 113 * 32, 96 * 32, 0x10000u);
      overlay_art_box(image->pixels, width, height, 111 * 32, 96 * 32, 0x10001u);
   }
   else if (!strcmp(style.kind, "archive") || !strcmp(style.kind, "back")
         || !strcmp(style.kind, "add") || !strcmp(style.kind, "information"))
   {
      /* Pack the 192-unit icon grid into the renderer's 12-bit coordinates.
       * The archive lid, body and handle share one even-odd layer. */
#define ICON_POS(v) (((v) * 4095 + 96) / 192)
#define ICON_PT(x,y) (ICON_POS(x) >> 4), (((ICON_POS(x) & 15) << 4) | (ICON_POS(y) >> 8)), (ICON_POS(y) & 255)
      static const uint8_t archive[] = {
         4, ICON_PT(24,24), ICON_PT(168,24), ICON_PT(168,56), ICON_PT(24,56),
         4, ICON_PT(32,64), ICON_PT(160,64), ICON_PT(160,168), ICON_PT(32,168),
         12, ICON_PT(72,104), ICON_PT(72,96), ICON_PT(73,93), ICON_PT(74,90),
         ICON_PT(77,89), ICON_PT(80,88), ICON_PT(112,88), ICON_PT(115,89),
         ICON_PT(118,90), ICON_PT(119,93), ICON_PT(120,96), ICON_PT(120,104)
      };
      static const uint8_t back[] = {
         9, ICON_PT(64,96), ICON_PT(96,64), ICON_PT(102,70),
         ICON_PT(80,92), ICON_PT(128,92), ICON_PT(128,100),
         ICON_PT(80,100), ICON_PT(102,122), ICON_PT(96,128)
      };
      static const uint8_t add[] = {
         12, ICON_PT(88,40), ICON_PT(104,40), ICON_PT(104,88), ICON_PT(152,88),
         ICON_PT(152,104), ICON_PT(104,104), ICON_PT(104,152), ICON_PT(88,152),
         ICON_PT(88,104), ICON_PT(40,104), ICON_PT(40,88), ICON_PT(88,88)
      };
      static const uint8_t info[] = {
         4, ICON_PT(88,56), ICON_PT(104,56), ICON_PT(104,72), ICON_PT(88,72),
         4, ICON_PT(88,88), ICON_PT(104,88), ICON_PT(104,136), ICON_PT(88,136)
      };
#undef ICON_PT
#undef ICON_POS
      static const uint16_t layers[] = {0, 13, 26, 65535};
      static const uint16_t holes[] = {0, 13, 65535};
      const uint8_t *points = !strcmp(style.kind, "archive") ? archive
            : !strcmp(style.kind, "back") ? back
            : !strcmp(style.kind, "add") ? add : info;
      static const uint16_t single[] = {0, 65535};
      if (points == info)
         overlay_art_box(image->pixels, width, height, 3413, 0, 1);
      overlay_art_edges(points, points == archive ? layers : points == info ? holes : single,
            image->pixels, width, height, 0);
   }
#define ART_PT(x, y) ((x) >> 4), ((((x) & 15) << 4) | ((y) >> 8)), ((y) & 255)
   else if (!strcmp(style.kind, "handlebar"))
   {
      /* Bent bar, clutch and brake levers, with inset rubber grips. */
      static const uint8_t bar[] = {
         12, ART_PT(144,1120), ART_PT(1110,1120), ART_PT(1690,1900),
         ART_PT(2406,1900), ART_PT(2986,1120), ART_PT(3952,1120),
         ART_PT(3952,1680), ART_PT(3030,1680), ART_PT(2610,2240),
         ART_PT(1486,2240), ART_PT(1066,1680), ART_PT(144,1680),
         4, ART_PT(224,700), ART_PT(1050,930), ART_PT(1050,1080), ART_PT(224,860),
         4, ART_PT(3872,700), ART_PT(3046,930), ART_PT(3046,1080), ART_PT(3872,860)
      };
      static const uint8_t grips[] = {
         4, ART_PT(260,1230), ART_PT(960,1230), ART_PT(960,1570), ART_PT(260,1570),
         4, ART_PT(3136,1230), ART_PT(3836,1230), ART_PT(3836,1570), ART_PT(3136,1570)
      };
      static const uint16_t outline[] = {0, 37, 50, 65535};
      static const uint16_t inset[] = {0, 13, 65535};
      overlay_art_edges(bar, outline, image->pixels, width, height, 16);
      overlay_art_edges(grips, inset, image->pixels, width, height, 16);
      overlay_art_edges(grips, inset, image->pixels, width, height, 0);
   }
   else if (!strcmp(style.kind, "star-circle"))
   {
      /* Material-style 24-unit disc with a five-point knockout. Toggle
       * the star in the same coverage layer to keep its centre clear. */
      static const uint8_t star[] = {
         10, ART_PT(2048, 896), ART_PT(2389, 1640),
         ART_PT(3220, 1700), ART_PT(2560, 2250),
         ART_PT(2750, 3040), ART_PT(2048, 2610),
         ART_PT(1346, 3040), ART_PT(1536, 2250),
         ART_PT(876, 1700), ART_PT(1707, 1640)
      };
      static const uint16_t recipe[] = {0, 65535};
      overlay_art_box(image->pixels, width, height, 3413, 0, 1);
      overlay_art_edges(star, recipe, image->pixels, width, height, 0);
   }
   else
   {
      bool legend = !strncmp(style.kind, "label_", 6);
      int flat = !strcmp(style.kind, "square") ? 240
         : !strcmp(style.kind, "rounded-rect") ? 240 - (int)((style.radius * 240 + 50) / 100)
         : (legend || !strncmp(style.kind, "fader-", 6) ||
            !strcmp(style.kind, "button_l") || !strcmp(style.kind, "button_r") ? 175 : 0);
      int inner = 240 - (int)((style.width * 512 + 50) / 100);
      /* The outer box paints ink. The inner box toggles ink off and
       * fill on. Transparent primitives have always stored zero RGB. */
      overlay_art_box(image->pixels, width, height, 240 * 16, flat * 16, 0x10000u);
      overlay_art_box(image->pixels, width, height, inner * 16, flat * 16, 0x10001u);
      if (!strcmp(style.kind, "knob") || !strncmp(style.kind, "fader-", 6))
      {
         /* The stripe is perpendicular to the fader's travel axis. */
         static const uint16_t recipe[] = {0, 65535};
         static const uint8_t pointer[] = {
            4, ART_PT(1920,480), ART_PT(2176,480),
            ART_PT(2176,1744), ART_PT(1920,1744)
         };
         static const uint8_t horizontal[] = {
            4, ART_PT(1920,576), ART_PT(2176,576),
            ART_PT(2176,3520), ART_PT(1920,3520)
         };
         static const uint8_t vertical[] = {
            4, ART_PT(576,1920), ART_PT(3520,1920),
            ART_PT(3520,2176), ART_PT(576,2176)
         };
         overlay_art_edges(style.kind[0] == 'k' ? pointer :
               style.kind[6] == 'h' ? horizontal : vertical,
               recipe, image->pixels, width, height, 16);
      }
      else if (!strcmp(style.kind, "wheel"))
      {
         /* Three spokes inside the rim. */
         static const uint16_t recipe[] = {0, 65535};
         static const uint8_t spokes[] = {
            8, ART_PT(375,1872), ART_PT(3721,1872),
            ART_PT(3721,2150), ART_PT(2340,2400),
            ART_PT(2180,3721), ART_PT(1916,3721),
            ART_PT(1756,2400), ART_PT(375,2150)
         };
         overlay_art_edges(spokes, recipe, image->pixels, width, height, 16);
      }
#undef ART_PT
      else if (legend || !strncmp(style.kind, "round_", 6))
         overlay_art_legend(style.kind + 6, image->pixels, width, height);
      else if (!strncmp(style.kind, "button_", 7))
         overlay_art_button_mark(style.kind, image->pixels, width, height);
      if (!(style.fill & 255))
         style.fill = 0;
      if (!(style.stroke & 255))
         style.stroke = 0;
   }
   overlay_art_resolve(image, &style, width, height);
   if (!strcmp(style.kind, "keycap"))
   {
      /* Shade the top lip in place, keeping the resolved alpha. */
      unsigned y;
      for (y = (17 * height + 128) / 256; y < (19 * height + 128) / 256; y++)
      {
         unsigned x;
         for (x = (32 * width + 128) / 256; x < (224 * width + 128) / 256; x++)
         {
            uint32_t *p = image->pixels + y * width + x;
            unsigned shift;
            for (shift = 0; shift < 24; shift += 8)
            {
               unsigned c = (*p >> shift) & 255;
               *p += (c > 235 ? 255 - c : 20) << shift;
            }
         }
      }
   }
effects:
   if (style.gradient)
      overlay_art_gradient(image, &style);
   if (style.finish || style.gloss > 50 || style.illumination)
      overlay_art_finish(image, &style, layer);
   return true;
}

bool input_overlay_v2_render_tile(uint32_t *pixels, const char *name)
{
   struct texture_image image = {0};
   memset(pixels, 0, 32 * 32 * sizeof(*pixels));
   return overlay_art_render(&image, name, 32, 32, pixels, OVERLAY_ART_WHOLE);
}

bool input_overlay_v2_has_rim(const char *ref)
{
   struct overlay_v2_style style;
   return ref && !strncmp(ref, "@shape/", 7) &&
         input_overlay_v2_style_parse(ref, &style) &&
         (style.finish == OVERLAY_FINISH_CONVEX || style.finish == OVERLAY_FINISH_CONCAVE) &&
         (!strcmp(style.kind, "circle") || !strncmp(style.kind, "round_", 6) ||
          !strncmp(style.kind, "button_", 7));
}

bool input_overlay_v2_render_layer(struct texture_image *image, const char *name,
      unsigned width, unsigned height, enum overlay_art_layer layer)
{
   return overlay_art_render(image, name, width, height, NULL, layer);
}

bool input_overlay_v2_render_art_sized(struct texture_image *image, const char *name,
      unsigned width, unsigned height)
{
   return overlay_art_render(image, name, width, height, NULL, OVERLAY_ART_WHOLE);
}

bool input_overlay_v2_render_art(struct texture_image *image, const char *name)
{
   return input_overlay_v2_render_art_sized(image, name, 0, 0);
}
