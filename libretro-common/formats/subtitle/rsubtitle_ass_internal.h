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

/* Plain-text SSA v4 / ASS v4+ events for the shared timed cue index.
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

/* Matroska replaces the two timestamps with ReadOrder and supplies
 * timing separately. Both forms leave the final Text field unsplit. */
static int ass_dialogue(rsubtitle_srt_t *track, char *p, int embedded)
{
   unsigned i, fields = embedded ? 9 : track->ass_text;
   int drawing = 0, unmatched = 0;
   char *text, *out;
   for (i = 1; i < fields; i++)
   {
      char *next = strchr(p, ',');
      if (!next) return 0;
      *next++ = 0;
      if (!embedded && i == track->ass_start
            && !ass_time(ass_trim(p), &track->pending.start_us)) return 0;
      if (!embedded && i == track->ass_end
            && !ass_time(ass_trim(p), &track->pending.end_us)) return 0;
      p = next;
   }
   if (track->pending.end_us <= track->pending.start_us) return 1;
   text = out = p;
   while (*p)
   {
      if (!unmatched && *p == '{')
      {
         char *close = strchr(p, '}');
         if (close)
         {
            while (++p < close)
            {
               if (*p != '\\') continue;
               if (p[1] == 'r') drawing = 0;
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
      else if (drawing) p++;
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
   if (out == text) return 1;
   track->pending.text = text;
   track->pending.length = out - text;
   return srt_append(track, &track->pending);
}

static int ass_lines_step(rsubtitle_srt_t *track)
{
   size_t end = track->scan;
   char *line = track->data + track->line_begin, *value;
   if (end < track->written && track->data[end] != '\n')
      return ++track->scan - track->line_begin <= 65536;
   if (end == track->written && end == track->line_begin)
      return track->count && srt_prepare_index(track);
   track->data[end] = 0;
   track->scan = track->line_begin = end + (end < track->written);
   while (*line == ' ' || *line == '\t') line++;
   if (*line == '[')
   {
      track->line_kind = ass_equal(ass_trim(line), "[events]");
      track->ass_start = 2;
      track->ass_end = 3;
      track->ass_text = 10;
      return 1;
   }
   if (!track->line_kind || !(value = strchr(line, ':'))) return 1;
   *value++ = 0;
   line = ass_trim(line);
   if (ass_equal(line, "format")) return ass_format(track, value);
   if (ass_equal(line, "dialogue")) return ass_dialogue(track, value, 0);
   return 1;
}
