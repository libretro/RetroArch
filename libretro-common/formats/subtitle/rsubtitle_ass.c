/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rsubtitle_ass.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */
#include <formats/rsubtitle_ass.h>
#include "rsubtitle_ass_workspace.h"
#include <gfx/font/rtt.h>
#include <encodings/utf.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

struct ass_point { float x, y; };
struct ass_canvas
{
   const rsubtitle_ass_target_t *t;
   const rsubtitle_srt_t *track;
   rsubtitle_ass_event_t event;
   rsubtitle_ass_style_t pen;
   float sx, sy, anchor_x, anchor_y, elapsed, duration, opacity;
   float karaoke, start, finish;
   int sweep, drawing, positioned, x, y, line, paint;
   int widths[64], heights[64], ends[64], syllable, origin;
   unsigned budget;
   rtt_font_t font;
   rtt_scratch_t scratch;
   const uint8_t *face;
   char selected[64];
   uint8_t mask[256 * 256];
   struct ass_point points[512];
   int cuts[512];
};

static float ass_clamp(float x, float lo, float hi)
{
   return x < lo ? lo : x > hi ? hi : x;
}

static float ass_read(const char **cursor)
{
   const char *p = *cursor;
   float n = 0, scale = 1;
   int sign;
   while (*p == ' ' || *p == ',' || *p == '\t') p++;
   sign = *p == '-' ? -1 : 1;
   if (*p == '-' || *p == '+') p++;
   while (*p >= '0' && *p <= '9')
   {
      if (n < 1000000) n = n * 10 + *p - '0';
      p++;
   }
   if (*p == '.')
   {
      p++;
      while (*p >= '0' && *p <= '9')
      {
         scale *= 0.1f;
         n += scale * (*p++ - '0');
      }
   }
   *cursor = p;
   return sign * n;
}

static float ass_phase(float now, float a, float b)
{
   if (b <= a) return now >= a ? 1.0f : 0.0f;
   return ass_clamp((now - a) / (b - a), 0, 1);
}

static uint32_t ass_mix(uint32_t from, uint32_t to, float f)
{
   unsigned i;
   uint32_t value = 0;
   for (i = 0; i < 32; i += 8)
   {
      int a = (from >> i) & 255, b = (to >> i) & 255;
      value |= (uint32_t)(a + (b - a) * f + 0.5f) << i;
   }
   return value;
}

static uint32_t ass_ink(struct ass_canvas *c, uint32_t color)
{
   return (color & 0xffffff) | ((uint32_t)((color >> 24) * c->opacity) << 24);
}

static void ass_rect(struct ass_canvas *c, int x, int y, int w, int h, uint32_t color)
{
   if (x < 0) { w += x; x = 0; }
   if (y < 0) { h += y; y = 0; }
   if (w > c->t->width - x) w = c->t->width - x;
   if (h > c->t->height - y) h = c->t->height - y;
   if (w > 0 && h > 0 && (color >> 24) && c->budget)
   {
      c->budget--;
      c->t->rect(c->t->user, x, y, w, h, color);
   }
}

static int ass_cut_order(const void *a, const void *b)
{
   int x = *(const int*)a, y = *(const int*)b;
   return (x > y) - (x < y);
}

/* Scan-convert closed contours at pixel centers. */
static void ass_fill(struct ass_canvas *c, int n)
{
   int i, row, top = c->t->height, bottom = 0;
   if (!c->paint || n < 3) return;
   for (i = 0; i < n; i++)
   {
      int y = (int)c->points[i].y;
      if (top > y) top = y;
      if (bottom < y) bottom = y;
   }
   if (top < 0) top = 0;
   if (bottom >= c->t->height) bottom = c->t->height - 1;
   for (row = top; row <= bottom && c->budget; row++)
   {
      float y = row + 0.5f;
      int count = 0;
      for (i = 0; i < n; i++)
      {
         struct ass_point a = c->points[i], b = c->points[(i+1)%n];
         if ((a.y > y) != (b.y > y))
            c->cuts[count++] = (int)(a.x + (b.x-a.x) * ((y-a.y)/(b.y-a.y)) + 0.5f);
      }
      qsort(c->cuts, count, sizeof(int), ass_cut_order);
      for (i = 1; i < count; i += 2)
         ass_rect(c, c->cuts[i-1], row, c->cuts[i]-c->cuts[i-1], 1,
               ass_ink(c, c->pen.argb));
   }
}

static const char *ass_path(struct ass_canvas *c, const char *p)
{
   int n = 0, k = 0, width = 0, height = 0;
   char cmd = 0;
   float scale = 1.0f / (1 << (c->drawing - 1));
   struct ass_point curve[4];
   while (*p && *p != '{')
   {
      float x, y;
      if (*p == ' ' || *p == ',' || *p == '\t') { p++; continue; }
      if ((*p < '0' || *p > '9') && *p != '-' && *p != '.' && *p != '+')
      {
         cmd = *p++;
         k = 0;
         if (cmd == 'm') { ass_fill(c, n); n = 0; }
         continue;
      }
      x = ass_clamp(ass_read(&p) * c->sx * scale, -65536, 65536);
      y = ass_clamp(ass_read(&p) * c->sy * scale, -65536, 65536);
      if (x > width) width = (int)x;
      if (y > height) height = (int)y;
      x += c->x; y += c->y;
      if (cmd == 'b' && n)
      {
         curve[++k].x = x; curve[k].y = y;
         if (k == 3)
         {
            int j;
            curve[0] = c->points[n-1];
            for (j = 1; j <= 16 && n < 512; j++)
            {
               float t = j / 16.0f, u = 1-t;
               c->points[n].x = u*u*u*curve[0].x + 3*u*u*t*curve[1].x
                  + 3*u*t*t*curve[2].x + t*t*t*curve[3].x;
               c->points[n++].y = u*u*u*curve[0].y + 3*u*u*t*curve[1].y
                  + 3*u*t*t*curve[2].y + t*t*t*curve[3].y;
            }
            k = 0;
         }
      }
      else if (n < 512)
      {
         c->points[n].x = x; c->points[n++].y = y;
      }
   }
   ass_fill(c, n);
   c->x += width;
   if (c->heights[c->line] < height) c->heights[c->line] = height;
   return p;
}

static uint32_t ass_rgb(const char *p, uint32_t reset)
{
   uint32_t value = 0;
   if (*p != '&') return reset;
   p++;
   if (*p == 'H' || *p == 'h') p++;
   while (*p)
   {
      unsigned digit = (unsigned char)*p++;
      if (digit >= '0' && digit <= '9') digit -= '0';
      else if (digit >= 'a' && digit <= 'f') digit -= 'a'-10;
      else if (digit >= 'A' && digit <= 'F') digit -= 'A'-10;
      else break;
      value = value * 16 + digit;
   }
   return 0xff000000U | (value & 255) << 16 | (value & 0xff00) | ((value >> 16) & 255);
}

static void ass_tags(struct ass_canvas *c, const char *p, const char *end, int nested, float f)
{
   while (p < end)
   {
      const char *q;
      float a, b;
      if (*p++ != '\\' || p == end) continue;
      if (!nested && !strncmp(p, "pos(", 4))
      {
         p += 4;
         c->anchor_x = ass_read(&p) * c->sx;
         c->anchor_y = ass_read(&p) * c->sy;
         c->positioned = 1;
      }
      else if (!nested && !strncmp(p, "move(", 5))
      {
         float x, y, t;
         p += 5;
         x = ass_read(&p); y = ass_read(&p);
         a = ass_read(&p); b = ass_read(&p);
         t = 0;
         if (*p == ',')
         {
            float begin = ass_read(&p), finish = ass_read(&p);
            t = ass_phase(c->elapsed, begin, finish);
         }
         else t = ass_phase(c->elapsed, 0, c->duration);
         c->anchor_x = (x + (a-x)*t)*c->sx;
         c->anchor_y = (y + (b-y)*t)*c->sy;
         c->positioned = 1;
      }
      else if (!nested && !strncmp(p, "fad(", 4))
      {
         p += 4;
         a = ass_read(&p); b = ass_read(&p);
         c->opacity = ass_phase(c->elapsed, 0, a) * ass_phase(c->duration-c->elapsed, 0, b);
      }
      else if (!nested && !strncmp(p, "t(", 2))
      {
         float accel = 1, t;
         p += 2;
         a = 0; b = c->duration;
         if (*p != '\\')
         {
            a = ass_read(&p);
            if (*p == ',' && p[1] == '\\') { accel = a; a = 0; }
            else
            {
               b = ass_read(&p);
               if (*p == ',' && p[1] != '\\') accel = ass_read(&p);
            }
         }
         t = ass_phase(c->elapsed, a, b);
         if (accel > 0 && accel != 1) t = (float)pow(t, accel);
         q = p;
         while (q < end && *q != ')') q++;
         ass_tags(c, p, q, 1, t);
         p = q;
      }
      else if (*p == 'c' || !strncmp(p, "1c", 2) || !strncmp(p, "2c", 2))
      {
         int second = *p == '2';
         uint32_t *color = second ? &c->pen.secondary : &c->pen.argb;
         p += *p == 'c' ? 1 : 2;
         if (*p == '&' || p == end || *p == '\\')
            *color = ass_mix(*color, ass_rgb(p, second ? c->event.base.secondary
                     : c->event.base.argb), f);
      }
      else if (!strncmp(p, "fs", 2) && p[2] >= '0' && p[2] <= '9')
      {
         p += 2;
         a = ass_read(&p);
         c->pen.size = (unsigned)ass_clamp(c->pen.size + (a-c->pen.size)*f, 1, 4096);
      }
      else if (!strncmp(p, "fn", 2))
      {
         p += 2; q = p;
         while (q < end && *q != '\\') q++;
         if (q-p < (int)sizeof(c->pen.face))
         {
            memcpy(c->pen.face, p, q-p);
            c->pen.face[q-p] = 0;
         }
         p = q;
      }
      else if (*p == 'r') c->pen = c->event.base;
      else if (*p == 'p' && p[1] >= '0' && p[1] <= '9')
      {
         p++;
         c->drawing = (int)ass_clamp(ass_read(&p), 0, 16);
      }
      else if (*p == 'k' || *p == 'K')
      {
         c->sweep = *p == 'K' || p[1] == 'f';
         p++;
         if (*p == 'o' || *p == 'f') p++;
         c->start = c->karaoke;
         c->karaoke += 10 * ass_clamp(ass_read(&p), 0, 1000000);
         c->finish = c->karaoke;
         if (c->syllable < 63) c->syllable++;
         c->origin = c->x;
      }
      else if (strchr("bius", *p) && (p[1] == '-' || (p[1] >= '0' && p[1] <= '9')))
      {
         unsigned bit = *p == 'b' ? 1 : *p == 'i' ? 2 : *p == 'u' ? 4 : 8;
         p++;
         if (ass_read(&p)) c->pen.flags |= bit;
         else c->pen.flags &= ~bit;
      }
   }
}

static unsigned ass_name_word(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

static unsigned ass_name_fold(unsigned c)
{
   return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* Unicode and Windows name records store UTF-16BE. Compare borrowed
 * table bytes with the requested family, full name or PostScript name. */
static int ass_face_matches(const rtt_font_t *font, const uint16_t *name, size_t units)
{
   uint32_t length;
   const uint8_t *table = rtt_table(font, "name", &length);
   unsigned i, count, strings;
   if (!table || length < 6 || !units) return 0;
   count = ass_name_word(table + 2);
   strings = ass_name_word(table + 4);
   if (count > (length - 6) / 12 || strings > length) return 0;
   for (i = 0; i < count; i++)
   {
      const uint8_t *r = table + 6 + 12*i;
      unsigned platform = ass_name_word(r);
      unsigned id = ass_name_word(r + 6);
      unsigned bytes = ass_name_word(r + 8);
      unsigned offset = strings + ass_name_word(r + 10);
      size_t j;
      if ((platform != 0 && platform != 3)
            || (id != 1 && id != 4 && id != 6 && id != 16)
            || bytes != units * 2 || offset > length || bytes > length - offset)
         continue;
      for (j = 0; j < units; j++)
         if (ass_name_fold(ass_name_word(table + offset + j*2)) != ass_name_fold(name[j]))
            break;
      if (j == units) return 1;
   }
   return 0;
}

/* Cache misses too, so the fallback font does not rescan attachments
 * for each glyph. The cache and all font bytes share the track lifetime. */
static int ass_select_face(struct ass_canvas *c)
{
   const uint8_t *face;
   size_t size, units;
   unsigned index;
   uint16_t name[64];
   if (!c->pen.face[0]) return 0;
   if (!strcmp(c->selected, c->pen.face)) return c->face != NULL;
   strcpy(c->selected, c->pen.face);
   c->face = NULL;
   face = rsubtitle_ass_font(c->track, c->selected, &size);
   if (face && rtt_init(&c->font, face, size, 0))
   {
      c->face = face;
      return 1;
   }
   units = utf8_conv_utf16(name, 64, c->selected, strlen(c->selected));
   index = 0;
   while ((face = rsubtitle_ass_next_font(c->track, &index, &size)) != NULL)
      if (size && rtt_init(&c->font, face, size, 0) && ass_face_matches(&c->font, name, units))
      {
         c->face = face;
         return 1;
      }
   return 0;
}

static int ass_custom(struct ass_canvas *c, const char *s, int px, uint32_t ink, int split)
{
   int gi, advance, lsb, x0, y0, x1, y1, w, h, row, x, y;
   unsigned cp = (unsigned char)*s++;
   float scale;
   if (!ass_select_face(c)) return 0;
   if (cp >= 128)
   {
      cp &= cp < 224 ? 31 : cp < 240 ? 15 : 7;
      while (*s) cp = (cp << 6) | (*s++ & 63);
   }
   gi = rtt_find_glyph(&c->font, cp);
   if (!gi) return 0;
   scale = rtt_scale_for_em_to_pixels(&c->font, (float)px);
   rtt_glyph_hmetrics(&c->font, gi, &advance, &lsb);
   advance = (int)ass_clamp(advance * scale + 0.5f, 1, 1024);
   if (!c->paint || !rtt_glyph_box(&c->font, gi, &x0, &y0, &x1, &y1)) return advance;
   x = (int)floor(x0 * scale);
   y = (int)floor(-y1 * scale);
   w = (int)ceil(x1 * scale) - x;
   h = (int)ceil(-y0 * scale) - y;
   if (w <= 0 || h <= 0 || w > 256 || h > 256) return advance;
   rtt_render_glyph(&c->font, &c->scratch, c->mask, w, h, w, scale, scale, gi, x0, y1, 0);
   for (row = 0; row < h; row++)
   {
      int col = 0;
      int shift = c->pen.flags & 2 ? (h-row)/5 : 0;
      while (col < w)
      {
         int at = col, alpha = c->mask[row*w+col++];
         uint32_t color = at+x < split ? ink : ass_ink(c, c->pen.secondary);
         while (col < w && c->mask[row*w+col] == alpha && col+x != split) col++;
         color = (color & 0xffffff) | (((color >> 24)*alpha/255) << 24);
         ass_rect(c, c->x+x+at+shift, c->y+px+y+row, col-at+(c->pen.flags&1), 1, color);
      }
   }
   return advance;
}

static void ass_begin_line(struct ass_canvas *c)
{
   unsigned align = c->event.base.alignment;
   int w = c->widths[c->line];
   c->x = 0;
   if (!c->paint) return;
   if (c->positioned)
      c->x = (int)ass_clamp(c->anchor_x, -65536, 65536) - w * ((align-1)%3) / 2;
   else if (align % 3 == 1) c->x = c->t->width / 20;
   else if (align % 3 == 2) c->x = (c->t->width-w)/2;
   else c->x = c->t->width - c->t->width/20 - w;
   c->origin = c->x;
}

static void ass_layout(struct ass_canvas *c)
{
   const char *p = c->event.script;
   int limit = 4096, unmatched = 0;
   c->line = c->drawing = c->syllable = 0;
   c->origin = 0;
   c->karaoke = c->start = c->finish = 0;
   c->sweep = 0;
   c->pen = c->event.base;
   ass_begin_line(c);
   while (*p && limit-- && c->budget)
   {
      int px, advance, split = 65536;
      uint32_t ink;
      char glyph[5];
      if (!unmatched && *p == '{')
      {
         const char *end = strchr(p, '}');
         if (end)
         {
            ass_tags(c, p+1, end, 0, 1);
            p = end+1;
            continue;
         }
         unmatched = 1;
      }
      if (c->drawing && *p != '{')
      {
         p = ass_path(c, p);
         continue;
      }
      px = (int)ass_clamp(c->pen.size * c->sy, 4, 256);
      if (c->heights[c->line] < px) c->heights[c->line] = px;
      if (*p == '\n' || (*p == '\\' && p[1] == 'N'))
      {
         p += *p == '\n' ? 1 : 2;
         if (c->line == 63) break;
         if (!c->paint) c->widths[c->line] = c->x;
         c->y += c->heights[c->line++];
         ass_begin_line(c);
         continue;
      }
      if (*p == '\\' && (p[1] == 'n' || p[1] == 'h'))
      {
         glyph[0] = ' '; glyph[1] = 0; p += 2;
      }
      else
      {
         int len = 0;
         do { glyph[len++] = *p++; } while (((unsigned char)*p & 192) == 128 && len < 4);
         glyph[len] = 0;
      }
      ink = ass_ink(c, c->elapsed < c->start ? c->pen.secondary : c->pen.argb);
      if (c->sweep && c->paint)
         split = (int)(c->ends[c->syllable] * ass_phase(c->elapsed,c->start,c->finish))
            - (c->x-c->origin);
      advance = ass_custom(c, glyph, px, ink, split);
      if (!advance)
      {
         advance = c->t->glyph(c->t->user, glyph, c->x, c->y, px,
               ink, c->pen.flags, 0);
         if (advance < 0 || advance > 4096) advance = 0;
         if (split < advance/2) ink = ass_ink(c, c->pen.secondary);
         if (c->paint && (ink >> 24) && c->x >= 0 && c->y >= 0
               && c->x+advance <= c->t->width && c->y+px <= c->t->height)
            c->t->glyph(c->t->user, glyph, c->x, c->y, px, ink, c->pen.flags, 1);
      }
      if (c->paint && (c->pen.flags & 4)) ass_rect(c,c->x,c->y+px-1,advance,1,ink);
      if (c->paint && (c->pen.flags & 8)) ass_rect(c,c->x,c->y+px/2,advance,1,ink);
      c->x += advance;
      if (!c->paint) c->ends[c->syllable] = c->x - c->origin;
   }
   if (!c->paint) c->widths[c->line] = c->x;
}

static void ass_canvas_destroy(void *data)
{
   struct ass_canvas *c = (struct ass_canvas*)data;
   rtt_scratch_free(&c->scratch);
   free(c);
}

int rsubtitle_ass_render(rsubtitle_srt_t *track, int64_t time_us,
      const rsubtitle_ass_target_t *target)
{
   return rsubtitle_ass_render_inset(track, time_us, target, 0, 0);
}

int rsubtitle_ass_render_inset(rsubtitle_srt_t *track, int64_t time_us,
      const rsubtitle_ass_target_t *target, int top, int bottom)
{
   struct ass_canvas *c;
   struct ass_workspace *workspace;
   int cached;
   size_t index = rsubtitle_srt_find(track, time_us);
   unsigned count = 0;
   rsubtitle_ass_event_t event;
   if (!target || !target->glyph || !target->rect || target->width < 1
         || target->height < 1 || target->width > 65535 || target->height > 65535
         || !rsubtitle_ass_event(track, index, &event)) return 0;
   if (top < 0 || bottom < 0 || top >= target->height ||
         bottom >= target->height - top)
      top = bottom = 0;
   if (top < target->height/20) top = target->height/20;
   if (bottom < target->height/20) bottom = target->height/20;
   workspace = rsubtitle_ass_workspace(track);
   cached = retro_atomic_cas_int(&workspace->busy, 0, 1);
   c = cached ? (struct ass_canvas*)workspace->canvas : NULL;
   if (!c)
   {
      c = (struct ass_canvas*)calloc(1, sizeof(*c));
      if (!c)
      {
         if (cached) retro_atomic_store_release_int(&workspace->busy, 0);
         return 0;
      }
      if (cached)
      {
         workspace->canvas = c;
         workspace->destroy = ass_canvas_destroy;
      }
   }
   c->track = track; c->t = target; c->budget = 32768;
   do
   {
      int i, row, height = 0;
      const rsubtitle_srt_cue_t *cue = rsubtitle_srt_cue(track, index);
      c->event = event;
      c->sx = (float)target->width/event.width;
      c->sy = (float)target->height/event.height;
      c->duration = (float)(((double)cue->end_us - cue->start_us)/1000);
      c->elapsed = (float)(((double)time_us - cue->start_us)/1000);
      if (!event.base.argb) c->event.base.argb = 0xffffffffU;
      if (!event.base.secondary) c->event.base.secondary = 0xffffff00U;
      if (!event.base.alignment) c->event.base.alignment = 2;
      if (!event.base.size) c->event.base.size = event.height/24 + 1;
      c->positioned = c->paint = c->y = 0;
      c->opacity = 1;
      memset(c->heights, 0, sizeof(c->heights));
      memset(c->ends, 0, sizeof(c->ends));
      ass_layout(c);
      for (i = 0; i <= c->line; i++) height += c->heights[i];
      row = (c->event.base.alignment - 1)/3;
      if (c->positioned)
         c->y = (int)ass_clamp(c->anchor_y,-65536,65536) - height*(2-row)/2;
      else if (row == 2) c->y = top;
      else if (row == 1)
      {
         c->y = (target->height-height)/2;
         if (height <= target->height-top-bottom)
         {
            if (c->y < top) c->y = top;
            if (c->y > target->height-bottom-height)
               c->y = target->height-bottom-height;
         }
      }
      else c->y = target->height-bottom-height*(1+(int)count);
      c->paint = 1;
      ass_layout(c);
      index = rsubtitle_srt_find_from(track, time_us, index+1);
   } while (++count < 8 && c->budget && rsubtitle_ass_event(track,index,&event));
   c->t = NULL;
   if (cached) retro_atomic_store_release_int(&workspace->busy, 0);
   else ass_canvas_destroy(c);
   return 1;
}
