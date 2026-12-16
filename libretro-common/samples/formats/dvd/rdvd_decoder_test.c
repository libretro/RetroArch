/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <formats/rdvd_decoder.h>
#include <formats/rac3.h>
#include "../mpeg2/rmpeg2_fixtures.h"
static unsigned failures;
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static size_t pes(uint8_t *out, unsigned id, const uint8_t *payload,
                  size_t size)
{
   out[0] = out[1] = 0;
   out[2] = 1;
   out[3] = (uint8_t)id;
   out[4] = (uint8_t)((size + 3) >> 8);
   out[5] = (uint8_t)(size + 3);
   out[6] = 0x80;
   out[7] = out[8] = 0;
   memcpy(out + 9, payload, size);
   return size + 9;
}
static size_t pes_pts(uint8_t *out, unsigned id, const uint8_t *payload,
                      size_t size, uint64_t pts)
{
   size_t bytes = pes(out, id, payload, size);
   memmove(out + 14, out + 9, size);
   out[4] = (uint8_t)((size + 8) >> 8);
   out[5] = (uint8_t)(size + 8);
   out[7] = 0x80;
   out[8] = 5;
   out[9] = (uint8_t)(0x21 | ((pts >> 29) & 14));
   out[10] = (uint8_t)(pts >> 22);
   out[11] = (uint8_t)(((pts >> 14) & 0xfe) | 1);
   out[12] = (uint8_t)(pts >> 7);
   out[13] = (uint8_t)(((pts << 1) & 0xfe) | 1);
   return bytes + 5;
}
static uint32_t hash_frame(uint32_t hash, const rmpeg1_video_frame_t *frame)
{
   unsigned plane, x, y;
   for (plane = 0; plane < 3; plane++)
   {
      unsigned w = plane ? (frame->width + 1) / 2 : frame->width;
      unsigned h = plane ? (frame->height + 1) / 2 : frame->height;
      unsigned stride = plane ? frame->c_stride : frame->y_stride;
      const uint8_t *p = plane == 0   ? frame->y
                         : plane == 1 ? frame->cb
                                      : frame->cr;
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
            hash = (hash ^ p[(size_t)y * stride + x]) * 16777619u;
   }
   return hash;
}
static void video(const uint8_t *data, size_t size, uint32_t expected)
{
   size_t chunks[] = {1, 7, 2048, 65536};
   unsigned i;
   uint8_t *packet = (uint8_t *)malloc(size + 14);
   size_t bytes = pes_pts(packet, 0xe0, data, size, 90000);
   for (i = 0; i < sizeof(chunks) / sizeof(chunks[0]); i++)
   {
      rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
      rdvd_decoded_t out;
      enum rdvd_decode_result result;
      size_t at = 0;
      unsigned frames = 0;
      uint32_t hash = 2166136261u;
      CHECK(d != NULL);
      if (!d)
         break;
      while (at < bytes)
      {
         size_t n = bytes - at;
         if (n > chunks[i])
            n = chunks[i];
         CHECK(rdvd_decoder_feed(d, packet + at, n));
         at += n;
         while ((result = rdvd_decoder_next(d, &out)) != RDVD_DECODE_MORE)
         {
            CHECK(result == RDVD_DECODE_VIDEO);
            if (result != RDVD_DECODE_VIDEO)
               break;
            CHECK(out.video.width == 64 && out.video.height == 48);
            CHECK(out.pts == 90000 && out.rate_num == 25 && out.rate_den == 1);
            hash = hash_frame(hash, &out.video);
            frames++;
         }
      }
      rdvd_decoder_flush(d);
      while ((result = rdvd_decoder_next(d, &out)) == RDVD_DECODE_VIDEO)
      {
         hash = hash_frame(hash, &out.video);
         frames++;
      }
      CHECK(result == RDVD_DECODE_END && frames == 8 && hash == expected);
      CHECK(!rdvd_decoder_feed(d, packet, bytes));
      rdvd_decoder_reset(d);
      CHECK(rdvd_decoder_feed(d, packet, bytes));
      CHECK(!rdvd_decoder_feed(d, packet, bytes));
      rdvd_decoder_free(d);
   }
   free(packet);
}
static void lpcm(void)
{
   static const uint8_t payload[] = {0xa0, 1,    0, 4,    0, 1,    0, 0x10,
                                     0,    0x20, 0, 0x30, 0, 0x40, 0};
   uint8_t packet[64];
   size_t bytes = pes(packet, 0xbd, payload, sizeof(payload));
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   enum rdvd_decode_result result;
   unsigned i;
   CHECK(d != NULL);
   if (!d)
      return;
   CHECK(rdvd_decoder_feed(d, NULL, 0));
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   result = rdvd_decoder_next(d, &out);
   CHECK(result == RDVD_DECODE_AUDIO && out.frames == 2 && out.channels == 2 &&
         out.sample_rate == 48000 && out.pts == RMPEG1_PS_NO_PTS);
   if (result == RDVD_DECODE_AUDIO)
      for (i = 0; i < 4; i++)
         CHECK(out.pcm[i] == (float)(i + 1) / 8.0f);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_END);
   rdvd_decoder_reset(d);
   packet[6] |= 0x30;
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_ENCRYPTED);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_ENCRYPTED);
   rdvd_decoder_reset(d);
   packet[6] &= 0xcf;
   bytes = pes(packet, 0xbd, payload, sizeof(payload) - 1);
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   while ((result = rdvd_decoder_next(d, &out)) == RDVD_DECODE_AUDIO)
   {
   }
   CHECK(result == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_ERROR);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_ERROR);
   rdvd_decoder_reset(d);
   bytes = pes(packet, 0xc0, payload, sizeof(payload));
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_UNSUPPORTED);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_UNSUPPORTED);
   CHECK(rdvd_decoder_select_audio(d, RDVD_PACKET_NONE, 0));
   bytes = pes(packet, 0xbd, payload, sizeof(payload));
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_END);
   CHECK(!rdvd_decoder_select_audio(d, RDVD_PACKET_DTS, 0));
   CHECK(rdvd_decoder_select_audio(d, RDVD_PACKET_LPCM, 0));
   {
      static const uint8_t dts_header[4] = {0x88, 1, 0, 1};
      bytes = pes(packet, 0xbd, dts_header, sizeof(dts_header));
      CHECK(rdvd_decoder_feed(d, packet, bytes));
      CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   }
   bytes = pes(packet, 0xbd, payload, sizeof(payload));
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO && out.frames == 2);
   rdvd_decoder_free(d);
}
static void ac3(void)
{
   static float pcm[1536 * 2];
   static uint8_t payload[4 + 2 * RAC3_MAX_FRAME_BYTES],
       packet[sizeof(payload) + 14];
   rac3_encoder_t *encoder = rac3_encoder_new(48000, 3, 192);
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   enum rdvd_decode_result result;
   size_t frame, bytes, at;
   unsigned frames = 0;
   CHECK(encoder && d);
   if (!encoder || !d)
      return;
   payload[0] = 0x80;
   payload[1] = 2;
   payload[2] = 0;
   payload[3] = 1;
   frame = rac3_encode_frame(encoder, pcm, payload + 4, RAC3_MAX_FRAME_BYTES);
   CHECK(frame > 0);
   CHECK(rac3_encode_frame(encoder, pcm, payload + 4 + frame,
                           RAC3_MAX_FRAME_BYTES) == frame);
   bytes = pes_pts(packet, 0xbd, payload, 4 + 2 * frame,
                   (uint64_t)0x1fffffffu << 4);
   for (at = 0; at < bytes; at++)
   {
      CHECK(rdvd_decoder_feed(d, packet + at, 1));
      while ((result = rdvd_decoder_next(d, &out)) == RDVD_DECODE_AUDIO)
      {
         size_t i;
         frames++;
         CHECK(out.frames == 1536 && out.channels == 2 &&
               out.sample_rate == 48000);
         CHECK(out.pts ==
               ((((uint64_t)0x1fffffffu << 4) + (frames - 1) * 2880) &
                (((uint64_t)0x1fffffffu << 4) | 15u)));
         for (i = 0; i < out.frames * out.channels; i++)
            CHECK(fabs(out.pcm[i]) < 0.00001);
      }
      CHECK(result == RDVD_DECODE_MORE);
   }
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_END && frames == 2);
   rac3_encoder_free(encoder);
   rdvd_decoder_free(d);
}
static void audio_anchor(void)
{
   static float pcm[1536 * 2];
   static uint8_t coded[RAC3_MAX_FRAME_BYTES],
       payload[2 * RAC3_MAX_FRAME_BYTES + 4];
   static uint8_t packet[sizeof(payload) + 14];
   rac3_encoder_t *encoder = rac3_encoder_new(48000, 3, 192);
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   size_t frame, half, bytes, tail;
   CHECK(encoder && d);
   if (!encoder || !d)
      return;
   frame = rac3_encode_frame(encoder, pcm, coded, sizeof(coded));
   CHECK(frame > 0);
   half = frame / 2;
   tail = frame - half;
   payload[0] = 0x80;
   payload[1] = 1;
   payload[2] = 0;
   payload[3] = 1;
   memcpy(payload + 4, coded, half);
   bytes = pes(packet, 0xbd, payload, half + 4);
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   payload[2] = (uint8_t)((tail + 1) >> 8);
   payload[3] = (uint8_t)(tail + 1);
   memcpy(payload + 4, coded + half, tail);
   memcpy(payload + 4 + tail, coded, frame);
   bytes = pes_pts(packet, 0xbd, payload, tail + frame + 4, 90000);
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO);
   CHECK(out.pts == RMPEG1_PS_NO_PTS);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO);
   CHECK(out.pts == 90000);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_END);
   rac3_encoder_free(encoder);
   rdvd_decoder_free(d);
}

static void lpcm_packed_anchor(void)
{
   unsigned bits, split;
   for (bits = 20; bits <= 24; bits += 4)
   {
      unsigned block = bits / 2;
      for (split = 1; split < block; split++)
      {
         uint8_t payload[40], packet[64];
         size_t bytes;
         rdvd_decoded_t out;
         rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
         CHECK(d != NULL);
         if (!d) return;
         memset(payload, 0, sizeof(payload));
         payload[0] = 0xa0; payload[1] = 1; payload[3] = 4;
         payload[5] = (uint8_t)(bits == 20 ? 0x41 : 0x81);
         bytes = pes_pts(packet, 0xbd, payload, 7 + split, 90000);
         CHECK(rdvd_decoder_feed(d, packet, bytes));
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
         /* A timestamp inside the retained packing group must not discard
          * samples or replace the clock established by the first packet. */
         bytes = pes_pts(packet, 0xbd, payload, 7 + 2 * block - split, 180000);
         CHECK(rdvd_decoder_feed(d, packet, bytes));
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO);
         CHECK(out.frames == 2 && out.pts == 90000);
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO);
         CHECK(out.frames == 2 && out.pts == 90003);
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
         /* A subsequent correctly aligned anchor still takes effect. */
         bytes = pes_pts(packet, 0xbd, payload, 7 + block, 270000);
         CHECK(rdvd_decoder_feed(d, packet, bytes));
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO);
         CHECK(out.frames == 2 && out.pts == 270000);
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
         rdvd_decoder_flush(d);
         CHECK(rdvd_decoder_next(d, &out) == RDVD_DECODE_END);
         rdvd_decoder_free(d);
      }
   }
}

static void deferred_video(const uint8_t *data, size_t size, uint32_t expected)
{
   uint8_t *packet = (uint8_t *)malloc(size + 14);
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   enum rdvd_decode_result result;
   uint32_t hash = 2166136261u;
   unsigned frames = 0;
   size_t bytes;
   CHECK(packet && d);
   if (!packet || !d)
   {
      free(packet);
      rdvd_decoder_free(d);
      return;
   }
   bytes = pes_pts(packet, 0xe0, data, size, 90000);
   CHECK(rdvd_decoder_feed(d, packet, bytes));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_MORE);
   memset(packet, 0xa5, bytes);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_NEED_VIDEO);
   while ((result = rdvd_decoder_poll(d, &out, true)) == RDVD_DECODE_VIDEO)
   {
      CHECK(out.pts == 90000);
      hash = hash_frame(hash, &out.video);
      frames++;
      if (frames == 3)
      {
         CHECK(rdvd_decoder_audio_stream(d, RDVD_PACKET_LPCM, 1));
         CHECK(!rdvd_decoder_audio_stream(d, RDVD_PACKET_DTS, 0));
      }
   }
   CHECK(result == RDVD_DECODE_END && frames == 8 && hash == expected);
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_END);
   free(packet);
   rdvd_decoder_free(d);
}
static void tag_backpressure(void)
{
   uint8_t *packet = (uint8_t *)malloc(sizeof(m2_prog) + 14);
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   unsigned batch, frames = 0, blocked = 0, guard = 0;
   uint32_t hash = 2166136261u;
   enum rdvd_decode_result result;
   CHECK(packet && d);
   if (!packet || !d)
   {
      free(packet);
      rdvd_decoder_free(d);
      return;
   }
   for (batch = 0; batch < 40; batch++)
   {
      size_t bytes = pes_pts(packet, 0xe0, m2_prog, sizeof(m2_prog),
                             90000 + batch * 28800);
      CHECK(rdvd_decoder_feed(d, packet, bytes));
      for (;;)
      {
         result = rdvd_decoder_poll(d, &out, false);
         if (result == RDVD_DECODE_MORE)
            break;
         CHECK(result == RDVD_DECODE_NEED_VIDEO);
         if (result != RDVD_DECODE_NEED_VIDEO || ++guard > 1000)
            break;
         blocked++;
         CHECK(!rdvd_decoder_feed(d, packet, bytes));
         result = rdvd_decoder_poll(d, &out, true);
         CHECK(result == RDVD_DECODE_VIDEO);
         if (result != RDVD_DECODE_VIDEO)
            break;
         CHECK(out.pts == 90000 + (frames / 8) * 28800);
         hash = hash_frame(hash, &out.video);
         frames++;
         if (!(frames % 8))
         {
            CHECK(hash == 0x595061e8u);
            hash = 2166136261u;
         }
      }
      memset(packet, 0xa5, bytes);
   }
   rdvd_decoder_flush(d);
   while ((result = rdvd_decoder_poll(d, &out, true)) == RDVD_DECODE_VIDEO)
   {
      CHECK(out.pts == 90000 + (frames / 8) * 28800);
      hash = hash_frame(hash, &out.video);
      frames++;
      if (!(frames % 8))
      {
         CHECK(hash == 0x595061e8u);
         hash = 2166136261u;
      }
      if (++guard > 1000)
         break;
   }
   CHECK(result == RDVD_DECODE_END && frames == 320 && blocked > 0);
   free(packet);
   rdvd_decoder_free(d);
}
static void byte_backpressure(void)
{
   static uint8_t zeros[65500], packet[65514];
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   unsigned batch, blocked = 0;
   size_t bytes;
   CHECK(d != NULL);
   if (!d)
      return;
   zeros[2] = 1;
   zeros[3] = 0xb2;
   bytes = pes_pts(packet, 0xe0, zeros, sizeof(zeros), 90000);
   for (batch = 0; batch < 20; batch++)
   {
      enum rdvd_decode_result result;
      CHECK(rdvd_decoder_feed(d, packet, bytes));
      result = rdvd_decoder_poll(d, &out, false);
      if (result == RDVD_DECODE_NEED_VIDEO)
      {
         blocked++;
         CHECK(!rdvd_decoder_feed(d, packet, bytes));
         result = rdvd_decoder_poll(d, &out, true);
      }
      CHECK(result == RDVD_DECODE_MORE);
   }
   CHECK(blocked > 0);
   rdvd_decoder_flush(d);
   CHECK(rdvd_decoder_poll(d, &out, true) == RDVD_DECODE_END);
   rdvd_decoder_free(d);
}
static void subpicture_and_switch(void)
{
   static const uint8_t spu[] = {0x20, 0, 6, 0, 4, 0, 0xff};
   static const uint8_t pcm[] = {0xa0, 1,    0, 4,    0, 1,    0, 0x10,
                                 0,    0x20, 0, 0x30, 0, 0x40, 0};
   uint8_t *packets = (uint8_t *)malloc(sizeof(m2_prog) + 128);
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   enum rdvd_decode_result result;
   size_t at, spu_at;
   unsigned frames = 0;
   uint32_t hash = 2166136261u;
   CHECK(packets && d);
   if (!packets || !d)
   {
      free(packets);
      rdvd_decoder_free(d);
      return;
   }
   at = pes_pts(packets, 0xe0, m2_prog, sizeof(m2_prog), 90000);
   at += pes(packets + at, 0xbd, pcm, sizeof(pcm));
   spu_at = at;
   at += pes_pts(packets + at, 0xbd, spu, sizeof(spu), 93600);
   CHECK(rdvd_decoder_select_subpicture(d, 0, true));
   CHECK(!rdvd_decoder_select_subpicture(d, 32, true));
   CHECK(rdvd_decoder_feed(d, packets, at));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_AUDIO &&
         out.frames == 2);
   CHECK(rdvd_decoder_audio_stream(d, RDVD_PACKET_NONE, 0));
   CHECK(!rdvd_decoder_feed(d, packets, at));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_SUBPICTURE);
   CHECK(out.pts == 93600 && out.subpicture.kind == RDVD_PACKET_SUBPICTURE &&
         out.subpicture.index == 0 && out.subpicture.size == sizeof(spu) - 1);
   CHECK(out.subpicture.data == packets + spu_at + 15);
   CHECK(!memcmp(out.subpicture.data, spu + 1, sizeof(spu) - 1));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_MORE);
   memset(packets, 0x5a, at);
   rdvd_decoder_flush(d);
   while ((result = rdvd_decoder_poll(d, &out, true)) == RDVD_DECODE_VIDEO)
   {
      hash = hash_frame(hash, &out.video);
      frames++;
   }
   CHECK(result == RDVD_DECODE_END && frames == 8 && hash == 0x595061e8u);
   rdvd_decoder_reset(d);
   CHECK(rdvd_decoder_select_subpicture(d, 1, true));
   at = pes(packets, 0xbd, spu, sizeof(spu));
   CHECK(rdvd_decoder_feed(d, packets, at));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_MORE);
   rdvd_decoder_reset(d);
   CHECK(rdvd_decoder_select_subpicture(d, 0, false));
   CHECK(rdvd_decoder_feed(d, packets, at));
   CHECK(rdvd_decoder_poll(d, &out, false) == RDVD_DECODE_MORE);
   free(packets);
   rdvd_decoder_free(d);
}
static void file(const char *path, bool probe)
{
   static uint8_t buffer[32768];
   FILE *input = fopen(path, "rb");
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdvd_decoded_t out;
   enum rdvd_decode_result result = RDVD_DECODE_MORE;
   unsigned video_frames = 0, audio_frames = 0, nav = 0;
   size_t bytes = 0;
   CHECK(input && d);
   if (!input || !d)
      return;
   for (;;)
   {
      size_t n = fread(buffer, 1, sizeof(buffer), input);
      bytes += n;
      if (n)
         CHECK(rdvd_decoder_feed(d, buffer, n));
      else
         rdvd_decoder_flush(d);
      while ((result = rdvd_decoder_next(d, &out)) != RDVD_DECODE_MORE &&
             result != RDVD_DECODE_END)
      {
         size_t i;
         CHECK(result < RDVD_DECODE_ERROR);
         if (result >= RDVD_DECODE_ERROR)
         {
            fprintf(stderr, "DVD fixture decode result %u\n", (unsigned)result);
            break;
         }
         if (result == RDVD_DECODE_VIDEO)
            video_frames++;
         if (result == RDVD_DECODE_NAV)
            nav++;
         if (result == RDVD_DECODE_AUDIO)
         {
            audio_frames += (unsigned)out.frames;
            for (i = 0; i < out.frames * out.channels; i++)
               CHECK(out.pcm[i] == out.pcm[i] && fabs(out.pcm[i]) < 16);
         }
      }
      if (!n || result >= RDVD_DECODE_ERROR ||
          (probe &&
           ((video_frames >= 25 && audio_frames) || bytes >= 16 * 1024 * 1024)))
         break;
   }
   CHECK(!ferror(input) && (probe || result == RDVD_DECODE_END) &&
         video_frames && audio_frames);
   printf("DVD decode: %u video frames, %u PCM frames, %u NAV packets\n",
          video_frames, audio_frames, nav);
   fclose(input);
   rdvd_decoder_free(d);
}
int main(int argc, char **argv)
{
   CHECK(!rdvd_decoder_new(16, 0) && !rdvd_decoder_new(0, 8));
   video(m2_prog, sizeof(m2_prog), 0x595061e8u);
   video(m2_ilace, sizeof(m2_ilace), 0xe0cab4cau);
   video(m2_tools, sizeof(m2_tools), 0x5c9b314eu);
   deferred_video(m2_prog, sizeof(m2_prog), 0x595061e8u);
   deferred_video(m2_ilace, sizeof(m2_ilace), 0xe0cab4cau);
   deferred_video(m2_tools, sizeof(m2_tools), 0x5c9b314eu);
   tag_backpressure();
   byte_backpressure();
   subpicture_and_switch();
   lpcm();
   ac3();
   audio_anchor();
   lpcm_packed_anchor();
   if (argc > 1)
      file(argv[1], argc > 2);
   printf("DVD native decoder: %u failures\n", failures);
   return failures ? 1 : 0;
}
