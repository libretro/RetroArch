/* The ASIO ring's lend, the shipping functions on a real ring: whole
 * frames of the layout in use, published by write_end, none past the
 * size asked for, none once the driver is shutting down. And the
 * callback's read of it, over many laps of a ring mapped twice and of a
 * plain one: every period what the reference makes of the same frames,
 * the fades at an underrun's edges included. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <retro_inline.h>
#include <retro_spsc.h>
#include <sys/types.h>
#include "audio/drivers/asio_ring.h"
#include "audio/drivers/asio_convert.h"

typedef struct
{
   retro_spsc_t ring;
   size_t ring_size;
   size_t ring_pass_room;
   unsigned channels;
   retro_atomic_int_t shutdown;
   unsigned latency_picks;
   struct { void *buffers[2]; } buf_info[8];
   float *scratch;
   ASIOSampleType sample_type;
   long buffer_frames;
   bool last_underran;
   retro_atomic_size_t underruns, consumed;
} ra_asio_t;

static void asio_pick_up_latencies(ra_asio_t *ad) { ad->latency_picks++; }
#include "asio_lend.inc"

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %u: %s\n",(unsigned)__LINE__,#x); return 1; } } while (0)

#define PERIOD 96

static int periods(bool mirrored, unsigned channels, ASIOSampleType type)
{
   static uint8_t got[8][2][PERIOD * 8], want[8][PERIOD * 8];
   static float input[PERIOD * 8], sent[1 << 14];
   ra_asio_t ad;
   void *bufs[8];
   size_t head = 0, tail = 0, frame = channels * sizeof(float), bps = asio_bytes_per_sample(type);
   unsigned c, k, n = 0, crossed = 0;
   bool underran = false;

   memset(&ad, 0, sizeof(ad));
   CHECK(mirrored ? retro_spsc_init_mirrored(&ad.ring, 4096) : retro_spsc_init(&ad.ring, 4096));
   ad.ring_size     = 4096;
   ad.channels      = channels;
   ad.sample_type   = type;
   ad.buffer_frames = PERIOD;
   CHECK(asio_size_scratch(&ad) && !ad.scratch == !!ad.ring.mirror);
   for (c = 0; c < channels; c++)
   {
      ad.buf_info[c].buffers[0] = got[c][0];
      ad.buf_info[c].buffers[1] = got[c][1];
      bufs[c]                   = want[c];
   }
   for (k = 0; k < 3000; k++)
   {
      size_t room = retro_spsc_write_avail(&ad.ring) / frame, i;
      size_t put  = (size_t)rand() % (2 * PERIOD);
      long have;
      if (put > room)
         put = room;
      for (i = 0; i < put * channels; i++)
      {
         float v = (float)((int)(n++ * 2654435761u >> 16) - 32768) / 32768.0f;
         sent[(head + i) % (sizeof(sent) / sizeof(*sent))] = v;
         retro_spsc_write(&ad.ring, &v, sizeof(v));
      }
      head += put * channels;
      have  = (long)((head - tail) / channels);
      if (have > PERIOD)
         have = PERIOD;
      for (i = 0; i < (size_t)have * channels; i++)
         input[i] = sent[(tail + i) % (sizeof(sent) / sizeof(*sent))];
      if ((tail * sizeof(float)) % 4096 + (size_t)have * frame > 4096)
         crossed++;
      tail += (size_t)have * channels;
      asio_convert_frames(type, input, have, PERIOD, channels, bufs, underran);
      underran = have < PERIOD;
      asio_deinterleave_to_buffers(&ad, k & 1, PERIOD);
      for (c = 0; c < channels; c++)
         CHECK(!memcmp(got[c][k & 1], want[c], PERIOD * bps));
      CHECK(retro_spsc_read_avail(&ad.ring) == (head - tail) * sizeof(float));
   }
   CHECK(crossed > 100 && ad.underruns > 100 && ad.consumed == 3000u * PERIOD);
   free(ad.scratch);
   retro_spsc_free(&ad.ring);
   return 0;
}

int main(void)
{
   ra_asio_t ad;
   void *span;
   size_t got;
   unsigned frame;

   memset(&ad, 0, sizeof(ad));
   CHECK(retro_spsc_init(&ad.ring, 4096));
   ad.ring_size = 3000;
   ad.channels  = 6;
   frame        = 6 * sizeof(float);

   got = ra_asio_write_begin(&ad, 1000, &span);
   CHECK(span && got == 1000 - 1000 % frame);
   CHECK(ad.latency_picks == 1);
   CHECK(retro_spsc_read_avail(&ad.ring) == 0);
   memset(span, 0, got);
   CHECK(ra_asio_write_end(&ad, got + 1) == (ssize_t)got);
   CHECK(retro_spsc_read_avail(&ad.ring) == got);

   /* Never past the size asked for, though the ring rounds up */
   got = ra_asio_write_begin(&ad, 100000, &span);
   CHECK(got && got + retro_spsc_read_avail(&ad.ring) <= 3000);
   CHECK(ra_asio_write_end(&ad, 0) == 0);

   /* A whole pass taken (set_pass_bytes) is room on top of the size */
   got = asio_ring_room(&ad);
   ad.ring_pass_room = 512;
   CHECK(asio_ring_room(&ad) == got + 512);
   ad.ring_pass_room = 0;

   retro_atomic_store_release_int(&ad.shutdown, 1);
   CHECK(ra_asio_write_begin(&ad, 100, &span) == 0 && !span);

   retro_spsc_free(&ad.ring);

   {
      static const unsigned layouts[] = { 2, 6, 8 };
      unsigned i, m;
      for (i = 0; i < 3; i++)
         for (m = 0; m < 2; m++)
            if (     periods(m != 0, layouts[i], ASIOSTInt32LSB)
                  || periods(m != 0, layouts[i], ASIOSTFloat32LSB))
               return 1;
   }
   puts("PASS: ASIO ring lend and read");
   return 0;
}
