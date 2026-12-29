/* The XAudio2 driver's lend (write_begin / write_end) in
 * audio/drivers/xaudio.c, the shipping driver on wine's XAudio2 or
 * Windows' own.
 *
 * The driver queues sixteen buffers cut from one allocation. A lend
 * hands out the free span at the head, up to the allocation's end, so
 * the frontend's resampler writes into the buffer XAudio2 plays rather
 * than into its own and then through write()'s copy. What this pins:
 *
 *   room             -> a lend is never more than write_avail reports,
 *                       nor past the allocation's end
 *   one stream       -> lends and writes mixed, each lend starts where
 *                       the last lend or write left off, wrapping only
 *                       at the end of the allocation
 *   no waiting       -> write_end publishes all it is given at once,
 *                       even filling the whole free room
 *   it plays         -> blocking on wait_writable, a second of audio
 *                       through lends plays at the pace a second of
 *                       written blocks does
 *   abandoned        -> write_end(0) publishes nothing */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "../../../audio/device_list.h"

#include "audio/audio_driver.h"
#include "configuration.h"
#include "audio/audio_upmix.h"

extern uint32_t test_layout;
extern int source_format_matches(unsigned mask, unsigned channels, unsigned frame_bytes);

extern audio_driver_t audio_xa;
extern void fail_nth_submit(unsigned n);
extern void set_manual_completion(int enabled);
extern void complete_slot(void *stream);
extern void raise_critical_error(void *stream);
extern size_t wait_across_completions(void *stream, size_t bytes);
extern bool notifications_time_out(void *stream, size_t bytes);
extern void expect_submitted_audio(const unsigned char *bytes, size_t size, size_t slot_size);
extern int submitted_audio_matches(void);
#if _WIN32_WINNT >= 0x0602
extern int last_open_used_default_endpoint(void);
#endif

static unsigned failures = 0;

static void check(bool cond, const char *what)
{
   printf("  [%s] %s\n", cond ? "pass" : "FAIL", what);
   if (!cond)
      failures++;
}

static double now_ms(void)
{
   LARGE_INTEGER f, c;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&c);
   return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

#define RATE  44100
#define BLOCK (441 * 2 * sizeof(int16_t)) /* 10 ms of stereo s16 */

/* A second of audio through blocking writes, or through lends where
 * the span reaches (the staged write where it stops at the end of the
 * allocation), after the queue is full; the ms it took, 0 if a block
 * did not go through */
static double play_second(audio_driver_t *d, void *xa, const uint8_t *block,
      bool lend)
{
   int    i;
   double t0 = 0;
   for (i = 0; i < 120; i++)
   {
      void  *region = NULL;
      size_t got    = 0;
      if (i == 20)
         t0 = now_ms();
      d->wait_writable(xa, BLOCK);
      if (lend && (got = d->write_begin(xa, BLOCK, &region)) == BLOCK)
      {
         memset(region, 0, got);
         if (d->write_end(xa, got) != (ssize_t)got)
            return 0;
         continue;
      }
      if (got)
         d->write_end(xa, 0);
      if (d->write(xa, block, BLOCK) != (ssize_t)BLOCK)
         return 0;
   }
   return now_ms() - t0;
}

static bool completion_releases_one_slot(audio_driver_t *d, void *xa, size_t total)
{
   void *base = NULL;
   size_t offset, slot = total / 16;
   if (d->write_begin(xa, total, &base) != total || !base)
      return false;
   memset(base, 0, total);
   if (d->write_end(xa, total) != (ssize_t)total)
      return false;
   for (offset = 0; offset < total; offset += slot)
   {
      void *region = base;
      if (d->write_avail(xa) || d->write_begin(xa, total, &region) || region)
         return false;
      complete_slot(xa);
      if (!offset)
      {
         /* One slot is free. A writer asking for two must time out
          * without consuming or lending the already available slot. */
         double start = now_ms();
         check(d->wait_writable(xa, 2 * slot) == 0,
               "a stalled wait for two slots returns zero");
         check(now_ms() - start >= 230,
               "the stalled writer waits for the 256 ms timeout");
         check(d->wait_writable(xa, slot) == slot,
               "the completed slot remains writable after timeout");
         check(notifications_time_out(xa, 2 * slot),
               "notifications without a completion preserve the original deadline");
      }
      if (d->write_avail(xa) != slot || d->write_begin(xa, total, &region) != slot
            || region != (uint8_t*)base + offset)
         return false;
      memset(region, 0, slot);
      if (d->write_end(xa, slot) != (ssize_t)slot)
         return false;
   }
   if (d->write_avail(xa))
      return false;
   if (wait_across_completions(xa, 2 * slot) != 2 * slot)
   {
      check(false, "a completion at the renewed timeout satisfies the writer");
      return false;
   }
   for (offset = 2 * slot; offset < total; offset += slot)
      complete_slot(xa);
   return d->write_avail(xa) == total;
}

int main(void)
{
   audio_driver_t *d = &audio_xa;
   unsigned new_rate = 0;
   void    *xa;
   uint8_t  block[BLOCK];
   uint8_t *base = NULL, *top = NULL, *next = NULL;
   size_t   total, lent_bytes = 0;
   bool     room_ok = true, stream_ok = true, end_ok = true;
   int      i;


   setvbuf(stdout, NULL, _IONBF, 0);
   memset(block, 0, sizeof(block));
   printf("init\n");
   if (!(xa = d->init(NULL, RATE, 33, &new_rate)))
   {
      puts(getenv("REQUIRE_XAUDIO") ? "FAIL: no XAudio2"
            : "SKIP: no XAudio2 device");
      return getenv("REQUIRE_XAUDIO") ? 1 : 0;
   }
   check(d->write_begin && d->write_end, "the driver lends");
   d->set_nonblock_state(xa, false);
   d->start(xa, false);
   total = d->buffer_size(xa);
   /* 33 ms requests 1455 frames, rounded up to 91 per voice buffer. */
   check(total == 16 * 91 * 2 * sizeof(int16_t), "all sixteen slots hold whole frames");
   check(d->write_avail(xa) == total,
         "the empty queue exposes its full reported capacity");
   if (!failures)
   {
      set_manual_completion(1);
      check(completion_releases_one_slot(d, xa, total),
            "each OnBufferEnd releases exactly the oldest slot through a full wrap");
      set_manual_completion(0);
   }
   check(d->write(xa, block, (size_t)PTRDIFF_MAX + 1) == -1
         && d->write_avail(xa) == total,
         "an unrepresentable write is rejected before accepting bytes");
   if (failures)
   {
      d->free(xa);
      return 1;
   }
   {
      void *region = NULL;
      size_t got = d->write_begin(xa, total, &region);
      check(region && got == total, "one lend covers the empty ring");
      if (region)
      {
         memset(region, 0, got);
         expect_submitted_audio(region, total, total / 16);
         check(d->write_end(xa, got) == (ssize_t)got,
               "commit all sixteen voice buffers at once");
         check(submitted_audio_matches(), "each voice buffer points directly into the lent ring");
      }
   }

   printf("lends and writes, one stream\n");
   /* the first lend finds the head at the allocation's start */
   for (i = 0; i < 400; i++)
   {
      void  *region = NULL;
      size_t avail, got, want = BLOCK * (1 + (size_t)(i % 7));

      d->wait_writable(xa, BLOCK);
      avail = d->write_avail(xa);
      if (i % 5 == 4)
      {
         /* a plain write moves the head the same way */
         size_t n = BLOCK < avail ? BLOCK : avail;
         if (d->write(xa, block, n) != (ssize_t)n)
            end_ok = false;
         if (next)
            next += n;
         continue;
      }
      got = d->write_begin(xa, want, &region);
      /* XAudio2's thread frees buffers at any time, so the room read
       * before the lend can be less than the lend found: the room is
       * read again after it. Only this thread takes room, so it can
       * only have grown since the lend measured it. */
      if (got > d->write_avail(xa))
         room_ok = false;
      if (!got)
         continue;
      if (!base)
      {
         base = (uint8_t*)region;
         top  = base + total;
      }
      if ((uint8_t*)region + got > top || (uint8_t*)region < base)
         room_ok = false;
      if (next && next >= top)
         next = base + (size_t)(next - top);
      if (next && (uint8_t*)region != next)
         stream_ok = false;
      memset(region, 0, got);
      /* publish a part or all of it */
      if (i % 3 == 0)
         got -= got / 2 & ~(size_t)3;
      if (d->write_end(xa, got) != (ssize_t)got)
         end_ok = false;
      next        = (uint8_t*)region + got;
      lent_bytes += got;
   }
   check(room_ok, "a lend is within the free room and the allocation");
   check(stream_ok, "each lend starts where the stream left off");
   check(end_ok, "write_end and write publish all they are given");

   printf("the whole free room at once\n");
   {
      void  *region = NULL;
      size_t got;
      double t;
      /* wait for most of the queue to drain */
      Sleep(200);
      got = d->write_begin(xa, total, &region);
      memset(region, 0, got);
      t   = now_ms();
      check(got > 0 && d->write_end(xa, got) == (ssize_t)got,
            "filling it publishes it all");
      check(now_ms() - t < 20, "without waiting");
   }

   printf("abandoned\n");
   {
      void  *region = NULL, *again = NULL;
      size_t got, avail;
      d->wait_writable(xa, BLOCK);
      avail = d->write_avail(xa);
      got   = d->write_begin(xa, BLOCK, &region);
      check(d->write_end(xa, 0) == 0, "write_end(0) publishes nothing");
      check(d->write_avail(xa) >= avail, "and takes no room");
      d->write_begin(xa, BLOCK, &again);
      check(!got || again == region, "the next lend is the same span");
      d->write_end(xa, 0);
   }

   printf("it plays\n");
   {
      double plain = play_second(d, xa, block, false);
      double lent  = play_second(d, xa, block, true);
      printf("  (1 s of audio: %.0f ms written, %.0f ms lent; %u bytes lent "
            "before)\n", plain, lent, (unsigned)lent_bytes);
      check(plain > 0 && lent > 0, "every block went through");
      /* the device's pace, whatever wine's is, as plain writes keep it */
      check(lent > plain * 0.85 && lent < plain * 1.15,
            "lent blocks play at the pace written ones do");
   }

   check(!d->lost(xa), "an engine that plays is not lost");
   raise_critical_error(xa);
   check(d->lost(xa), "a critical error is a lost device");

   d->free(xa);
   if (sizeof(size_t) == 4)
   {
      /* At 44.1 kHz stereo s16 this asks for a ring just over 2 GiB. */
      xa = d->init(NULL, RATE, 12200000, &new_rate);
      check(!xa, "ring capacity must fit the signed write result");
      if (xa)
         d->free(xa);
   }
   xa = d->init(NULL, RATE, 33, &new_rate);
   if (!xa)
      return 1;
   {
      uint8_t silence[16 * 91 * 2 * sizeof(int16_t)] = {0};
      size_t slot = sizeof(silence) / 16;
      void *start = NULL, *after = NULL;
      d->set_nonblock_state(xa, true);
      d->write_begin(xa, slot, &start);
      d->write_end(xa, 0);
      check(d->write(xa, silence, 4) == 4 && d->write_avail(xa) == total - 4,
            "a staged frame takes exactly one frame of room");
      check(d->write(xa, silence, 15 * slot - 4) == (ssize_t)(15 * slot - 4),
            "a nonblocking write fills the first fifteen slots");
      d->wait_writable(xa, BLOCK);
      check(d->write(xa, block, BLOCK) == (ssize_t)BLOCK,
            "a staged write crosses the end of the ring");
      d->wait_writable(xa, slot);
      d->write_begin(xa, slot, &after);
      check(start && after == (uint8_t*)start + (BLOCK - slot),
            "the next lend follows the partial slot after wrap");
      d->write_end(xa, 0);
   }
   d->free(xa);
   /* Close immediately, including when the endpoint watcher is still
    * starting and has no Windows message queue yet. */
   for (i = 0; i < 8; i++)
   {
      xa = d->init(NULL, RATE, 33, &new_rate);
      if (!xa)
         break;
      if (i & 1)
         check(d->write(xa, block, BLOCK) == (ssize_t)BLOCK,
               "queue audio immediately before close");
      d->free(xa);
   }
   check(i == 8, "eight streams reopen and close immediately");
   xa = d->init(NULL, RATE, 33, &new_rate);
   if (!xa)
      return 1;
   {
      size_t slot = d->buffer_size(xa) / 16;
      void *region = NULL;
      size_t got;
      if (slot < 4 || slot > sizeof(block) / 3)
         return 1;
      /* Small signed PCM values with a different sequence in each slot. */
      for (i = 0; i < 3 * slot; i++)
         block[i] = (i & 1) ? 0 : (uint8_t)(i / 2);
      expect_submitted_audio(block, 3 * slot, 0);
      got = d->write_begin(xa, slot, &region);
      check(region && got == slot, "lend one slot for a partial commit");
      if (region && got == slot)
      {
         memset(region, 0x55, got);
         memcpy(region, block, 4);
         check(d->write_end(xa, 4) == 4, "commit only the first frame");
      }
      else if (region)
         d->write_end(xa, 0);
      got = d->write_begin(xa, slot, &region);
      check(region && got == slot, "lend across the partially committed slot");
      if (region)
      {
         memset(region, 0x33, got);
         check(d->write_end(xa, 0) == 0, "cancel the filled span");
      }
      check(d->write_avail(xa) == total - 4, "only the committed frame occupies room");
      fail_nth_submit(1);
      check(d->write(xa, block, slot - 4) == -1, "first submit failure accepts no new bytes");
      check(d->write_avail(xa) == total - 4, "the previously staged frame survives failure");
      got = d->write_begin(xa, 2 * slot - 4, &region);
      if (region && got == 2 * slot - 4)
      {
         memcpy(region, block + 4, got);
         fail_nth_submit(2);
         check(d->write_end(xa, got) == (ssize_t)(slot - 4),
               "a failed lend reports just the newly submitted prefix");
         check(d->lend_tail_readable &&
               !memcmp((uint8_t*)region + slot - 4, block + slot, slot),
               "the rejected slot remains readable before retry");
      }
      else
      {
         check(false, "obtain the two-slot retry lend");
         if (region)
            d->write_end(xa, 0);
      }
      fail_nth_submit(2);
      check(d->write(xa, block + slot, 2 * slot) == (ssize_t)slot,
            "a staged write reports its prefix on a later submit failure");
      check(d->write(xa, block + 2 * slot, slot) == (ssize_t)slot, "retry the unsubmitted slot");
      check(submitted_audio_matches(), "successful submissions contain the exact retry stream");
   }
   d->free(xa);
   {
      struct audio_device_list *devices = d->device_list_new(NULL);
      if (devices && devices->size)
      {
#if _WIN32_WINNT >= 0x0602
         unsigned selected_rate = 0;
#endif
         xa = d->init(devices->entries[0].name, 32000, 33, &new_rate);
         check(xa != NULL, "open a named endpoint");
         if (xa)
         {
            size_t frames = (new_rate * 33 / 1000 + 15) / 16;
            printf("  (named endpoint: requested 32000 Hz, selected %u Hz)\n", new_rate);
            check(d->buffer_size(xa) == frames * 16 * 2 * sizeof(int16_t),
                  "ring capacity follows the selected endpoint rate");
            d->free(xa);
         }
#if _WIN32_WINNT >= 0x0602
         xa = d->init("0 - RetroArch test missing endpoint", 32000, 33, &selected_rate);
         check(xa && last_open_used_default_endpoint(),
               "a missing endpoint name requests the system default");
         if (xa)
            d->free(xa);
         xa = d->init("0", 32000, 33, &selected_rate);
         check(xa && !last_open_used_default_endpoint(),
               "a numeric index requests the enumerated endpoint");
         check(xa && selected_rate == new_rate,
               "index and name select the same sample rate");
         if (xa)
            d->free(xa);
#endif
      }
      else
         puts("  [skip] no named endpoint");
      if (devices)
         d->device_list_free(NULL, devices);
   }
   config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_FLOAT;
   xa = d->init(NULL, RATE, 33, &new_rate);
   check(xa && d->use_float(xa), "open a floating-point PCM stream");
   if (xa)
   {
      void *region = NULL;
      size_t capacity = d->buffer_size(xa);
      size_t got = d->write_begin(xa, capacity, &region);
      check(capacity == total / sizeof(int16_t) * sizeof(float),
            "float and int16 rings hold the same number of stereo frames");
      check(region && got == capacity, "lend the full float ring");
      if (region && got == capacity)
      {
         memset(region, 0, got);
         expect_submitted_audio(region, got, got / 16);
         check(d->write_end(xa, got) == (ssize_t)got && submitted_audio_matches(),
               "float PCM reaches all sixteen source buffers directly");
         check(d->wait_writable(xa, capacity / 2) >= capacity / 2,
               "playback releases the submitted float buffers");
      }
      else if (region)
         d->write_end(xa, 0);
      d->free(xa);
   }
   for (i = 0; i < 4; i++)
   {
      unsigned frame_bytes = 6 * (i & 1 ? sizeof(float) : sizeof(int16_t));
      size_t capacity = 16 * 91 * frame_bytes;
      void *region = NULL;
      test_layout = i < 2 ? AUDIO_LAYOUT_5POINT1 : AUDIO_LAYOUT_5POINT1_SURROUND;
      config_get_ptr()->uints.audio_format_negotiation = i & 1
            ? AUDIO_FORMAT_NEGOTIATION_FLOAT : AUDIO_FORMAT_NEGOTIATION_INT16;
      xa = d->init(NULL, RATE, 33, &new_rate);
      check(xa && source_format_matches(test_layout, 6, frame_bytes),
            "5.1 source voice preserves speaker positions and frame size");
      if (!xa)
         continue;
      check(d->buffer_size(xa) == capacity, "5.1 slots contain whole frames");
      if (d->write_begin(xa, capacity, &region) == capacity && region)
      {
         memset(region, 0, capacity);
         expect_submitted_audio(region, capacity, capacity / 16);
         check(d->write_end(xa, capacity) == (ssize_t)capacity && submitted_audio_matches(),
               "5.1 PCM reaches all sixteen source buffers directly");
      }
      else
      {
         if (region)
            d->write_end(xa, 0);
         check(false, "lend the full 5.1 ring");
      }
      d->free(xa);
   }
   printf("\n%s\n", failures ? "FAILURES" : "all passed");
   return failures ? 1 : 0;
}
