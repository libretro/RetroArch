/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/audio.h>
#include <formats/rwebm.h>
#include <audio/audio_mixer.h>

static int16_t sample(float v)
{
   v *= 32768; v += v >= 0 ? 0.5f : -0.5f;
   if (v > 32767) v = 32767;
   if (v < -32768) v = -32768;
   return (int16_t)v;
}

static void rebase(const uint8_t *bytes, size_t size)
{
   uint8_t *first = (uint8_t*)malloc(size), *second = (uint8_t*)malloc(size);
   rwebm_t *m;
   rwebm_packet p;
   size_t length, i;
   char language[64];
   const char *text;
   assert(first && second); memcpy(first, bytes, size); memcpy(second, bytes, size);
   m = rwebm_open_memory(first, size); assert(m);
   text = rwebm_get_track_language(m, 0, &length, NULL);
   assert(text && length < sizeof(language)); memcpy(language, text, length);
   assert(rwebm_read_packet(m, &p) == 1);
   assert(!rwebm_set_buffer(m, second, size - 1));
   assert(rwebm_set_buffer(m, second, size)); free(first);
   text = rwebm_get_track_language(m, 0, &i, NULL);
   assert(i == length && !memcmp(text, language, length));
   while (rwebm_read_packet(m, &p) == 1)
   {
      assert(p.data >= second && p.size <= size - (size_t)(p.data - second));
      for (i = 0; i < p.size; i++) assert(p.data[i] == bytes[p.data - second + i]);
   }
   rwebm_close(m); free(second);
}

static void mixer(const uint8_t *bytes, size_t size)
{
   uint8_t *owned = (uint8_t*)malloc(size);
   audio_mixer_sound_t *sound;
   audio_mixer_voice_t *voice;
   static float out[512];
   unsigned i, j, active = 0;
   assert(owned); memcpy(owned, bytes, size);
   audio_mixer_init(48000);
   sound = audio_mixer_load_weba(owned, size); assert(sound);
   voice = audio_mixer_play(sound, false, 1, "nearest", RESAMPLER_QUALITY_NORMAL, NULL);
   assert(voice);
   for (i = 0; i < 32; i++)
   {
      memset(out, 0, sizeof(out)); audio_mixer_mix(out, 256, 1, false);
      for (j = 0; j < 512; j++) if (out[j] > 0.0001f || out[j] < -0.0001f) active++;
   }
   assert(active);
   audio_mixer_stop(voice); audio_mixer_destroy(sound); audio_mixer_done();
}

int main(int argc, char **argv)
{
   FILE *fp;
   long length;
   uint8_t *bytes, *prefix = NULL;
   float *expected, *out;
   int16_t *out16;
   void *a;
   size_t size, count = 0, got, offset, resident, steps, target;
   unsigned channels, rate, pass;
   uint64_t total;
   int result, track = argc > 3 ? atoi(argv[3]) : -1;
   assert(argc >= 3);
   fp = fopen(argv[1], "rb"); assert(fp);
   assert(!fseek(fp, 0, SEEK_END)); length = ftell(fp);
   assert(length > 0 && !fseek(fp, 0, SEEK_SET)); size = (size_t)length;
   bytes = (uint8_t*)malloc(size); assert(bytes);
   assert(fread(bytes, 1, size, fp) == size); fclose(fp);
   rebase(bytes, size);
   assert(audio_transfer_webm_audio_track_type(bytes, size, track) == AUDIO_TYPE_DTS);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, bytes, size);
   assert(audio_transfer_set_container_track(a, AUDIO_TYPE_DTS, track));
   assert(audio_transfer_start(a, AUDIO_TYPE_DTS));
   assert(audio_transfer_info(a, AUDIO_TYPE_DTS, &channels, &rate, &total));
   assert(channels && channels <= 6 && rate == 48000);
   assert(audio_transfer_container_track(a, AUDIO_TYPE_DTS) == (track >= 0 ? track : 0));
   expected = (float*)malloc(48000 * 12 * channels * sizeof(float));
   out = (float*)malloc(8192 * channels * sizeof(float));
   out16 = (int16_t*)malloc(8192 * channels * sizeof(int16_t));
   assert(expected && out && out16);
   for (steps = 0; steps < 10000; steps++)
   {
      result = audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 8192, &got);
      assert(result >= 0 && count + got <= 48000 * 12);
      memcpy(expected + count * channels, out, got * channels * sizeof(float)); count += got;
      if (result == AUDIO_PROCESS_END) break;
   }
   assert(steps < 10000 && count > 1000);
   assert(audio_transfer_info(a, AUDIO_TYPE_DTS, NULL, NULL, &total) && total == count);
   fp = fopen(argv[2], "wb"); assert(fp);
   assert(fwrite(expected, sizeof(float), count * channels, fp) == count * channels); fclose(fp);
   audio_transfer_free(a, AUDIO_TYPE_DTS);
   for (pass = 0; pass < 3; pass++)
   {
      int selected = track < 0;
      resident = 1; prefix = (uint8_t*)malloc(resident); assert(prefix); prefix[0] = bytes[0];
      a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
      for (;;)
      {
         uint8_t *next;
         audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, prefix, size);
         audio_transfer_set_avail(a, AUDIO_TYPE_DTS, resident);
         if (!selected && resident >= 4)
         { assert(audio_transfer_set_container_track(a, AUDIO_TYPE_DTS, track)); selected = 1; }
         if (audio_transfer_start(a, AUDIO_TYPE_DTS)) break;
         assert(resident < size);
         resident += size - resident > 31 ? 31 : size - resident;
         next = (uint8_t*)malloc(resident); assert(next); memcpy(next, bytes, resident);
         audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, next, size);
         free(prefix); prefix = next;
      }
      offset = 0;
      for (steps = 0; steps < 100000; steps++)
      {
         size_t i, need;
         result = pass ? audio_transfer_read_s16(a, AUDIO_TYPE_DTS, out16, pass == 2 ? 8192 : 137, &got)
            : audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 137, &got);
         assert(result >= 0 && got <= count - offset);
         for (i = 0; i < got * channels; i++)
            assert(pass ? out16[i] == sample(expected[offset * channels + i])
                  : out[i] == expected[offset * channels + i]);
         offset += got;
         if (result == AUDIO_PROCESS_END) break;
         need = audio_transfer_buffer_read_end(a, AUDIO_TYPE_DTS);
         if (need > resident)
         {
            uint8_t *next;
            assert(need <= size); resident = need;
            next = (uint8_t*)malloc(resident); assert(next); memcpy(next, bytes, resident);
            audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, next, size);
            audio_transfer_set_avail(a, AUDIO_TYPE_DTS, resident);
            free(prefix); prefix = next;
         }
      }
      assert(steps < 100000 && offset == count);
      target = count / 2 + 17;
      assert(audio_transfer_seek_begin(a, AUDIO_TYPE_DTS, target));
      audio_transfer_set_avail(a, AUDIO_TYPE_DTS, resident);
      for (steps = 0; steps < 100000; steps++)
      {
         result = audio_transfer_seek_step(a, AUDIO_TYPE_DTS);
         assert(result >= 0); if (result) break;
      }
      assert(steps < 100000);
      assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 137, &got) >= 0 && got == 137);
      assert(!memcmp(out, expected + target * channels, got * channels * sizeof(float)));
      audio_transfer_free(a, AUDIO_TYPE_DTS); free(prefix);
   }
   if (track < 0 && count < 48000) mixer(bytes, size);
   free(bytes); free(expected); free(out); free(out16);
   puts("PASS: Matroska DTS f32/s16, relocated prefixes, exact seeks and mixer");
   return 0;
}
