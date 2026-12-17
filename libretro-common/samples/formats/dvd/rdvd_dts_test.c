/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_dts.h>
#include <formats/rdvd_decoder.h>

static uint8_t assembly[RDVD_DTS_BUFFER_BYTES];
static float expected[4096 * 6];

static void put(uint8_t *data, size_t *at, unsigned value, unsigned bits)
{
   while (bits)
   {
      bits--;
      if ((value >> bits) & 1)
         data[*at / 8] |= (uint8_t)(1u << (7 - *at % 8));
      (*at)++;
   }
}

static rdvd_packet_t packet(const uint8_t *data, size_t size)
{
   rdvd_packet_t p;
   memset(&p, 0, sizeof(p));
   p.kind = RDVD_PACKET_DTS;
   p.data = data;
   p.size = size;
   p.frame_count = 1;
   p.first_access_unit = 1;
   return p;
}

static void maximum(void)
{
   static uint8_t core[16384], packed[RDVD_DTS_BUFFER_BYTES];
   size_t bit = 0, i, size;
   unsigned packing;
   put(core, &bit, 0x7ffe8001u, 32);
   put(core, &bit, 1, 1); put(core, &bit, 31, 5); put(core, &bit, 0, 1);
   put(core, &bit, 15, 7); put(core, &bit, 16383, 14);
   put(core, &bit, 2, 6); put(core, &bit, 13, 4); put(core, &bit, 15, 5);
   for (packing = 0; packing < 4; packing++)
   {
      rdvd_dts_t a;
      rdvd_dts_frame_t f;
      if (packing < 2)
      {
         size = sizeof(core);
         memcpy(packed, core, size);
         if (packing == 1)
            for (i = 0; i < size; i += 2)
            {
               packed[i] = core[i + 1]; packed[i + 1] = core[i];
            }
      }
      else
      {
         size = sizeof(packed);
         for (i = 0; i < size / 2; i++)
         {
            unsigned j, word = 0;
            for (j = 0; j < 14; j++)
            {
               bit = i * 14 + j;
               word <<= 1;
               if (bit < sizeof(core) * 8)
                  word |= (core[bit / 8] >> (7 - bit % 8)) & 1;
            }
            if (i == 1) word |= 0xc000;
            packed[2 * i + (packing == 2 ? 0 : 1)] = (uint8_t)(word >> 8);
            packed[2 * i + (packing == 2 ? 1 : 0)] = (uint8_t)word;
         }
      }
      assert(rdvd_dts_init(&a, 7, assembly, sizeof(assembly)));
      for (i = 0; i < size; i++)
      {
         rdvd_packet_t p = packet(packed + i, 1);
         enum rdvd_dts_result status;
         p.index = 7; p.frame_count = i ? 0 : 1;
         assert(rdvd_dts_feed(&a, &p));
         status = rdvd_dts_next(&a, &f);
         if (i + 1 == size)
         {
            assert(status == RDVD_DTS_FRAME && f.data == assembly && f.size == size);
            assert(!memcmp(f.data, packed, size));
            assert(rdvd_dts_next(&a, &f) == RDVD_DTS_MORE);
         }
         else assert(status == RDVD_DTS_MORE && a.used == i + 1);
      }
      assert(!a.used && !a.borrowing);
   }
}

static void framing(const uint8_t *data, size_t size, size_t first)
{
   size_t split;
   /* Two complete frames, cut at every byte, including the packed header. */
   for (split = 1; split < size; split++)
   {
      rdvd_dts_t a;
      rdvd_dts_frame_t f;
      rdvd_packet_t p = packet(data, split);
      enum rdvd_dts_result status;
      size_t at = 0;
      assert(rdvd_dts_init(&a, 0, assembly, sizeof(assembly)));
      assert(rdvd_dts_feed(&a, &p));
      assert(!rdvd_dts_feed(&a, &p));
      while ((status = rdvd_dts_next(&a, &f)) == RDVD_DTS_FRAME)
      {
         assert(f.data == data + at && f.size == first);
         at += f.size;
      }
      assert(status == RDVD_DTS_MORE && !a.borrowing && !f.data);
      p = packet(data + split, size - split);
      p.frame_count = split < first ? 1 : 0;
      p.first_access_unit = split < first ? (unsigned)(first - split + 1) : 0;
      assert(rdvd_dts_feed(&a, &p));
      while ((status = rdvd_dts_next(&a, &f)) == RDVD_DTS_FRAME)
      {
         assert(f.size <= size - at);
         assert(!memcmp(f.data, data + at, f.size));
         assert(f.data == ((split > at && split < at + f.size)
                  ? assembly : data + at));
         at += f.size;
      }
      assert(status == RDVD_DTS_MORE && at == size && !a.used);
   }
}

/* DVD private-stream header and PES PTS; pointer is relative to the byte
 * immediately after the two-byte access-unit pointer. */
static size_t pes(uint8_t *out, const uint8_t *data, size_t size,
      unsigned pointer, uint64_t pts, unsigned index)
{
   size_t len = size + 12;
   out[0] = out[1] = 0; out[2] = 1; out[3] = 0xbd;
   out[4] = (uint8_t)(len >> 8); out[5] = (uint8_t)len;
   out[6] = 0x80; out[7] = 0x80; out[8] = 5;
   out[9] = (uint8_t)(0x21 | ((pts >> 29) & 14));
   out[10] = (uint8_t)(pts >> 22);
   out[11] = (uint8_t)(((pts >> 14) & 0xfe) | 1);
   out[12] = (uint8_t)(pts >> 7);
   out[13] = (uint8_t)(((pts << 1) & 0xfe) | 1);
   out[14] = (uint8_t)(0x88 + index);
   out[15] = pointer ? 1 : 0;
   out[16] = (uint8_t)(pointer >> 8); out[17] = (uint8_t)pointer;
   memcpy(out + 18, data, size);
   return size + 18;
}

static void decoding(const uint8_t *data, size_t size)
{
   rdvd_decoder_t *d = rdvd_decoder_new(0, 0);
   rdts_decoder_t *native = rdts_decoder_new();
   rdts_frame_info_t info;
   rdvd_decoded_t out;
   enum rdvd_decode_result result;
   uint8_t *ps = (uint8_t*)malloc(3 * size + 64);
   size_t frame, at, n, frames, split, bytes, offset;
   unsigned pass;
   uint64_t samples;
   assert(d && native && ps);
   assert(rdts_parse_frame_info(data, size, &info) == RDTS_OK);
   frame = info.frame_bytes;
   split = frame / 2;
   /* First PES ends mid-frame. The second PES timestamps the next frame;
    * continuation bytes must not shift that anchor onto the earlier frame. */
   bytes = pes(ps, data, split, 1, 90000, 0);
   bytes += pes(ps + bytes, data + split, size - split,
         (unsigned)(frame - split + 1), 90000 + info.samples * 90000 / info.sample_rate, 0);
   for (pass = 0; pass < 3; pass++)
   {
      size_t chunk = pass == 0 ? 1 : pass == 1 ? 7 : bytes;
      rdvd_decoder_reset(d);
      rdts_decoder_reset(native);
      if (pass)
         assert(rdvd_decoder_select_audio(d, RDVD_PACKET_DTS, 0));
      at = offset = 0; samples = 0;
      while (offset < bytes)
      {
         n = bytes - offset;
         if (n > chunk) n = chunk;
         assert(rdvd_decoder_feed(d, ps + offset, n));
         offset += n;
         while ((result = rdvd_decoder_next(d, &out)) == RDVD_DECODE_AUDIO)
         {
            frames = rdts_decode_frame(native, data + at, size - at, expected, &info);
            assert(frames && frames == out.frames);
            assert(out.channels == info.channels && out.sample_rate == info.sample_rate);
            assert(out.layout == info.layout);
            /* The second explicit anchor is rounded down to integer ticks. */
            assert(out.pts == 90000 + samples * 90000 / info.sample_rate ||
                  out.pts + 1 == 90000 + samples * 90000 / info.sample_rate);
            assert(!memcmp(out.pcm, expected, frames * out.channels * sizeof(float)));
            at += info.frame_bytes;
            samples += frames;
         }
         assert(result == RDVD_DECODE_MORE);
      }
      assert(at == size);
      rdvd_decoder_flush(d);
      assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_END);
   }
   /* Stream switching drops a partial DTS frame and timestamp history. */
   rdvd_decoder_reset(d);
   n = pes(ps, data, split, 1, 90000, 0);
   assert(rdvd_decoder_feed(d, ps, n));
   assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   assert(rdvd_decoder_audio_stream(d, RDVD_PACKET_LPCM, 0));
   assert(rdvd_decoder_audio_stream(d, RDVD_PACKET_DTS, 7));
   n = pes(ps, data, frame, 1, 180000, 7);
   assert(rdvd_decoder_feed(d, ps, n));
   assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_AUDIO && out.pts == 180000);
   rdts_decoder_reset(native);
   frames = rdts_decode_frame(native, data, frame, expected, &info);
   assert(frames == out.frames);
   assert(!memcmp(out.pcm, expected, frames * info.channels * sizeof(float)));
   assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_reset(d);
   n = pes(ps, data, frame - 1, 1, 0, 7);
   assert(rdvd_decoder_feed(d, ps, n));
   assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_MORE);
   rdvd_decoder_flush(d);
   assert(rdvd_decoder_next(d, &out) == RDVD_DECODE_ERROR);
   rdvd_decoder_free(d);
   rdts_decoder_free(native);
   free(ps);
}

static void contracts(const uint8_t *data, size_t first)
{
   rdvd_dts_t a;
   rdvd_dts_frame_t f;
   rdvd_packet_t p = packet(data, first);
   uint8_t *prefix = (uint8_t*)malloc(first + 3);
   assert(prefix);
   assert(!rdvd_dts_init(&a, 8, assembly, sizeof(assembly)));
   assert(!rdvd_dts_init(&a, 0, assembly, sizeof(assembly) - 1));
   assert(rdvd_dts_init(&a, 0, assembly, sizeof(assembly)));
   p.index = 1; assert(!rdvd_dts_feed(&a, &p));
   p.index = 0; p.kind = RDVD_PACKET_AC3; assert(!rdvd_dts_feed(&a, &p));
   p.kind = RDVD_PACKET_DTS; p.first_access_unit = 0;
   assert(!rdvd_dts_feed(&a, &p));
   p.first_access_unit = (unsigned)first + 2; assert(!rdvd_dts_feed(&a, &p));
   p.frame_count = 0; assert(rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_MORE && !a.used);
   memset(prefix, 0xff, 3); memcpy(prefix + 3, data, first);
   p = packet(prefix, first + 3); p.first_access_unit = 4;
   assert(rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_FRAME && f.data == prefix + 3);
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_MORE);
   rdvd_dts_reset(&a); p = packet(prefix, first);
   assert(rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_ERROR);
   assert(!rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_ERROR);
   rdvd_dts_reset(&a); p = packet(data, 1);
   assert(rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_MORE && a.used == 1);
   rdvd_dts_reset(&a); assert(!a.used && !a.synchronized);
   /* Extension substreams cannot be mistaken for DVD core frames. */
   memset(prefix, 0, first);
   prefix[0] = 0x64; prefix[1] = 0x58; prefix[2] = 0x20; prefix[3] = 0x25;
   p = packet(prefix, first);
   assert(rdvd_dts_feed(&a, &p));
   assert(rdvd_dts_next(&a, &f) == RDVD_DTS_ERROR);
   free(prefix);
}

int main(int argc, char **argv)
{
   FILE *fp;
   long length;
   uint8_t *data;
   rdts_frame_info_t info, second;
   assert(argc == 2);
   fp = fopen(argv[1], "rb"); assert(fp);
   assert(!fseek(fp, 0, SEEK_END)); length = ftell(fp);
   assert(length > 0 && !fseek(fp, 0, SEEK_SET));
   data = (uint8_t*)malloc((size_t)length); assert(data);
   assert(fread(data, 1, (size_t)length, fp) == (size_t)length); fclose(fp);
   assert(rdts_parse_frame_info(data, (size_t)length, &info) == RDTS_OK);
   assert(info.frame_bytes < (size_t)length);
   assert(rdts_parse_frame_info(data + info.frame_bytes,
            (size_t)length - info.frame_bytes, &second) == RDTS_OK);
   framing(data, info.frame_bytes + second.frame_bytes, info.frame_bytes);
   maximum();
   contracts(data, info.frame_bytes);
   decoding(data, (size_t)length);
   free(data);
   puts("PASS: DVD DTS borrowing, every PES split, PCM, PTS, reset and EOF");
   return 0;
}
