/* The 3DS CSND and NDSP drivers against the latency contract.
 *
 * audio_driver.h: buffer_size() and write_avail() are in bytes of the
 * format write() takes - here int16 stereo - write_avail() never above
 * buffer_size(). The rate control steers write_avail() toward half of
 * buffer_size(); fast-forward bounds the resampler's input by
 * write_avail(), and the threaded pipeline sizes its passes from it,
 * all in bytes. The driver keeps its ring as 2048 frames across two
 * channel buffers; a report in frames is a quarter of the room.
 *
 * CSND's device is the system tick (ctr_mock.h): playing n samples moves
 * the driver's play position by n frames, and the room must grow by
 * n frames' bytes; a write of n bytes must take exactly n bytes of it.
 *
 * Both drivers keep a 2048-frame ring and take at most half of it a
 * call: NDSP's write copied the caller's whole length into its ring
 * with a single wrap, so a write longer than the ring ran past it -
 * ASan sees that - and CSND's overwrote its own unplayed audio. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include "../../../audio/audio_driver.h"
#include "ctr_mock.h"

extern audio_driver_t audio_ctr_csnd;
extern audio_driver_t audio_ctr_dsp;

#define FRAME_BYTES 4u      /* int16 stereo */
#define RING_FRAMES 2048u
#define HALF_RING   (RING_FRAMES / 2 * FRAME_BYTES)

static unsigned failures = 0;

#define CHECK(cond, msg, a, b) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: %s (%lu, %lu)\n", __FILE__, __LINE__, \
               msg, (unsigned long)(a), (unsigned long)(b)); \
         failures++; \
      } \
   } while (0)

static void play(unsigned samples)
{
   mock_tick += (u64)samples * MOCK_TICKS_PER_SAMPLE;
}

static int16_t big[2 * 8192];   /* 32 KiB: four rings' worth */

static void test_csnd(void)
{
   int16_t buf[2 * 512];
   unsigned rate = 0;
   size_t   size, before, after;
   ssize_t  wrote;
   void    *h;
   const audio_driver_t *drv = &audio_ctr_csnd;

   memset(buf, 0, sizeof(buf));

   h = drv->init(NULL, 48000, 64, &rate);
   if (!h)
   {
      printf("FAIL: csnd init\n");
      failures++;
      return;
   }
   CHECK(rate == 32730, "new_rate is CSND's output rate", rate, 32730);
   drv->set_nonblock_state(h, true);

   /* The capacity, in bytes of what write() takes. */
   size = drv->buffer_size(h);
   CHECK(size == RING_FRAMES * FRAME_BYTES,
         "buffer_size is the ring in bytes", size, RING_FRAMES * FRAME_BYTES);

   /* Half the ring plays out: that much room, in bytes. */
   play(RING_FRAMES / 2);
   before = drv->write_avail(h);
   CHECK(before == (RING_FRAMES / 2) * FRAME_BYTES,
         "write_avail is the played-out room in bytes",
         before, (RING_FRAMES / 2) * FRAME_BYTES);
   CHECK(before <= size, "write_avail within buffer_size", before, size);

   /* A write of 1024 bytes - 256 frames - takes 1024 bytes of room. */
   wrote = drv->write(h, buf, 1024);
   CHECK(wrote == 1024, "the write is taken whole", wrote, 1024);
   after = drv->write_avail(h);
   CHECK(before - after == 1024,
         "the room shrinks by the bytes written", before - after, 1024);

   /* 128 samples play: the room comes back by their bytes. */
   before = after;
   play(128);
   after  = drv->write_avail(h);
   CHECK(after - before == 128 * FRAME_BYTES,
         "the room grows by the bytes played", after - before,
         128 * FRAME_BYTES);
   CHECK(after <= size, "write_avail within buffer_size", after, size);
   CHECK(after % FRAME_BYTES == 0, "write_avail is whole frames",
         after % FRAME_BYTES, 0);

   /* Frames and bytes agree across a full write of the room. */
   before = drv->write_avail(h);
   wrote  = drv->write(h, buf, sizeof(buf));
   after  = drv->write_avail(h);
   CHECK(wrote == (ssize_t)sizeof(buf), "a second write is taken whole",
         wrote, sizeof(buf));
   CHECK(before - after == sizeof(buf),
         "the room shrinks by the bytes written", before - after,
         sizeof(buf));

   /* A write longer than the ring takes half the ring, no more. */
   wrote = drv->write(h, big, sizeof(big));
   CHECK(wrote == (ssize_t)HALF_RING, "a long write takes half the ring",
         wrote, HALF_RING);

   drv->free(h);
}

static void test_csnd_wrap(void)
{
   unsigned i, rate = 0;
   const audio_driver_t *drv = &audio_ctr_csnd;
   void *h = drv->init(NULL, 48000, 64, &rate);
   CHECK(h != NULL, "csnd wrap init", 0, 0);
   if (!h)
      return;
   drv->set_nonblock_state(h, true);
   play(RING_FRAMES / 2 - 1);
   for (i = 0; i < RING_FRAMES; i++)
      big[i] = (int16_t)(i - 1024);
   mock_flushes = 0;
   CHECK(drv->write(h, big, HALF_RING) == HALF_RING, "wrapped write", 0, 0);
   CHECK(mock_flushes == 4, "two flushed spans per channel", mock_flushes, 4);
   if (mock_flushes == 4)
      for (i = 0; i < 4; i++)
      {
         size_t n = i < 2 ? 1 : RING_FRAMES / 2 - 1;
         const int16_t *samples = (const int16_t*)mock_flush_addr[i];
         size_t k;
         CHECK(mock_flush_size[i] == n * 2, "flushed plane length", mock_flush_size[i], n * 2);
         if (mock_flush_size[i] == n * 2)
            for (k = 0; k < n; k++)
               CHECK(samples[k] == big[2 * (k + (i >= 2)) + (i & 1)],
                     "channel sample across wrap", i, k);
      }
   drv->free(h);
}

static void test_dsp(void)
{
   unsigned rate = 0, i;
   ssize_t  wrote;
   void    *h;
   const audio_driver_t *drv = &audio_ctr_dsp;

   for (i = 0; i < sizeof(big) / sizeof(big[0]); i++)
      big[i] = (int16_t)i;

   mock_sample_pos = 0;
   h = drv->init(NULL, 48000, 64, &rate);
   if (!h)
   {
      printf("FAIL: dsp init\n");
      failures++;
      return;
   }
   CHECK(rate == 32728, "new_rate is NDSP's output rate", rate, 32728);
   CHECK(drv->buffer_size(h) == RING_FRAMES * FRAME_BYTES,
         "buffer_size is the ring in bytes", drv->buffer_size(h),
         RING_FRAMES * FRAME_BYTES);

   /* Non-blocking, longer than the ring: half of it goes in, and the
    * copy stays inside the ring (ASan is the check on that). */
   drv->set_nonblock_state(h, true);
   wrote = drv->write(h, big, sizeof(big));
   CHECK(wrote == (ssize_t)HALF_RING, "a long write takes half the ring",
         wrote, HALF_RING);

   /* Again from a position where the half wraps the ring's end. */
   mock_sample_pos = 1900;
   wrote = drv->write(h, big, sizeof(big));
   CHECK(wrote == (ssize_t)HALF_RING, "a long write across the wrap takes half the ring",
         wrote, HALF_RING);

   /* Blocking: the write waits on the DSP's frame event for the channel
    * to play, and takes half the ring; nothing sleeps. */
   drv->set_nonblock_state(h, false);
   mock_sleeps = mock_event_waits = 0;
   wrote = drv->write(h, big, sizeof(big));
   CHECK(wrote == (ssize_t)HALF_RING, "a blocking long write takes half the ring",
         wrote, HALF_RING);
   CHECK(mock_sleeps == 0, "the blocking write never sleeps",
         mock_sleeps, 0);
   CHECK(mock_event_waits > 0, "it waits on the frame event",
         mock_event_waits, 1);

   /* A DSP that has stopped: the write gives up having written nothing,
    * one bounded wait at a time */
   mock_dsp_stopped = true;
   mock_event_waits = 0;
   wrote = drv->write(h, big, sizeof(big));
   CHECK(wrote == 0, "a write to a stopped DSP returns nothing", wrote, 0);
   CHECK(mock_event_waits == 1, "after one wait runs out",
         mock_event_waits, 1);
   mock_dsp_stopped = false;

   /* Whole frames only. */
   drv->set_nonblock_state(h, true);
   wrote = drv->write(h, big, 1023);
   CHECK(wrote % FRAME_BYTES == 0, "a write takes whole frames", wrote, 1020);

   /* A span lent out of the ring: inside it, whole frames, published
    * by write_end and not before, stopped short of the ring's end. */
   {
      void  *span = NULL;
      size_t got, room;
      mock_sample_pos = 1000;
      drv->set_nonblock_state(h, true);
      for (i = 0; i < 6; i++)
      {
         mock_sample_pos = (mock_sample_pos + RING_FRAMES / 2)
            & (RING_FRAMES - 1);
         room = drv->write_avail(h);
         got  = drv->write_begin(h, 1023, &span);
         if (!got)
            continue;
         CHECK(span != NULL && got % FRAME_BYTES == 0 && got <= 1023,
               "a lent span is whole frames", got, 1020);
         CHECK(drv->write_avail(h) == room, "nothing published yet",
               drv->write_avail(h), room);
         memset(span, 0x5a, got);
         CHECK(drv->write_end(h, got) == (ssize_t)got,
               "write_end publishes the span", got, got);
         CHECK(room - drv->write_avail(h) == got, "the room goes down by it",
               room - drv->write_avail(h), got);
      }
   }

   drv->free(h);
}

int main(void)
{
   test_csnd();
   test_csnd_wrap();
   test_dsp();

   if (failures)
   {
      printf("[fail] ctr_audio_test: %u check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] ctr_audio_test\n");
   return 0;
}
