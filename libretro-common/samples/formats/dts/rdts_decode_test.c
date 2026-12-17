/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later
 * Native PCM, pull/seek/prefix ownership and mixer regression harness. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../../../formats/dts/rdts_output.h"
#include <formats/audio.h>
#include <audio/audio_mixer.h>

#ifdef RDTS_TEST_LEND
static size_t preroll_samples;
size_t __real_rdts_decode_preroll(rdts_decoder_t *, const uint8_t *,
      size_t, rdts_frame_info_t *);
size_t __wrap_rdts_decode_preroll(rdts_decoder_t *d, const uint8_t *src,
      size_t len, rdts_frame_info_t *info)
{
   size_t n = __real_rdts_decode_preroll(d, src, len, info);
   preroll_samples += n;
   return n;
}

static int16_t *expected_lend;
size_t __real_rdts_decode_frame_s16(rdts_decoder_t *, const uint8_t *,
      size_t, int16_t *, rdts_frame_info_t *);
size_t __wrap_rdts_decode_frame_s16(rdts_decoder_t *d, const uint8_t *src,
      size_t len, int16_t *out, rdts_frame_info_t *info)
{
   if (expected_lend)
   {
      assert(out == expected_lend);
      expected_lend = NULL;
   }
   return __real_rdts_decode_frame_s16(d, src, len, out, info);
}
#endif

static int16_t dts_test_s16(float v)
{
   v *= 32768.0f; v += v >= 0 ? 0.5f : -0.5f;
   if (v > 32767) v = 32767;
   if (v < -32768) v = -32768;
   return (int16_t)v;
}

static void dts_test_spans(const uint8_t *input, size_t size,
      const float *expected, size_t frames, unsigned channels)
{
   rdts_frame_info_t info;
   size_t count = 0, at = 0, used = 31, offset, got, steps, total_size;
   size_t *offsets = (size_t*)malloc((size / 96) * sizeof(*offsets)), *moved_offsets;
   uint32_t *sizes = (uint32_t*)malloc((size / 96) * sizeof(*sizes)), *moved_sizes;
   uint8_t *source, *moved, sync;
   float *out = (float*)malloc(4096 * channels * sizeof(float));
   void *a = audio_transfer_new(AUDIO_TYPE_DTS);
   unsigned first_frames = 0;
   int result;
   assert(offsets && sizes && out && a);
   total_size = size + (size / 96) * 17 + 128;
   source = (uint8_t*)malloc(total_size); assert(source); memset(source, 0xa5, total_size);
   while (at < size)
   {
      assert(rdts_parse_frame_info(input + at, size - at, &info) == RDTS_OK);
      if (!count) first_frames = info.samples;
      offsets[count] = used; sizes[count++] = info.frame_bytes;
      memcpy(source + used, input + at, info.frame_bytes);
      at += info.frame_bytes; used += info.frame_bytes + 17;
   }
   assert(count > 1);
   assert(!audio_transfer_set_demuxed_spans(a, AUDIO_TYPE_NONE, source, total_size, offsets, sizes, count));
   assert(audio_transfer_set_demuxed_spans(a, AUDIO_TYPE_DTS, source, total_size, offsets, sizes, 1));
   assert(audio_transfer_start(a, AUDIO_TYPE_DTS));
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 17, &got) >= 0 && got == 17);
   assert(!memcmp(out, expected, got * channels * sizeof(float)));
   moved = (uint8_t*)malloc(total_size);
   moved_offsets = (size_t*)malloc(count * sizeof(*moved_offsets));
   moved_sizes = (uint32_t*)malloc(count * sizeof(*moved_sizes));
   assert(moved && moved_offsets && moved_sizes);
   memcpy(moved, source, total_size);
   memcpy(moved_offsets, offsets, count * sizeof(*offsets)); memcpy(moved_sizes, sizes, count * sizeof(*sizes));
   assert(audio_transfer_set_demuxed_spans(a, AUDIO_TYPE_DTS, moved, total_size, moved_offsets, moved_sizes, count));
   free(source); free(offsets); free(sizes);
   assert(audio_transfer_buffer_tell(a, AUDIO_TYPE_DTS) == moved_offsets[1]);
   assert(!audio_transfer_set_demuxed_ptr(a, AUDIO_TYPE_DTS, NULL, 0, moved, total_size, moved_sizes, count));
   /* Mutating an unread packet proves the source is borrowed, rather than
    * cached. Already-decoded pending PCM survives both relocation and edits. */
   sync = moved[moved_offsets[1]]; moved[moved_offsets[1]] = 0;
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, first_frames - 17, &got) >= 0 && got == first_frames - 17);
   assert(!memcmp(out, expected + 17 * channels, got * channels * sizeof(float)));
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 1, &got) == AUDIO_PROCESS_ERROR && !got);
   moved[moved_offsets[1]] = sync;
   assert(audio_transfer_seek(a, AUDIO_TYPE_DTS, 0));
   assert(audio_transfer_buffer_tell(a, AUDIO_TYPE_DTS) == moved_offsets[0]);
   offset = 0;
   do
   {
      result = audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 137, &got);
      assert(result >= 0 && got <= frames - offset);
      assert(!memcmp(out, expected + offset * channels, got * channels * sizeof(float)));
      offset += got;
   } while (result == AUDIO_PROCESS_NEXT);
   assert(offset == frames);
   assert(audio_transfer_seek_begin(a, AUDIO_TYPE_DTS, frames + 1));
   for (steps = 0; steps < count + 2; steps++)
   {
      result = audio_transfer_seek_step(a, AUDIO_TYPE_DTS);
      if (result) break;
   }
   assert(result < 0 && steps < count + 2);
   audio_transfer_free(a, AUDIO_TYPE_DTS);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   moved_offsets[0] = total_size;
   assert(audio_transfer_set_demuxed_spans(a, AUDIO_TYPE_DTS, moved, total_size, moved_offsets, moved_sizes, 1));
   assert(!audio_transfer_start(a, AUDIO_TYPE_DTS));
   audio_transfer_free(a, AUDIO_TYPE_DTS);
   free(moved); free(moved_offsets); free(moved_sizes); free(out);
}

static void dts_test_packets(const uint8_t *input, size_t size, size_t frames)
{
   void *raw = audio_transfer_new(AUDIO_TYPE_DTS), *a;
   rdts_frame_info_t info;
   size_t at = 0, count = 0, got, offset, target;
   unsigned channels;
   float *expected, *out;
   uint32_t *sizes = (uint32_t*)malloc(size / 96 * sizeof(*sizes));
   uint32_t *moved;
   uint8_t *prefix, *grown;
   int result;
   assert(raw && sizes);
   audio_transfer_set_buffer_ptr(raw, AUDIO_TYPE_DTS, (void*)input, size);
   assert(audio_transfer_start(raw, AUDIO_TYPE_DTS));
   assert(audio_transfer_info(raw, AUDIO_TYPE_DTS, &channels, NULL, NULL));
   expected = (float*)malloc(frames * channels * sizeof(float));
   out = (float*)malloc((frames + 4096) * channels * sizeof(float));
   assert(expected && out);
   assert(audio_transfer_read_f32(raw, AUDIO_TYPE_DTS, expected, frames, &got) >= 0 && got == frames);
   while (at < size)
   {
      assert(rdts_parse_frame_info(input + at, size - at, &info) == RDTS_OK);
      sizes[count++] = info.frame_bytes; at += info.frame_bytes;
   }
   assert(count > 1);
   prefix = (uint8_t*)malloc(sizes[0]); assert(prefix);
   memcpy(prefix, input, sizes[0]);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   assert(!audio_transfer_set_demuxed_ptr(a, AUDIO_TYPE_DTS, input, 1, prefix, sizes[0], sizes, 1));
   assert(audio_transfer_set_demuxed_ptr(a, AUDIO_TYPE_DTS, NULL, 0, prefix, sizes[0], sizes, 1));
   assert(audio_transfer_start(a, AUDIO_TYPE_DTS));
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 17, &got) >= 0 && got == 17);
   assert(!memcmp(out, expected, got * channels * sizeof(float)));
   offset = got;
   grown = (uint8_t*)malloc(size); moved = (uint32_t*)malloc(count * sizeof(*moved));
   assert(grown && moved);
   memcpy(grown, input, size); memcpy(moved, sizes, count * sizeof(*moved));
   assert(audio_transfer_set_demuxed_ptr(a, AUDIO_TYPE_DTS, NULL, 0, grown, size, moved, count));
   free(prefix); free(sizes);
   at = 0;
   while (offset < frames)
   {
      size_t i;
      /* Header-only duration queries must leave prediction and PCM untouched. */
      for (i = 0; i < count; i++)
      {
         assert(audio_transfer_demuxed_packet_frames(a, AUDIO_TYPE_DTS,
                  grown + at, moved[i], i) > 0);
         at += moved[i];
      }
      at = 0;
      result = audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 137, &got);
      assert(result >= 0 && got && got <= frames - offset);
      assert(!memcmp(out, expected + offset * channels, got * channels * sizeof(float)));
      offset += got;
   }
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 1, &got) == AUDIO_PROCESS_END && !got);
   target = frames / 2 + 17;
   assert(audio_transfer_seek(a, AUDIO_TYPE_DTS, target));
   offset = 0;
   do
   {
      assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 37, &got) >= 0);
      assert(++offset <= count + 1);
   } while (!got);
   assert(got == 37);
   assert(!memcmp(out, expected + target * channels, got * channels * sizeof(float)));
   assert(audio_transfer_demuxed_packet_frames(a, AUDIO_TYPE_DTS, grown, moved[0] - 1, 0) < 0);
   assert(audio_transfer_demuxed_packet_frames(a, AUDIO_TYPE_DTS, grown, moved[0] + moved[1], 0) < 0);
   audio_transfer_free(a, AUDIO_TYPE_DTS);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   moved[0]--;
   assert(audio_transfer_set_demuxed_ptr(a, AUDIO_TYPE_DTS, NULL, 0, grown, moved[0], moved, 1));
   assert(!audio_transfer_start(a, AUDIO_TYPE_DTS));
   audio_transfer_free(a, AUDIO_TYPE_DTS);
   audio_transfer_free(raw, AUDIO_TYPE_DTS);
   dts_test_spans(input, size, expected, frames, channels);
   free(grown); free(moved); free(expected); free(out);
}

static void dts_test_transfer(const uint8_t *input, size_t size,
      const float *expected, size_t frames, unsigned channels, unsigned expected_rate)
{
   void *a;
   float *out = (float*)malloc(8192 * channels * sizeof(float));
   int16_t *out16 = (int16_t*)malloc((8192 * channels + 1) * sizeof(int16_t));
   uint8_t *prefix;
   size_t at, got, need, resident;
   unsigned rate, reported;
   uint64_t total;
   int result, steps;
   assert(out && out16);
   assert(audio_decode_get_type("music.DTS") == AUDIO_TYPE_DTS);
   assert(audio_transfer_sniff_type(input, size, NULL) == AUDIO_TYPE_DTS);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, (void*)input, size);
   assert(audio_transfer_start(a, AUDIO_TYPE_DTS));
   assert(audio_transfer_info(a, AUDIO_TYPE_DTS, &reported, &rate, &total));
   assert(reported == channels && rate == expected_rate && total == frames);
   at = 0;
   do
   {
      result = audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 8192, &got);
      assert(result >= 0 && got <= frames - at);
      assert(!memcmp(out, expected + at * channels, got * channels * sizeof(float)));
      at += got;
   } while (result == AUDIO_PROCESS_NEXT);
   assert(at == frames);
   /* Full-frame lends followed by a partial tail in the same read. */
   assert(audio_transfer_seek(a, AUDIO_TYPE_DTS, 0));
   at = 0;
   do
   {
      size_t i;
#ifdef RDTS_TEST_LEND
      if (!at)
      {
         rdts_frame_info_t info;
         assert(rdts_parse_frame_info(input, size, &info) == RDTS_OK);
         if (info.layout == 3) expected_lend = out16;
      }
#endif
      out16[8191 * channels] = 12345;
      result = audio_transfer_read_s16(a, AUDIO_TYPE_DTS, out16, 8191, &got);
      assert(result >= 0 && got <= frames - at && got <= 8191);
      assert(out16[8191 * channels] == 12345);
#ifdef RDTS_TEST_LEND
      assert(!expected_lend);
#endif
      for (i = 0; i < got * channels; i++)
         assert(out16[i] == dts_test_s16(expected[at * channels + i]));
      at += got;
   } while (result == AUDIO_PROCESS_NEXT);
   assert(at == frames);
   assert(audio_transfer_seek(a, AUDIO_TYPE_DTS, 0));
   at = 0;
   do
   {
      size_t i;
      result = audio_transfer_read_s16(a, AUDIO_TYPE_DTS, out16, 131, &got);
      assert(result >= 0 && got <= frames - at);
      for (i = 0; i < got * channels; i++)
         assert(out16[i] == dts_test_s16(expected[at * channels + i]));
      at += got;
   } while (result == AUDIO_PROCESS_NEXT);
   assert(at == frames);
#ifdef RDTS_TEST_LEND
   preroll_samples = 0;
#endif
   at = frames / 2 + 17;
   assert(audio_transfer_seek_begin(a, AUDIO_TYPE_DTS, at));
   steps = 0;
   while (!(result = audio_transfer_seek_step(a, AUDIO_TYPE_DTS))) assert(++steps < 1000);
   assert(result == 1);
#ifdef RDTS_TEST_LEND
   {
      size_t pos = 0, skipped = 0;
      while (skipped < at)
      {
         rdts_frame_info_t info;
         assert(rdts_parse_frame_info(input + pos, size - pos, &info) == RDTS_OK);
         if (info.samples > at - skipped) break;
         skipped += info.samples;
         pos += info.frame_bytes;
      }
      assert(preroll_samples == skipped);
   }
#endif
   assert(audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 97, &got) == AUDIO_PROCESS_NEXT);
   assert(got == 97 && !memcmp(out, expected + at * channels, got * channels * sizeof(float)));
   audio_transfer_free(a, AUDIO_TYPE_DTS);

   /* A short allocation, with a larger declared reservation, makes accidental
    * reads beyond the resident prefix visible to ASan. Relocation is legal:
    * the decoder retains no encoded input between pulls. */
   resident = 16; prefix = (uint8_t*)malloc(resident); assert(prefix);
   memcpy(prefix, input, resident);
   a = audio_transfer_new(AUDIO_TYPE_DTS); assert(a);
   audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, prefix, size);
   audio_transfer_set_avail(a, AUDIO_TYPE_DTS, resident);
   assert(audio_transfer_start(a, AUDIO_TYPE_DTS));
   at = 0; steps = 0;
   do
   {
      result = audio_transfer_read_f32(a, AUDIO_TYPE_DTS, out, 73, &got);
      assert(result >= 0 && got <= frames - at);
      assert(!memcmp(out, expected + at * channels, got * channels * sizeof(float)));
      at += got;
      need = audio_transfer_buffer_read_end(a, AUDIO_TYPE_DTS);
      if (need)
      {
         assert(need > resident && need <= size);
         prefix = (uint8_t*)realloc(prefix, need); assert(prefix);
         memcpy(prefix + resident, input + resident, need - resident); resident = need;
         audio_transfer_set_buffer_ptr(a, AUDIO_TYPE_DTS, prefix, size);
         audio_transfer_set_avail(a, AUDIO_TYPE_DTS, resident);
      }
      assert(++steps < 10000);
   } while (result == AUDIO_PROCESS_NEXT);
   assert(at == frames);
   audio_transfer_free(a, AUDIO_TYPE_DTS); free(prefix); free(out); free(out16);
}

static void dts_test_mixer(const uint8_t *input, size_t size, const float *expected)
{
   audio_mixer_sound_t *sound;
   audio_mixer_voice_t *voice;
   uint8_t *owned;
   float out[128];
   int16_t out16[128];
   unsigned pass, i;
   for (pass = 0; pass < 2; pass++)
   {
      owned = (uint8_t*)malloc(size); assert(owned); memcpy(owned, input, size);
      audio_mixer_init(48000);
      sound = audio_mixer_load_dts(owned, size); assert(sound);
      audio_mixer_sound_set_avail(sound, 16);
      voice = pass ? audio_mixer_play_s16(sound, false, AUDIO_MIXER_GAIN_UNITY,
            "nearest", RESAMPLER_QUALITY_NORMAL, NULL)
         : audio_mixer_play(sound, false, 1.0f, "nearest", RESAMPLER_QUALITY_NORMAL, NULL);
      assert(voice);
      memset(out, 0, sizeof(out)); memset(out16, 0, sizeof(out16));
      if (pass) audio_mixer_mix_s16(out16, 64, AUDIO_MIXER_GAIN_UNITY, false);
      else audio_mixer_mix(out, 64, 1.0f, false);
      for (i = 0; i < 128; i++) assert(pass ? out16[i] == 0 : out[i] == 0.0f);
      audio_mixer_voice_set_avail(voice, size);
      if (pass) audio_mixer_mix_s16(out16, 64, AUDIO_MIXER_GAIN_UNITY, false);
      else audio_mixer_mix(out, 64, 1.0f, false);
      for (i = 0; i < 128; i++)
         if (pass) assert(abs((int)out16[i] - dts_test_s16(expected[i])) <= 1);
         else assert(fabs(out[i] - expected[i]) < 0.000001);
      audio_mixer_stop(voice); audio_mixer_destroy(sound); audio_mixer_done();
   }
}

static void dts_test_bad(rdts_decoder_t *d, const uint8_t *input, size_t size, float *pcm)
{
   rdts_frame_info_t info;
   uint8_t *copy;
   size_t len, i, j;
   uint32_t rng = 1;
   assert(rdts_parse_frame_info(input, size, &info) == RDTS_OK);
   len = info.frame_bytes; copy = (uint8_t*)malloc(len); assert(copy);
   memcpy(copy, input, len); copy[4] &= (uint8_t)~0x7cu;
   assert(!rdts_decode_frame(d, copy, len, pcm, &info)); /* final deficit samples */
   memcpy(copy, input, len); copy[5] &= (uint8_t)~0x04u;
   assert(!rdts_decode_frame(d, copy, len, pcm, &info)); /* partial 256-sample block */
   for (i = 0; i < len; i++) assert(!rdts_decode_frame(d, input, i, pcm, &info));
   for (i = 0; i < 20000; i++)
   {
      memcpy(copy, input, len);
      for (j = 0; j < 1 + i % 12; j++)
      {
         size_t at;
         rng = rng * 1664525u + 1013904223u; at = 14 + rng % (len - 14);
         rng = rng * 1664525u + 1013904223u; copy[at] ^= (uint8_t)(rng >> 24);
      }
      rdts_decoder_reset(d); rdts_decode_frame(d, copy, len, pcm, &info);
   }
   free(copy);
}

int main(int argc, char **argv)
{
   FILE *f, *output;
   uint8_t *input;
   float *pcm, *all;
   long size;
   size_t at = 0, frames = 0, got;
   unsigned channels = 0;
   rdts_frame_info_t info;
   rdts_decoder_t *d;
   if (argc != 3 && !(argc == 4 && !strcmp(argv[3], "--native-only"))) { puts("Run check.py with this executable to generate the reference streams."); return 0; }
   f = fopen(argv[1], "rb"); assert(f && !fseek(f, 0, SEEK_END));
   size = ftell(f); assert(size > 0 && !fseek(f, 0, SEEK_SET));
   input = (uint8_t*)malloc((size_t)size); pcm = (float*)malloc(4096 * 6 * sizeof(float));
   assert(input && pcm && fread(input, 1, (size_t)size, f) == (size_t)size); fclose(f);
   assert(rdts_parse_frame_info(input, (size_t)size, &info) == RDTS_OK);
   channels = info.channels;
   assert(rdts_scan(input, (size_t)size, NULL, NULL, &frames));
   all = (float*)malloc(frames * channels * sizeof(float)); assert(all);
   d = rdts_decoder_new(); assert(d); frames = 0;
   while (at < (size_t)size)
   {
      got = rdts_decode_frame(d, input + at, (size_t)size - at, pcm, &info); assert(got);
      memcpy(all + frames * channels, pcm, got * channels * sizeof(float));
      frames += got; at += info.frame_bytes;
   }
   output = fopen(argv[2], "wb"); assert(output);
   assert(fwrite(all, sizeof(float), frames * channels, output) == frames * channels); assert(!fclose(output));
   rdts_decoder_reset(d);
   got = rdts_decode_frame(d, input, (size_t)size, pcm, &info); assert(got);
   assert(!memcmp(pcm, all, got * channels * sizeof(float)));
   if (info.layout == 3 && channels == 2)
   {
      /* Expand stereo to three outputs with a split right channel. */
      static const int first[] = { 0, 1, 1 }, second[] = { -1, -1, -1 };
      static const float gain[] = { 1.0f, 0.70710678f, 0.70710678f };
      struct rdts_output dst = { pcm, NULL, 3, first, second, gain };
      int16_t *s16 = (int16_t*)malloc((got * 3 + 1) * sizeof(*s16));
      size_t i;
      assert(s16);
      pcm[got * 3] = 12345.0f;
      rdts_decoder_reset(d);
      assert(rdts_decode_mapped(d, input, (size_t)size, &dst, &info) == got);
      assert(pcm[got * 3] == 12345.0f);
      dst.f32 = NULL;
      dst.s16 = s16;
      s16[got * 3] = 12345;
      rdts_decoder_reset(d);
      assert(rdts_decode_mapped(d, input, (size_t)size, &dst, &info) == got);
      assert(s16[got * 3] == 12345);
      for (i = 0; i < got * 3; i++)
      {
         float v = all[2 * (i / 3) + first[i % 3]] * gain[i % 3];
         assert(pcm[i] == v && s16[i] == dts_test_s16(v));
      }
      free(s16);
   }
   if (info.layout == 12 && channels == 2)
   {
      /* Mono + LFE maps to centre only. Check both direct formats,
       * split reads and seeks against the native centre samples. */
      size_t i;
      float *centre = (float*)malloc(frames * sizeof(float));
      assert(centre);
      for (i = 0; i < frames; i++) centre[i] = all[2 * i];
      dts_test_transfer(input, (size_t)size, centre, frames, 1, info.sample_rate);
      free(centre);
   }
   if (argc == 3)
   {
      dts_test_transfer(input, (size_t)size, all, frames, channels, info.sample_rate);
      dts_test_packets(input, (size_t)size, frames);
      if (channels == 2 && info.layout == 3 && info.sample_rate == 48000)
         dts_test_mixer(input, (size_t)size, all);
   }
   if ((channels == 6 || info.joint_intensity) && info.packing == RDTS_PACK_16BE) dts_test_bad(d, input, (size_t)size, pcm);
   rdts_decoder_free(d); free(input); free(pcm); free(all);
   puts(argc == 3 ? "PASS: native DTS PCM, transfer, prefix relocation, exact seek and mixer"
         : "PASS: native DTS PCM and reset");
   return 0;
}
