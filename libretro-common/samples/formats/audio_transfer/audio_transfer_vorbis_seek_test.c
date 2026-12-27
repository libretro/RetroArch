/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (audio_transfer_vorbis_seek_test.c).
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

/* Seeking an Ogg Vorbis file held in memory, over packets of 1024
 * frames: the frames before the target are dropped without landing in
 * a buffer (AddressSanitizer), and what is read after the seek is what
 * a playthrough reads there, in both pipelines. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/audio.h>
#include <formats/rvorbis.h>

#include "vorbis_seek_fixture.h"
#include "vorbis_blocks_fixture.h"

#define READ_FRAMES 1000

static int failures = 0;

static void *open_fixture(void)
{
   void *a = audio_transfer_new(AUDIO_TYPE_VORBIS);
   if (!a)
      return NULL;
   audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_VORBIS,
         (void*)vorbis_seek_fixture, sizeof(vorbis_seek_fixture));
   if (!audio_transfer_start(a, AUDIO_TYPE_VORBIS))
   {
      audio_transfer_free(a, AUDIO_TYPE_VORBIS);
      return NULL;
   }
   return a;
}

/* Reads up to @frames, through short reads. */
static size_t read_frames(void *a, int s16, void *out, size_t frames)
{
   size_t done = 0;
   while (done < frames)
   {
      size_t got = 0;
      int    r   = s16
         ? audio_transfer_read_s16(a, AUDIO_TYPE_VORBIS,
               (int16_t*)out + done, frames - done, &got)
         : audio_transfer_read_f32(a, AUDIO_TYPE_VORBIS,
               (float*)out + done, frames - done, &got);
      done += got;
      if (r != AUDIO_PROCESS_NEXT || !got)
         break;
   }
   return done;
}

static void test_pipeline(int s16)
{
   /* The last is one frame short of the end, where the input has run out
    * before the target is reached. */
   uint64_t targets[] = { 1, 700, 1024, 3000, 6933, 13866, 0 };
   size_t   size = s16 ? sizeof(int16_t) : sizeof(float);
   unsigned ch = 0, rate = 0;
   uint64_t total = 0;
   size_t   n, t;
   unsigned char *ref, *out;
   void    *a = open_fixture();

   if (!a)
   {
      fprintf(stderr, "FAIL: open\n");
      failures++;
      return;
   }
   audio_transfer_info(a, AUDIO_TYPE_VORBIS, &ch, &rate, &total);
   if (ch != 1 || total < 16000)
   {
      fprintf(stderr, "FAIL: %u channels, %u frames\n", ch, (unsigned)total);
      failures++;
      audio_transfer_free(a, AUDIO_TYPE_VORBIS);
      return;
   }
   targets[sizeof(targets) / sizeof(targets[0]) - 1] = total - 1;
   ref = (unsigned char*)calloc((size_t)total, size);
   out = (unsigned char*)calloc(READ_FRAMES, size);
   n   = ref && out ? read_frames(a, s16, ref, (size_t)total) : 0;
   if (n != (size_t)total)
   {
      fprintf(stderr, "FAIL: %s playthrough read %u of %u\n",
            s16 ? "s16" : "f32", (unsigned)n, (unsigned)total);
      failures++;
   }
   for (t = 0; n && t < sizeof(targets) / sizeof(targets[0]); t++)
   {
      size_t want = READ_FRAMES, got;
      if (targets[t] + want > total)
         want = (size_t)(total - targets[t]);
      if (!audio_transfer_seek(a, AUDIO_TYPE_VORBIS, targets[t]))
      {
         fprintf(stderr, "FAIL: %s seek to %u\n", s16 ? "s16" : "f32",
               (unsigned)targets[t]);
         failures++;
         continue;
      }
      got = read_frames(a, s16, out, want);
      if (got != want || memcmp(out, ref + (size_t)targets[t] * size,
               want * size))
      {
         fprintf(stderr, "FAIL: %s at %u: %u frames, or not the playthrough's\n",
               s16 ? "s16" : "f32", (unsigned)targets[t], (unsigned)got);
         failures++;
      }
   }
   free(ref);
   free(out);
   audio_transfer_free(a, AUDIO_TYPE_VORBIS);
}

/* Started again on a file with the same headers, in the middle of one:
 * the decoder is kept, and plays it from the head as a new one does. */
static void test_restart(void)
{
   static float ref[READ_FRAMES], out[READ_FRAMES];
   void    *a    = open_fixture();
   uint8_t *copy = (uint8_t*)malloc(sizeof(vorbis_seek_fixture));
   size_t   n, got = 0;
   int      i;

   if (!a || !copy)
   {
      fprintf(stderr, "FAIL: restart: open\n");
      failures++;
      free(copy);
      if (a)
         audio_transfer_free(a, AUDIO_TYPE_VORBIS);
      return;
   }
   n = read_frames(a, 0, ref, READ_FRAMES);
   for (i = 0; i < 2; i++)
   {
      read_frames(a, 0, out, 777);
      memcpy(copy, vorbis_seek_fixture, sizeof(vorbis_seek_fixture));
      audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_VORBIS, copy,
            sizeof(vorbis_seek_fixture));
      if (audio_transfer_start(a, AUDIO_TYPE_VORBIS))
         got = read_frames(a, 0, out, READ_FRAMES);
      if (got != n || memcmp(out, ref, n * sizeof(float)))
      {
         fprintf(stderr, "FAIL: restart %d: %u frames, or not a new one's\n",
               i, (unsigned)got);
         failures++;
      }
   }
   audio_transfer_free(a, AUDIO_TYPE_VORBIS);
   free(copy);
}

/* Feed the mono fixture in windows that split the identification,
 * setup and audio packets at different positions. */
static size_t stream_read(size_t window, int16_t *pcm)
{
   rvorbis_stream_t *s = rvorbis_stream_new();
   size_t offset = 0, frames = 0;
   if (!s)
      return 0;
   rvorbis_stream_set_out_s16(s, pcm, 8192);
   while (offset < sizeof(vorbis_seek_fixture))
   {
      size_t rd = 0, wr = 0;
      size_t size = sizeof(vorbis_seek_fixture) - offset;
      int result;
      if (size > window) size = window;
      rvorbis_stream_set_in(s, vorbis_seek_fixture + offset, size);
      result = rvorbis_stream_process(s, &rd, &wr);
      frames += wr;
      offset += rd;
      if (result != RVORBIS_STREAM_NEED_IN || !rd)
         break;
   }
   rvorbis_stream_free(s);
   return frames;
}

static void test_windows(void)
{
   static const size_t windows[] = { 1, 29, 47, 255, 511, 2048 };
   static int16_t expected[8192], actual[8192];
   size_t i;
   if (stream_read(sizeof(vorbis_seek_fixture), expected) != 8192)
      failures++;
   for (i = 0; i < sizeof(windows) / sizeof(windows[0]); i++)
      if (stream_read(windows[i], actual) != 8192
            || memcmp(expected, actual, sizeof(actual)))
      {
         fprintf(stderr, "Vorbis window %zu differs\n", windows[i]);
         failures++;
      }
}

/* Pages that end in a long block ahead of a short one have decoded past
 * their granule by then: a seek that starts from one lands where it was
 * asked to all the same. */
static void test_blocks(int s16, const unsigned char *file, size_t len,
      const char *what)
{
   size_t   size  = s16 ? sizeof(int16_t) : sizeof(float);
   unsigned ch    = 0, rate = 0;
   uint64_t total = 0, at;
   int      wrong = 0;
   unsigned char *ref, *out;
   void    *a = audio_transfer_new(AUDIO_TYPE_VORBIS);

   if (!a)
   {
      failures++;
      return;
   }
   audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_VORBIS,
         (void*)file, len);
   if (audio_transfer_start(a, AUDIO_TYPE_VORBIS))
      audio_transfer_info(a, AUDIO_TYPE_VORBIS, &ch, &rate, &total);
   ref = (unsigned char*)calloc((size_t)total + 1, size);
   out = (unsigned char*)calloc(READ_FRAMES, size);
   if (     !ref || !out || total != 16000
         || read_frames(a, s16, ref, (size_t)total) != (size_t)total)
   {
      fprintf(stderr, "FAIL: %s: playthrough\n", what);
      failures++;
      total = 0;
   }
   for (at = 0; at < total; at += 61)
   {
      size_t want = READ_FRAMES;
      if (at + want > total)
         want = (size_t)(total - at);
      if (     !audio_transfer_seek(a, AUDIO_TYPE_VORBIS, at)
            || read_frames(a, s16, out, want) != want
            || memcmp(out, ref + (size_t)at * size, want * size))
         wrong++;
   }
   if (wrong)
   {
      fprintf(stderr, "FAIL: %s: %d %s seeks off the playthrough\n",
            what, wrong, s16 ? "s16" : "f32");
      failures++;
   }
   free(ref);
   free(out);
   audio_transfer_free(a, AUDIO_TYPE_VORBIS);
}

/* With another stream among its pages, a file is read by the packet, and a
 * seek decodes and drops what comes before the frame it is asked for: more
 * of it at once than there was room for, with long blocks. */
static void test_multiplexed(void)
{
   const unsigned char *in   = vorbis_blocks_fixture;
   size_t               head = 27 + (size_t)in[26], i;
   unsigned char       *file = (unsigned char*)malloc(
         sizeof(vorbis_blocks_fixture) + 29);
   unsigned char       *page;
   uint32_t             crc  = 0;

   if (!file)
   {
      failures++;
      return;
   }
   for (i = 0; i < in[26]; i++)
      head += in[27 + i];
   memcpy(file, in, head);
   /* one page of one byte, first and last of a stream of its own */
   page     = file + head;
   memset(page, 0, 29);
   memcpy(page, "OggS", 4);
   page[5]  = 2 | 4;
   memcpy(page + 14, in + 14, 4);
   page[14] = (unsigned char)(page[14] ^ 1);
   page[26] = 1;
   page[27] = 1;
   page[28] = 'x';
   for (i = 0; i < 29; i++)
   {
      int bit;
      crc ^= (uint32_t)page[i] << 24;
      for (bit = 0; bit < 8; bit++)
         crc = (crc << 1) ^ ((crc & 0x80000000U) ? 0x04c11db7U : 0);
   }
   for (i = 0; i < 4; i++)
      page[22 + i] = (unsigned char)(crc >> (8 * i));
   memcpy(page + 29, in + head, sizeof(vorbis_blocks_fixture) - head);
   test_blocks(1, file, sizeof(vorbis_blocks_fixture) + 29, "multiplexed");
   test_blocks(0, file, sizeof(vorbis_blocks_fixture) + 29, "multiplexed");
   free(file);
}

int main(void)
{
   test_windows();
   test_pipeline(1);
   test_restart();
   test_pipeline(0);
   test_blocks(1, vorbis_blocks_fixture, sizeof(vorbis_blocks_fixture),
         "blocks");
   test_blocks(0, vorbis_blocks_fixture, sizeof(vorbis_blocks_fixture),
         "blocks");
   test_multiplexed();
   printf("audio_transfer_vorbis_seek: %s (%d failures)\n",
         failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
