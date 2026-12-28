/* RetroArch - GPLv3 or later. Controller contours and rasterizer.
 * Monochrome controllers use a 256-unit canvas. Keep the shell in
 * the video context and draw the port state independently over it. */
#include "../../gfx/gfx_monochrome.h"

struct menu_pad_layout
{
   unsigned start, count;
   int cross_x, cross_y, face_x, face_y, pitch_x, pitch_y;
   int left_x, left_y, right_x, right_y, select_x, select_y;
};

#include "menu_pad.inc"

/* Four vertical samples per pixel, with horizontal coverage in
 * sixteenths. Decode each contour once, independent of output size.
 * The generated shells stay inside the 256 x 208 visible canvas. */
struct menu_pad_row
{
   uint16_t hits[24];
   unsigned count;
};

static bool menu_pad_raster(const struct menu_pad_layout *layout,
      uint32_t *pixels, unsigned factor)
{
   const uint16_t *points = menu_pad_points + layout->start;
   struct gfx_mono_resume resume = {0};
   unsigned width = 256 * factor;
   unsigned height = 208 * factor;
   struct menu_pad_row *rows = (struct menu_pad_row*)calloc(
         height * 4, sizeof(*rows));
   uint32_t first, next;
   unsigned i, y;
   if (!rows)
      return false;
   first = next = gfx_mono_vertex(&points, &resume, 0);
   for (i = 0; i < layout->count; i++)
   {
      uint32_t a, b;
      int x0, x1, y0, y1, sample;
      gfx_mono_edge(&points, &resume, layout->count - i, &first, &next, &a, &b);
      if (a > b)
      {
         uint32_t tmp = a;
         a = b;
         b = tmp;
      }
      x0 = (a & 8191) * factor;
      x1 = (b & 8191) * factor;
      y0 = (a >> 13) * factor;
      y1 = (b >> 13) * factor;
      if (y0 == y1)
         continue;
      if (y1 > (int)height * 16 || MAX(x0, x1) > (int)width * 16)
         goto error;
      for (sample = (y0 + 1) / 4; sample * 4 + 2 < y1; sample++)
      {
         struct menu_pad_row *row = rows + sample;
         unsigned j = row->count;
         int x = (x0 * (y1 - y0) + (sample * 4 + 2 - y0) * (x1 - x0)
               + (y1 - y0) / 2) / (y1 - y0);
         if (j == ARRAY_SIZE(row->hits))
            goto error;
         while (j && row->hits[j - 1] > x)
         {
            row->hits[j] = row->hits[j - 1];
            j--;
         }
         row->hits[j] = (uint16_t)x;
         row->count++;
      }
   }
   for (y = 0; y < height; y++, pixels += width)
   {
      unsigned x, sub;
      memset(pixels, 0, width * sizeof(*pixels));
      for (sub = 0; sub < 4; sub++)
      {
         const struct menu_pad_row *row = rows + y * 4 + sub;
         for (i = 1; i < row->count; i += 2)
         {
            unsigned start = row->hits[i - 1], end = row->hits[i];
            for (x = start / 16; x * 16 < end; x++)
               pixels[x] += MIN(end, x * 16 + 16) - MAX(start, x * 16);
         }
      }
      for (x = 0; x < width; x++)
         pixels[x] = (((pixels[x] * 255u + 32) / 64) << 24) | 0xffffffu;
   }
   free(rows);
   return true;

error:
   free(rows);
   return false;
}

/* The touchpad is the isolated middle span above the PS button on
 * both shells. Keep its antialiased edge from the original raster. */
static bool menu_pad_touch_row(unsigned model, unsigned y)
{
   return (model == MENU_PAD_PS4 && y >= 68 && y < 104)
       || (model == MENU_PAD_PS5 && y >= 58 && y < 110);
}

/* Pack four consecutive tiles in the unused front of the shell buffer. */
static void menu_pad_touch_mask(uint32_t *pixels, unsigned factor)
{
   unsigned y, width = 256 * factor;
   for (y = 0; y < 52 * factor; y++)
   {
      uint32_t *src = pixels + (y + 58 * factor) * width;
      unsigned half = 44 * factor;
      unsigned tile = half * 26 * factor;
      uint32_t *dst = pixels + (y >= 26 * factor ? 2 * tile : 0)
            + (y % (26 * factor)) * half;
      unsigned left = 128 * factor, right = left;
      while (left > 84 * factor && (src[left - 1] >> 24))
         left--;
      while (right < 172 * factor && (src[right] >> 24))
         right++;
      memset(dst, 0, half * sizeof(*dst));
      memset(dst + tile, 0, half * sizeof(*dst));
      memcpy(dst + left - 84 * factor, src + left, (128 * factor - left) * sizeof(*dst));
      memcpy(dst + tile, src + 128 * factor, (right - 128 * factor) * sizeof(*dst));
   }
}
