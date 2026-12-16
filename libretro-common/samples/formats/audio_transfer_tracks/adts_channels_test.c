/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/audio.h>
#include <formats/raac.h>

static float scratch[257 * 8];
static int16_t scratch_s16[257 * 8];

static uint8_t *load(const char *path, size_t *size)
{
   FILE *file = fopen(path, "rb");
   long length;
   uint8_t *data;
   assert(file && !fseek(file, 0, SEEK_END));
   length = ftell(file);
   assert(length > 0 && !fseek(file, 0, SEEK_SET));
   data = (uint8_t*)malloc((size_t)length);
   assert(data && fread(data, 1, (size_t)length, file) == (size_t)length);
   assert(!fclose(file));
   *size = (size_t)length;
   return data;
}

static void rejected(uint8_t *data, size_t size, int pce)
{
   void *decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   uint8_t second = data[2], third = data[3];
   uint8_t *payload = NULL, first = 0;
   assert(decoder);
   if (pce)
   {
      data[2] &= 0xfe;
      data[3] &= 0x3f;
      {
         raac_adts_t header;
         assert(raac_adts_parse(data, size, &header) == 0);
         payload = data + header.header_size;
         first = *payload;
         *payload |= 0xe0; /* END before a PCE */
      }
   }
   else data[2] &= 0x3f; /* AAC Main */
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, data, size);
   assert(!audio_transfer_start(decoder, AUDIO_TYPE_AAC));
   audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   data[2] = second;
   data[3] = third;
   if (payload) *payload = first;
}

static int malformed(const char *path)
{
   size_t size, got;
   uint8_t *data = load(path, &size);
   void *decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   unsigned steps;
   int result = AUDIO_PROCESS_NEXT;
   assert(decoder);
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, data, size);
   if (audio_transfer_start(decoder, AUDIO_TYPE_AAC))
   {
      for (steps = 0; steps < 4096 && result == AUDIO_PROCESS_NEXT; steps++)
         result = audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got);
      assert(result == AUDIO_PROCESS_ERROR);
   }
   audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   free(data);
   return 0;
}

/* Repacked transport fixtures retain the original compressed blocks. Fill
 * their syntax CRCs through the public raw decoder; independent FDK gold
 * streams in check_adts_crc.py validate the checksum implementation itself. */
static int fix_crc_file(const char *source, const char *destination)
{
   size_t size, pos = 0;
   uint8_t *data = load(source, &size);
   raac_t *raw = raac_open_adts(data, size);
   FILE *out;
   assert(raw);
   while (pos < size)
   {
      raac_adts_t h;
      size_t base, at;
      unsigned i;
      assert(!raac_adts_parse(data + pos, size - pos, &h));
      assert(h.header_size > 7 && h.frame_size <= size - pos);
      base = at = pos + h.header_size;
      for (i = 0; i < h.raw_blocks; i++)
      {
         size_t end = pos + h.frame_size, bytes, word;
         uint16_t crc;
         if (i + 1 < h.raw_blocks)
            end = base + ((unsigned)data[pos + 7 + 2 * i] << 8)
                  + data[pos + 8 + 2 * i];
         assert(end > at + (h.raw_blocks > 1 ? 2 : 0));
         bytes = end - at - (h.raw_blocks > 1 ? 2 : 0);
         assert(raac_decode_adts_crc(raw, data + at, bytes,
                  h.raw_blocks == 1 ? data + pos : NULL, &crc) > 0);
         assert(raac_last_size(raw) == bytes);
         word = h.raw_blocks == 1 ? pos + 7 : end - 2;
         data[word] = (uint8_t)(crc >> 8);
         data[word + 1] = (uint8_t)crc;
         at = end;
      }
      pos += h.frame_size;
   }
   out = fopen(destination, "wb");
   assert(out && fwrite(data, 1, size, out) == size && !fclose(out));
   raac_close(raw);
   free(data);
   return 0;
}

static int resync_test(const char *clean_path, const char *dirty_path, unsigned split)
{
   size_t clean_size, dirty_size, pos = 0, total = 0, offset, got;
   uint8_t *clean = load(clean_path, &clean_size);
   uint8_t *dirty = load(dirty_path, &dirty_size);
   raac_t *raw = raac_open_adts(clean, clean_size);
   float *reference;
   unsigned channels, index = 0, pass;
   raac_adts_t header;
   assert(raw && split);
   channels = raac_channels(raw);
   raac_set_channel_order(raw, RAAC_ORDER_WAVE);
   while (pos < clean_size)
   {
      assert(!raac_adts_parse(clean + pos, clean_size - pos, &header));
      total += raac_frame_len(raw);
      pos += header.frame_size;
   }
   reference = (float*)malloc(total * channels * sizeof(*reference));
   assert(reference);
   pos = offset = 0;
   while (pos < clean_size)
   {
      int count;
      assert(!raac_adts_parse(clean + pos, clean_size - pos, &header));
      if (index++ == split) raac_reset(raw);
      count = raac_decode(raw, clean + pos + header.header_size,
            header.frame_size - header.header_size);
      assert(count > 0);
      raac_copy_f32(raw, 0, (size_t)count, reference + offset * channels);
      offset += (size_t)count;
      pos += header.frame_size;
   }
   assert(offset == total);
   for (pass = 0; pass < 2; pass++)
   {
      void *decoder = audio_transfer_new(AUDIO_TYPE_AAC);
      unsigned steps = 0, yields = 0;
      size_t available = dirty_size;
      int result = AUDIO_PROCESS_NEXT;
      assert(decoder);
      audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, dirty, dirty_size);
      if (pass)
      {
         assert(!raac_adts_parse(dirty, dirty_size, &header));
         available = header.frame_size;
         audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, available);
      }
      assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
      offset = 0;
      while (result == AUDIO_PROCESS_NEXT && steps++ < 4096)
      {
         size_t before = audio_transfer_buffer_tell(decoder, AUDIO_TYPE_AAC);
         result = audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got);
         assert(result != AUDIO_PROCESS_ERROR && offset + got <= total);
         assert(!memcmp(scratch, reference + offset * channels,
                  got * channels * sizeof(*scratch)));
         offset += got;
         if (result == AUDIO_PROCESS_NEXT && !got)
         {
            size_t need = audio_transfer_buffer_read_end(decoder, AUDIO_TYPE_AAC);
            size_t after = audio_transfer_buffer_tell(decoder, AUDIO_TYPE_AAC);
            if (need > available)
            {
               assert(pass && need <= dirty_size);
               available = need;
               audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, available);
            }
            else
            {
               assert(after > before && after - before <= 256);
               yields++;
            }
         }
      }
      assert(result == AUDIO_PROCESS_END && offset == total && yields > 1);
      if (!pass)
      {
         for (index = 0; index < 2; index++)
         {
            size_t target = index ? total - 257 : (split + 2) * raac_frame_len(raw) + 17;
            if (target + 257 > total) target = total - 257;
            assert(audio_transfer_seek(decoder, AUDIO_TYPE_AAC, target));
            assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
                  == AUDIO_PROCESS_NEXT && got == 257);
            assert(!memcmp(scratch, reference + target * channels,
                     got * channels * sizeof(*scratch)));
         }
         assert(audio_transfer_seek(decoder, AUDIO_TYPE_AAC, 0));
         assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
               == AUDIO_PROCESS_NEXT && got == 257);
         assert(!memcmp(scratch, reference, got * channels * sizeof(*scratch)));
      }
      audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   }
   raac_close(raw);
   free(reference);
   free(clean);
   free(dirty);
   puts("PASS bounded ADTS resync, false headers and windowed recovery");
   return 0;
}

static void loas_raw_test(const uint8_t *data, size_t size,
      const float *reference, size_t total, unsigned channels, unsigned frames)
{
   raac_t *raw = raac_open_loas(data, size);
   raac_loas_t spans;
   static const raac_loas_t empty;
   size_t pos = 0, offset = 0, first;
   uint8_t *bad;
   size_t skip;
   assert(audio_transfer_sniff_type(data, size, &skip) == AUDIO_TYPE_AAC && !skip);
   assert(raw && !raac_set_channel_order(raw, RAAC_ORDER_WAVE));
   assert(!raac_loas_parse(raw, data, size, &spans));
   first = spans.frame_size;
   bad = (uint8_t*)malloc(first + 1);
   assert(bad);
   memcpy(bad, data, first);
   bad[first] = 0;
   bad[1] = (uint8_t)(0xe0 | ((first - 2) >> 8));
   bad[2] = (uint8_t)(first - 2);
   assert(raac_loas_parse(raw, bad, first + 1, &spans) < 0);
   assert(!memcmp(&spans, &empty, sizeof(spans)));
   assert(raac_loas_parse(raw, data, first - 1, &spans) < 0);
   assert(!memcmp(&spans, &empty, sizeof(spans)));
   assert(raac_decode_bits(raw, data, size, (size_t)-1, 8) < 0);
   free(bad);
   while (pos < size)
   {
      unsigned i;
      assert(!raac_loas_parse(raw, data + pos, size - pos, &spans));
      for (i = 0; i < spans.subframes; i++)
      {
         size_t take = 0;
         assert(raac_decode_bits(raw, data + pos, spans.frame_size,
                  spans.bit_offset[i], spans.bit_count[i]) == (int)frames);
         assert(raac_last_size(raw) * 8 == spans.bit_count[i]);
         while (take < frames)
         {
            size_t count = frames - take < 257 ? frames - take : 257;
            assert(offset + count <= total);
            raac_copy_f32(raw, take, count, scratch);
            assert(!memcmp(scratch, reference + offset * channels,
                     count * channels * sizeof(*scratch)));
            offset += count;
            take += count;
         }
      }
      pos += spans.frame_size;
   }
   assert(offset == total);
   raac_close(raw);
}

static int loas_crc_state_test(const char *source, const char *corrupt)
{
   static const raac_loas_t empty;
   raac_loas_t span;
   size_t size, bad_size, next;
   uint8_t *data = load(source, &size);
   uint8_t *bad = load(corrupt, &bad_size);
   raac_t *raw = raac_open_loas(data, size);
   assert(raw && !raac_loas_parse(raw, data, size, &span));
   assert(span.subframes == 1);
   next = span.frame_size;
   assert(next + 3 < size && (data[next + 3] & 0x80));
   assert(raac_loas_parse(raw, bad, bad_size, &span) < 0);
   assert(!memcmp(&span, &empty, sizeof(span)));
   assert(!raac_loas_parse(raw, data + next, size - next, &span));
   assert(span.subframes == 1);
   raac_close(raw);
   free(bad);
   free(data);
   puts("PASS: rejected LATM CRC preserves configuration for reuse");
   return 0;
}

int main(int argc, char **argv)
{
   size_t size, pos = 0, units = 0, frames, total, got, offset;
   unsigned channels, rate, expected, config, pass;
   uint8_t *data, *play_data;
   float *reference;
   int16_t *reference_s16;
   raac_adts_t header;
   raac_t *raw;
   void *decoder;
   FILE *output;
   size_t play_size;
   if (argc == 3 && !strcmp(argv[1], "--reject")) return malformed(argv[2]);
   if (argc == 4 && !strcmp(argv[1], "--fix-crc")) return fix_crc_file(argv[2], argv[3]);
   if (argc == 4 && !strcmp(argv[1], "--loas-crc-state"))
      return loas_crc_state_test(argv[2], argv[3]);
   if (argc == 5 && !strcmp(argv[1], "--resync"))
      return resync_test(argv[2], argv[3], (unsigned)atoi(argv[4]));
   assert(argc == 5 || argc == 6);
   data = load(argv[1], &size);
   play_data = argc == 6 ? load(argv[5], &play_size) : data;
   if (argc == 5) play_size = size;
   expected = (unsigned)atoi(argv[3]);
   config = (unsigned)atoi(argv[4]);
   assert(raac_adts_parse(data, size, &header) == 0);
   assert(((header.asc[1] >> 3) & 15) == config);
   raw = config ? raac_open(header.asc, sizeof(header.asc)) : raac_open_adts(data, size);
   assert(raw && raac_channels(raw) == expected);
   assert(raac_set_channel_order(raw, RAAC_ORDER_WAVE) == 0);
   frames = raac_frame_len(raw);
   while (pos < size)
   {
      assert(raac_adts_parse(data + pos, size - pos, &header) == 0);
      assert(header.raw_blocks == 1 && header.frame_size <= size - pos);
      pos += header.frame_size;
      units++;
   }
   assert(units > 4);
   total = units * frames;
   reference = (float*)malloc(total * expected * sizeof(*reference));
   reference_s16 = (int16_t*)malloc(total * expected * sizeof(*reference_s16));
   assert(reference && reference_s16);
   pos = offset = 0;
   while (pos < size)
   {
      assert(raac_adts_parse(data + pos, size - pos, &header) == 0);
      assert(raac_decode(raw, data + pos + header.header_size,
               header.frame_size - header.header_size) == (int)frames);
      raac_copy_f32(raw, 0, frames, reference + offset * expected);
      raac_copy_s16(raw, 0, frames, reference_s16 + offset * expected);
      offset += frames;
      pos += header.frame_size;
   }
   if (play_data[0] == 0x56)
      loas_raw_test(play_data, play_size, reference, total, expected, frames);
   decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   assert(decoder);
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, play_data, play_size);
   assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
   assert(audio_transfer_info(decoder, AUDIO_TYPE_AAC, &channels, &rate, NULL));
   assert(channels == expected && rate == raac_sample_rate(raw));
   for (pass = 0; pass < 2; pass++)
   {
      int result = AUDIO_PROCESS_NEXT;
      if (pass) assert(audio_transfer_seek(decoder, AUDIO_TYPE_AAC, 0));
      offset = 0;
      while (result != AUDIO_PROCESS_END)
      {
         if (pass && (offset & 1))
         {
            result = audio_transfer_read_s16(decoder, AUDIO_TYPE_AAC,
                  scratch_s16, 257, &got);
            assert(got <= 257 && offset + got <= total);
            assert(!memcmp(scratch_s16, reference_s16 + offset * channels,
                     got * channels * sizeof(*scratch_s16)));
         }
         else
         {
            result = audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC,
                  scratch, 257, &got);
            assert(got <= 257 && offset + got <= total);
            assert(!memcmp(scratch, reference + offset * channels,
                     got * channels * sizeof(*scratch)));
         }
         assert(result != AUDIO_PROCESS_ERROR);
         assert(got || result == AUDIO_PROCESS_END);
         offset += got;
      }
      assert(offset == total);
   }
   output = fopen(argv[2], "wb");
   assert(output && fwrite(reference, sizeof(*reference), total * channels,
            output) == total * channels && !fclose(output));
   audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   assert(decoder);
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, play_data, play_size);
   audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, 7);
   offset = 0;
   if (play_data[0] == 0x56)
   {
      size_t first = 3 + (((unsigned)play_data[1] & 31) << 8) + play_data[2];
      int result;
      assert(!audio_transfer_start(decoder, AUDIO_TYPE_AAC));
      audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, first - 1);
      assert(!audio_transfer_start(decoder, AUDIO_TYPE_AAC));
      audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, first);
      assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
      do
      {
         result = audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got);
         assert(result == AUDIO_PROCESS_NEXT && offset + got <= total);
         assert(!memcmp(scratch, reference + offset * channels,
                  got * channels * sizeof(*scratch)));
         offset += got;
      } while (got);
      assert(offset && audio_transfer_buffer_tell(decoder, AUDIO_TYPE_AAC) == first);
      assert(audio_transfer_buffer_read_end(decoder, AUDIO_TYPE_AAC) == first + 3);
      audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, first + 3);
      assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
            == AUDIO_PROCESS_NEXT && !got);
      assert(audio_transfer_buffer_read_end(decoder, AUDIO_TYPE_AAC) > first + 3);
   }
   else
   {
      assert(raac_adts_parse(play_data, play_size, &header) == 0);
      if (!config || header.header_size > 9)
      {
         assert(!audio_transfer_start(decoder, AUDIO_TYPE_AAC));
         audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, header.frame_size - 1);
      }
      assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
      for (pass = 0; pass < 2; pass++)
      {
         assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
               == AUDIO_PROCESS_NEXT && !got);
         assert(audio_transfer_buffer_read_end(decoder, AUDIO_TYPE_AAC)
               == header.frame_size);
         audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, header.frame_size - 1);
      }
   }
   audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, play_size);
   while (offset < total)
   {
      assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
            == AUDIO_PROCESS_NEXT && got && offset + got <= total);
      assert(!memcmp(scratch, reference + offset * channels,
               got * channels * sizeof(*scratch)));
      offset += got;
   }
   assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
         == AUDIO_PROCESS_END && !got);
   audio_transfer_free(decoder, AUDIO_TYPE_AAC);

   decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   assert(decoder);
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, play_data, play_size);
   assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
   /* SBR noise/decorrelation history after finite seek preroll is not
    * byte-exact. Full reads and rewind above still compare every sample. */
   for (pass = 0; pass < 3 && frames != 2048; pass++)
   {
      size_t target = pass == 0 ? frames + 17 : pass == 1 ? 5 * frames + 23 : total - 257;
      assert(audio_transfer_seek(decoder, AUDIO_TYPE_AAC, target));
      assert(audio_transfer_read_f32(decoder, AUDIO_TYPE_AAC, scratch, 257, &got)
            == AUDIO_PROCESS_NEXT && got == 257);
      assert(!memcmp(scratch, reference + target * channels,
               got * channels * sizeof(*scratch)));
   }
   audio_transfer_free(decoder, AUDIO_TYPE_AAC);
   rejected(data, size, 1);
   rejected(data, size, 0);
   raac_close(raw);
   free(reference_s16);
   free(reference);
   free(data);
   if (argc == 6) free(play_data);
   printf("PASS AAC configuration %u: %u channels, mixed reads and rewind\n",
         config, channels);
   return 0;
}
