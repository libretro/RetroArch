/* The prefix owner retires only the minimum of all consumers. Pending
 * PCM survives retirement; backward seek readmits the encoded source. */
#include "../../../cores/libretro-media/media_core.c"
#include <assert.h>
static size_t offsets[2];
static uint32_t sizes[2];
static struct media_audio_time times[2];
static int16_t expected[2048], actual[2048];
int main(int argc, char **argv)
{
   media_player_t *p = &media_player;
   rwebm_packet packet;
   void *reference;
   size_t n = 0, got = 0, consumed, length;
   int status;
   assert(argc == 2);
   memset(p, 0, sizeof(*p));
   p->dt = data_transfer_open_prefix(argv[1], 0);
   assert(p->dt);
   data_transfer_iterate(p->dt, 0);
   assert(data_transfer_complete(p->dt));
   p->file_buf = (uint8_t*)data_transfer_ptr(p->dt, &length);
   p->file_len = (int64_t)length;
   p->webm = rwebm_open_memory(p->file_buf, p->file_len);
   assert(p->webm);
   while ((status = rwebm_read_packet(p->webm, &packet)) > 0)
      if (packet.track == 1)
      {
         assert(n < 2 && packet.size <= UINT32_MAX);
         offsets[n] = (size_t)(packet.data - p->file_buf);
         sizes[n] = (uint32_t)packet.size;
         times[n].pts = packet.timestamp;
         n++;
      }
   assert(status == 0 && n == 2);
   p->atype = AUDIO_TYPE_DTS;
   p->aoffsets = offsets; p->asizes = sizes; p->atimes = times;
   p->anpkts = 2; p->atotal = -1;
   p->actx = audio_transfer_new(p->atype);
   assert(p->actx && media_audio_bind(p, p->actx, NULL, 0));
   assert(audio_transfer_start(p->actx, p->atype));
   assert(audio_transfer_info(p->actx, p->atype, &p->ach, &p->arate, NULL));
   assert(p->ach == 2 && p->arate == 48000 && media_audio_channels(p));
   assert(media_audio_map(p) > 0 && p->amapped == 2);
   reference = audio_transfer_new(p->atype);
   assert(reference && media_audio_bind(p, reference, NULL, 0));
   assert(audio_transfer_start(reference, p->atype));
   audio_transfer_read_s16(reference, p->atype, expected, 1024, &got);
   assert(got == 1024);
   audio_transfer_free(reference, p->atype);
   assert(media_native_consumed(p) == offsets[0]);
   assert(media_audio_read(p, actual, 17, &got) == AUDIO_PROCESS_NEXT && got == 17);
   p->apos += got;
   assert(!memcmp(actual, expected, got * 4));
   consumed = media_native_consumed(p);
   assert(consumed == offsets[1] && consumed > 2 * MEDIA_DISCARD_MARGIN);
   data_transfer_discard(p->dt, consumed - MEDIA_DISCARD_MARGIN);
   p->discarded = 1;
   /* First packet is retired: only decoder-owned pending PCM is legal. */
   media_audio_read(p, actual, 100, &got);
   assert(got == 100 && !memcmp(actual, expected + 34, got * 4));
   p->apos += got;
   /* Finished audio must not pin the remaining video tail. */
   p->aeof = 1;
   assert(media_native_consumed(p) == rwebm_consumed(p->webm));
   assert(media_seek_audio(p, 0) && !p->discarded && !p->aeof);
   assert(media_native_consumed(p) == offsets[0]);
   media_audio_read(p, actual, 17, &got);
   assert(got == 17 && !memcmp(actual, expected, got * 4));
   p->apos += got;
   assert(media_seek_audio(p, 529));
   media_audio_read(p, actual, 100, &got);
   assert(got == 100 && !memcmp(actual, expected + 1058, got * 4));
   audio_transfer_free(p->actx, p->atype);
   rwebm_close(p->webm);
   data_transfer_free(p->dt);
   memset(p, 0, sizeof(*p));
   puts("PASS: borrowed DTS source, pending PCM, strict retirement and seek refill");
   return 0;
}
