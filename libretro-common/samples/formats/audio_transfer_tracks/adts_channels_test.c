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
   decoder = audio_transfer_new(AUDIO_TYPE_AAC);
   assert(decoder);
   audio_transfer_set_buffer_ptr(decoder, AUDIO_TYPE_AAC, play_data, play_size);
   assert(audio_transfer_start(decoder, AUDIO_TYPE_AAC));
   assert(audio_transfer_info(decoder, AUDIO_TYPE_AAC, &channels, &rate, NULL));
   assert(channels == expected && rate == 48000);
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
   assert(raac_adts_parse(play_data, play_size, &header) == 0);
   if (!config)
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
   audio_transfer_set_avail(decoder, AUDIO_TYPE_AAC, play_size);
   offset = 0;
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
   for (pass = 0; pass < 3; pass++)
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
   printf("PASS ADTS configuration %u: %u channels, mixed reads and rewind\n",
         config, channels);
   return 0;
}
