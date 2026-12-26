/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (subtitle_ass_test.c).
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "../../gfx/font/rtt_fonts.h"

static int xs[16], ys[16], sizes[16], glyphs, area;
static unsigned bits[16];
static uint32_t colors[16];

static int glyph(void *user, const char *s, int x, int y, int size,
      uint32_t color, unsigned flags, int paint)
{
   (void)user;
   assert(*s);
   if (paint)
   {
      assert(glyphs < 16);
      xs[glyphs] = x; ys[glyphs] = y; sizes[glyphs] = size;
      bits[glyphs] = flags; colors[glyphs++] = color;
   }
   return 10;
}

static void rect(void *user, int x, int y, int w, int h, uint32_t color)
{
   (void)user;
   assert(x >= 0 && y >= 0 && x+w <= 640 && y+h <= 360 && (color >> 24));
   area += w*h;
}

static void draw_inset(const char *text, int64_t us, int top, int bottom)
{
   rsubtitle_ass_target_t target = {NULL,640,360,glyph,rect};
   rsubtitle_srt_t *track;
   size_t n = strlen(text);
   char *owned = (char*)malloc(n);
   int status;
   assert(owned);
   memcpy(owned, text, n);
   track = rsubtitle_ass_begin(owned, n);
   do { status = rsubtitle_srt_iterate(track, 31); } while (!status);
   assert(status == 1 && rsubtitle_ass_retain(track));
   rsubtitle_srt_free(track);
   glyphs = area = 0;
   assert(rsubtitle_ass_render_inset(track, us, &target, top, bottom));
   assert(!rsubtitle_ass_render(track, 5000000, &target));
   rsubtitle_srt_free(track);
}

static void draw(const char *text, int64_t us)
{
   draw_inset(text, us, 0, 0);
}

#define EVENT "[Script Info]\nPlayResX: 320\nPlayResY: 180\n" \
   "[Events]\nFormat: Start, End, Text\nDialogue: 0:00:00.00,0:00:04.00,"

static void embedded_font(const unsigned char *font, size_t size)
{
   static const char prefix[] = "[Fonts]\nfontname: Test_0.ttf\n";
   static const char suffix[] = "\n[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:04.00,{\\fnTest\\fs32}A{\\fnRTT Test}O";
   char *data = (char*)malloc(sizeof(prefix) + size*2 + sizeof(suffix));
   size_t i, n = sizeof(prefix)-1;
   unsigned acc = 0, bits_pending = 0, column = 0;
   assert(data);
   memcpy(data, prefix, n);
   for (i = 0; i < size; i++)
   {
      acc = (acc << 8) | font[i];
      bits_pending += 8;
      while (bits_pending >= 6)
      {
         bits_pending -= 6;
         data[n++] = (char)(33 + ((acc >> bits_pending) & 63));
         if (++column == 80)
         {
            data[n++] = '\n';
            column = 0;
         }
      }
   }
   if (bits_pending) data[n++] = (char)(33 + ((acc << (6-bits_pending)) & 63));
   memcpy(data+n, suffix, sizeof(suffix));
   draw(data, 0);
   assert(!glyphs && area > 0);
   free(data);
}

static void attached_font(void)
{
   static const char packet[] = "0,0,Default,,0,0,0,,{\\fnRTT Test}A";
   rsubtitle_ass_target_t target = {NULL,640,360,glyph,rect};
   rsubtitle_srt_span_t *span = (rsubtitle_srt_span_t*)calloc(1, sizeof(*span));
   char *text = (char*)malloc(sizeof(packet));
   rsubtitle_srt_t *track;
   uint8_t *dst;
   int status;
   assert(span && text);
   memcpy(text, packet, sizeof(packet));
   span->length = sizeof(packet)-1;
   span->end_us = 1000000;
   track = rsubtitle_ass_begin_cues(text, sizeof(packet), span, 1);
   assert(track);
   dst = rsubtitle_ass_reserve_font(track, "other.otf", sizeof(rtt_test_cff));
   assert(dst);
   memcpy(dst, rtt_test_cff, sizeof(rtt_test_cff));
   assert(!rsubtitle_ass_reserve_font(track, "large.ttf", RSUBTITLE_SRT_MAX_INPUT));
   do { status = rsubtitle_srt_iterate(track, 1); } while (!status);
   assert(status == 1);
   glyphs = area = 0;
   assert(rsubtitle_ass_render(track, 0, &target));
   assert(!glyphs && area > 0);
   rsubtitle_srt_free(track);
   puts("PASS: packet selects an attached CFF font by family");
}

int main(int argc, char **argv)
{
   static const char motion[] = EVENT "{\\an7\\move(10,20,110,40,0,2000)"
      "\\fs10\\t(0,2000,\\fs30\\c&H0000FF&)}A{\\b1\\i1\\u1\\s1\\c&H00FF00&}B";
   static const char song[] = EVENT "{\\an7\\pos(10,20)\\k50}A{\\kf100}BC";
   draw(motion, 1000000);
   assert(glyphs == 2 && xs[0] == 120 && ys[0] == 60 && sizes[0] == 40);
   assert(colors[0] == 0xffff8080U && colors[1] == 0xff00ff00U);
   assert(bits[1] == 15 && area == 20);
   draw(motion, 0);
   assert(xs[0] == 20 && ys[0] == 40 && sizes[0] == 20);
   draw(song, 1000000);
   assert(xs[0] == 20 && ys[0] == 40 && colors[1] == 0xffffffffU
         && colors[2] == 0xffffff00U);
   draw(song, 250000);
   assert(colors[1] == 0xffffff00U);
   draw(EVENT "{\\an7\\pos(0,0)\\p1}m 0 0 l 10 0 10 5 0 5", 0);
   assert(!glyphs && area == 200);
   draw(EVENT "{\\an7\\pos(0,0)\\p1}m 0 0 b 0 10 10 10 10 0", 0);
   assert(!glyphs && area > 150 && area < 300);
   draw_inset(EVENT "{\\an8}A", 0, 100, 0);
   assert(glyphs == 1 && ys[0] == 100);
   draw_inset(EVENT "{\\an2}A", 0, 0, 100);
   assert(glyphs == 1 && ys[0] + sizes[0] <= 260);
   draw_inset(EVENT "{\\an7\\pos(12,10)}A", 0, 100, 0);
   assert(glyphs == 1 && ys[0] == 20 && xs[0] == 24);
   draw(EVENT "{\\fad(1000,0)}A", 500000);
   assert((colors[0] >> 24) == 127);
   attached_font();
   embedded_font(rtt_test_ttf, sizeof(rtt_test_ttf));
   embedded_font(rtt_test_cff, sizeof(rtt_test_cff));
   if (argc == 2)
   {
      FILE *file = fopen(argv[1], "rb");
      long n;
      char *text;
      assert(file && !fseek(file, 0, SEEK_END));
      n = ftell(file);
      assert(n > 0 && !fseek(file, 0, SEEK_SET));
      text = (char*)malloc(n + 1);
      assert(text && fread(text, 1, n, file) == (size_t)n);
      text[n] = 0;
      fclose(file);
      draw(text, 0);
      assert(!glyphs && area > 0);
      free(text);
      puts("PASS: embedded font rasterized through RTT");
   }
   puts("PASS: native ASS positioning, overrides, animation, karaoke and vector coverage");
   return 0;
}
