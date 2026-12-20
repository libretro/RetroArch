/* File-free glyphs for the CoreText and STB font backends. The only mutable
 * workspace belongs to the face and is reused on cache misses. */
#ifndef RARCH_STROKE_FONT_H
#define RARCH_STROKE_FONT_H
#include "stroke_data.h"

typedef struct
{
   short a, b, c, d;
} stroke_line;
typedef struct
{
   unsigned px;
   int n;
   stroke_line lines[128];
} stroke_canvas;

/* Match CoreText's two-pixel margin on each side so an external
 * fallback face can use the same cell. */
static stroke_canvas *stroke_init(float size, unsigned *dims,
      struct font_line_metrics *metrics)
{
   stroke_canvas *s = (stroke_canvas*)malloc(sizeof(*s));
   unsigned cell;
   if (!s)
      return NULL;
   s->px              = size > 127.0f ? 127 : (unsigned)size;
   cell               = s->px + 4;
   *dims              = VIDEO_SCALE_PACK(cell, cell);
   metrics->ascender  = s->px * 0.95f;
   metrics->descender = s->px * 0.25f;
   metrics->height    = s->px * 1.2f;
   return s;
}

/* Stroke coordinates are in thousandths of an em, y up from the baseline. */
static void stroke_segment(stroke_canvas *s, int a, int b, int c, int d)
{
   if (s->n < 128)
   {
      stroke_line *l = &s->lines[s->n];
      l->a = a;
      l->b = 850 - b;
      l->c = c;
      l->d = 850 - d;
   }
   s->n++;
}
static void stroke_shape(stroke_canvas *s, int id, int x, int y, int w, int h)
{
   /* 0..13: g n d r m b s ng j ch k t p h. 14..23: vowels. */
   static const char forms[][36] = {"008088",
                                    "000888",
                                    "80000888",
                                    "008084040888",
                                    "0080880800",
                                    "00088880/0484",
                                    "403408/3488",
                                    "20607182867768281706021120",
                                    "0080/403408/3488",
                                    "3050/0282/423508/3588",
                                    "008088/0484",
                                    "80000888/0484",
                                    "0080/2028/6068/0888",
                                    "3050/0282/246475776828171524",
                                    "0008/0484",
                                    "0008/0282/0686",
                                    "8088/0484",
                                    "8088/0282/0686",
                                    "0888/4048",
                                    "0888/2028/6068",
                                    "0080/4048",
                                    "0080/2028/6068",
                                    "0484",
                                    "4048"};
   const char *p = forms[id];
   int a = 0, b = 0, first = 1;
   while (*p)
   {
      int u, v;
      if (*p == '/')
      {
         first = 1;
         p++;
         continue;
      }
      u = x + (*p++ - '0') * w / 8;
      v = y + (*p++ - '0') * h / 8;
      if (!first)
         stroke_segment(s, a, b, u, v);
      first = 0;
      a = u;
      b = v;
   }
}
static void stroke_consonant(stroke_canvas *s, int code, int x, int y, int w,
                             int h)
{
   if (code >= 16)
   {
      stroke_shape(s, code / 16 - 1, x, y, w * 4 / 10, h);
      stroke_shape(s, code % 16, x + w * 6 / 10, y, w * 4 / 10, h);
   }
   else
      stroke_shape(s, code, x, y, w, h);
}
#define STROKE_PAIR(a, b) (((a) + 1) * 16 + (b))
static int stroke_hangul(unsigned cp, stroke_canvas *s)
{
   static const unsigned char lead[] = {0,
                                        STROKE_PAIR(0, 0),
                                        1,
                                        2,
                                        STROKE_PAIR(2, 2),
                                        3,
                                        4,
                                        5,
                                        STROKE_PAIR(5, 5),
                                        6,
                                        STROKE_PAIR(6, 6),
                                        7,
                                        8,
                                        STROKE_PAIR(8, 8),
                                        9,
                                        10,
                                        11,
                                        12,
                                        13};
   static const unsigned char tail[] = {0,
                                        0,
                                        STROKE_PAIR(0, 0),
                                        STROKE_PAIR(0, 6),
                                        1,
                                        STROKE_PAIR(1, 8),
                                        STROKE_PAIR(1, 13),
                                        2,
                                        3,
                                        STROKE_PAIR(3, 0),
                                        STROKE_PAIR(3, 4),
                                        STROKE_PAIR(3, 5),
                                        STROKE_PAIR(3, 6),
                                        STROKE_PAIR(3, 11),
                                        STROKE_PAIR(3, 12),
                                        STROKE_PAIR(3, 13),
                                        4,
                                        5,
                                        STROKE_PAIR(5, 6),
                                        6,
                                        STROKE_PAIR(6, 6),
                                        7,
                                        8,
                                        9,
                                        10,
                                        11,
                                        12,
                                        13};
   static const int side[] = {14, 14, 15, 15, 16, 16, 17, 17, 0,  14, 14,
                              23, 0,  0,  16, 16, 23, 0,  0,  23, 23};
   int l, v, t, h, w, bar, dbl, left;
   if (!s || cp < 0xac00 || cp > 0xd7a3)
      return 0;
   cp -= 0xac00;
   l = lead[cp / 588];
   v = cp / 28 % 21;
   t = cp % 28;
   h = t ? 510 : 830;
   dbl = v == 1 || v == 3 || v == 5 || v == 7 || v == 10 || v == 15;
   left = side[v] == 16 || side[v] == 17;
   w = !side[v] ? 820 : (dbl ? 390 : 480);
   bar = v >= 8 && v <= 19;
   if (bar)
   {
      int k = v <= 11 ? 18 : v == 12 ? 19 : v <= 16 ? 20 : v == 17 ? 21 : 22;
      int low = k == 22 ? h * 9 / 10 : h * 66 / 100;
      stroke_consonant(s, l, 95 + w / 8, 75, w * 3 / 4,
                       k == 22 ? h * 62 / 100 : h * 425 / 1000);
      stroke_shape(s, k, 85, 75 + low, w, h - low);
   }
   else
      stroke_consonant(s, l, 90, 75 + h / 8, w, h * 3 / 4);
   if (side[v])
   {
      int x = 90 + w + 115;
      if (side[v] == 23)
         stroke_shape(s, 23, 755, 70, 0, h);
      else
         stroke_shape(s, side[v], x, 70, dbl ? 145 : (left ? 155 : 205), h);
      if (dbl)
         stroke_shape(s, 23, 895, 70, 0, h);
   }
   if (t)
      stroke_consonant(s, tail[t], 205, 706, 590, 224);
   return 1;
}

#undef STROKE_PAIR
static void stroke_keyboard_glyph(stroke_canvas *s, unsigned offset)
{
   int row;
   const unsigned char *p = stroke_keybits + offset;

   for (row = 0; row < 10; row++)
   {
      int col = 0;
      int bit = row * 10;
      unsigned mask =
            (p[bit / 8] | ((unsigned)p[bit / 8 + 1] << 8)) >> (bit % 8);

      while (col < 10)
      {
         int start;
         if (!(mask & (1u << col)))
         {
            col++;
            continue;
         }
         start = col++;
         while (col < 10 && (mask & (1u << col)))
            col++;
         stroke_segment(s, 68 + 96 * start, 60 + 96 * row, 68 + 96 * (col - 1),
                        60 + 96 * row);
      }
   }
}

/* FE references a flat component. FD ends a stream. FF lifts the pen. */
/* Modes select coordinate grids for accents, script marks and full-width
 * characters. Modes 16, 40 and 80 start ranges encoding advances in
 * 60-unit increments. */
static void stroke_draw(stroke_canvas *s, const unsigned char *p, int mode)
{
   const unsigned char *resume = NULL, *literal = NULL;
   int a = 0, b = 0, pen = 0, x = 0, y = 0, w = 14, h = 14;
   for (;;)
   {
      int k = *p++, u, v;
      /* A shared literal can start or end in the middle of a stroke. */
      if (k == 252)
      {
         literal = p + 1;
         p = stroke_points + stroke_runs[*p];
         continue;
      }
      if (k == 253 && literal)
      {
         p = literal;
         literal = NULL;
         continue;
      }
      if (k >= 253)
      {
         pen = 0;
         if (k == 253)
         {
            if (!resume)
               break;
            p = resume;
            resume = NULL;
            x = y = 0;
            w = h = 14;
         }
         else if (k == 254)
         {
            resume = p + 3;
            x = p[1] / 16;
            y = p[1] % 16;
            w = p[2] / 16 - x;
            h = p[2] % 16 - y;
            p = stroke_points + stroke_parts[*p];
         }
         continue;
      }
      u = x + (k / 16 * w + 7) / 14;
      v = y + (k % 16 * h + 7) / 14;
      if (mode >= 80)
      {
         u *= 60;
         v = 90 + v * 60;
      }
      else if (mode >= 40)
      {
         u = 60 + u * 60;
         v = 90 + v * 60;
      }
      else if (mode >= 16)
      {
         u *= 60;
         v = 145 + v * 60;
      }
      else
         switch (mode)
         {
            case 13:
               if (v < 4)
               {
                  u = 50 * u - 492;
                  v = 154 + v * 54;
                  break;
               }
               u = 63 + u * 55;
               v = v * 70;
               break;
            case 9:
               u = 63 + u * 55;
               v = v * 70;
               break;
            case 10:
               u = 50 * u - 492;
               v = 154 + v * 54;
               break;
            case 11:
               u = 50 * u - 492;
               v = v * 44;
               break;
            case 12:
               u = 50 * u - 492;
               v = 928 + v * 41;
               break;
            case 14:
               u = 62 + u * 66 + (10 - v) * 12;
               v = 128 + v * 62;
               break;
            case 1:
               u = 62 + u * 66;
               v = 128 + v * 62;
               break;
            case 4:
               u = 62 + u * 66;
               v = -22 + v * 59;
               break;
            case 3:
               u = 75 + u * 82;
               v = 72 + v * 82;
               break;
            case 5:
               u = 87 + u * 69;
               v = 79 + v * 69;
               break;
            case 6:
               u = 205 + u * 51;
               v = 277 + v * 51;
               break;
            case 7:
            case 8:
               u = 67 + u * 57;
               v = 167 + v * 62;
               break;
            default:
               u = 44 + u * 65;
               v = 44 + v * 65;
               break;
         }
      if (pen)
         stroke_segment(s, a, b, u, v);
      a = u;
      b = v;
      pen = 1;
   }
   if (mode == 7)
   {
      stroke_segment(s, 723, 112, 806, 221);
      stroke_segment(s, 848, 60, 931, 169);
   }
   if (mode == 8)
   {
      static const short ring[][2] = {{806, 55},  {889, 55},  {940, 106},
                                      {940, 189}, {889, 240}, {806, 240},
                                      {755, 189}, {755, 106}, {806, 55}};
      int j;
      for (j = 0; j < 8; j++)
         stroke_segment(s, ring[j][0], ring[j][1], ring[j + 1][0],
                        ring[j + 1][1]);
   }
}

/* The bidi pass requests isolated presentation forms as well as joined
 * ones. The isolated outlines already live at the base codepoints. */
static unsigned stroke_lookup(unsigned cp)
{
   unsigned lo = 0, hi = sizeof(stroke_glyphs) / sizeof(stroke_glyphs[0]);
   unsigned i;
   if (cp == 32 || (cp >= 0xac00 && cp <= 0xd7a3))
      return cp;
   if (cp > 65535)
   {
      for (i = 0; i < sizeof(stroke_extra) / sizeof(stroke_extra[0]); i++)
         if (stroke_extra[i].cp == cp)
            return cp;
      return 0;
   }
#ifdef HAVE_LANGEXTRA
   if (cp >= 0xfb50 && cp <= 0xfefc)
      for (i = 0; i < 256; i++)
         if (font_driver_arabic_shapes[i][0] == cp)
         {
            cp = 0x600 + i;
            break;
         }
#endif
   while (lo < hi)
   {
      unsigned mid = lo + (hi - lo) / 2;
      if (stroke_glyphs[mid].cp < cp)
         lo = mid + 1;
      else
         hi = mid;
   }
   if (lo >= sizeof(stroke_glyphs) / sizeof(stroke_glyphs[0]) ||
       stroke_glyphs[lo].cp != cp)
      return 0;
   /* Keep the table index distinct from spaces, Hangul and supplementary
    * characters. */
   return 0x110000 + lo;
}

/* Blend the coverage of a round-ended stroke into the atlas. Bounding
 * each pass to its ink keeps short strokes cheap. A dot is a zero-length
 * segment. Pitch is in samples for both atlas formats. */
static void stroke_ink(uint8_t *dst, unsigned pitch, int w, int h, bool high,
                       float x0, float y0, float x1, float y1, float radius)
{
   float dx = x1 - x0, dy = y1 - y0;
   float len = dx * dx + dy * dy;
   float inv = len > 0.0f ? 1.0f / len : 0.0f;
   float reach = radius + 0.5f;
   int l = (int)(MIN(x0, x1) - reach);
   int r = (int)(MAX(x0, x1) + reach);
   int t = (int)(MIN(y0, y1) - reach);
   int b = (int)(MAX(y0, y1) + reach);
   int x, y;
   if (l < 0)
      l = 0;
   if (t < 0)
      t = 0;
   if (r >= w)
      r = w - 1;
   if (b >= h)
      b = h - 1;
   for (y = t; y <= b; y++)
      for (x = l; x <= r; x++)
      {
         float u = x + 0.5f - x0, v = y + 0.5f - y0;
         float k = (u * dx + v * dy) * inv;
         float dist, alpha;
         size_t pos = (size_t)y * pitch + x;
         if (k < 0.0f)
            k = 0.0f;
         if (k > 1.0f)
            k = 1.0f;
         u -= dx * k;
         v -= dy * k;
         dist = u * u + v * v;
         if (dist >= reach * reach)
            continue;
         alpha = reach - (float)sqrt(dist);
         if (alpha > 1.0f)
            alpha = 1.0f;
         if (high)
         {
            uint16_t *row = (uint16_t *)(void *)dst;
            unsigned sample = (unsigned)(alpha * 65535.0f + 0.5f);
            if (sample > row[pos])
               row[pos] = (uint16_t)sample;
         }
         else
         {
            unsigned sample = (unsigned)(alpha * 255.0f + 0.5f);
            if (sample > dst[pos])
               dst[pos] = (uint8_t)sample;
         }
      }
}

/* Filled symbols use byte pairs on a 250-unit grid. Each contour
 * starts with its vertex count. A zero count ends the glyph. */
static void stroke_outline(stroke_canvas *s, const unsigned char *p)
{
   while (*p)
   {
      unsigned n = *p++;
      const unsigned char *last = p + (n - 1) * 2;
      while (n--)
      {
         stroke_segment(s, last[0] * 4, last[1] * 4, p[0] * 4, p[1] * 4);
         last = p;
         p += 2;
      }
   }
}

/* Even-odd fill with eight subrows and fractional horizontal coverage.
 * The face is capped at 127 pixels plus four pixels of padding. */
static void stroke_fill(const stroke_canvas *s, uint8_t *dst, unsigned pitch,
      int w, int h, bool high, float scale, int left, int top)
{
   float crossings[128];
   float coverage[131];
   int x, y, sub;
   if (w > 131)
      return;
   for (y = 0; y < h; y++)
   {
      memset(coverage, 0, sizeof(coverage));
      for (sub = 0; sub < 8; sub++)
      {
         float scan = (top - y - (sub + 0.5f) * 0.125f) / scale;
         int i, n = 0;
         for (i = 0; i < s->n; i++)
         {
            const stroke_line *l = &s->lines[i];
            if ((scan < l->b) != (scan < l->d))
            {
               float t = (scan - l->b) / (l->d - l->b);
               float edge = (l->a + t * (l->c - l->a)) * scale - left;
               int j = n++;
               while (j && crossings[j - 1] > edge)
               {
                  crossings[j] = crossings[j - 1];
                  j--;
               }
               crossings[j] = edge;
            }
         }
         for (i = 1; i < n; i += 2)
         {
            float a = MAX(0.0f, crossings[i - 1]);
            float b = MIN((float)w, crossings[i]);
            for (x = (int)a; x < b; x++)
               coverage[x] += MIN(b, x + 1.0f) - MAX(a, (float)x);
         }
      }
      for (x = 0; x < w; x++)
      {
         float alpha = MIN(1.0f, coverage[x] * 0.125f);
         size_t pos = (size_t)y * pitch + x;
         if (high)
            ((uint16_t *)(void *)dst)[pos] = (uint16_t)(alpha * 65535.0f + 0.5f);
         else
            dst[pos] = (uint8_t)(alpha * 255.0f + 0.5f);
      }
   }
}

static bool stroke_render(stroke_canvas *s, unsigned gi,
                          uint8_t *dst, unsigned pitch, unsigned dims,
                          bool high, struct font_glyph *g)
{
   unsigned cp = gi, mode = 0, off = 0;
   unsigned px = s->px;
   float scale = px / 1000.0f;
   int advance = 0, i, left = 2000, right = -2000, top = -2000, bottom = 2000;
   int radius, w, h;
   int cw = VIDEO_SCALE_W(dims), ch = VIDEO_SCALE_H(dims);
   if (!gi)
      return false;
   /* The atlas can recycle a cell from a larger glyph. Clear the
    * full cell, including empty glyphs, without touching its neighbours. */
   for (i = 0; i < ch; i++)
      memset(dst + (size_t)i * pitch * (high ? 2 : 1), 0,
            (size_t)cw * (high ? 2 : 1));
   s->n = 0;
   if (gi >= 0x110000)
   {
      const struct stroke_entry *e;
      if (gi - 0x110000 >= sizeof(stroke_glyphs) / sizeof(stroke_glyphs[0]))
         return false;
      e = &stroke_glyphs[gi - 0x110000];
      cp = e->cp;
      mode = e->mode;
      off = e->offset;
   }
   else if (gi > 65535)
   {
      unsigned k;
      for (k = 0; k < sizeof(stroke_extra) / sizeof(stroke_extra[0]); k++)
         if (stroke_extra[k].cp == gi)
            break;
      if (k == sizeof(stroke_extra) / sizeof(stroke_extra[0]))
         return false;
      mode = stroke_extra[k].mode;
      off = stroke_extra[k].offset;
   }
   g->advance_y = 0;
   if (cp == 32 || cp == 160 || cp == 0x2003 || cp == 0x200b || cp == 0x200c ||
       cp == 0x200e || cp == 0x200f || cp == 0x202f || cp == 0xfe0f)
   {
      if (cp == 32 || cp == 160)
         advance = 330;
      else if (cp == 0x2003)
         advance = 1000;
      else if (cp == 0x202f)
         advance = 200;
      g->dims = 0;
      g->draw_offset_x = g->draw_offset_y = 0;
      g->advance_x = (advance * px + 500) / 1000;
      return true;
   }
   if (cp >= 0xac00 && cp <= 0xd7a3)
      stroke_hangul(cp, s);
   else if (mode == STROKE_FILLED)
      stroke_outline(s, stroke_points + off);
   else if (mode == 15)
      stroke_keyboard_glyph(s, off);
   else
      stroke_draw(s, stroke_points + off, mode);
   if (!s->n || s->n > 128)
      return false;
   radius = 36;
   if (mode == STROKE_FILLED)
      radius = 0;
   else if (mode == 15)
      radius = 48;
   else if (mode >= 16)
      radius = 32;
   else if (cp >= 0xe00 && cp <= 0xe7f)
      radius = 28;
   else if (cp >= 0x4e00 && cp < 0xac00)
      radius = 21;
   else if (cp >= 0x3000 && cp <= 65535)
      radius = 25;
   for (i = 0; i < s->n; i++)
   {
      const stroke_line *l = s->lines + i;
      left = MIN(left, MIN(l->a, l->c));
      right = MAX(right, MAX(l->a, l->c));
      top = MAX(top, MAX(l->b, l->d));
      bottom = MIN(bottom, MIN(l->b, l->d));
   }
   if (mode == STROKE_FILLED)
      advance = 1000;
   else if (mode >= 80)
      advance = (mode - 80) * 60;
   else if (mode >= 40)
      advance = (mode - 40) * 60;
   else if (mode >= 16)
      advance = (mode - 16) * 60;
   else if (cp == 0xe31 || (cp >= 0xe34 && cp <= 0xe39) ||
            (cp >= 0xe47 && cp <= 0xe4d))
      advance = 0;
   else if (cp >= 0x3000 && cp <= 65535)
      advance = 1000;
   else
      advance = right + radius + 56;
   g->advance_x = (advance * px + 500) / 1000;
   left = (int)floor((left - radius) * scale) - 1;
   top = (int)ceil((top + radius) * scale) + 1;
   w = (int)ceil((right + radius) * scale) - left + 1;
   h = top - (int)floor((bottom - radius) * scale) + 1;
   w = MIN(w, cw);
   h = MIN(h, ch);
   g->draw_offset_x = left;
   g->draw_offset_y = -top;
   g->dims = VIDEO_SCALE_PACK(w, h);
   if (mode == STROKE_FILLED)
   {
      if (px)
         stroke_fill(s, dst, pitch, w, h, high, scale, left, top);
      return true;
   }
   for (i = 0; i < s->n; i++)
   {
      const stroke_line *l = s->lines + i;
      stroke_ink(dst, pitch, w, h, high, l->a * scale - left,
                 top - l->b * scale, l->c * scale - left, top - l->d * scale,
                 radius * scale);
   }
   return true;
}
#endif
