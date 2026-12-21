/* SPDX-License-Identifier: GPL-3.0-or-later
 * Shape rasterizer for procedural overlay controls.
 * Contour data adapted from libretro/common-overlays, neo-retropad,
 * revision d57cf07. Flat silhouettes and label outlines derived from
 * the original artwork, distributed under CC BY 4.0:
 * https://github.com/libretro/common-overlays/tree/d57cf07/gamepads/neo-retropad
 * https://creativecommons.org/licenses/by/4.0/
 */
#include "overlay_v2_art.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/image.h>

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
static const uint16_t *overlay_art_edges(const uint16_t *recipe,
      uint32_t *pixels, unsigned width, unsigned height, unsigned bit)
{
   while (*recipe != 65535)
   {
      const uint8_t *p = contour_points + *recipe++;
      unsigned n = *p++;
      const uint8_t *prev = p + (n - 1) * 3;
      for (; n; n--, p += 3)
      {
         unsigned prev_y = ((prev[1] & 15) << 8) | prev[2];
         unsigned next_y = ((p[1] & 15) << 8) | p[2];
         const uint8_t *lo = prev_y < next_y ? prev : p;
         const uint8_t *hi = lo == p ? prev : p;
         int x0 = (lo[0] << 4) | (lo[1] >> 4);
         int x1 = (hi[0] << 4) | (hi[1] >> 4);
         int y0 = (lo == prev ? prev_y : next_y) * height * 8;
         int y1 = (lo == prev ? next_y : prev_y) * height * 8;
         unsigned first = (y0 + 4094) / 8190;
         unsigned end   = (y1 + 4094) / 8190;
         unsigned j;
         for (j = first; j < end; j++)
         {
            float t = (float)((int)(j * 8190 + 4095) - y0) / (y1 - y0);
            float x = x0 + t * (x1 - x0);
            unsigned k = (unsigned)(x * (width * 4.0f / 4095.0f) + 0.5f);
            if (k < width * 4)
               pixels[(j >> 2) * width + (k >> 2)] ^=
                     bit << ((j & 3) * 8 + (k & 3) * 2);
         }
         prev = p;
      }
   }
   return recipe + 1;
}

static bool overlay_art_contours(struct texture_image *image,
      const struct overlay_contour_art *art, const struct overlay_v2_style *style,
      unsigned width, unsigned height)
{
   unsigned y;
   const uint16_t *recipe;
   uint32_t fill = style->fill;
   uint32_t ink = style->stroke;
   unsigned rs = image->supports_rgba ? 0 : 16, bs = 16 - rs;
   uint32_t solid_fill = ((fill & 255) << 24) | ((fill >> 24) << rs)
         | ((fill >> 8) & 0xff00) | (((fill >> 8) & 255) << bs);
   uint32_t solid_ink = ((ink & 255) << 24) | ((ink >> 24) << rs)
         | ((ink >> 8) & 0xff00) | (((ink >> 8) & 255) << bs);
   image->pixels = (uint32_t*)calloc(width * height, sizeof(*image->pixels));
   if (!image->pixels)
      return false;
   recipe = overlay_art_edges(art->contours, image->pixels, width, height, 1);
   overlay_art_edges(recipe, image->pixels, width, height, 2);
   for (y = 0; y < height; y++)
   {
      unsigned x, state = 0;
      uint32_t *row = image->pixels + y * width;
      for (x = 0; x < width; x++)
      {
         unsigned marks = row[x];
         unsigned f = 0, k = 0, a, sample;
         if (!marks && (state == 0 || state == 0x01010101u
                  || (state & 0x02020202u) == 0x02020202u))
         {
            row[x] = !state ? 0 : state == 0x01010101u ? solid_fill : solid_ink;
            continue;
         }
         /* Each byte tracks one subpixel row. Count four rows together. */
         for (sample = 0; sample < 4; sample++, marks >>= 2)
         {
            unsigned ink_rows, fill_rows;
            state ^= marks & 0x03030303u;
            ink_rows = (state >> 1) & 0x01010101u;
            fill_rows = state & ~ink_rows & 0x01010101u;
            k += (ink_rows * 0x01010101u) >> 24;
            f += (fill_rows * 0x01010101u) >> 24;
         }
         k *= ink & 255;
         f *= fill & 255;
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
      }
   }
   image->width  = width;
   image->height = height;
   image->pix10  = false;
   return true;
}

static const char *const primitives[] = {
   "ring", "thumb", "circle", "square", "rounded-rect"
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

bool input_overlay_v2_style_parse(const char *ref, struct overlay_v2_style *style)
{
   size_t i, n;
   const char *suffix;
   unsigned width = 0;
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
   if (i == sizeof(primitives) / sizeof(primitives[0]))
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
   style->width = i == 0 ? 2 : 4;
   if (!suffix)
      return true;
   if (!overlay_art_hex(suffix + 1, &style->fill)
         || !overlay_art_hex(suffix + 10, &style->stroke))
      return false;
   suffix += 19;
   if (!*suffix)
      return false;
   for (; *suffix; suffix++)
   {
      if (*suffix < '0' || *suffix > '9')
         return false;
      width = width * 10 + (*suffix - '0');
      if (width > 100)
         return false;
   }
   style->width = width;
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
   return n >= 0 && (size_t)n < size;
}

/* Signed distance tests in quarter pixels about the texture centre.
 * The rounded rectangle is the sum of an axis-aligned box and a disc. */
static bool overlay_art_inside(int x, int y, int extent, int flat)
{
   int radius;
   if (extent <= 0 || x > extent || y > extent)
      return false;
   if (flat >= extent)
      return true;
   radius = extent - flat;
   x = x > flat ? x - flat : 0;
   y = y > flat ? y - flat : 0;
   return x * x + y * y <= radius * radius;
}

bool input_overlay_v2_render_art_sized(struct texture_image *image, const char *name,
      unsigned width, unsigned height)
{
   struct overlay_v2_style style;
   unsigned x, y;
   int flat, inner;
   unsigned rs = image->supports_rgba ? 0 : 16;
   unsigned bs = 16 - rs;
   if (!name || width > 4096 || height > 4096 || ((width == 0) != (height == 0)))
      return false;
   if (!strncmp(name, "@shape/", 7))
      name += 7;
   if (!input_overlay_v2_style_parse(name, &style))
      return false;
   {
      size_t i;
      for (i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
         if (!strcmp(controls[i].name, style.kind))
            return overlay_art_contours(image, &controls[i], &style,
                  width ? width : controls[i].width, height ? height : controls[i].height);
   }
   flat = !strcmp(style.kind, "square") ? 240
      : (!strcmp(style.kind, "rounded-rect") ? 175 : 0);
   inner = 240 - (int)((style.width * 512 + 50) / 100);
   if (!width)
      width = height = 128;
   image->pixels = (uint32_t*)malloc(width * height * sizeof(*image->pixels));
   if (!image->pixels)
      return false;
   for (y = 0; y < height; y++)
      for (x = 0; x < width; x++)
      {
         unsigned sx, sy, alpha = 0, red = 0, green = 0, blue = 0;
         for (sy = 0; sy < 2; sy++)
            for (sx = 0; sx < 2; sx++)
            {
               int dx = abs((int)((4 * x + 2 * sx + 1) * 2048 / width) - 4096);
               int dy = abs((int)((4 * y + 2 * sy + 1) * 2048 / height) - 4096);
               uint32_t c;
               unsigned a;
               if (!overlay_art_inside(dx, dy, 240 * 16, flat * 16))
                  continue;
               c = overlay_art_inside(dx, dy, inner * 16, flat * 16)
                  ? style.fill : style.stroke;
               a = c & 255;
               alpha += a;
               red   += a * (c >> 24);
               green += a * ((c >> 16) & 255);
               blue  += a * ((c >> 8) & 255);
            }
         image->pixels[y * width + x] = alpha
            ? ((uint32_t)((alpha + 2) / 4) << 24) | ((red / alpha) << rs)
               | ((green / alpha) << 8) | ((blue / alpha) << bs) : 0;
      }
   image->width  = width;
   image->height = height;
   image->pix10  = false;
   return true;
}

bool input_overlay_v2_render_art(struct texture_image *image, const char *name)
{
   return input_overlay_v2_render_art_sized(image, name, 0, 0);
}
