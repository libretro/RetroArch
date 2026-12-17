/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/audio.h>

static int check(const char *path, int floating, int indexed)
{
   static const unsigned targets[] = {4096, 4200, 100, 4999, 0};
   FILE *file = fopen(path, "rb");
   uint8_t *bytes = NULL, *reference = NULL;
   void *decoder = NULL;
   long size;
   size_t got, count = 0, stride = floating ? 2 * sizeof(float) : 2 * sizeof(int16_t);
   unsigned i, rate, channels, lap;
   uint64_t total;
   int failed = 1, restarted = 0;
   union { float f[32]; int16_t s[32]; } output;
   if (!file || fseek(file, 0, SEEK_END) || (size = ftell(file)) <= 0
         || fseek(file, 0, SEEK_SET)) goto done;
   bytes = (uint8_t*)malloc((size_t)size);
   reference = (uint8_t*)malloc(5003 * stride);
   if (!bytes || !reference || fread(bytes, 1, (size_t)size, file) != (size_t)size) goto done;
   decoder = audio_transfer_new(AUDIO_TYPE_FLAC);
   if (!decoder) goto done;
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_FLAC, bytes, (size_t)size);
   if (!audio_transfer_start(decoder, AUDIO_TYPE_FLAC)
         || !audio_transfer_info(decoder, AUDIO_TYPE_FLAC, &channels, &rate, &total)
         || channels != 2 || rate != 48000 || total != 5003) goto done;
   while (count < 5003)
   {
      int result = floating
         ? audio_transfer_read_f32(decoder, AUDIO_TYPE_FLAC, (float*)(reference + count * stride), 5003 - count, &got)
         : audio_transfer_read_s16(decoder, AUDIO_TYPE_FLAC, (int16_t*)(reference + count * stride), 5003 - count, &got);
      if (result == AUDIO_PROCESS_ERROR || !got) goto done;
      count += got;
   }
   for (i = 0; i < sizeof(targets) / sizeof(targets[0]); i++)
   {
      unsigned steps = 0;
      size_t take = 5003 - targets[i];
      int result = 0;
      if (take > 16) take = 16;
      /* Replace an unfinished request; stale decoder input must disappear. */
      if (!audio_transfer_seek_begin_format(decoder, AUDIO_TYPE_FLAC, 4200, !floating)) goto done;
      if (audio_transfer_seek_step(decoder, AUDIO_TYPE_FLAC) < 0) goto done;
      if (!audio_transfer_seek_begin_format(decoder, AUDIO_TYPE_FLAC, targets[i], !floating)) goto done;
      while (!result && steps++ < 16) result = audio_transfer_seek_step(decoder, AUDIO_TYPE_FLAC);
      if (result != 1 || (indexed && targets[i] >= 4096 && steps > 2)) goto done;
      if (audio_transfer_seek_begin(decoder, AUDIO_TYPE_FLAC, total + 1)) goto done;
      result = floating ? audio_transfer_read_f32(decoder, AUDIO_TYPE_FLAC, output.f, take, &got)
                        : audio_transfer_read_s16(decoder, AUDIO_TYPE_FLAC, output.s, take, &got);
      if (result == AUDIO_PROCESS_ERROR || got != take
            || memcmp(&output, reference + targets[i] * stride, take * stride)) goto done;
   }
   /* Stop in the middle of a frame, poll twice without feeding, then
    * resume. Compare every sample across the split with the full file. */
   audio_transfer_free(decoder, AUDIO_TYPE_FLAC);
   decoder = audio_transfer_new(AUDIO_TYPE_FLAC);
   if (!decoder) goto done;
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_FLAC, bytes, (size_t)size);
   audio_transfer_set_avail(decoder, AUDIO_TYPE_FLAC, (size_t)size / 2);
   if (!audio_transfer_start(decoder, AUDIO_TYPE_FLAC)
         || !audio_transfer_info(decoder, AUDIO_TYPE_FLAC, &channels, &rate, &total))
      goto done;
   for (lap = 0; lap < 2; lap++)
   {
      size_t end = (size_t)size / 2;
      /* A loop must forget the previous lap's resident tail. */
      if (lap && !audio_transfer_seek(decoder, AUDIO_TYPE_FLAC, 0)) goto done;
      count = 0;
      for (i = 0; count < 5003; )
      {
         size_t take = 5003 - count;
         int result;
         if (take > 16) take = 16;
         result = floating ? audio_transfer_read_f32(decoder, AUDIO_TYPE_FLAC, output.f, take, &got)
                           : audio_transfer_read_s16(decoder, AUDIO_TYPE_FLAC, output.s, take, &got);
         if (!got)
         {
            if (result != AUDIO_PROCESS_NEXT || end == (size_t)size
                  || audio_transfer_buffer_tell(decoder, AUDIO_TYPE_FLAC) > end)
               goto done;
            /* Abandon a partial later frame. Its retry checkpoint
             * must not survive the rewind to the first frame. */
            if (lap && count && !restarted)
            {
               if (!audio_transfer_seek(decoder, AUDIO_TYPE_FLAC, 0)) goto done;
               restarted = 1;
               end = (size_t)size / 2;
               count = i = 0;
               continue;
            }
            /* Poll twice at each boundary. On the second lap split
             * the same frame repeatedly across tiny input spans. */
            if (++i % 2 == 0)
            {
               end = lap && (size_t)size - end > 127 ? end + 127 : (size_t)size;
               audio_transfer_set_avail(decoder, AUDIO_TYPE_FLAC, end);
            }
            continue;
         }
         if (got > take || memcmp(&output, reference + count * stride, got * stride))
            goto done;
         count += got;
      }
      if (lap ? i <= 2 : i != 2) goto done;
   }
   if (!restarted) goto done;

   /* Seek into a split first frame. Polling while stalled must leave
    * the seek pending, and the first step after refill must finish it. */
   if (!audio_transfer_seek(decoder, AUDIO_TYPE_FLAC, 0)
         || !audio_transfer_info(decoder, AUDIO_TYPE_FLAC, &channels, &rate, &total)
         || !audio_transfer_seek_begin_format(decoder, AUDIO_TYPE_FLAC, 100, !floating))
      goto done;
   for (i = 0; i < 8; i++)
      if (audio_transfer_seek_step(decoder, AUDIO_TYPE_FLAC) != 0) goto done;
   audio_transfer_set_avail(decoder, AUDIO_TYPE_FLAC, (size_t)size);
   if (audio_transfer_seek_step(decoder, AUDIO_TYPE_FLAC) != 1) goto done;
   if (floating)
      audio_transfer_read_f32(decoder, AUDIO_TYPE_FLAC, output.f, 16, &got);
   else
      audio_transfer_read_s16(decoder, AUDIO_TYPE_FLAC, output.s, 16, &got);
   if (got != 16 || memcmp(&output, reference + 100 * stride, 16 * stride)) goto done;
   failed = 0;
done:
   if (file) fclose(file);
   if (decoder) audio_transfer_free(decoder, AUDIO_TYPE_FLAC);
   free(reference); free(bytes);
   printf("%s %s seek and window resume: %s\n", path, floating ? "f32" : "s16", failed ? "FAIL" : "PASS");
   return failed;
}

int main(void)
{
   return check("fixtures/s24_seek.flac", 0, 1) | check("fixtures/s24_seek.flac", 1, 1)
      | check("fixtures/s24_stereo.flac", 0, 0) | check("fixtures/s24_stereo.flac", 1, 0);
}
