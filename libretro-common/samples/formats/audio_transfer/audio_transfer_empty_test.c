/* Decoder metadata must initialize a growing packet source before its
 * first access unit arrives, including sample-rate discovery. */
#include <stdio.h>
#include <stdint.h>
#include <formats/audio.h>
#include "../../../formats/audio_ogg.h"
static unsigned failures;
static int16_t pcm[2048];
static float float_pcm[2048];
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"FAIL %u: %s\n",(unsigned)__LINE__,#c); failures++; } } while (0)
/* First AAC access unit of the generated 48 kHz mono 440 Hz fixture. */
static const uint8_t aac_packet[] = {
   0xde, 0x02, 0x00, 0x4c, 0x61, 0x76, 0x63, 0x36, 0x30, 0x2e, 0x33, 0x31,
   0x2e, 0x31, 0x30, 0x32, 0x00, 0x02, 0x5c, 0xad, 0x5b, 0xaa, 0x5a, 0x12,
   0x1e, 0xa5, 0xc7, 0x8a, 0xfd, 0x3e, 0xfc, 0x67, 0x5d, 0x4d, 0x71, 0x50,
   0xb9, 0x75, 0x72, 0x22, 0x54, 0xa8, 0xec, 0xf0, 0x70, 0x10, 0x0d, 0x7d,
   0xad, 0x7f, 0x85, 0x66, 0x83, 0x3f, 0x6c, 0x5d, 0x8d, 0xf4, 0x97, 0x57,
   0x70, 0x4b, 0x24, 0xcc, 0xdf, 0xe1, 0xb5, 0xb6, 0xc8, 0x56, 0x6d, 0x91,
   0xb9, 0x27, 0x31, 0x6c, 0x5d, 0x55, 0x94, 0x6f, 0x2d, 0xfb, 0xb2, 0xb3,
   0xee, 0x6a, 0xf8, 0x9f, 0x5a, 0xeb, 0x9e, 0x92, 0xd9, 0x39, 0xfb, 0x54,
   0xe2, 0xdd, 0x67, 0x86, 0xe3, 0xbb, 0xd7, 0x03, 0xbd, 0x67, 0x39, 0x56,
   0x37, 0x15, 0x71, 0xb3, 0x6f, 0x39, 0xd6, 0xbb, 0x95, 0x65, 0x38, 0xec,
   0xe7, 0x42, 0xce, 0x74, 0x2c, 0x4e, 0x3b, 0x6d, 0xda, 0xb7, 0x9c, 0xeb,
   0x59, 0xce, 0xae, 0x36, 0x2b, 0x0d, 0x6a, 0x76, 0xd5, 0x9c, 0xe8, 0x58,
   0x9c, 0x76, 0x36, 0xc5, 0x71, 0xb3, 0x68, 0x38, 0xad, 0x06, 0xc5, 0x8d,
   0xb9, 0x62, 0x6d, 0x58, 0x9d, 0x0a, 0xc3, 0x8e, 0xb8, 0xd8, 0xad, 0x36,
   0x2b, 0x4c, 0xf5, 0xc6, 0xb5, 0x59, 0xa6, 0x9d, 0xb5, 0x4e, 0xd3, 0x46,
   0xd6, 0xab, 0x35, 0xab, 0x4c, 0xf5, 0xa6, 0x7a, 0x96, 0xb5, 0x59, 0xa6,
   0x8d, 0xab, 0x46, 0xd3, 0x46, 0xd3, 0x3e, 0xc7, 0x55, 0x63, 0xaa, 0xb1,
   0xd4, 0xaf, 0xd1, 0xb4, 0xd1, 0xb5, 0x68, 0xda, 0xb3, 0xed, 0x33, 0xeb,
   0xf5, 0x55, 0xb5, 0x55, 0x54, 0x2a, 0xa5, 0x30, 0xca, 0x61, 0x94, 0xc3,
   0x29, 0x5c, 0xb5, 0x54, 0x2a, 0xa8, 0x55, 0x50, 0xab, 0x94, 0xc3, 0x29,
   0xbb, 0x53, 0x76, 0xb5, 0x72, 0xd5, 0x57, 0x4a, 0xa5, 0x14, 0xb5, 0x72,
   0xd9, 0x64, 0xcb, 0x26, 0x59, 0x2b, 0x96, 0x95, 0x28, 0xa9, 0x4b, 0xa5,
   0x2e, 0x5b, 0x2c, 0x99, 0x64, 0xcb, 0x26, 0x5c, 0xa2, 0xa5, 0x15, 0x14,
   0x51, 0x45, 0x14, 0x51, 0x45, 0x14, 0x51, 0x45, 0x14, 0x51, 0x45, 0x14,
   0x51, 0x45, 0x14, 0x51, 0x45, 0xc0,
};
static const uint8_t aac_48[] = { 0x11, 0x88 };
static const uint8_t aac_44[] = { 0x12, 0x10 };
static const uint8_t opus_head[] = {
 'O','p','u','s','H','e','a','d',1,2,0,0,0x80,0xbb,0,0,0,0,0
};
static const uint8_t opus_packet[] = { 0xf8, 0xff, 0xfe };
static void empty(enum audio_type_enum type,const uint8_t *setup,size_t setup_size,
      unsigned rate,unsigned channels,const uint8_t *packet,size_t packet_size)
{
 void *ctx=audio_transfer_new(type);
 unsigned got_rate=0,got_channels=0;
 size_t got=0;
 int status;
 uint32_t size=(uint32_t)packet_size;
 CHECK(ctx!=NULL);if(!ctx)return;
 CHECK(audio_transfer_set_demuxed_ptr(ctx,type,setup,setup_size,NULL,0,NULL,0));
 if(!audio_transfer_start(ctx,type))
 { CHECK(0);audio_transfer_free(ctx,type);return; }
 CHECK(audio_transfer_info(ctx,type,&got_channels,&got_rate,NULL));
 CHECK(got_rate==rate && got_channels==channels);
 status=audio_transfer_read_s16(ctx,type,pcm,16,&got);
 CHECK(status==AUDIO_PROCESS_END && !got);
 if(packet)
 {
  CHECK(audio_transfer_set_demuxed_ptr(ctx,type,setup,setup_size,packet,packet_size,&size,1));
  if(type==AUDIO_TYPE_AAC)
  {
   status=audio_transfer_read_s16(ctx,type,pcm,1022,&got);
   CHECK(status==AUDIO_PROCESS_NEXT && got==1022);
   status=audio_transfer_read_s16(ctx,type,pcm,2,&got);
   CHECK(status==AUDIO_PROCESS_NEXT && got==2);
   CHECK(audio_transfer_seek(ctx,type,0));
   status=audio_transfer_read_f32(ctx,type,float_pcm,1022,&got);
   CHECK(status==AUDIO_PROCESS_NEXT && got==1022);
   status=audio_transfer_read_f32(ctx,type,float_pcm,2,&got);
   CHECK(status==AUDIO_PROCESS_NEXT && got==2);
  }
  else
  {
   status=audio_transfer_read_s16(ctx,type,pcm,1024,&got);
   CHECK(status==AUDIO_PROCESS_NEXT && got>0);
  }
 }
 audio_transfer_free(ctx,type);
 ctx=audio_transfer_new(type);CHECK(ctx!=NULL);if(!ctx)return;
 CHECK(audio_transfer_set_demuxed_ptr(ctx,type,setup,setup_size,NULL,0,NULL,1));
 CHECK(!audio_transfer_start(ctx,type));
 audio_transfer_free(ctx,type);
}
/* A 255-byte run, optional unrelated page, then two laces. */
static void ogg_packet(int filtered)
{
   uint8_t input[400] = {0};
   struct audio_ogg_scratch scratch = {NULL, 0};
   const uint8_t *data = NULL;
   uint32_t serial = 7, len = 0;
   size_t page = 0, body = 0, next = 283;
   unsigned seg = 0;
#define NEXT_PACKET() audio_transfer_ogg_packet(input, sizeof(input), \
      filtered ? &serial : NULL, &page, &seg, &body, &scratch, 512, &data, &len)
   memcpy(input, "OggS", 4);
   input[14] = 7;
   input[26] = 1;
   input[27] = 255;
   memset(input + 28, 42, 255);
   if (filtered)
   {
      memcpy(input + next, "OggS", 4);
      input[next + 14] = 8;
      next += 27;
   }
   memcpy(input + next, "OggS", 4);
   input[next + 5] = 1;
   input[next + 14] = 7;
   input[next + 26] = 2;
   input[next + 28] = 1;
   input[next + 29] = 99;
   CHECK(NEXT_PACKET() == 1 && data == input + 28 && len == 255 && !scratch.bytes);
   CHECK(NEXT_PACKET() == 1 && data == input + next + 29 && len == 1 && !scratch.bytes);
   page = 0;
   input[next + 27] = 1;
   CHECK(NEXT_PACKET() == 1 && scratch.bytes && data == scratch.bytes && len == 256);
   CHECK(data && !memcmp(data, input + 28, 255) && data[255] == 99);
   page = seg = 0;
   input[next + 27] = 0;
   CHECK(NEXT_PACKET() == 1 && data == input + 28 && len == 255);
   page = seg = 0;
   input[next + 5] = 0;
   CHECK(NEXT_PACKET() == -1);
   free(scratch.bytes);
#undef NEXT_PACKET
}

static void ogg_growth(void)
{
   uint8_t input[3 * 283] = {0};
   struct audio_ogg_scratch scratch = {NULL, 0};
   const uint8_t *data = NULL;
   size_t page = 0, body = 0, i;
   unsigned seg = 0;
   uint32_t len = 0;
   for (i = 0; i < 3; i++)
   {
      uint8_t *p = input + 283 * i;
      memcpy(p, "OggS", 4);
      p[5] = i != 0;
      p[26] = 1;
      p[27] = i == 2 ? 3 : 255;
      memset(p + 28, (int)i + 1, p[27]);
   }
#define READ_OGG(limit, dst) audio_transfer_ogg_packet(input, sizeof(input), \
      NULL, &page, &seg, &body, &scratch, limit, dst, &len)
   CHECK(READ_OGG(61500, NULL) == 1 && len == 513 && !scratch.bytes);
   CHECK(page == 2 * 283 + 31 && !seg);
   page = 0;
   CHECK(READ_OGG(512, NULL) == -1 && !scratch.bytes);
   page = 0;
   CHECK(READ_OGG(61500, &data) == 1 && len == 513 && scratch.capacity == 1024);
   if (data)
      for (i = 0; i < len; i++)
         CHECK(data[i] == 1 + i / 255);
   page = 0;
   input[283 + 27] = 1;
   CHECK(READ_OGG(61500, &data) == 1 && len == 256 && scratch.capacity == 1024);
   free(scratch.bytes);
#undef READ_OGG
}

int main(void)
{
 ogg_growth();
 ogg_packet(0);
 ogg_packet(1);
 empty(AUDIO_TYPE_AAC,aac_48,sizeof(aac_48),48000,1,aac_packet,sizeof(aac_packet));
 empty(AUDIO_TYPE_AAC,aac_44,sizeof(aac_44),44100,2,NULL,0);
 empty(AUDIO_TYPE_OPUS,opus_head,sizeof(opus_head),48000,2,opus_packet,sizeof(opus_packet));
 printf("metadata-only audio setup: %u failures\n",failures);
 return failures?1:0;
}
