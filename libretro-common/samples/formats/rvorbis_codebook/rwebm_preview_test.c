/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static size_t preview_resizes, preview_mallocs, preview_copies;
static void *preview_last_resize;
static void *preview_realloc(void *ptr, size_t size)
{
   void *result = realloc(ptr, size);
   preview_resizes++; preview_last_resize = result;
   return result;
}
static void *preview_malloc(size_t size)
{
   preview_mallocs++;
   return malloc(size);
}
static void *preview_memcpy(void *out, const void *in, size_t size)
{
   preview_copies += size;
   return memcpy(out, in, size);
}
#define realloc preview_realloc
#define malloc preview_malloc
#define memcpy preview_memcpy
#include "../../../formats/webm/rwebm_audio.c"
#undef realloc
#undef malloc
#undef memcpy

static uint32_t preview_le32(const uint8_t *p)
{
   return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
      (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void preview_wave(const float *pcm, size_t frames, unsigned rate,
      unsigned channels, const void *wave, size_t size)
{
   const uint8_t *w = (const uint8_t*)wave;
   size_t i;
   assert(size == 44 + frames * channels * 4);
   assert(!memcmp(w, "RIFF", 4) && !memcmp(w + 8, "WAVEfmt ", 8));
   assert(preview_le32(w + 4) == size - 8 && preview_le32(w + 24) == rate);
   assert(w[20] == 3 && w[22] == channels && !memcmp(w + 36, "data", 4));
   assert(preview_le32(w + 40) == frames * channels * 4);
   for (i = 0; i < frames * channels; i++)
   {
      uint32_t bits;
      memcpy(&bits, pcm + i, 4);
      assert(preview_le32(w + 44 + 4 * i) == bits);
   }
}

int main(int argc, char **argv)
{
   FILE *fp;
   long length;
   uint8_t *bytes;
   float *all, *part;
   int16_t *all16, *part16;
   void *wave;
   size_t frames, frames16, count, size, wave_size, i, resident;
   unsigned rate, channels, part_rate, part_channels;
   static const unsigned caps[] = {1, 7, 100, 1000};
   int vorbis;
   (void)preview_malloc;
   assert(argc == 4); vorbis = !strcmp(argv[3], "vorbis");
   fp = fopen(argv[1], "rb"); assert(fp);
   assert(!fseek(fp, 0, SEEK_END)); length = ftell(fp);
   assert(length > 0 && !fseek(fp, 0, SEEK_SET)); size = (size_t)length;
   bytes = (uint8_t*)malloc(size); assert(bytes);
   assert(fread(bytes, 1, size, fp) == size); fclose(fp);
   assert(rwebm_audio_decode_f32(bytes, size, 0, &all, &frames, &rate, &channels));
   assert(rwebm_audio_decode(bytes, size, 0, &all16, &frames16, &part_rate, &part_channels));
   assert(frames16 == frames && rate == part_rate && channels == part_channels);
   assert(channels && channels <= 2 && frames > rate);
   fp = fopen(argv[2], "wb"); assert(fp);
   assert(fwrite(all, sizeof(float), frames * channels, fp) == frames * channels); fclose(fp);
   for (i = 0; i < sizeof(caps)/sizeof(caps[0]); i++)
   {
      size_t wanted = (size_t)rate * caps[i] / 1000;
      assert(rwebm_audio_decode_f32(bytes, size, caps[i], &part, &count, &part_rate, &part_channels));
      assert(count == wanted && rate == part_rate && channels == part_channels);
      assert(!memcmp(all, part, count * channels * sizeof(float))); free(part);
      assert(rwebm_audio_decode(bytes, size, caps[i], &part16, &count, &part_rate, &part_channels));
      assert(count == wanted && !memcmp(all16, part16, count * channels * sizeof(int16_t))); free(part16);
      preview_resizes = preview_mallocs = preview_copies = 0; preview_last_resize = NULL;
      assert(rwebm_audio_decode_wav(bytes, size, caps[i], &wave, &wave_size));
      /* The producer's allocation is returned directly, including its
       * reserved header. No Ogg staging and no PCM-to-WAVE allocation. */
      assert(!preview_mallocs && wave == preview_last_resize);
      if (vorbis) assert(preview_resizes == 1);
#ifndef MSB_FIRST
      assert(preview_copies == 44);
#endif
      preview_wave(all, wanted, rate, channels, wave, wave_size); free(wave);
   }
   for (resident = 1; resident < size; resident += 997)
   {
      uint8_t *prefix = (uint8_t*)malloc(resident);
      int need_more = 0;
      assert(prefix); memcpy(prefix, bytes, resident);
      if (rwebm_audio_decode_wav_avail(prefix, size, resident, 100,
               &wave, &wave_size, &need_more))
      {
         count = (wave_size - 44) / channels / 4;
         assert(count <= (size_t)rate / 10);
         preview_wave(all, count, rate, channels, wave, wave_size); free(wave);
      }
      free(prefix);
   }
   free(bytes); free(all); free(all16);
   puts("PASS: borrowed preview packets, direct WAVE allocation, f32/s16 caps and short prefixes");
   return 0;
}
