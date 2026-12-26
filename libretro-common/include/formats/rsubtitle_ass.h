/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rsubtitle_ass.h).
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
#ifndef RSUBTITLE_ASS_H
#define RSUBTITLE_ASS_H
#include <formats/rsubtitle_srt.h>
RETRO_BEGIN_DECLS

/* Coordinates are top-left pixels, colors straight ARGB. The glyph
 * callback returns advance in pixels, including during measurement.
 * Rectangles implement paths, decorations and native RTT coverage. */
typedef struct rsubtitle_ass_target
{
   void *user;
   int width, height;
   int (*glyph)(void *user, const char *utf8, int x, int y, int size,
         uint32_t color, unsigned flags, int paint);
   void (*rect)(void *user, int x, int y, int w, int h, uint32_t color);
} rsubtitle_ass_target_t;

int rsubtitle_ass_render(rsubtitle_srt_t *track, int64_t time_us,
      const rsubtitle_ass_target_t *target);
/* Minimum vertical margins in target pixels for automatic alignment.
 * Explicit positions and motion retain the script's full video coordinates. */
int rsubtitle_ass_render_inset(rsubtitle_srt_t *track, int64_t time_us,
      const rsubtitle_ass_target_t *target, int top, int bottom);
RETRO_END_DECLS
#endif
