/* Copyright (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------
 * The following license statement only applies to this file (rmpeg2_test.c).
 * ---------------------------------------------------------------------------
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

/* MPEG-2 video through rmpeg1_video.
 *
 * With no arguments: three small streams FFmpeg wrote (progressive;
 * interlaced with field DCT and field motion; Table B.15, alternate scan,
 * the non-linear quantiser and 10-bit intra DC), each decoded whole and
 * fed one byte at a time, must give every frame, no error and no skipped
 * picture, and the same pixels as when they were checked against FFmpeg.
 * Lent rather than written, however the bytes arrive, each gives the same
 * frames, tags and protected pictures.
 * Frames held stay as they were through decoding and a change of size,
 * and holding them changes no frame, nor how a corrupt slice's
 * macroblocks are filled.
 *
 * With a stream and a reference (raw 4:2:0 frames, one per decoded
 * picture, as `ffmpeg -fps_mode passthrough -f rawvideo` writes them):
 * every frame within 3 of the reference and within 0.5 on average, as
 * two IEEE 1180 inverse transforms may differ, with no slice error. A
 * third argument skips that many reference frames first: leading B
 * pictures of an open GOP, which other decoders show and this one, with
 * no reference before them, counts as skipped.
 *
 * The CI workflow runs the second form over FFmpeg-written streams and
 * the field-picture, dual-prime and mixed streams of the ISO/IEC 13818-4
 * conformance suite.
 *
 * Build and run:  make && ./rmpeg2_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rmpeg1_video.h>

#include "rmpeg2_fixtures.h"

static unsigned failures;

#define CHECK(c) do { if (!(c)) { printf("  FAIL  %s (line %u)\n", #c, \
      (unsigned)__LINE__); failures++; } } while (0)

static unsigned long fnv(unsigned long h, const unsigned char *p, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      h = (h ^ p[i]) * 16777619UL;
   return h & 0xFFFFFFFFUL;
}

static unsigned long frame_hash(unsigned long h, const rmpeg1_video_frame_t *f)
{
   unsigned y;
   for (y = 0; y < f->height; y++)
      h = fnv(h, f->y + (size_t)y * f->y_stride, f->width);
   for (y = 0; y < (f->height + 1) / 2; y++)
      h = fnv(h, f->cb + (size_t)y * f->c_stride, (f->width + 1) / 2);
   for (y = 0; y < (f->height + 1) / 2; y++)
      h = fnv(h, f->cr + (size_t)y * f->c_stride, (f->width + 1) / 2);
   return h;
}

/* Stream positions handed to rmpeg1_video_protect() on each decoder the
 * helpers below make, and what it counted when they freed it */
static uint64_t prot_first[8], prot_end[8];
static unsigned prot_n;
static uint32_t prot_counted;

static rmpeg1_video_t *decoder_init(void)
{
   rmpeg1_video_t *v = rmpeg1_video_init();
   unsigned        i;
   for (i = 0; v && i < prot_n; i++)
      rmpeg1_video_protect(v, prot_first[i], prot_end[i]);
   return v;
}

static void decoder_free(rmpeg1_video_t *v)
{
   prot_counted = rmpeg1_video_protected_i(v);
   rmpeg1_video_free(v);
}

/* The stream fed @chunk bytes at a time; its frames' hash */
static unsigned long decode_all(const unsigned char *data, size_t len, size_t chunk,
      unsigned *frames, unsigned *errors, unsigned *skipped)
{
   rmpeg1_video_t      *v = decoder_init();
   rmpeg1_video_frame_t f;
   unsigned long        h = 2166136261UL;
   size_t               at = 0;

   *frames = 0;
   if (!v)
      return 0;
   while (at < len)
   {
      size_t n = len - at < chunk ? len - at : chunk;
      at += rmpeg1_video_write(v, data + at, n);
      while (rmpeg1_video_decode(v, &f))
      {
         h = frame_hash(h, &f);
         (*frames)++;
      }
   }
   rmpeg1_video_flush(v);
   while (rmpeg1_video_decode(v, &f))
   {
      h = frame_hash(h, &f);
      (*frames)++;
   }
   *errors  = rmpeg1_video_errors(v);
   *skipped = rmpeg1_video_skipped(v);
   decoder_free(v);
   return h;
}

/* The stream lent rather than written, @chunk bytes arriving at a time:
 *   0  into one buffer the stream grows in, each lend from where the
 *      last left off
 *   1  into a ring of @ring bytes, a span that reaches the ring's end
 *      lent as one that ends there
 *   2  each piece lent once as a span that ends, as a sector that is
 *      gone after the call
 *   3  pieces written and lent by turns
 * its frames' hash */
static unsigned long decode_lent(const unsigned char *data, size_t len, size_t chunk,
      int mode, size_t ring, unsigned *frames, unsigned *errors, unsigned *skipped)
{
   static unsigned char buf[4096];
   rmpeg1_video_t      *v = decoder_init();
   rmpeg1_video_frame_t f;
   unsigned long        h = 2166136261UL;
   size_t               fed = 0, at = 0, rp = 0, count = 0, piece = 0;
   int                  flushed = 0;

   *frames = 0;
   if (!v)
      return 0;
   for (;;)
   {
      const unsigned char *span;
      size_t               n, used = 0;
      int                  ends, got;

      /* What has arrived and is not used, as one span */
      if (mode == 0)
      {
         span = data + at;
         n    = fed - at;
         ends = 0;
      }
      else if (mode == 1)
      {
         span = buf + rp;
         n    = ring - rp < count ? ring - rp : count;
         ends = n < count;
      }
      else
      {
         span = data + at;
         n    = fed - at;
         ends = 1;
      }

      if (mode == 3 && (piece & 1) && n)
      {
         used = rmpeg1_video_write(v, span, n);
         got  = rmpeg1_video_decode(v, &f);
      }
      else
         got  = rmpeg1_video_decode_lent(v, n ? span : NULL, n, ends != 0, &used, &f);

      /* No more than was lent, and all of a span that ends unless a
       * picture came out first */
      if (used > n || (ends && !got && used != n))
      {
         failures++;
         break;
      }
      if (mode == 1)
      {
         rp     = (rp + used) % ring;
         count -= used;
      }
      else
         at    += used;

      if (got)
      {
         h = frame_hash(h, &f);
         (*frames)++;
         continue;
      }
      if (used)
         continue;

      /* Nothing more to do with what is in: more arrives, or the end */
      if (fed < len)
      {
         size_t k = len - fed < chunk ? len - fed : chunk;
         if (mode == 1)
         {
            size_t i;
            if (count + k > ring)
               k = ring - count;
            /* The ring is full of what the decoder will not take */
            if (!k)
            {
               failures++;
               break;
            }
            for (i = 0; i < k; i++)
               buf[(rp + count + i) % ring] = data[fed + i];
            count += k;
         }
         fed += k;
         piece++;
         continue;
      }
      if (flushed)
         break;
      rmpeg1_video_flush(v);
      flushed = 1;
   }
   *errors  = rmpeg1_video_errors(v);
   *skipped = rmpeg1_video_skipped(v);
   decoder_free(v);
   return h;
}

/* Lent however it arrives, the same frames as written whole */
static void test_lent(const char *name, const unsigned char *data, size_t len,
      unsigned long want)
{
   static const size_t chunk[] = { 1, 7, 188, 2324, 100000 };
   static const size_t ring[]  = { 4096, 1500, 701 };
   unsigned i, m, r, bad = 0, runs = 0;

   for (m = 0; m < 4; m++)
      for (i = 0; i < sizeof(chunk) / sizeof(chunk[0]); i++)
         for (r = 0; r < (m == 1 ? sizeof(ring) / sizeof(ring[0]) : 1); r++)
         {
            unsigned      frames, errors, skipped;
            unsigned long hash = decode_lent(data, len, chunk[i], (int)m,
                  ring[r], &frames, &errors, &skipped);
            runs++;
            if (hash != want || frames != 8 || errors || skipped)
            {
               printf("  %s lent: mode %u, %lu bytes at a time, ring %lu: %u frames, hash %08lx\n",
                     name, m, (unsigned long)chunk[i], (unsigned long)ring[r], frames, hash);
               bad++;
            }
         }
   printf("%s lent: %u of %u ways give the written frames\n", name, runs - bad, runs);
   CHECK(bad == 0);
}

/* A range of the stream given by position, the last 24 bytes of each I
 * picture, before the next picture, GOP, sequence header or end: the
 * protected I pictures counted when lent as when written, so lent bytes
 * keep their place in the stream */
static void test_lent_positions(const char *name, const unsigned char *data, size_t len)
{
   static const size_t chunk[] = { 7, 188 };
   unsigned      frames, errors, skipped, m, i, bad = 0;
   uint32_t      written;
   size_t        k;

   prot_n = 0;
   for (k = 0; k + 6 < len && prot_n < 8; k++)
      if (!data[k] && !data[k + 1] && data[k + 2] == 1 && data[k + 3] == 0x00
            && ((data[k + 5] >> 3) & 7) == 1)
      {
         size_t e = k + 4;
         while (e + 4 <= len && !(!data[e] && !data[e + 1] && data[e + 2] == 1
                  && (data[e + 3] == 0x00 || data[e + 3] == 0xB3
                     || data[e + 3] == 0xB8 || data[e + 3] == 0xB7)))
            e++;
         if (e + 4 > len)
            e = len;
         prot_first[prot_n] = e - 24;
         prot_end[prot_n++] = e;
      }

   decode_all(data, len, len, &frames, &errors, &skipped);
   written = prot_counted;
   for (m = 0; m < 4; m++)
      for (i = 0; i < sizeof(chunk) / sizeof(chunk[0]); i++)
      {
         decode_lent(data, len, chunk[i], (int)m, 701, &frames, &errors, &skipped);
         bad += prot_counted != written;
      }
   printf("%s lent positions: %u I picture(s) protected as written, %u way(s) differ\n",
         name, (unsigned)written, bad);
   CHECK(written > 0 && bad == 0);
   prot_n = 0;
}

/* The first frame held to the end, and every other frame held as it
 * comes out and let go at the next: each the same when let go as when it
 * came out, and the frames the same as with none held. Then the two still
 * held through the stream again with a narrower picture, which makes the
 * planes again: each still there and the same. */
static void test_holds(const char *name, const unsigned char *data, size_t len,
      unsigned long want)
{
   static unsigned char narrow[8192];
   rmpeg1_video_t      *v = rmpeg1_video_init();
   rmpeg1_video_frame_t f, kept[2];
   unsigned long        h = 2166136261UL, at_hold[2];
   int                  handle[2] = { -1, -1 };
   unsigned             frames = 0, changed = 0, i;
   int                  flushed = 0;

   CHECK(v != NULL);
   if (!v)
      return;
   CHECK(rmpeg1_video_set_holds(v, 2));
   CHECK(rmpeg1_video_write(v, data, len) == len);
   for (;;)
   {
      if (!rmpeg1_video_decode(v, &f))
      {
         if (flushed)
            break;
         rmpeg1_video_flush(v);
         flushed = 1;
         continue;
      }
      h = frame_hash(h, &f);
      i = frames++ ? 1 : 0;
      if (handle[i] >= 0)
      {
         changed += frame_hash(2166136261UL, &kept[i]) != at_hold[i];
         rmpeg1_video_release(v, handle[i]);
      }
      kept[i]    = f;
      at_hold[i] = frame_hash(2166136261UL, &f);
      handle[i]  = rmpeg1_video_hold(v, &f);
      CHECK(handle[i] >= 0);
   }
   CHECK(!rmpeg1_video_set_holds(v, 1));
   printf("%s holds: %u frames, %u changed while held\n", name, frames, changed);
   CHECK(frames == 8 && h == want && changed == 0);

   /* A sequence header that is not 64 wide makes the planes again */
   CHECK(len <= sizeof(narrow) && data[3] == 0xB3 && data[4] == 0x04);
   if (len <= sizeof(narrow))
   {
      memcpy(narrow, data, len);
      narrow[4] = 0x02;
      rmpeg1_video_reset(v);
      CHECK(rmpeg1_video_write(v, narrow, len) == len);
      rmpeg1_video_flush(v);
      while (rmpeg1_video_decode(v, &f))
         CHECK(f.width == 32);
      CHECK(rmpeg1_video_width(v) == 32);
      for (i = 0; i < 2; i++)
      {
         CHECK(frame_hash(2166136261UL, &kept[i]) == at_hold[i]);
         rmpeg1_video_release(v, handle[i]);
      }
   }
   rmpeg1_video_free(v);
}

/* The frames' hashes from a decoder with two holds, used as test_holds()
 * uses them when @hold is set */
static unsigned decode_hashes(const unsigned char *data, size_t len, int hold,
      unsigned long *hash, unsigned max, unsigned *errors)
{
   rmpeg1_video_t      *v = rmpeg1_video_init();
   rmpeg1_video_frame_t f;
   int                  handle[2] = { -1, -1 };
   unsigned             n = 0, i;

   if (!v)
      return 0;
   rmpeg1_video_set_holds(v, 2);
   rmpeg1_video_write(v, data, len);
   rmpeg1_video_flush(v);
   while (rmpeg1_video_decode(v, &f) && n < max)
   {
      hash[n] = frame_hash(2166136261UL, &f);
      i = n++ ? 1 : 0;
      if (hold)
      {
         if (handle[i] >= 0)
            rmpeg1_video_release(v, handle[i]);
         handle[i] = rmpeg1_video_hold(v, &f);
      }
   }
   *errors = rmpeg1_video_errors(v);
   rmpeg1_video_free(v);
   return n;
}

/* A slice made corrupt in every picture after the first, on a decoder
 * with holds: the macroblocks it leaves are filled the same whatever the
 * slot decoded into held before, so the frames are the same whether
 * pictures are held or not */
static void test_conceal(const char *name, const unsigned char *data, size_t len)
{
   static unsigned char bad[8192];
   unsigned long        a[16], b[16];
   unsigned             na, nb, ea, eb, pictures = 0, same = 0, i;
   size_t               k;

   CHECK(len <= sizeof(bad));
   if (len > sizeof(bad))
      return;
   memcpy(bad, data, len);
   for (k = 0; k + 12 < len; k++)
   {
      if (!bad[k] && !bad[k + 1] && bad[k + 2] == 1 && bad[k + 3] == 0x00)
         pictures++;
      /* the second slice of the picture: its data after the header */
      if (pictures > 1 && !bad[k] && !bad[k + 1] && bad[k + 2] == 1 && bad[k + 3] == 0x02)
         memset(bad + k + 6, 0xFF, 4);
   }

   na = decode_hashes(bad, len, 0, a, 16, &ea);
   nb = decode_hashes(bad, len, 1, b, 16, &eb);
   for (i = 0; i < na && i < nb; i++)
      same += a[i] == b[i];
   printf("%s concealed: %u slice errors, %u of %u frames the same held\n",
         name, ea, same, na);
   CHECK(ea > 0 && ea == eb && na == 8 && nb == 8 && same == na);
}

/* Access unit by access unit - a picture with the headers before it,
 * each tagged with its number - every frame comes out with the tag of
 * the picture it is (a field pair, its first field's): that picture's
 * temporal reference and coding type, read from its header here, each
 * once */
static void test_tags(const char *name, const unsigned char *data, size_t len, int lend)
{
   rmpeg1_video_t      *v = rmpeg1_video_init();
   rmpeg1_video_frame_t f;
   unsigned             tref[64], type[64], aus = 0, frames = 0, bad = 0, reordered = 0, last = 0;
   unsigned char        seen[64];
   size_t               at = 0, i;
   int                  after_slice = 1;

   memset(seen, 0, sizeof(seen));
   CHECK(v != NULL);
   if (!v)
      return;
   for (i = 0; i <= len; i++)
   {
      unsigned code = i + 3 < len && !data[i] && !data[i + 1] && data[i + 2] == 1 ? data[i + 3] : 0x100;
      /* a picture, GOP or sequence header after slices starts the next
       * unit; the end of the data ends the last */
      if (i == len || ((code == 0x00 || code == 0xB3 || code == 0xB8) && after_slice))
      {
         if (i > at)
         {
            size_t off = 0, used = 0;
            int    got;
            /* Lent as a span that ends, as a sector that is gone after
             * the call, or written */
            if (!lend)
               CHECK(rmpeg1_video_write(v, data + at, i - at) == i - at);
            for (;;)
            {
               if (lend && off < i - at)
               {
                  got  = rmpeg1_video_decode_lent(v, data + at + off,
                        i - at - off, true, &used, &f);
                  off += used;
                  if (!got && !used)
                     break;
               }
               else if (!(got = rmpeg1_video_decode(v, &f)))
                  break;
               if (!got)
                  continue;
               frames++;
               if (f.tag < 1 || f.tag > aus || seen[f.tag] || tref[f.tag] != f.temporal_ref
                     || type[f.tag] != f.coding_type)
                  bad++;
               else
                  seen[f.tag] = 1;
               reordered += f.tag < last;
               last = (unsigned)f.tag;
            }
            CHECK(!lend || off == i - at);
         }
         at = i;
         after_slice = 0;
         if (i < len && aus + 1 < 64)
            rmpeg1_video_set_tag(v, ++aus);
      }
      if (code == 0x00 && i + 6 < len)
      {
         tref[aus] = ((unsigned)data[i + 4] << 2) | (data[i + 5] >> 6);
         type[aus] = (data[i + 5] >> 3) & 7;
      }
      if (code >= 0x01 && code <= 0xAF)
         after_slice = 1;
   }
   rmpeg1_video_flush(v);
   while (rmpeg1_video_decode(v, &f))
   {
      frames++;
      if (f.tag < 1 || f.tag > aus || seen[f.tag] || tref[f.tag] != f.temporal_ref
            || type[f.tag] != f.coding_type)
         bad++;
      else
         seen[f.tag] = 1;
      reordered += f.tag < last;
      last = (unsigned)f.tag;
   }
   printf("%s%s: %u units tagged, %u frames back with theirs, %u out of decode order\n",
         name, lend ? " lent" : "", aus, frames - bad, reordered);
   CHECK(bad == 0 && frames == 8);
   rmpeg1_video_free(v);
}

static void test_fixture(const char *name, const unsigned char *data, size_t len,
      unsigned long want)
{
   unsigned      frames, errors, skipped, frames1, errors1, skipped1;
   unsigned long whole = decode_all(data, len, len, &frames, &errors, &skipped);
   unsigned long bytes = decode_all(data, len, 1, &frames1, &errors1, &skipped1);

   printf("%s: %u frames, hash %08lx\n", name, frames, whole);
   CHECK(frames == 8 && errors == 0 && skipped == 0);
   CHECK(whole == want);
   CHECK(frames1 == frames && errors1 == 0 && skipped1 == 0 && bytes == whole);
}

static void test_reference(const char *path, const char *reference, long lead)
{
   FILE                *input  = fopen(path, "rb");
   FILE                *oracle = fopen(reference, "rb");
   rmpeg1_video_t      *v      = rmpeg1_video_init();
   rmpeg1_video_frame_t frame;
   unsigned char        bytes[4096];
   unsigned             frames = 0, peak = 0;
   unsigned long        samples = 0, difference = 0;
   int                  finished = 0, started = 0;

   CHECK(input && oracle && v);
   if (!input || !oracle || !v)
      return;
   while (!finished)
   {
      size_t n = fread(bytes, 1, sizeof(bytes), input);
      if (n)
         CHECK(rmpeg1_video_write(v, bytes, n) == n);
      else
      {
         rmpeg1_video_flush(v);
         finished = 1;
      }
      while (rmpeg1_video_decode(v, &frame))
      {
         unsigned plane, y, x;
         if (!started)
         {
            /* the reference's leading frames, as many frames as asked */
            long skip = lead * (long)frame.width * (long)frame.height * 3 / 2;
            CHECK(fseek(oracle, skip, SEEK_SET) == 0);
            started = 1;
         }
         frames++;
         for (plane = 0; plane < 3; plane++)
         {
            const unsigned char *p = plane == 0 ? frame.y : plane == 1 ? frame.cb : frame.cr;
            unsigned w      = plane == 0 ? frame.width  : (frame.width + 1) / 2;
            unsigned h      = plane == 0 ? frame.height : (frame.height + 1) / 2;
            unsigned stride = plane == 0 ? frame.y_stride : frame.c_stride;
            for (y = 0; y < h; y++)
               for (x = 0; x < w; x++)
               {
                  int      expected = fgetc(oracle);
                  unsigned error;
                  if (expected == EOF)
                  {
                     CHECK(expected != EOF);
                     goto done;
                  }
                  error = (unsigned)abs((int)p[(size_t)y * stride + x] - expected);
                  if (error > peak)
                     peak = error;
                  difference += error;
                  samples++;
               }
         }
      }
   }
done:
   CHECK(frames > 0 && fgetc(oracle) == EOF);
   CHECK(rmpeg1_video_errors(v) == 0);
   CHECK(peak <= 3 && difference * 2 <= samples);
   printf("%s: frames=%u skipped=%u peak=%u mean=%f\n", path, frames,
         (unsigned)rmpeg1_video_skipped(v), peak,
         samples ? (double)difference / samples : 0.0);
   fclose(input);
   fclose(oracle);
   rmpeg1_video_free(v);
}

int main(int argc, char **argv)
{
   if (argc >= 3)
      test_reference(argv[1], argv[2], argc > 3 ? atol(argv[3]) : 0);
   else
   {
      test_fixture("progressive", m2_prog,  sizeof(m2_prog),  0x595061e8UL);
      test_fixture("interlaced",  m2_ilace, sizeof(m2_ilace), 0xe0cab4caUL);
      test_fixture("tools",       m2_tools, sizeof(m2_tools), 0x5c9b314eUL);
      test_lent("progressive", m2_prog,  sizeof(m2_prog),  0x595061e8UL);
      test_lent("interlaced",  m2_ilace, sizeof(m2_ilace), 0xe0cab4caUL);
      test_lent("tools",       m2_tools, sizeof(m2_tools), 0x5c9b314eUL);
      test_holds("progressive", m2_prog,  sizeof(m2_prog),  0x595061e8UL);
      test_holds("interlaced",  m2_ilace, sizeof(m2_ilace), 0xe0cab4caUL);
      test_holds("tools",       m2_tools, sizeof(m2_tools), 0x5c9b314eUL);
      test_conceal("progressive", m2_prog,  sizeof(m2_prog));
      test_conceal("interlaced",  m2_ilace, sizeof(m2_ilace));
      test_conceal("tools",       m2_tools, sizeof(m2_tools));
      test_lent_positions("progressive", m2_prog,  sizeof(m2_prog));
      test_lent_positions("interlaced",  m2_ilace, sizeof(m2_ilace));
      test_lent_positions("tools",       m2_tools, sizeof(m2_tools));
      test_tags("progressive tags",  m2_prog,  sizeof(m2_prog), 0);
      test_tags("progressive tags",  m2_prog,  sizeof(m2_prog), 1);
      test_tags("interlaced tags",   m2_ilace, sizeof(m2_ilace), 0);
      test_tags("interlaced tags",   m2_ilace, sizeof(m2_ilace), 1);
      test_tags("tools tags",        m2_tools, sizeof(m2_tools),  0);
      test_tags("tools tags",        m2_tools, sizeof(m2_tools),  1);
   }
   if (failures)
      printf("\n%u check(s) failed\n", failures);
   else
      printf("\nall checks passed\n");
   return failures ? 1 : 0;
}
