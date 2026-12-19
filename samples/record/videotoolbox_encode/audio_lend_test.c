/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <retro_spsc.h>
static unsigned releases;
static void counted_end(retro_spsc_t *queue, size_t bytes)
{
   releases++;
   retro_spsc_read_end(queue, bytes);
}
#define retro_spsc_read_end counted_end
#include "../../../record/record_audio_queue.c"
#undef retro_spsc_read_end
#ifdef RECORD_AUDIO_LEND_NEGATIVE
#define record_audio_queue_peek_lend record_audio_queue_peek
#endif

static void contiguous(void)
{
   record_audio_queue_t *queue = record_audio_queue_new(2, 4, 96);
   int16_t source[8] = {1, 2, 3, 4, 5, 6, 7, 8};
   const int16_t *loan, *again;
   uint64_t timestamp;
   size_t frames;
   unsigned i, pushed = 1;
   int result;
   assert(queue);
   loan = source;
   frames = timestamp = 1;
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, &timestamp) == RECORD_AUDIO_BUSY);
   assert(!loan && !frames && !timestamp);
   loan = source;
   frames = 1;
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, NULL) == RECORD_AUDIO_ERROR);
   assert(!loan && !frames);
   assert(record_audio_queue_push(queue, source, 4, 0) == RECORD_AUDIO_OK);
   releases = 0;
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, &timestamp) == RECORD_AUDIO_OK);
   assert(releases == 1 && frames == 4 && !timestamp);
   assert(loan != queue->staging && loan != source);
   memset(source, 0, sizeof(source));
   while ((result = record_audio_queue_push(queue, source, 4, pushed * 4)) == RECORD_AUDIO_OK)
   {
      pushed++;
      assert(pushed < 8);
   }
   assert(result == RECORD_AUDIO_BUSY && pushed == 3 && !record_audio_queue_free(queue));
   assert(record_audio_queue_peek(queue, &again, &frames, &timestamp) == RECORD_AUDIO_OK);
   assert(again == loan && releases == 1);
   for (i = 0; i < 8; i++) assert(loan[i] == (int16_t)(i + 1));
   assert(record_audio_queue_finish(queue) && record_audio_queue_ack(queue));
   for (i = 1; i < pushed; i++)
   {
      unsigned sample;
      assert(record_audio_queue_peek_lend(queue, &loan, &frames, &timestamp) == RECORD_AUDIO_OK);
      assert(frames == 4 && timestamp == i * 4);
      for (sample = 0; sample < 8; sample++) assert(!loan[sample]);
      assert(record_audio_queue_ack(queue));
   }
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, &timestamp) == RECORD_AUDIO_END);
   assert(!loan && !frames && !timestamp);
   assert(record_audio_queue_free(queue));
}

static void wrapped(void)
{
   record_audio_queue_t *queue = record_audio_queue_new(2, 4, 48);
   const int16_t *loan, *again;
   int16_t source[6];
   size_t frames;
   uint64_t timestamp;
   unsigned packet, sample, wrapped = 0;
   assert(queue && queue->data.capacity == 48 && queue->data.mask == 63);
   for (packet = 0; packet < 32; packet++)
   {
      size_t start = ((size_t)packet * 28 + 16) & 63;
      bool split = start + sizeof(source) > 64;
      for (sample = 0; sample < 6; sample++) source[sample] = (int16_t)(packet * 7 + sample);
      assert(record_audio_queue_push(queue, source, 3, packet * 3) == RECORD_AUDIO_OK);
      releases = 0;
      assert(record_audio_queue_peek_lend(queue, &loan, &frames, &timestamp) == RECORD_AUDIO_OK);
      assert(frames == 3 && timestamp == packet * 3);
      assert(releases == 1);
      assert((loan == queue->staging) == split);
      assert(record_audio_queue_peek_lend(queue, &again, &frames, &timestamp) == RECORD_AUDIO_OK);
      assert(again == loan && releases == 1);
      for (sample = 0; sample < 6; sample++) assert(loan[sample] == source[sample]);
      assert(record_audio_queue_ack(queue) && !record_audio_queue_ack(queue));
      if (split) wrapped++;
   }
   assert(wrapped && record_audio_queue_finish(queue));
   assert(record_audio_queue_free(queue));
}

/* With an exact ring budget the pair write itself enforces capacity.
 * A loan frees its header immediately but pins the payload through ack. */
static void exact_budget(void)
{
   record_audio_queue_t *queue = record_audio_queue_new(2, 8, 64);
   const int16_t *loan;
   int16_t input[16] = { 17, -23 };
   size_t frames;
   uint64_t pts;
   assert(queue && queue->data.capacity == 64);
   assert(record_audio_queue_push(queue, input, 8, 0) == RECORD_AUDIO_OK);
   assert(record_audio_queue_push(queue, input, 4, 8) == RECORD_AUDIO_BUSY);
   assert(retro_spsc_read_avail(&queue->data) == 48);
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, &pts) == RECORD_AUDIO_OK);
   assert(frames == 8 && !pts);
   assert(record_audio_queue_push(queue, input, 4, 8) == RECORD_AUDIO_OK);
   assert(!memcmp(loan, input, sizeof(input)));
   assert(record_audio_queue_ack(queue));
   assert(record_audio_queue_peek_lend(queue, &loan, &frames, &pts) == RECORD_AUDIO_OK);
   assert(frames == 4 && pts == 8 && !memcmp(loan, input, 16));
   assert(record_audio_queue_ack(queue) && record_audio_queue_free(queue));
}

static void maximum_staging(void)
{
   static int16_t input[65536 * 8];
   record_audio_queue_t *queue = record_audio_queue_new(8, 65536, sizeof(input) + 16);
   const int16_t *pcm;
   size_t frames;
   uint64_t pts;
   assert(queue && (uintptr_t)queue->staging % RETRO_SPSC_CACHE_LINE == 0);
   assert((uintptr_t)queue->staging - (uintptr_t)(queue + 1) < RETRO_SPSC_CACHE_LINE);
   input[0] = 123;
   input[65536 * 8 - 1] = -321;
   assert(record_audio_queue_push(queue, input, 65536, 0) == RECORD_AUDIO_OK);
   assert(record_audio_queue_peek(queue, &pcm, &frames, &pts) == RECORD_AUDIO_OK);
   assert(pcm == queue->staging && frames == 65536 && !pts);
   assert(!memcmp(pcm, input, sizeof(input)));
   assert(!record_audio_queue_free(queue));
   assert(record_audio_queue_ack(queue) && record_audio_queue_free(queue));
}

static record_audio_queue_t *converting;
static unsigned converted;
static void narrow(int16_t *dst, const float *src, size_t count)
{
   size_t i;
   uintptr_t offset = (uintptr_t)dst - (uintptr_t)converting->data.buffer;
   size_t extent = converting->data.mirror ? 2 * converting->data.mirror :
         converting->data.mask + 1;
   assert(count && offset < extent);
   assert(count * sizeof(*dst) <= extent - offset);
   assert(!retro_spsc_read_avail(&converting->data));
   converted++;
   for (i = 0; i < count; i++)
      dst[i] = (int16_t)src[i];
}

static void float_packets(bool mirror)
{
   unsigned i, j;
   const int16_t *pcm;
   float input[9];
   size_t frames;
   uint64_t pts;
   size_t packets;
   /* Visit every even offset, including wraps through the header and
    * three-channel frames. The mapping may exceed the logical budget. */
   converting = mirror ? record_audio_queue_new_mirrored(3, 3, 63)
                       : record_audio_queue_new(3, 3, 63);
   assert(converting && converting->data.capacity == 63);
   assert((converting->staging == NULL) == (converting->data.mirror != 0));
   packets = (converting->data.mask + 1) / 2;
   converted = releases = 0;
   for (i = 0; i < packets; i++)
   {
      unsigned calls;
      for (j = 0; j < 9; j++) input[j] = (float)((i * 9 + j) & 32767);
      assert(record_audio_queue_push_float(converting, input, 3, i * 3, narrow)
            == RECORD_AUDIO_OK);
      calls = converted;
      assert(record_audio_queue_push_float(converting, input, 3, i * 3 + 3, narrow)
            == RECORD_AUDIO_BUSY);
      assert(converted == calls);
      if (converting->data.mirror && (i & 1))
         assert(record_audio_queue_peek(converting, &pcm, &frames, &pts)
               == RECORD_AUDIO_OK);
      else
         assert(record_audio_queue_peek_lend(converting, &pcm, &frames, &pts)
               == RECORD_AUDIO_OK);
      if (converting->data.mirror)
         assert(retro_spsc_read_avail(&converting->data) == 9 * sizeof(*pcm));
      assert(frames == 3 && pts == i * 3);
      for (j = 0; j < 9; j++) assert(pcm[j] == (int16_t)input[j]);
      assert(record_audio_queue_ack(converting));
   }
   if (converting->data.mirror)
      assert(converted == packets && releases == 2 * packets);
   else
      assert(converted > packets && releases < 2 * packets);
   assert(record_audio_queue_free(converting));
}

int main(void)
{
   contiguous();
   wrapped();
   exact_budget();
   maximum_staging();
   float_packets(false);
   float_packets(true);
   puts("PASS: PCM ring loans, stable BUSY ownership, wrapped staging and EOF retirement");
   return 0;
}
