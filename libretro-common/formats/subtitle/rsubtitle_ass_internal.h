/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rsubtitle_ass_internal.h).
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

/*
 * What it implements: SSA and ASS dialogue extraction into timed text cues.
 *
 * What it does not implement: subtitle rendering, subtitle writing or
 * styled-text layout.
 */

/* Timed SSA v4 / ASS v4+ events for the shared timed cue index.
 * All fields and display text are split or compacted in owned storage. */
static char *ass_trim(char *p)
{
   char *end;
   while (*p == ' ' || *p == '\t') p++;
   end = p + strlen(p);
   while (end > p && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
   return p;
}

static int ass_equal(const char *p, const char *lower)
{
   while (*lower)
   {
      unsigned c = (unsigned char)*p++;
      if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
      if (c != (unsigned char)*lower++) return 0;
   }
   return !*p;
}

static int ass_time(const char *p, int64_t *us)
{
   uint64_t h, m, s, cs;
   if (!srt_number(&p, 1, 6, 999999, &h) || *p++ != ':'
         || !srt_number(&p, 2, 2, 59, &m) || *p++ != ':'
         || !srt_number(&p, 2, 2, 59, &s) || *p++ != '.'
         || !srt_number(&p, 2, 2, 99, &cs) || *p)
      return 0;
   *us = (int64_t)((h * 3600 + m * 60 + s) * 100 + cs) * 10000;
   return 1;
}

static int ass_format(rsubtitle_srt_t *track, char *p)
{
   unsigned i, start = 0, end = 0;
   track->ass_style_field = 0;
   for (i = 1; i <= 32; i++)
   {
      char *next = strchr(p, ',');
      if (next) *next++ = 0;
      p = ass_trim(p);
      if (ass_equal(p, "text"))
      {
         if (next || !start || !end) return 0;
         track->ass_start = start;
         track->ass_end = end;
         track->ass_text = i;
         return 1;
      }
      if (!next || !*p) return 0;
      if (ass_equal(p, "style")) track->ass_style_field = i;
      if (ass_equal(p, "start"))
      {
         if (start) return 0;
         start = i;
      }
      if (ass_equal(p, "end"))
      {
         if (end) return 0;
         end = i;
      }
      p = next;
   }
   return 0;
}

const rsubtitle_ass_style_t *rsubtitle_ass_style(
      const rsubtitle_srt_t *track, size_t index)
{
   if (index >= rsubtitle_srt_count(track) || !track->ass_styles)
      return NULL;
   {
      const rsubtitle_ass_style_t *style = &track->ass_styles[track->entries[index].order].style;
      return style->argb || style->alignment || style->size || style->flags
         || style->face[0] || style->secondary ? style : NULL;
   }
}

int rsubtitle_ass_event(const rsubtitle_srt_t *track, size_t index,
      rsubtitle_ass_event_t *event)
{
   const struct ass_event_data *data;
   if (!event || index >= rsubtitle_srt_count(track) || !track->ass_styles) return 0;
   data = &track->ass_styles[track->entries[index].order];
   event->script = data->script;
   event->base = data->style;
   event->base.argb = data->primary;
   event->width = track->ass_x ? track->ass_x : track->ass_y ? track->ass_y * 4 / 3 : 384;
   event->height = track->ass_y ? track->ass_y : track->ass_x ? (track->ass_x * 3 + 3) / 4 : 288;
   if (!event->height) event->height = 1;
   return 1;
}

static unsigned ass_unsigned(const char *p)
{
   uint64_t n;
   return srt_number(&p, 1, 5, 65535, &n) ? (unsigned)n : 0;
}

static unsigned ass_fold(unsigned c)
{
   return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

uint8_t *rsubtitle_ass_reserve_font(rsubtitle_srt_t *track,
      const char *name, size_t size)
{
   size_t length;
   struct ass_font_data *font;
   if (!track || !track->ass || !track->spans || track->span_cursor
         || track->font_count >= 32 || !name || !*name || !size
         || size > RSUBTITLE_SRT_MAX_INPUT - track->font_bytes)
      return NULL;
   length = strlen(name);
   if (length > 255) return NULL;
   if (!track->fonts)
      track->fonts = (struct ass_font_data*)calloc(32, sizeof(*track->fonts));
   if (!track->fonts) return NULL;
   font = &track->fonts[track->font_count];
   font->data = (uint8_t*)malloc(size + length + 1);
   if (!font->data) return NULL;
   font->size = size;
   font->name = (char*)font->data + size;
   memcpy(font->name, name, length + 1);
   track->font_count++;
   track->font_bytes += size;
   return font->data;
}

const uint8_t *rsubtitle_ass_next_font(const rsubtitle_srt_t *track,
      unsigned *index, size_t *size)
{
   while (*index < track->font_count)
   {
      const struct ass_font_data *font = &track->fonts[(*index)++];
      if (!font->size) continue;
      *size = font->size;
      return font->data;
   }
   return NULL;
}

const uint8_t *rsubtitle_ass_font(const rsubtitle_srt_t *track,
      const char *name, size_t *size)
{
   unsigned i;
   if (!track || !name || !*name || !size) return NULL;
   for (i = 0; i < track->font_count; i++)
   {
      const struct ass_font_data *font = &track->fonts[i];
      const char *a = font->name, *b = name;
      while (*b)
      {
         if (*b == ' ') { b++; continue; }
         if (*a == ' ') { a++; continue; }
         if (ass_fold((unsigned char)*a) != ass_fold((unsigned char)*b)) break;
         a++; b++;
      }
      if (!*b && (!*a || *a == '.' || *a == '_') && font->size)
      {
         *size = font->size;
         return font->data;
      }
   }
   return NULL;
}

/* Six-bit SSA font encoding. Output always trails the line being read. */
static int ass_font_line(rsubtitle_srt_t *track, char *line)
{
   struct ass_font_data *font;
   if (!strncmp(line, "fontname:", 9))
   {
      track->font_active = 0;
      if (track->font_count == 32) return 1;
      if (!track->fonts)
         track->fonts = (struct ass_font_data*)calloc(32, sizeof(*track->fonts));
      if (!track->fonts) return 0;
      font = &track->fonts[track->font_count++];
      font->name = ass_trim(line + 9);
      track->font_active = 1;
      track->font_bits = track->font_value = 0;
      return 1;
   }
   if (!track->font_active || !*line) return 1;
   font = &track->fonts[track->font_count - 1];
   if (!font->data) font->data = (uint8_t*)line;
   while (*line)
   {
      unsigned value = (unsigned char)*line++ - 33u;
      if (value > 63)
      {
         font->size = track->font_active = 0;
         break;
      }
      track->font_value = (track->font_value << 6) | value;
      track->font_bits += 6;
      if (track->font_bits >= 8)
      {
         track->font_bits -= 8;
         font->data[font->size++] = (uint8_t)(track->font_value >> track->font_bits);
      }
   }
   return 1;
}

static unsigned ass_alignment(const char *p, int legacy)
{
   static const unsigned map[] = {0,1,2,3,0,7,8,9,0,4,5,6};
   uint64_t n;
   if (!srt_number(&p, 1, 2, legacy ? 11 : 9, &n)) return 0;
   return legacy ? map[n] : (unsigned)n;
}

/* ASS stores the red channel in the least significant byte. */
static uint32_t ass_primary(const char *p)
{
   uint32_t value = 0;
   unsigned count = 0;
   if (p[0] == '&' && (p[1] == 'H' || p[1] == 'h'))
   {
      p += 2;
      while (count < 8)
      {
         unsigned c = (unsigned char)*p++;
         if (c >= '0' && c <= '9') c -= '0';
         else if (c >= 'A' && c <= 'F') c -= 'A' - 10;
         else if (c >= 'a' && c <= 'f') c -= 'a' - 10;
         else break;
         value = value * 16 + c;
         count++;
      }
      if (!count) return 0;
   }
   else
   {
      uint64_t n;
      int negative = *p == '-';
      if (negative) p++;
      if (!srt_number(&p, 1, 10, 0xffffffffU, &n)) return 0;
      value = negative ? 0u - (uint32_t)n : (uint32_t)n;
   }
   return 0xff000000U | ((value & 255) << 16) | (value & 0xff00)
      | ((value >> 16) & 255);
}

static int ass_style_line(rsubtitle_srt_t *track, char *p, int format)
{
   unsigned i;
   struct ass_named_style named;
   memset(&named, 0, sizeof(named));
   if (format)
   {
      track->ass_name = track->ass_color = track->ass_align = 0;
      track->ass_face = track->ass_size = track->ass_secondary = 0;
      memset(track->ass_flags, 0, sizeof(track->ass_flags));
   }
   for (i = 1; p && i <= 64; i++)
   {
      char *next = strchr(p, ',');
      if (next) *next++ = 0;
      p = ass_trim(p);
      if (format)
      {
         if (ass_equal(p, "fontname")) track->ass_face = i;
         if (ass_equal(p, "fontsize")) track->ass_size = i;
         if (ass_equal(p, "secondarycolour")) track->ass_secondary = i;
         if (ass_equal(p, "bold")) track->ass_flags[0] = i;
         if (ass_equal(p, "italic")) track->ass_flags[1] = i;
         if (ass_equal(p, "underline")) track->ass_flags[2] = i;
         if (ass_equal(p, "strikeout")) track->ass_flags[3] = i;
         if (ass_equal(p, "name")) track->ass_name = i;
         if (ass_equal(p, "primarycolour")) track->ass_color = i;
         if (ass_equal(p, "alignment")) track->ass_align = i;
      }
      else if (i == track->ass_face && strlen(p) < sizeof(named.style.face))
         strcpy(named.style.face, p);
      else if (i == track->ass_size) named.style.size = ass_unsigned(p);
      else if (i == track->ass_secondary) named.style.secondary = ass_primary(p);
      else if (i == track->ass_name) named.name = p;
      else if (i == track->ass_color) named.style.argb = ass_primary(p);
      else if (i == track->ass_align)
         named.style.alignment = ass_alignment(p, track->line_kind == 2);
      else if (p[0] == '-' || ass_unsigned(p))
      {
         unsigned j;
         for (j = 0; j < 4; j++)
            if (i == track->ass_flags[j]) named.style.flags |= 1u << j;
      }
      p = next;
   }
   if (named.name && *named.name && track->ass_count < 256)
   {
      if (!(track->ass_count % 16))
      {
         void *next = realloc(track->ass_names,
               (track->ass_count + 16) * sizeof(*track->ass_names));
         if (!next) return 0;
         track->ass_names = (struct ass_named_style*)next;
      }
      track->ass_names[track->ass_count++] = named;
   }
   return 1;
}

/* Matroska replaces the two timestamps with ReadOrder and supplies
 * timing separately. Both forms leave the final Text field unsplit. */
static int ass_dialogue(rsubtitle_srt_t *track, char *p, int embedded)
{
   unsigned i, fields = embedded ? 9 : track->ass_text;
   int drawing = 0, unmatched = 0;
   char *text, *out;
   rsubtitle_ass_style_t style = {0};
   char *plain = NULL;
   const char *script;
   int has_path = 0;
   uint32_t primary;
   unsigned depth = 0;
   for (i = 1; i < fields; i++)
   {
      char *next = strchr(p, ',');
      if (!next) return 0;
      *next++ = 0;
      if (i == (embedded ? 3 : track->ass_style_field))
      {
         unsigned n = track->ass_count;
         p = ass_trim(p);
         while (n--)
            if (!strcmp(p, track->ass_names[n].name))
            {
               style = track->ass_names[n].style;
               break;
            }
      }
      if (!embedded && i == track->ass_start
            && !ass_time(ass_trim(p), &track->pending.start_us)) return 0;
      if (!embedded && i == track->ass_end
            && !ass_time(ass_trim(p), &track->pending.end_us)) return 0;
      p = next;
   }
   if (track->pending.end_us <= track->pending.start_us) return 1;
   /* Keep the timed script in its original allocation. Only markup
    * needs a separate plain-text projection for legacy cue queries. */
   script = p;
   if (strpbrk(p, "{\\"))
   {
      plain = (char*)malloc(strlen(p) + 1);
      if (!plain) return 0;
   }
   primary = style.argb;
   text = out = plain ? plain : p;
   while (*p)
   {
      if (!unmatched && *p == '{')
      {
         char *close = strchr(p, '}');
         if (close)
         {
            depth = 0;
            while (++p < close)
            {
               if (*p == '(') depth++;
               if (*p == ')' && depth) depth--;
               if (depth || *p != '\\') continue;
               if (p[1] == 'a')
               {
                  unsigned align = p[2] == 'n' ? ass_alignment(p + 3, 0)
                     : ass_alignment(p + 2, 1);
                  if (align) style.alignment = align;
               }
               if (out == text && (p[1] == 'c' || (p[1] == '1' && p[2] == 'c')))
               {
                  const char *color = p + (p[1] == '1' ? 3 : 2);
                  if (*color == '&') style.argb = ass_primary(color);
                  else if (color == close || *color == '\\') style.argb = primary;
               }
               if (p[1] == 'r')
               {
                  drawing = 0;
                  if (out == text) style.argb = primary;
               }
               if (p[1] == 'p' && p[2] >= '0' && p[2] <= '9')
                  drawing = p[2] != '0';
            }
            p++;
            continue;
         }
         /* An unmatched opening brace is literal. */
         unmatched = 1;
         if (!drawing) *out++ = *p;
         p++;
      }
      else if (drawing)
      {
         if (*p == 'm' || *p == 'n') has_path = 1;
         p++;
      }
      else if (*p == '\\' && (p[1] == 'N' || p[1] == 'n' || p[1] == 'h'))
      {
         if (p[1] == 'h')
         {
            *out++ = (char)0xc2;
            *out++ = (char)0xa0;
         }
         else *out++ = p[1] == 'N' ? '\n' : ' ';
         p += 2;
      }
      else *out++ = *p++;
   }
   *out = 0;
   if (out == text && !has_path)
   {
      free(plain);
      return 1;
   }
   track->pending.text = text;
   track->pending.length = out - text;
   if (!srt_append(track, &track->pending))
   {
      free(plain);
      return 0;
   }
   if (!track->ass_styles)
   {
      track->ass_styles = (struct ass_event_data*)calloc(track->capacity,
            sizeof(*track->ass_styles));
      if (!track->ass_styles) { free(plain); return 0; }
   }
   track->ass_styles[track->count - 1].style = style;
   track->ass_styles[track->count - 1].primary = primary;
   track->ass_styles[track->count - 1].plain = plain;
   track->ass_styles[track->count - 1].script = script;
   return 1;
}

/* Names borrow header or sidecar bytes only during cue construction. */
static void ass_release_styles(rsubtitle_srt_t *track)
{
   free(track->ass_names);
   free(track->ass_header);
   track->ass_names = NULL;
   track->ass_header = NULL;
   track->ass_count = 0;
}

static int ass_lines_step(rsubtitle_srt_t *track)
{
   size_t end = track->scan;
   char *data = track->ass_header ? track->ass_header : track->data;
   char *line = data + track->line_begin, *value;
   if (end < track->written && data[end] != '\n' && data[end] != '\r')
   {
      unsigned length = track->ass_header
         ? srt_utf8_scalar(data + end, track->written - end) : 1;
      track->scan += length;
      return length && track->scan - track->line_begin <= 65536;
   }
   if (end == track->written && end == track->line_begin)
   {
      if (track->ass_header)
      {
         track->scan = 0;
         track->stage = SRT_CUES;
         return 1;
      }
      ass_release_styles(track);
      return track->count && srt_prepare_index(track);
   }
   data[end] = 0;
   track->scan = track->line_begin = end + (end < track->written);
   while (*line == ' ' || *line == '\t') line++;
   if (track->line_kind == 5 && !ass_equal(line, "[events]")
         && !ass_equal(line, "[graphics]") && !ass_equal(line, "[v4+ styles]")
         && !ass_equal(line, "[script info]") && !ass_equal(line, "[v4 styles]"))
      return ass_font_line(track, line);
   if (*line == '[')
   {
      line = ass_trim(line);
      track->line_kind = ass_equal(line, "[events]") ? 1
         : ass_equal(line, "[v4 styles]") ? 2
         : ass_equal(line, "[v4+ styles]") ? 3
         : ass_equal(line, "[script info]") ? 4
         : !track->ass_header && ass_equal(line, "[fonts]") ? 5 : 0;
      track->font_active = 0;
      track->ass_face = 2;
      track->ass_size = 3;
      track->ass_secondary = 5;
      track->ass_flags[0] = 8;
      track->ass_flags[1] = 9;
      track->ass_flags[2] = track->line_kind == 3 ? 10 : 0;
      track->ass_flags[3] = track->line_kind == 3 ? 11 : 0;
      track->ass_name = 1;
      track->ass_color = 4;
      track->ass_align = track->line_kind == 2 ? 13 : 19;
      track->ass_style_field = 4;
      track->ass_start = 2;
      track->ass_end = 3;
      track->ass_text = 10;
      return 1;
   }
   if (!track->line_kind || !(value = strchr(line, ':'))) return 1;
   *value++ = 0;
   line = ass_trim(line);
   if (track->line_kind == 4)
   {
      if (ass_equal(line, "playresx")) track->ass_x = ass_unsigned(ass_trim(value));
      if (ass_equal(line, "playresy")) track->ass_y = ass_unsigned(ass_trim(value));
      return 1;
   }
   if (track->line_kind >= 2)
   {
      if (ass_equal(line, "format")) return ass_style_line(track, value, 1);
      if (ass_equal(line, "style")) return ass_style_line(track, value, 0);
      return 1;
   }
   /* Matroska packets have fixed fields and their own timestamps. */
   if (track->ass_header) return 1;
   if (ass_equal(line, "format")) return ass_format(track, value);
   if (ass_equal(line, "dialogue")) return ass_dialogue(track, value, 0);
   return 1;
}
