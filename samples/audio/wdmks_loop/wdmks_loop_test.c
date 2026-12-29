/* Regression test for the WaveRT loop in audio/drivers/wdmks.c.
 *
 * A WaveRT pin plays a mapped loop round and round; unlike a packet
 * pin it has no notion of running out. The frontend stops writing on
 * every pause, behind every menu the core is silent for, and on every
 * stall, and it does so on the understanding that a device with
 * nothing to play plays nothing. On this pin the loop kept playing
 * the last few milliseconds of audio over and over, at full level, for
 * as long as the pause lasted; and when writes resumed they landed
 * behind the hardware, to be played a whole loop late from then on.
 *
 * What this pins, with the driver's loop bookkeeping driven by hand:
 *
 *   played bytes are cleared     -> whatever the cursor passes is silence
 *                                   until it is written again
 *   audio runs out               -> the whole loop is silence, not a
 *                                   repeat of its tail
 *   writes resume after that     -> they land a little ahead of the
 *                                   hardware, not a loop behind it
 *   a full loop is not an overrun-> the cursor a frame behind the
 *                                   write cursor is left alone
 *   laps went by unobserved      -> the loop is cleared and resynced
 *   underruns                    -> one per gap in the audio: not the
 *                                   start, not every sample of a pause
 *   the margin                   -> the pin's reported FIFO plus half a
 *                                   millisecond where it reports one,
 *                                   two milliseconds where it does not
 *   packet submission            -> leaves the packet's event to the I/O
 *                                   manager: no ResetEvent before it, no
 *                                   SetEvent after an inline completion
 *
 * The same contract on both paths: the caller-driven one and the
 * refill thread's pump, called directly, and with and without a FIFO
 * report. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include <rthreads/retro_eventcount.h>
static bool test_wait_timeout(retro_eventcount_t *ec, int key, int64_t usec);
#define retro_eventcount_commit_wait_timeout test_wait_timeout

/* The modelled cases drive the hardware through fake_pos, and the
 * driver reads the time between two samples of it to tell a lap lost
 * to a stall: a host that holds this process for longer than a small
 * loop between two pumps would read as one. Those cases run on a clock
 * that moves only as the model waits; the refill thread runs on the
 * real one. */
#include <features/features_cpu.h>
#include <retro_timers.h>
retro_time_t test_time_usec(void);
#define cpu_features_get_time_usec test_time_usec
/* The spans the driver times on the perf counter, on the same clock:
 * the modelled one counts its marks in microseconds */
retro_perf_tick_t test_mark(void);
retro_perf_tick_t test_usec_to_mark(retro_time_t usec);
retro_time_t      test_mark_to_usec(retro_perf_tick_t span);
#undef  CPU_FEATURES_MARK
#undef  CPU_FEATURES_USEC_TO_MARK
#undef  CPU_FEATURES_MARK_TO_USEC
#define CPU_FEATURES_MARK()             test_mark()
#define CPU_FEATURES_USEC_TO_MARK(usec) test_usec_to_mark(usec)
#define CPU_FEATURES_MARK_TO_USEC(span) test_mark_to_usec(span)

/* A packet goes to a device that takes it at once. */
static unsigned ioctl_calls;
static bool report_position;
static DWORD position_error;
static DWORDLONG device_position[2]; /* PlayOffset, WriteOffset */
static LPOVERLAPPED rejected_submission;
static DWORD submission_error = ERROR_DEVICE_NOT_CONNECTED;
static bool reject_state_change;
static ULONG *observed_state;
static BOOL test_ioctl(HANDLE h, DWORD code, LPVOID in, DWORD in_size,
      LPVOID out, DWORD out_size, LPDWORD returned, LPOVERLAPPED ov)
{
   (void)h; (void)code; (void)in; (void)in_size;
   (void)out; (void)out_size; (void)returned; (void)ov;
   ioctl_calls++;
   if (observed_state && !ov && out && out_size == sizeof(ULONG))
      memcpy(observed_state, out, sizeof(ULONG));
   if (reject_state_change && !ov && out_size == sizeof(ULONG))
   {
      SetLastError(ERROR_BUSY);
      return FALSE;
   }
   if (ov && ov == rejected_submission)
   {
      SetLastError(submission_error);
      return FALSE;
   }
   if (position_error && out && out_size == sizeof(device_position) && !ov)
   {
      SetLastError(position_error);
      return FALSE;
   }
   if (report_position && out && out_size == sizeof(device_position) && returned && !ov)
   {
      memcpy(out, device_position, out_size);
      *returned = out_size;
   }
   return TRUE;
}
#define DeviceIoControl test_ioctl
/* And a packet the device holds is one it has not finished. */
static DWORD packet_result = ERROR_IO_INCOMPLETE;
static LPOVERLAPPED completed_packet;
static unsigned completion_polls;
static BOOL test_overlapped(HANDLE h, LPOVERLAPPED ov, LPDWORD moved, BOOL wait)
{
   (void)h; (void)ov; (void)moved; (void)wait;
   if (ov == completed_packet && completion_polls++ > 0)
      return TRUE;
   SetLastError(packet_result);
   return FALSE;
}
#define GetOverlappedResult test_overlapped
/* Calls on a packet's event, which only the I/O manager moves */
static HANDLE   packet_event;
static unsigned packet_event_calls;
static BOOL test_reset_event(HANDLE h)
{
   if (h == packet_event)
      packet_event_calls++;
   return ResetEvent(h);
}
static BOOL test_set_event(HANDLE h)
{
   if (h == packet_event)
      packet_event_calls++;
   return SetEvent(h);
}
#define ResetEvent test_reset_event
#define SetEvent   test_set_event

/* The driver whole, as wdmks_abi_check.c includes it. */
#include "audio/drivers/wdmks.c"
#undef ResetEvent
#undef SetEvent
#undef retro_eventcount_commit_wait_timeout
#undef cpu_features_get_time_usec

static bool         real_clock;
static retro_time_t model_usec = 1000000;

retro_time_t test_time_usec(void)
{
   return real_clock ? cpu_features_get_time_usec() : model_usec;
}

retro_perf_tick_t test_mark(void)
{
   return real_clock ? cpu_features_get_perf_counter()
      : (retro_perf_tick_t)model_usec;
}

retro_perf_tick_t test_usec_to_mark(retro_time_t usec)
{
   return real_clock ? cpu_features_perf_from_usec(usec)
      : (retro_perf_tick_t)usec;
}

retro_time_t test_mark_to_usec(retro_perf_tick_t span)
{
   return real_clock ? cpu_features_perf_to_usec(span) : (retro_time_t)span;
}

/* The counter's rate, measured as the runloop measures it once a frame */
static void perf_rate_measure(void)
{
   int i;
   cpu_features_perf_from_usec(1);
   for (i = 0; i < 3; i++)
   {
      cpu_features_perf_calibrate(cpu_features_get_time_usec());
      retro_sleep_us(2000);
   }
}

/* What the driver reaches for in RetroArch. */
void RARCH_LOG(const char *f, ...)  { (void)f; }
void RARCH_WARN(const char *f, ...) { (void)f; }
void RARCH_ERR(const char *f, ...)  { (void)f; }
void RARCH_DBG(const char *f, ...)  { (void)f; }
uint32_t audio_driver_requested_layout(void) { return AUDIO_LAYOUT_STEREO; }
void audio_driver_set_device_latency(size_t frames) { (void)frames; }
settings_t *config_get_ptr(void)
{
   static settings_t settings;
   return &settings;
}

static unsigned failures = 0;

static void check(bool cond, const char *what)
{
   printf("  [%s] %s\n", cond ? "pass" : "FAIL", what);
   if (!cond)
      failures++;
}

#define RATE      48000
#define FRAME     4                      /* stereo s16 */
/* 200 ms: long enough that a descheduled test process does not trip
 * the driver's lost-lap watchdog between two of its own samples. */
#define LOOP_FRAMES (RATE / 5)
#define LOOP_BYTES  (LOOP_FRAMES * FRAME)

static ULONG fake_pos;

/* The hardware moves: the register goes forward by n bytes, wrapping
 * where the loop wraps. */
static void hw_play(size_t n)
{
   fake_pos = (ULONG)((fake_pos + n) % LOOP_BYTES);
}

/* What the pin reports as its FIFO for the run, in frames; 0 for a
 * pin that reports none. */
static unsigned fifo_frames;

static void loop_setup(wdmks_t *w)
{
   memset(w, 0, sizeof(*w));
   w->stream.handle = (HANDLE)(uintptr_t)1;  /* not INVALID, never used */
   w->stream.looped = true;
   w->frame_bytes   = FRAME;
   w->rate          = RATE;
   w->running       = true;
   w->nonblock      = true;               /* no waits on a fake pin */
   w->clk_ppm       = AUDIO_CLOCK_PPM_NONE;
   w->rt_buf        = (unsigned char*)malloc(LOOP_BYTES);
   w->rt_size       = LOOP_BYTES;
   w->rt_ahead      = LOOP_BYTES;    /* held ahead: the whole loop, as before */
   wdmks_rt_set_limits(w, fifo_frames * FRAME);
   w->rt_pos        = &fake_pos;
   fake_pos         = 0;
   /* As wdmks_rt_get_buffer leaves it. */
   memset(w->rt_buf, 0, w->rt_size);
   w->rt_write         = 0;
   w->rt_played        = 0;
   w->rt_played_bytes  = 0;
   w->rt_written_bytes = 0;
   w->rt_have_last     = false;
   w->rt_origin        = true;
   w->rt_fed           = false;
   retro_atomic_size_init(&w->rt_underruns, 0);
   w->rt_ring_size     = w->rt_ahead * 2;
   retro_spsc_init(&w->rt_ring, w->rt_ring_size);
   retro_eventcount_init(&w->rt_park);
   retro_atomic_int_init(&w->rt_run, 0);
   retro_atomic_64_init(&w->rt_frames_pub, 0);
   retro_atomic_int_init(&w->clk_ppm_pub, AUDIO_CLOCK_PPM_NONE);
}

static void loop_teardown(wdmks_t *w)
{
   retro_eventcount_free(&w->rt_park);
   retro_spsc_free(&w->rt_ring);
   free(w->rt_buf);
}

static wdmks_t *wait_model;
static int64_t wait_elapsed;

static bool test_wait_timeout(retro_eventcount_t *ec, int key, int64_t usec)
{
   model_usec += usec;
   if (wait_model)
   {
      unsigned char drained[RATE / 200 * FRAME];
      retro_eventcount_cancel_wait(ec);
      wait_elapsed += usec;
      /* A healthy 64 ms pin cannot free room before its notification. */
      if (wait_elapsed >= 64000)
      {
         retro_spsc_read(&wait_model->rt_ring, drained, sizeof(drained));
         return true;
      }
      return false;
   }
   return retro_eventcount_commit_wait_timeout(ec, key, usec);
}

static void run_fragment_wait(void)
{
   wdmks_t w;
   unsigned char tone[RATE / 200 * FRAME];
   unsigned mode;
   printf("-- 5 ms write waiting on a 64 ms fragment --\n");
   memset(tone, 0, sizeof(tone));
   for (mode = 0; mode < 2; mode++)
   {
      loop_setup(&w);
      w.rt_ahead = RATE * 64 / 1000 * FRAME;
      wdmks_rt_set_limits(&w, fifo_frames * FRAME);
      w.rt_thread = (sthread_t*)(uintptr_t)1;
      w.nonblock = false;
      while (wdmks_rt_ring_room(&w))
      {
         size_t n = wdmks_rt_ring_room(&w);
         if (n > sizeof(tone))
            n = sizeof(tone);
         retro_spsc_write(&w.rt_ring, tone, n);
      }
      check(wdmks_set_pass_bytes(&w, FRAME) == FRAME
            && wdmks_rt_ring_room(&w) == FRAME && !wdmks_write_avail(&w),
            "reserved frame is writable but excluded from rate-control room");
      wdmks_set_pass_bytes(&w, 0);
      retro_atomic_store_release_int(&w.rt_run, 1);
      wait_model = &w;
      wait_elapsed = 0;
      retro_spsc_skip(&w.rt_ring, FRAME);
      check(wdmks_write(&w, tone, FRAME + 1) == FRAME
            && !wait_elapsed && !wdmks_rt_ring_room(&w),
            "filling the last frame never parks for a trailing byte");
      if (mode == 0)
         check(wdmks_wait_writable(&w, sizeof(tone)) >= sizeof(tone),
               "writable wait survives a normal fragment");
      else
         check(wdmks_write(&w, tone, sizeof(tone)) == sizeof(tone),
               "blocking write survives a normal fragment");
      wait_model = NULL;
      w.rt_thread = NULL;
      loop_teardown(&w);
   }
}

/* A byte pattern no silence matches: every byte non-zero. */
static void fill_tone(unsigned char *buf, size_t n, unsigned char seed)
{
   size_t i;
   for (i = 0; i < n; i++)
      buf[i] = (unsigned char)(seed + (i & 0x3f) + 1);
}

static bool region_is_silent(const wdmks_t *w, size_t from, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (w->rt_buf[(from + i) % w->rt_size])
         return false;
   return true;
}

static bool region_matches(const wdmks_t *w, size_t from,
      const unsigned char *src, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (w->rt_buf[(from + i) % w->rt_size] != src[i])
         return false;
   return true;
}

/* Where the first byte of a pattern sits in the loop, or the size if
 * it is nowhere. */
static size_t find_in_loop(const wdmks_t *w, const unsigned char *src,
      size_t n)
{
   size_t at;
   for (at = 0; at < w->rt_size; at++)
      if (region_matches(w, at, src, n))
         return at;
   return w->rt_size;
}

/* One write into the loop by whichever path is under test. Returns
 * what was placed. */
typedef size_t (*put_fn)(wdmks_t *w, const unsigned char *src, size_t n);

static size_t put_direct(wdmks_t *w, const unsigned char *src, size_t n)
{
   ssize_t r = wdmks_rt_write(w, src, n);
   return r < 0 ? 0 : (size_t)r;
}

/* The thread's path: the frontend ring, then one pump pass moves it
 * into the loop against the register. What the loop cannot take
 * would sit in the ring for a later pass, which is the thread's
 * normal life but not this test's: each step wants the loop as the
 * only place the audio is, so a pass settles the model first and the
 * write is cut to what the loop has room for. */
static size_t put_pump(wdmks_t *w, const unsigned char *src, size_t n)
{
   size_t room;
   wdmks_rt_pump_once(w);
   room = wdmks_rt_room(w);
   if (room > wdmks_rt_ring_room(w))
      room = wdmks_rt_ring_room(w);
   if (n > room)
      n = room;
   retro_spsc_write(&w->rt_ring, src, n);
   return wdmks_rt_pump_once(w);
}

/* A sample of the register on the path under test: the caller-driven
 * path samples on every room query, the thread on every pass. */
static void sample(wdmks_t *w, bool pump)
{
   if (pump)
      wdmks_rt_pump_once(w);
   else
      wdmks_rt_free(w);
}

static void run_contract(const char *name, put_fn put, bool pump)
{
   wdmks_t       w;
   unsigned char tone[LOOP_BYTES];
   unsigned char block[RATE / 250 * FRAME];   /* 4 ms */
   size_t        placed, margin, at, seen;

   printf("%s\n", name);
   loop_setup(&w);
   margin = w.rt_margin;
   check(margin % FRAME == 0 && margin >= FRAME && margin < LOOP_BYTES / 4 + 1,
         "the resync margin is whole frames, a frame or more, under a quarter loop");
   check(margin == (fifo_frames ? fifo_frames + RATE / 2000 : RATE * 2 / 1000) * FRAME,
         fifo_frames ? "sized from the reported FIFO plus half a millisecond"
                     : "two milliseconds where the pin reports no FIFO");

   /* The hardware has started and moved a little by the time the
    * first audio arrives. Fill the loop: the audio lands a margin
    * ahead of the hardware - not, as it used to, behind a cursor the
    * model took for full - and the write keeps a frame back, so this
    * is the loop less both. */
   hw_play(RATE / 125 * FRAME);                /* 8 ms */
   fill_tone(tone, sizeof(tone), 0x10);
   placed = put(&w, tone, sizeof(tone));
   at     = (fake_pos + margin) % LOOP_BYTES;
   check(placed == LOOP_BYTES - FRAME - margin,
         "the first write fills the loop from a margin ahead of the hardware");
   check(region_matches(&w, at, tone, placed), "and the audio is in it");
   check(region_is_silent(&w, fake_pos, margin), "behind that margin of silence");
   check(wdmks_underruns(&w) == 0, "and a start is not an underrun");

   /* Half a loop plays. What was played is silence now; what was not
    * is untouched. */
   hw_play(LOOP_BYTES / 2);
   sample(&w, pump);
   check(region_is_silent(&w, fake_pos + LOOP_BYTES / 2, LOOP_BYTES / 2),
         "half a loop played: the bytes behind the cursor are silence");
   check(region_matches(&w, fake_pos, tone + LOOP_BYTES / 2 - margin,
            placed + margin - LOOP_BYTES / 2),
         "and the bytes ahead of it are still the audio");
   check(w.rt_write == (at + placed) % LOOP_BYTES,
         "the write cursor was not moved: nothing overran");
   check(wdmks_rt_room(&w) == LOOP_BYTES / 2,
         "and half a loop is free again");

   /* Nothing more is written - a pause. The hardware plays out the
    * rest, wraps, and goes on for a quarter loop more. */
   hw_play(LOOP_BYTES / 2 + LOOP_BYTES / 4);
   sample(&w, pump);
   check(region_is_silent(&w, 0, LOOP_BYTES),
         "the audio ran out: the whole loop is silence, not its tail again");
   check(wdmks_underruns(&w) == 1, "and that is one underrun");
   hw_play(LOOP_BYTES / 2);
   sample(&w, pump);
   check(wdmks_underruns(&w) == 1,
         "the pause goes on: still one, not one per sample");

   /* Audio resumes. It has to land just ahead of where the hardware
    * is now, not where the write cursor was left - a loop behind. */
   fill_tone(block, sizeof(block), 0x40);
   placed = put(&w, block, sizeof(block));
   check(placed == sizeof(block), "the first write after the gap goes in");
   at = find_in_loop(&w, block, sizeof(block));
   check(at < LOOP_BYTES, "and is somewhere in the loop");
   check(at == (fake_pos + margin) % LOOP_BYTES,
         "a margin ahead of the hardware, not a loop behind it");
   check(region_is_silent(&w, fake_pos, margin),
         "with silence between the hardware and it");
   check(w.rt_written_bytes == w.rt_played_bytes + margin + placed,
         "and the count taken up with the cursor");

   /* From there it plays normally: the block plays, the bytes behind
    * the cursor go silent, and a further write follows on. */
   hw_play(margin + sizeof(block));
   sample(&w, pump);
   check(region_is_silent(&w, at, sizeof(block)),
         "the block is silence once played");
   seen = w.rt_write;
   placed = put(&w, block, sizeof(block));
   check(placed == sizeof(block) && find_in_loop(&w, block, sizeof(block)) == seen,
         "the next write follows on at the cursor: no resync while it keeps up");

   /* A loop that is completely full is not an overrun: the hardware a
    * frame behind the write cursor is exactly what full looks like. */
   memset(tone, 0x55, sizeof(tone));
   placed = put(&w, tone, sizeof(tone));
   check(wdmks_rt_free(&w) == 0, "the loop is full");
   seen = w.rt_write;
   hw_play(FRAME * 8);
   sample(&w, pump);
   check(w.rt_write == seen, "a full loop with the hardware a frame behind is left alone");
   check(!region_is_silent(&w, fake_pos, FRAME * 8),
         "and the audio ahead of the cursor is still there");

   /* The lost-lap watchdog: the register could not be watched round.
    * What played meanwhile was never seen, so the loop is cleared and
    * the cursor resynced. */
   w.rt_last_mark -= (retro_perf_tick_t)LOOP_FRAMES * 1000000 / RATE * 2;
   hw_play(LOOP_BYTES / 3);
   sample(&w, pump);
   check(region_is_silent(&w, 0, LOOP_BYTES),
         "laps lost to a stall: the loop is silence");
   check(w.rt_write == (size_t)((fake_pos + margin) % LOOP_BYTES),
         "and the write cursor resynced ahead of the hardware");
   check(wdmks_underruns(&w) == 2, "counted as the second underrun");

   /* A stop and a start: the pin goes through ACQUIRE and the
    * hardware is back at the top of the loop, wherever the model had
    * got to. What the loop held was for the old cursor. */
   fill_tone(tone, sizeof(tone), 0x20);
   put(&w, tone, LOOP_BYTES / 4);
   wdmks_rt_prepare_start(&w);
   fake_pos    = 0;
   sample(&w, pump);
   check(region_is_silent(&w, 0, LOOP_BYTES),
         "after a start the loop is silence");
   check(w.rt_write == margin && wdmks_rt_room(&w) == LOOP_BYTES - FRAME - margin,
         "and the model starts over a margin ahead of the top");
   check(wdmks_underruns(&w) == 2, "without counting the start as an underrun");

   loop_teardown(&w);
}

/* The ranges a pin reports each bind their own bounds: a pin offering
 * 44100-48000 stereo and 44100-192000 8-channel PCM, and 48000 stereo
 * float, has not offered 192000 stereo PCM, nor float at 44100. */
static void run_ranges(void)
{
   wdmks_pin_t    pin;
   wdmks_format_t f;
   ra_ksmultiple_item_t   *item;
   ra_ksdatarange_audio_t *r;
   unsigned i;

   printf("pin ranges, kept apart\n");
   memset(&pin, 0, sizeof(pin));
   pin.range_count = 3;
   pin.ranges[0].max_channels = 2;  pin.ranges[0].min_bits = 16;
   pin.ranges[0].max_bits = 16;     pin.ranges[0].min_rate = 44100;
   pin.ranges[0].max_rate = 48000;
   pin.ranges[1].max_channels = 8;  pin.ranges[1].min_bits = 16;
   pin.ranges[1].max_bits = 24;     pin.ranges[1].min_rate = 44100;
   pin.ranges[1].max_rate = 192000;
   pin.ranges[2].max_channels = 2;  pin.ranges[2].min_bits = 32;
   pin.ranges[2].max_bits = 32;     pin.ranges[2].min_rate = 48000;
   pin.ranges[2].max_rate = 48000;  pin.ranges[2].is_float = true;

   memset(&f, 0, sizeof(f));
   f.rate = 48000; f.channels = 2; f.bits = 16;
   check(wdmks_format_in_pin(&pin, &f), "48000 stereo 16-bit: the first range");
   f.rate = 192000; f.channels = 8; f.bits = 24;
   check(wdmks_format_in_pin(&pin, &f), "192000 8-channel 24-bit: the second");
   f.rate = 192000; f.channels = 2; f.bits = 16;
   check(wdmks_format_in_pin(&pin, &f), "192000 stereo 16-bit: also the second");
   f.rate = 96000; f.channels = 2; f.bits = 32;
   check(!wdmks_format_in_pin(&pin, &f), "96000 stereo 32-bit integer: no range holds it");
   f.rate = 48000; f.channels = 2; f.bits = 32; f.is_float = true;
   check(wdmks_format_in_pin(&pin, &f), "48000 stereo float: the third");
   f.rate = 44100;
   check(!wdmks_format_in_pin(&pin, &f), "44100 float: not offered, though 44100 and float each are");
   f.rate = 48000; f.channels = 8; f.bits = 32;
   check(!wdmks_format_in_pin(&pin, &f), "8-channel float: not offered");

   /* Past the cap, the rest fold into the last kept range of their
    * own type, never the other's. */
   item = (ra_ksmultiple_item_t*)calloc(1, sizeof(*item)
         + (WDMKS_MAX_RANGES + 2) * sizeof(*r));
   item->Count = WDMKS_MAX_RANGES + 2;
   item->Size  = (ULONG)(sizeof(*item) + item->Count * sizeof(*r));
   r = (ra_ksdatarange_audio_t*)(item + 1);
   for (i = 0; i < item->Count; i++)
   {
      r[i].DataRange.f.FormatSize  = sizeof(*r);
      r[i].DataRange.f.MajorFormat = ra_ks_dataformat_type_audio;
      r[i].DataRange.f.SubFormat   = (i == 1)
         ? ra_ks_dataformat_subtype_float : ra_ks_dataformat_subtype_pcm;
      r[i].MaximumChannels         = 2;
      r[i].MinimumBitsPerSample    = (i == 1) ? 32 : 16;
      r[i].MaximumBitsPerSample    = (i == 1) ? 32 : 16;
      r[i].MinimumSampleFrequency  = 8000 + i * 1000;
      r[i].MaximumSampleFrequency  = 8000 + i * 1000;
   }
   /* The last two are the ones past the cap: one PCM at 176400, and
    * one float at 22050. */
   r[WDMKS_MAX_RANGES].MinimumSampleFrequency     = 176400;
   r[WDMKS_MAX_RANGES].MaximumSampleFrequency     = 176400;
   r[WDMKS_MAX_RANGES + 1].DataRange.f.SubFormat  = ra_ks_dataformat_subtype_float;
   r[WDMKS_MAX_RANGES + 1].MinimumBitsPerSample   = 32;
   r[WDMKS_MAX_RANGES + 1].MaximumBitsPerSample   = 32;
   r[WDMKS_MAX_RANGES + 1].MinimumSampleFrequency = 22050;
   r[WDMKS_MAX_RANGES + 1].MaximumSampleFrequency = 22050;

   memset(&pin, 0, sizeof(pin));
   wdmks_pin_fold_ranges(item, &pin);
   free(item);
   check(pin.range_count == WDMKS_MAX_RANGES, "the cap holds");
   memset(&f, 0, sizeof(f));
   f.channels = 2; f.bits = 16; f.rate = 176400;
   check(wdmks_format_in_pin(&pin, &f), "a PCM range past the cap widened the last PCM range");
   f.rate = 8000; f.bits = 32; f.is_float = true;
   check(!wdmks_format_in_pin(&pin, &f), "and not the float one");
   f.rate = 22050;
   check(wdmks_format_in_pin(&pin, &f), "a float range past the cap widened the float range");
   f.rate = 176400;
   check(!wdmks_format_in_pin(&pin, &f), "and not with the PCM one's rate");
}

/* A 64-bit position register: a byte count past 2^32, on a loop that
 * is not a power of two, lands where the count says and not where its
 * low word alone would. */
static void run_wide_register(void)
{
   wdmks_t  w;
   ULONG    reg[2];
   uint64_t count;

   printf("64-bit position register\n");
   memset(&w, 0, sizeof(w));
   w.rt_size     = LOOP_BYTES;
   w.frame_bytes = FRAME;
   w.rate        = RATE;
   w.rt_pos      = reg;
   w.rt_pos_wide = true;

   count  = ((uint64_t)1 << 32) + 4 * LOOP_BYTES + 1000;
   reg[0] = (ULONG)count;
   reg[1] = (ULONG)(count >> 32);
   check(wdmks_rt_register_read(&w) == (ULONG)(count % LOOP_BYTES),
         "the position is the whole count modulo the loop");
   check(wdmks_rt_register_read(&w) != (ULONG)(reg[0] % LOOP_BYTES),
         "which is not where the low word alone would put it");
   reg[1] = 0;
   reg[0] = LOOP_BYTES - 1;
   check(wdmks_rt_register_read(&w) == LOOP_BYTES - 1, "in-range wide offset is preserved");
   w.rt_pos_wide = false;
   reg[0] = LOOP_BYTES;
   check(wdmks_rt_register_read(&w) == 0, "narrow register wraps at the loop boundary");
   reg[0]        = 1000;
   check(wdmks_rt_register_read(&w) == 1000, "a 32-bit register is read as it is");
}

/* The capture side's fold into the fifo: a stereo pin averaged to mono
 * in either width, a mono pin copied through, and never more than the
 * fifo takes. */
static void run_capture_fold(void)
{
   wdmks_mic_t m;
   int16_t     s16[8] = { 100, 300, -400, -200, 32767, 32767, -32768, 0 };
   float       f32[4] = { 0.5f, 0.25f, -1.0f, 1.0f };
   int16_t     out16[4];
   float       outf[2];
   size_t      took;

   printf("capture fold\n");
   memset(&m, 0, sizeof(m));
   capture_ring_init(&m.fifo, 1024);
   m.frame_bytes = 4;
   m.out_bytes   = 2;
   took = wdmks_mic_fold(&m, (const unsigned char*)s16, sizeof(s16));
   check(took == sizeof(s16), "stereo s16: every frame taken");
   check(m.fifo.used == 4 * sizeof(int16_t), "four mono samples out");
   capture_ring_read(&m.fifo, out16, sizeof(out16));
   check(out16[0] == 200 && out16[1] == -300 && out16[2] == 32767
         && out16[3] == -16384, "each the average of its pair, without wrapping");

   {
      int16_t stereo[2 * 131];
      int16_t mono[131];
      size_t i;
      for (i = 0; i < ARRAY_SIZE(mono); i++)
      {
         stereo[2 * i]     = (int16_t)i;
         stereo[2 * i + 1] = (int16_t)(i + 2);
      }
      took = wdmks_mic_fold(&m, (const unsigned char*)stereo, sizeof(stereo));
      check(took == sizeof(stereo) && m.fifo.used == sizeof(mono),
            "multi-batch capture includes the final short batch");
      if (m.fifo.used == sizeof(mono))
      {
         capture_ring_read(&m.fifo, mono, sizeof(mono));
         for (i = 0; i < ARRAY_SIZE(mono); i++)
            if (mono[i] != (int16_t)(i + 1))
               break;
         check(i == ARRAY_SIZE(mono), "converted batches preserve sample order");
      }
   }

   m.frame_bytes = 8;
   m.out_bytes   = 4;
   m.is_float    = true;
   took = wdmks_mic_fold(&m, (const unsigned char*)f32, sizeof(f32));
   check(took == sizeof(f32), "stereo float: every frame taken");
   capture_ring_read(&m.fifo, outf, sizeof(outf));
   check(outf[0] == 0.375f && outf[1] == 0.0f, "averaged as float");

   m.frame_bytes = 4;
   m.is_float    = true;
   took = wdmks_mic_fold(&m, (const unsigned char*)f32, sizeof(f32));
   check(took == sizeof(f32) && m.fifo.used == sizeof(f32),
         "mono float: copied through");
   capture_ring_read(&m.fifo, f32, sizeof(f32));

   /* A fifo with room for two samples takes two frames of the three. */
   free(m.fifo.buffer);
   capture_ring_init(&m.fifo, 2 * sizeof(float) + 1);
   took = wdmks_mic_fold(&m, (const unsigned char*)f32, 12);
   check(took == 8, "only what the fifo takes, in whole samples");
   capture_ring_read(&m.fifo, outf, sizeof(outf));
   took = wdmks_mic_fold(&m, (const unsigned char*)f32, sizeof(float) + 1);
   check(took == sizeof(float) && m.fifo.used == sizeof(float),
         "mono capture leaves a partial input sample unconsumed");
   free(m.fifo.buffer);
}

/* A packet goes out on both paths, completing inline, without the
 * driver touching its event */
static void run_packet_events(void)
{
   wdmks_t       w;
   wdmks_mic_t   m;
   unsigned char data[256];

   printf("packet events\n");
   memset(&w, 0, sizeof(w));
   memset(&m, 0, sizeof(m));
   packet_event       = CreateEvent(NULL, TRUE, FALSE, NULL);
   packet_event_calls = 0;
   w.packet_bytes                 = sizeof(data);
   w.packets[0].data              = data;
   w.packets[0].overlapped.hEvent = packet_event;
   check(wdmks_packet_submit(&w, &w.packets[0], sizeof(data))
         && !w.packets[0].pending, "render packet submitted, inline");
   m.packet_bytes                 = sizeof(data);
   m.packets[0].data              = data;
   m.packets[0].overlapped.hEvent = packet_event;
   check(wdmks_mic_packet_submit(&m, &m.packets[0])
         && m.packets[0].pending, "capture packet submitted, inline");
   check(!packet_event_calls, "no call on the packet's event");
   CloseHandle(packet_event);
   packet_event = NULL;
}

/* The WaveRT read model: what the hardware writes is read from behind
 * its position, wrapping with the loop; a lap unseen means what it held
 * is gone and the read cursor moves up to the hardware. */
static void run_capture_loop(void)
{
   wdmks_mic_t   m;
   unsigned char loop[LOOP_BYTES];
   unsigned char out[LOOP_BYTES];
   size_t        i;

   printf("capture loop\n");
   memset(&m, 0, sizeof(m));
   m.stream.looped = true;
   m.stream.handle = INVALID_HANDLE_VALUE;
   capture_ring_init(&m.fifo, 2 * LOOP_BYTES);
   m.frame_bytes = FRAME;
   m.out_bytes   = FRAME;     /* a stereo-wide mono pin, no fold */
   m.rate        = RATE;
   m.rt_buf      = loop;
   m.rt_size     = LOOP_BYTES;
   m.rt_pos      = &fake_pos;
   for (i = 0; i < LOOP_BYTES; i++)
      loop[i] = (unsigned char)(i * 7);

   fake_pos = 0;
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == 0,
         "the first sample places the cursor and delivers nothing");

   hw_play(1000);
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == 1000,
         "what the hardware wrote is delivered");
   capture_ring_read(&m.fifo, out, 1000);
   check(!memcmp(out, loop, 1000), "from the start of the loop");

   /* Round the wrap. */
   hw_play(LOOP_BYTES - 1000 + 500);
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == LOOP_BYTES - 500,
         "a delivery that wraps is whole");
   capture_ring_read(&m.fifo, out, LOOP_BYTES - 500);
   check(!memcmp(out, loop + 1000, LOOP_BYTES - 1000)
         && !memcmp(out + LOOP_BYTES - 1000, loop, 500),
         "and in order across the wrap");

   /* A lap went by unobserved: the read cursor comes up to the
    * hardware and nothing stale is delivered. */
   m.rt_last_mark -= m.rt_ring_marks;
   hw_play(LOOP_BYTES / 3);
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == 0
         && m.rt_read == fake_pos, "laps lost: the cursor moves up to the hardware");

   /* The hardware overruns: more written than the loop holds. */
   hw_play(LOOP_BYTES / 2);
   wdmks_mic_rt_drain(&m);
   capture_ring_read(&m.fifo, out, m.fifo.used);
   fake_pos = (ULONG)((fake_pos + LOOP_BYTES / 2) % LOOP_BYTES);
   wdmks_mic_rt_sample(&m);   /* observed, but not drained */
   hw_play(LOOP_BYTES / 2 + FRAME);
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == 0
         && m.rt_read == fake_pos, "an overrun drops what was overwritten");

   free(m.fifo.buffer);
   capture_ring_init(&m.fifo, 2 * FRAME);
   check(m.fifo.buffer != NULL, "small capture FIFO created");
   if (!m.fifo.buffer)
      return;
   m.rt_have_last = false;
   fake_pos = LOOP_BYTES - FRAME + 1;
   wdmks_mic_rt_drain(&m);
   hw_play(3 * FRAME);
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == 2 * FRAME,
         "partial drain from a mid-frame origin crosses the loop boundary");
   if (m.fifo.used == 2 * FRAME)
   {
      capture_ring_read(&m.fifo, out, 2 * FRAME);
      check(!memcmp(out, loop + LOOP_BYTES - FRAME, FRAME)
            && !memcmp(out + FRAME, loop, FRAME),
            "wrapped capture begins on a frame boundary");
   }
   check(wdmks_mic_rt_drain(&m) && m.fifo.used == FRAME,
         "remaining complete frame drains without hardware movement");
   if (m.fifo.used == FRAME)
   {
      capture_ring_read(&m.fifo, out, FRAME);
      check(!memcmp(out, loop + FRAME, FRAME), "remaining frame arrives in order");
   }
   free(m.fifo.buffer);
}

/* A pin whose only range is 32-bit PCM stereo, 44100-384000 - a
 * USB Audio Class 2 DAC as its class driver reports it: the integer
 * shapes are in the ranges, float is the last-resort proposal, and the
 * conversion into the pin's width is full scale. */
static void run_wide_pcm_pin(void)
{
   wdmks_pin_t    pin;
   wdmks_format_t f;
   float          in[6]  = { 0.0f, 0.5f, -0.5f, 1.0f, -1.0f, 2.0f };
   int32_t        out[6];
   wdmks_mic_t    m;
   int32_t        s32[2] = { 0x40000000, (int32_t)-0x40000000 };
   float          fo;

   printf("32-bit PCM pin\n");
   memset(&pin, 0, sizeof(pin));
   pin.range_count = 1;
   pin.ranges[0].max_channels = 2;
   pin.ranges[0].min_bits     = 32;
   pin.ranges[0].max_bits     = 32;
   pin.ranges[0].min_rate     = 44100;
   pin.ranges[0].max_rate     = 384000;

   memset(&f, 0, sizeof(f));
   f.rate = 48000; f.channels = 2;
   f.bits = 32; f.container_bits = 32; f.is_float = true;
   check(!wdmks_format_in_pin(&pin, &f), "float is not in the ranges");
   check(wdmks_pin_has_wide(&pin, 48000, 2), "but the pin is 32 bits wide, so it is proposed last");
   check(!wdmks_pin_has_wide(&pin, 32000, 2), "not at a rate outside the range");
   f.is_float = false;
   check(wdmks_format_in_pin(&pin, &f), "32-bit integer is in the ranges");
   f.bits = 24;
   check(!wdmks_format_in_pin(&pin, &f), "24 valid bits is not, on a 32/32 range");
   f.bits = 16; f.container_bits = 16;
   check(!wdmks_format_in_pin(&pin, &f), "nor 16");
   check(wdmks_shape_order[0].is_float && wdmks_shape_order[1].bits == 32
         && !wdmks_shape_order[1].is_float && wdmks_shape_order[2].bits == 24
         && wdmks_shape_order[3].container_bits == 16,
         "shapes: float, 32, 24-in-32, 16");

   convert_float_to_s32(out, in, 6, 32);
   check(out[0] == 0 && out[1] == 0x40000000 && out[2] == (int32_t)-0x40000000,
         "float to 32-bit: full scale");
   check(out[3] == 0x7FFFFFFF && out[4] == (int32_t)-0x7FFFFFFF - 1
         && out[5] == 0x7FFFFFFF, "and clamped at the ends");
   in[1] = 0.5f + 1.0f / 4096.0f;
   convert_float_to_s32(out, in, 6, 24);
   check(out[1] == 0x40080000 && (out[1] & 0xFF) == 0,
         "24 in 32: the low byte is clear");

   memset(&m, 0, sizeof(m));
   capture_ring_init(&m.fifo, 64);
   m.frame_bytes = 8;
   m.out_bytes   = 4;
   m.pin_s32     = true;
   m.is_float    = true;
   check(wdmks_mic_fold(&m, (const unsigned char*)s32, sizeof(s32)) == 8, "capture: a stereo 32-bit frame taken");
   capture_ring_read(&m.fifo, &fo, sizeof(fo));
   check(fo == 0.0f, "averaged as float");
   m.frame_bytes = 4;
   wdmks_mic_fold(&m, (const unsigned char*)s32, 4);
   capture_ring_read(&m.fifo, &fo, sizeof(fo));
   check(fo == 0.5f, "mono 32-bit: full scale float out");
   free(m.fifo.buffer);
}

/* ------------------------------------------------------------------ */
/* The refill thread itself, on the fake register: it passes once a   */
/* notification, runs time-critical where the setting asks for it,    */
/* and keeps its own account of how it woke.                          */
/* ------------------------------------------------------------------ */

static void run_refill_thread(bool priority, bool mmcss)
{
   wdmks_t      w;
   sthread_t   *t;
   retro_time_t loop_usec = (retro_time_t)LOOP_FRAMES * 1000000 / RATE;
   retro_time_t slice     = loop_usec / 4 < 500 ? 500 : loop_usec / 4;
   /* Eight slices: enough passes for a gap between two of them even
    * on a host that holds the process for a slice or two. */
   retro_time_t run_usec  = slice * 8;
   unsigned     expect    = 8;
   unsigned     waited;

   printf("-- refill thread, priority %s, Pro Audio class %s --\n",
         priority ? "on" : "off", mmcss ? "on" : "off");
   real_clock = true;
   perf_rate_measure();
   loop_setup(&w);
   w.thread_priority = priority;
   w.mmcss           = mmcss;
   w.rt_event        = CreateEvent(NULL, FALSE, FALSE, NULL);
   retro_atomic_store_release_int(&w.rt_run, 1);
   t = sthread_create(wdmks_rt_refill_thread, &w);
   check(t != NULL, "the refill thread starts");
   /* The window opens once the thread has set itself up: raising
    * itself, or loading the class library, takes as long as the host
    * lets it, which on a busy one is longer than the window. */
   for (waited = 0; waited < 10000; waited++)
   {
      int grant = retro_atomic_load_acquire_int(&w.rt_grant);
      if (     grant != AUDIO_THREAD_GRANT_NONE
            && (!priority || grant != AUDIO_THREAD_GRANT_NORMAL))
         break;
      retro_sleep_us(1000);
   }
   /* The device's notifications, a slice apart */
   for (waited = 0; waited < expect; waited++)
   {
      retro_sleep_us((unsigned)(run_usec / expect));
      SetEvent(w.rt_event);
   }
   retro_sleep_us((unsigned)slice);
   retro_atomic_store_release_int(&w.rt_run, 0);
   SetEvent(w.rt_event);
   sthread_join(t);
   CloseHandle(w.rt_event);
   w.rt_event = NULL;

   check(w.rt_sched && (strcmp(w.rt_sched, "normal priority") != 0) == priority,
         priority ? "it raised itself" : "it left its priority alone");
   if (priority)
      printf("  (ran under %s)\n", w.rt_sched);
   check(w.rt_passes >= expect / 4,
         "it passed at least a quarter as often as it was notified");
   check(w.rt_passes <= expect + 1,
         "and only when notified: no pass of its own");
   check(test_mark_to_usec(w.rt_gap_max) > 0
         && test_mark_to_usec(w.rt_gap_max) < 1000000,
         "the worst gap between passes is recorded");
   loop_teardown(&w);
   real_clock = false;
}

/* ------------------------------------------------------------------ */
/* Audio held ahead of the hardware is the latency setting; the loop  */
/* it sits in is larger.  A short setting on a large loop: the write  */
/* fills the margin and the setting's worth and no more, a pass late  */
/* by several settings' worth is an overrun on the held audio and not */
/* a lost lap - the loop is still there to follow the cursor round -  */
/* and the margin is the FIFO's, not a quarter of a tiny loop.        */
/* ------------------------------------------------------------------ */

static void run_held_ahead(void)
{
   wdmks_t       w;
   unsigned char tone[LOOP_BYTES];
   size_t        ahead = RATE / 125 * FRAME;    /* 8 ms on a 200 ms loop */
   size_t        margin, placed;

   printf("-- 8 ms held ahead on a 200 ms loop --\n");
   fifo_frames = 48;
   loop_setup(&w);
   w.rt_ahead = ahead;
   wdmks_rt_set_limits(&w, fifo_frames * FRAME);
   margin     = w.rt_margin;
   check(margin == (48 + RATE / 2000) * FRAME,
         "the margin is the FIFO's, not cut to a quarter of the audio held");
   /* The notification is what paces every wait: it is taken */
   check(wdmks_rt_register_event(&w) && w.rt_event != NULL,
         "the notification event is taken");

   hw_play(RATE / 125 * FRAME);
   fill_tone(tone, sizeof(tone), 0x20);
   placed = put_direct(&w, tone, sizeof(tone));
   check(placed == ahead,
         "a write fills the setting's worth beyond the margin and no more");
   check(wdmks_rt_room(&w) == 0, "and the loop then has no room");
   check(wdmks_buffer_size(&w) == ahead,
         "what the frontend is told it holds is what is held");

   /* Half of it plays: that much room again, and nothing lost */
   hw_play(ahead / 2);
   check(wdmks_rt_free(&w) == ahead / 2, "half played: half the room");
   check(wdmks_underruns(&w) == 0, "no underrun");

   /* The refill is late by three settings' worth: the hardware ran
    * past the held audio, which is an overrun - counted, resynced -
    * but the loop is far from a lap, so the position was followed
    * and the loop was not cleared whole. */
   fill_tone(w.rt_buf, LOOP_BYTES, 0x30);   /* whatever is in the loop */
   hw_play(ahead * 3);
   check(wdmks_rt_free(&w) > 0, "three settings late: room again");
   check(wdmks_underruns(&w) == 1, "counted as one underrun");
   check(w.rt_have_last, "and the position was followed, not lost");
   check(!region_is_silent(&w, (fake_pos + LOOP_BYTES / 2) % LOOP_BYTES, FRAME * 16),
         "the loop was not cleared whole");

   wdmks_rt_unregister_event(&w);
   loop_teardown(&w);
   fifo_frames = 0;

   /* A loop the driver made larger than two fragments: the notification
    * fires twice a loop, so half the loop is held ahead */
   loop_setup(&w);
   w.rt_ahead = ahead;
   wdmks_rt_set_limits(&w, fifo_frames * FRAME);
   wdmks_rt_ahead_for_loop(&w);
   check(w.rt_ahead == LOOP_BYTES / 2 - (LOOP_BYTES / 2) % FRAME,
         "a loop of more than two fragments holds half of it ahead");
   w.rt_ahead = LOOP_BYTES / 2;
   wdmks_rt_ahead_for_loop(&w);
   check(w.rt_ahead == LOOP_BYTES / 2, "a loop of two fragments is left as asked");
   w.rt_ahead = SIZE_MAX;
   wdmks_rt_ahead_for_loop(&w);
   check(w.rt_ahead == LOOP_BYTES - FRAME,
         "a smaller device loop caps the fragment before the software queue is sized");
   loop_teardown(&w);
}

/* ------------------------------------------------------------------ */
/* The production geometry, run.  For a latency setting, the loop and */
/* the ring are what wdmks_init makes, the position moves a fragment  */
/* per notification (the coarsest a driver reports it), the refill    */
/* runs once per notification as the thread does, and the consumer    */
/* writes chunks of half the buffer it is told, whenever the ring has */
/* room, as the pipeline does.  A pass is made late by a fragment and */
/* a half, once; the loop must heal from it and then never run dry.   */
/*                                                                    */
/* Three things this has caught, each a build that crackled:          */
/*   a loop four times the setting, notified twice a loop - a refill  */
/*   two settings apart;                                              */
/*   a ring of one fragment - supply exactly consumption, a deficit   */
/*   nothing repays, every fourth pass short for good;                */
/*   a margin cut to a quarter of a loop the size of the FIFO.        */
/* ------------------------------------------------------------------ */

static void run_geometry(unsigned latency_ms, unsigned fifo)
{
   wdmks_t       w;
   size_t        ahead, loop, chunk, fragment, margin;
   unsigned char tone[65536];
   unsigned      step, late_at = 200, first_under = 0;
   size_t        under_before = 0, under_late = 0, under_after = 0;
   char          what[96];

   if (!wdmks_rt_geometry(latency_ms, RATE, FRAME, &ahead, &loop))
   {
      check(false, "test playback geometry fits the pin byte limit");
      return;
   }
   snprintf(what, sizeof(what), "-- geometry: %u ms setting, %u-frame FIFO:"
         " loop %u bytes, %u held --", latency_ms, fifo,
         (unsigned)loop, (unsigned)ahead);
   printf("%s\n", what);

   fifo_frames = fifo;
   loop_setup(&w);
   free(w.rt_buf);
   w.rt_buf   = (unsigned char*)calloc(1, loop);
   w.rt_size  = loop;
   w.rt_ahead = ahead;
   wdmks_rt_set_limits(&w, fifo_frames * FRAME);
   retro_spsc_free(&w.rt_ring);
   w.rt_ring_size = wdmks_rt_ring_bytes(ahead);
   retro_spsc_init(&w.rt_ring, w.rt_ring_size);
   fake_pos = 0;

   margin   = w.rt_margin;
   fragment = ahead;
   chunk    = wdmks_buffer_size(&w) / 2;
   check(margin >= (size_t)fifo * FRAME,
         "the resync margin covers the FIFO the pin reported");
   check(wdmks_buffer_size(&w) == ahead,
         "the frontend is told the held amount");
   check(w.rt_ring_size > fragment,
         "the ring holds more than one fragment, so a deficit can be repaid");

   fill_tone(tone, sizeof(tone), 0x50);
   for (step = 0; step < 2000; step++)
   {
      size_t before = wdmks_underruns(&w);
      /* A notification: the hardware has gone half a loop - late,
       * once, by a fragment and a half. */
      fake_pos = (ULONG)((fake_pos + loop / 2) % loop);
      if (step == late_at)
         fake_pos = (ULONG)((fake_pos + fragment * 3 / 2) % loop);
      wdmks_rt_pump_once(&w);
      /* The consumer, woken by the pass: chunks while the ring has room */
      while (wdmks_rt_ring_room(&w) >= chunk)
         retro_spsc_write(&w.rt_ring, tone, chunk);
      if (wdmks_underruns(&w) != before)
      {
         if (step < late_at)        under_before++;
         else if (step <= late_at + 2) under_late++;
         else                       under_after++;
         if (!first_under)
            first_under = step + 1;
      }
   }
   check(under_before == 0, "the loop never runs dry while the passes are on time");
   check(under_late <= 2, "a pass a fragment and a half late costs at most one short pull");
   check(under_after == 0, "and the loop heals: no short pull after it, ever");
   if (under_before || under_after)
      printf("  (first short pull at pass %u; %u before the late pass, %u after)\n",
            first_under, (unsigned)under_before, (unsigned)under_after);

   loop_teardown(&w);
   fifo_frames = 0;
}

/* ------------------------------------------------------------------ */
/* The lend pair on a threaded looped pin: the span is the ring's own, */
/* what is published reaches the loop exactly as write() would put it, */
/* an integer pin's float is converted in place, and every path that   */
/* write() must handle itself refuses the lend.                        */
/* ------------------------------------------------------------------ */

static void run_lend(void)
{
   static unsigned char tone[4096];
   static float         flt[1024];
   static int32_t       want[1024];
   wdmks_t w;
   void   *region = NULL;
   size_t  got, before;

   printf("-- lend pair --\n");
   loop_setup(&w);
   w.rt_thread = (sthread_t*)(uintptr_t)1; /* present, never run */

   fill_tone(tone, sizeof(tone), 7);
   got = wdmks_write_begin(&w, sizeof(tone), &region);
   check(region && got == sizeof(tone) && got % FRAME == 0,
         "the ring lends a frame-aligned span of what was asked");
   memcpy(region, tone, got);
   check(wdmks_write_end(&w, got) == (ssize_t)got, "and publishes it");
   check(retro_spsc_read_avail(&w.rt_ring) == got, "into the ring");
   {
      unsigned calls = ioctl_calls;
      w.rt_pos = NULL;
      position_error = ERROR_BUSY;
      check(!wdmks_rt_pump_once(&w) && ioctl_calls == calls + 1
            && retro_spsc_read_avail(&w.rt_ring) == got,
            "a missed cursor query leaves the queued span for the next refill");
      position_error = 0;
      calls = ioctl_calls;
      report_position = true;
      check(wdmks_rt_pump_once(&w) == got && ioctl_calls == calls + 1,
            "one position ioctl supplies both clock and room for the refill");
      report_position = false;
      w.rt_pos = &fake_pos;
   }
   check(find_in_loop(&w, tone, got) < w.rt_size,
         "the pump moves it into the loop unchanged");

   wdmks_rt_prepare_start(&w);
   w.rt_barrier = true;
   fake_pos = (ULONG)(w.rt_size - w.rt_margin - FRAME);
   /* Leave two frames before the queue wraps, one before the device wraps. */
   got = retro_spsc_write_begin(&w.rt_ring, &region) - 2 * FRAME;
   retro_spsc_write_end(&w.rt_ring, got);
   retro_spsc_skip(&w.rt_ring, got);
   retro_spsc_write(&w.rt_ring, tone, 3 * FRAME);
   check(wdmks_rt_pump_once(&w) == 3 * FRAME && w.rt_write == 2 * FRAME
         && !memcmp(w.rt_buf + w.rt_size - FRAME, tone, FRAME)
         && !memcmp(w.rt_buf, tone + FRAME, 2 * FRAME)
         && !retro_spsc_read_avail(&w.rt_ring),
         "one refill preserves frame order across different queue and device wraps");

   before = retro_spsc_read_avail(&w.rt_ring);
   got    = wdmks_write_begin(&w, 64, &region);
   check(got == 64 && region, "a second lend");
   check(wdmks_write_end(&w, 0) == 0
         && retro_spsc_read_avail(&w.rt_ring) == before,
         "abandoned, it publishes nothing");

   /* An integer pin: float in the lent span, s32 in the ring. */
   {
      size_t i;
      for (i = 0; i < 1024; i++)
         flt[i] = (float)((int)(i % 200) - 100) / 128.0f;
      convert_float_to_s32(want, flt, 1024, 24);
      w.convert_to_s32 = true;
      w.stream.fmt.bits = 24;
      got = wdmks_write_begin(&w, sizeof(flt), &region);
      check(got == sizeof(flt), "an integer pin lends too");
      memcpy(region, flt, got);
      wdmks_write_end(&w, got);
      wdmks_rt_pump_once(&w);
      check(find_in_loop(&w, (const unsigned char*)want, sizeof(want))
            < w.rt_size, "converted in place to the pin's integers");
      retro_spsc_clear(&w.rt_ring);
      got = wdmks_write_begin(&w, 64, &region);
      check(got == 64, "threaded integer ring grants a short span");
      if (got == 64)
      {
         memcpy(region, flt, got);
         check(wdmks_write_end(&w, 128) == 64
               && retro_spsc_read_avail(&w.rt_ring) == 64
               && retro_spsc_read(&w.rt_ring, tone, 64) == 64
               && !memcmp(tone, want, 64),
               "threaded commit publishes only the granted integer samples");
      }
      /* Leave one sample before the physical wrap, splitting a
       * stereo frame across the two conversion destinations. */
      retro_spsc_clear(&w.rt_ring);
      got = retro_spsc_write_begin(&w.rt_ring, &region) - sizeof(float);
      retro_spsc_write_end(&w.rt_ring, got);
      retro_spsc_skip(&w.rt_ring, got);
      w.frame_bytes = 2 * sizeof(float);
      wdmks_rt_set_limits(&w, fifo_frames * FRAME);
      check(wdmks_write(&w, flt, sizeof(flt)) == sizeof(flt)
            && retro_spsc_read(&w.rt_ring, tone, sizeof(tone)) == sizeof(tone)
            && !memcmp(tone, want, sizeof(want)),
            "ordinary write converts across the refill ring wrap");
      w.frame_bytes = FRAME;
      wdmks_rt_set_limits(&w, fifo_frames * FRAME);
      w.convert_to_s32 = false;
   }

   w.ac3 = (rac3_encoder_t*)(uintptr_t)1;
   check(!wdmks_write_begin(&w, 64, &region) && !region,
         "the bit-stream path refuses");
   w.ac3 = NULL;
   w.stream.looped = false;
   {
      static unsigned char pkt[WDMKS_PACKETS][1024];
      size_t i;
      unsigned calls = ioctl_calls;
      for (i = 0; i < WDMKS_PACKETS; i++)
         w.packets[i].data = pkt[i];
      w.packet_bytes = sizeof(pkt[0]);
      w.next         = 0;
      got = wdmks_write_begin(&w, sizeof(pkt[0]) * 2 + 1, &region);
      check(region == (void*)pkt[0] && got == sizeof(pkt[0]),
            "a packet pin lends the next packet, at most its size");
      memset(region, 0x5a, got);
      check(wdmks_write_end(&w, got) == (ssize_t)got,
            "and sends it");
      check(ioctl_calls == calls + 1 && w.next == 1
            && w.packets[0].header.DataUsed == sizeof(pkt[0])
            && w.packets[0].header.Data == pkt[0],
            "to the device, the bytes that were written");
      got = wdmks_write_begin(&w, 64, &region);
      check(got == 64 && region == (void*)pkt[1], "the next packet follows");
      check(wdmks_write_end(&w, 0) == 0 && w.next == 1
            && ioctl_calls == calls + 1, "abandoned, nothing is sent");

      /* An integer pin: float in the packet, s32 as it goes */
      for (i = 0; i < 256; i++)
         flt[i] = (float)((int)(i % 200) - 100) / 128.0f;
      convert_float_to_s32(want, flt, 256, 24);
      w.convert_to_s32  = true;
      w.stream.fmt.bits = 24;
      got = wdmks_write_begin(&w, 256 * sizeof(float), &region);
      memcpy(region, flt, got);
      wdmks_write_end(&w, got);
      check(!memcmp(pkt[1], want, 256 * sizeof(int32_t)),
            "converted in place to the pin's integers");
      {
         size_t first = w.next;
         got = wdmks_write_begin(&w, 64, &region);
         check(got == 64, "short integer packet span granted");
         if (got == 64)
         {
            memcpy(region, flt, got);
            memset(pkt[first] + got, 0x55, sizeof(float));
            check(wdmks_write_end(&w, 128) == 64
                  && w.packets[first].header.DataUsed == 64
                  && !memcmp(pkt[first], want, 64)
                  && pkt[first][64] == 0x55,
                  "conversion and submission stop at the granted span");
         }
      }
      w.packet_bytes = 512;
      {
         size_t first = w.next;
         check(wdmks_write(&w, flt, 1024) == 1024
               && !memcmp(pkt[first], want, 512)
               && !memcmp(pkt[(first + 1) % WDMKS_PACKETS], want + 128, 512),
               "ordinary write converts directly into successive integer packets");
      }
      w.convert_to_s32 = false;

      w.packets[w.next].pending = true;
      check(!wdmks_write_begin(&w, 64, &region) && !region,
            "a packet the device still holds is not lent");
      w.packets[w.next].pending = false;
      {
         unsigned lent = w.next;
         unsigned held = (lent + 1) % WDMKS_PACKETS;
         calls = ioctl_calls;
         got = wdmks_write_begin(&w, 64, &region);
         check(got == 64 && region == pkt[lent], "packet lent before completion error");
         w.packets[held].pending = true;
         packet_result = ERROR_OPERATION_ABORTED;
         check(!wdmks_write_avail(&w) && !wdmks_alive(&w),
               "availability query detects a later packet failure during the lend");
         check(wdmks_write_end(&w, got) == -1 && !w.lend_packet_bytes
               && w.next == lent && ioctl_calls == calls,
               "failed stream releases the outstanding lend without submission");
         packet_result = ERROR_IO_INCOMPLETE;
         w.packets[held].pending = false;
      }
      retro_atomic_int_init(&w.dead, 0);
      for (i = 0; i < WDMKS_PACKETS; i++)
         w.packets[i].data = NULL;
   }
   w.stream.looped = true;
   retro_atomic_int_init(&w.dead, 1);
   check(!wdmks_write_begin(&w, 64, &region), "a dead pin refuses");
   retro_atomic_int_init(&w.dead, 0);

   /* Full: nothing to lend, and nothing left reserved. */
   while (wdmks_rt_ring_room(&w))
   {
      size_t n = wdmks_rt_ring_room(&w);
      if (n > sizeof(tone))
         n = sizeof(tone);
      retro_spsc_write(&w.rt_ring, tone, n);
   }
   check(!wdmks_write_begin(&w, 64, &region) && !region,
         "a full ring refuses");
   retro_spsc_skip(&w.rt_ring, FRAME - 1);
   check(!wdmks_write_begin(&w, FRAME, &region) && !region,
         "less than one frame of room cannot be lent");
   retro_spsc_skip(&w.rt_ring, 1);
   check(!wdmks_write_begin(&w, FRAME - 1, &region) && !region
         && wdmks_write_begin(&w, FRAME, &region) == FRAME,
         "a subframe request leaves the available frame for the next lend");
   wdmks_write_end(&w, 0);
   w.rt_thread = NULL;
   loop_teardown(&w);
}

/* ------------------------------------------------------------------ */
/* The lend pair on a looped pin with no refill thread: the loop       */
/* itself is lent at the write cursor, up to its wrap, and what is     */
/* published moves the cursor and the count exactly as the copy in     */
/* wdmks_rt_write() would. An integer pin keeps the copy.              */
/* ------------------------------------------------------------------ */

static void run_clock_fit_restart(void)
{
   wdmks_t w = {0};
   double ppm;
   w.rate = 48000;
   w.clk_freq = 1000;
   check(wdmks_start(&w, false), "clock fit stream starts");
   wdmks_clock_sample_qpc(&w, 1, 1000);
   wdmks_clock_sample_qpc(&w, 48049, 2000);
   wdmks_clock_sample_qpc(&w, 96097, 3000);
   check(wdmks_start(&w, false) && wdmks_device_clock_ppm(&w, &ppm)
         && ppm >= 999 && ppm <= 1001, "already-running start preserves the measured rate");
   check(wdmks_stop(&w) && wdmks_start(&w, false)
         && !wdmks_device_clock_ppm(&w, &ppm), "restart clears the previous rate estimate");
   wdmks_clock_sample_qpc(&w, 96098, 13000);
   wdmks_clock_sample_qpc(&w, 144098, 14000);
   wdmks_clock_sample_qpc(&w, 192098, 15000);
   check(wdmks_device_clock_ppm(&w, &ppm) && ppm == 0,
         "rate fit excludes the pause and measures the restarted stream");
   wdmks_clock_sample_qpc(&w, 192098, 15000);
   check(w.clk_n == 2 && wdmks_device_clock_ppm(&w, &ppm) && ppm == 0,
         "repeated presentation sample keeps its original weight");
   wdmks_clock_sample_qpc(&w, 150000, 16000);
   check(!wdmks_device_clock_ppm(&w, &ppm), "position reset invalidates the rate");
   wdmks_clock_sample_qpc(&w, 198048, 17000);
   wdmks_clock_sample_qpc(&w, 246096, 18000);
   check(wdmks_device_clock_ppm(&w, &ppm) && ppm >= 999 && ppm <= 1001,
         "rate recovers after a position reset");
   wdmks_clock_sample_qpc(&w, 0, 0);
   check(wdmks_device_clock_ppm(&w, &ppm), "missing timestamp preserves the rate");
   wdmks_clock_sample_qpc(&w, 0, 19000);
   check(!wdmks_device_clock_ppm(&w, &ppm), "timestamped frame zero clears the rate");
   wdmks_clock_sample_qpc(&w, 0, 29000);
   wdmks_clock_sample_qpc(&w, 1, 30000);
   wdmks_clock_sample_qpc(&w, 48001, 31000);
   wdmks_clock_sample_qpc(&w, 96001, 32000);
   check(wdmks_device_clock_ppm(&w, &ppm) && ppm == 0,
         "rate fit excludes time spent at frame zero");
}

static void run_packet_position(void)
{
   wdmks_t w = {0};
   unsigned calls;
   double ppm;
   w.frame_bytes = FRAME;
   check(wdmks_start(&w, false), "packet clock stream starts");
   report_position = true;
   device_position[0] = 19 * FRAME;
   check(wdmks_frames_consumed(&w) == 19, "packet clock reads the device count");
   report_position = false;
   check(wdmks_start(&w, false) && wdmks_frames_consumed(&w) == 19,
         "already-running packet stream retains its count on a missed query");
   report_position = true;
   device_position[0] += 3 * FRAME;
   check(wdmks_frames_consumed(&w) == 22, "packet clock recovers at the device count");
   report_position = false;
   check(wdmks_stop(&w) && wdmks_start(&w, false) && !wdmks_frames_consumed(&w),
         "restarted packet clock starts empty until the device reports a position");
   report_position = true;
   check(wdmks_frames_consumed(&w) == 22, "restarted packet clock acquires a position");
   w.clk_ppm = 37;
   position_error = ERROR_BUSY;
   check(wdmks_frames_consumed(&w) == 22 && wdmks_alive(&w),
         "temporary packet position error keeps playback available");
   check(wdmks_device_clock_ppm(&w, &ppm) && ppm == 37,
         "temporary position error retains the measured device rate");
   position_error = ERROR_DEVICE_NOT_CONNECTED;
   check(wdmks_frames_consumed(&w) == 22 && !wdmks_alive(&w),
         "packet position disconnect preserves the final frame count");
   ppm = 123;
   check(!wdmks_device_clock_ppm(&w, &ppm) && ppm == 123,
         "disconnected packet clock leaves the rate unavailable and the output untouched");
   calls = ioctl_calls;
   position_error = 0;
   check(wdmks_frames_consumed(&w) == 22 && !wdmks_start(&w, false) && ioctl_calls == calls,
         "disconnected packet clock returns its count without another device request");
   report_position = false;
   device_position[0] = 0;
}

static void run_missed_lap_clock(bool presentation)
{
   wdmks_t w;
   double ppm;
   loop_setup(&w);
   w.rt_presentation = presentation;
   w.clk_freq = 1000;
   wdmks_rt_advance(&w, 0);
   wdmks_clock_sample_qpc(&w, 1, 1000);
   wdmks_clock_sample_qpc(&w, w.rate + 1, 2000);
   wdmks_clock_sample_qpc(&w, 2 * w.rate + 1, 3000);
   check(wdmks_device_clock_ppm(&w, &ppm) && ppm == 0, "clock measured before missed lap");
   w.rt_last_mark -= w.rt_ring_marks;
   wdmks_rt_advance(&w, 0);
   if (presentation)
      check(w.clk_have_anchor && wdmks_device_clock_ppm(&w, &ppm) && ppm == 0,
            "missed register lap preserves the presentation clock fit");
   else
      check(!w.clk_have_anchor && !wdmks_device_clock_ppm(&w, &ppm),
            "missed register lap invalidates the register clock fit");
   loop_teardown(&w);
}

static void run_presentation_gap(bool threaded)
{
   wdmks_t w;
   loop_setup(&w);
   report_position = true;
   device_position[0] = 0;
   device_position[1] = 999;
   wdmks_rt_probe_presentation(&w);
   check(w.rt_presentation, "timestamped frame zero selects the presentation clock");
   if (threaded)
      w.rt_thread = (sthread_t*)(uintptr_t)1;
   device_position[0] = 9000;
   device_position[1] = 1000;
   if (threaded)
      wdmks_rt_pump_once(&w);
   check(wdmks_frames_consumed(&w) == 9000, "presentation count uses the device origin");
   report_position = false;
   hw_play(FRAME);
   if (threaded)
      wdmks_rt_pump_once(&w);
   check(wdmks_frames_consumed(&w) == 9000,
         "missed presentation sample preserves the absolute frame count");
   report_position = true;
   device_position[0] = 0;
   device_position[1] = 0;
   if (threaded)
      wdmks_rt_pump_once(&w);
   check(wdmks_frames_consumed(&w) == 9000,
         "untimestamped presentation reply preserves the last frame count");
   device_position[0] = 9003;
   device_position[1] = 1010;
   if (threaded)
      wdmks_rt_pump_once(&w);
   check(wdmks_frames_consumed(&w) == 9003, "presentation count resumes at the device position");
   device_position[0] = device_position[1] = 0;
   report_position = false;
   w.rt_thread = NULL;
   if (threaded)
   {
      w.rt_clock_probed = true;
      w.rt_event = CreateEvent(NULL, FALSE, FALSE, NULL);
      check(w.rt_event != NULL, "restart notification event created");
      if (w.rt_event)
      {
         /* The simulated pump has published its final count. Give stop
          * a joinable refill thread with rt_run already clear. */
         w.rt_thread = sthread_create(wdmks_rt_refill_thread, &w);
         check(w.rt_thread && wdmks_stop(&w) && wdmks_frames_consumed(&w) == 9003,
               "stopped presentation stream retains the last threaded count on a missed query");
         check(wdmks_start(&w, false) && w.rt_thread,
               "presentation stream restarts with a refill thread");
         check(wdmks_frames_consumed(&w) == 0,
               "restarted thread holds zero until its first valid presentation sample");
         wdmks_stop(&w);
         CloseHandle(w.rt_event);
      }
   }
   loop_teardown(&w);
}

static void run_capture_geometry(void)
{
   wdmks_mic_t m = {0};
   size_t fifo, pin;
   m.rate = 48000;
   m.frame_bytes = 8;
   m.out_bytes = 4;
   m.stream.looped = true;
   check(wdmks_mic_geometry(&m, 1, &fifo, &pin) && fifo == 1024 && pin == 512,
         "small WaveRT capture uses the 64-frame floor");
   check(!wdmks_mic_geometry(&m, UINT32_MAX, &fifo, &pin),
         "oversized WaveRT capture is rejected before allocation");
   m.stream.looped = false;
   check(wdmks_mic_geometry(&m, 1, &fifo, &pin) && fifo == 1024 && pin == 384,
         "small packet capture keeps its one-millisecond floor");
   check(!wdmks_mic_geometry(&m, UINT32_MAX, &fifo, &pin),
         "oversized capture packets are rejected before allocation");
}

static void run_geometry_limit(void)
{
   size_t ahead, loop;
   unsigned frames = UINT32_MAX / 8;
   check(wdmks_rt_geometry(frames, 1000, 4, &ahead, &loop)
         && ahead == (size_t)frames * 4 && loop == UINT32_MAX - 7,
         "largest representable stereo playback loop keeps both fragments");
   check(!wdmks_rt_geometry(frames + 1, 1000, 4, &ahead, &loop),
         "a playback loop above the pin byte limit is rejected");
}

static void run_large_ring_resync(void)
{
   wdmks_t w = {0};
   w.frame_bytes = 4;
   w.rt_size = UINT32_MAX - 3;
   w.rt_margin = 16;
   wdmks_rt_resync(&w, (ULONG)(w.rt_size - 1), false);
   check(w.rt_write == 16 && w.rt_written_bytes == 17,
         "resync across the 32-bit boundary keeps the aligned margin");
}

static void run_render_position_wrap(void)
{
   wdmks_t w;
   unsigned calls = ioctl_calls;
   loop_setup(&w);
   w.rt_pos = NULL;
   report_position = true;
   device_position[0] = LOOP_BYTES - 2 * FRAME + 1;
   check(wdmks_frames_consumed(&w) == 0, "position property establishes playback origin");
   device_position[0] = FRAME + 1;
   check(wdmks_frames_consumed(&w) == 3, "position property counts frames across wrap");
   check(wdmks_frames_consumed(&w) == 3, "stationary position keeps the same frame count");
   device_position[0] += 2 * FRAME;
   check(wdmks_frames_consumed(&w) == 5 && ioctl_calls == calls + 4,
         "playback count advances with one property query per sample");
   report_position = false;
   check(wdmks_frames_consumed(&w) == 5, "missing position sample preserves the count");
   report_position = true;
   device_position[0] += 3 * FRAME;
   check(wdmks_frames_consumed(&w) == 8,
         "next valid position includes frames played across the missed sample");
   device_position[0] += FRAME - 1;
   check(wdmks_frames_consumed(&w) == 8 && w.rt_last_pos == device_position[0],
         "position property retains subframe progress from a mid-frame origin");
   device_position[0] = 0;
   report_position = false;
   loop_teardown(&w);
}

/* A pin whose position is read from a register is asked nothing in the
 * ordinary way; a removed device is found by the wait that times out. */
static void run_register_disconnect(void)
{
   wdmks_t w;
   unsigned calls;
   loop_setup(&w);
   w.rt_event     = CreateEvent(NULL, FALSE, TRUE, NULL);
   position_error = ERROR_DEVICE_NOT_CONNECTED;
   calls          = ioctl_calls;
   wdmks_rt_wait_room(&w);
   check(ioctl_calls == calls && wdmks_alive(&w), "an answered wait asks the driver nothing");
   wdmks_rt_wait_room(&w);
   check(ioctl_calls == calls + 1 && audio_wdmks.lost(&w),
         "one that times out finds the device gone");
   position_error = 0;
   CloseHandle(w.rt_event);
   w.rt_event = NULL;
   loop_teardown(&w);
}

static void run_capture_position_wait(void)
{
   wdmks_mic_driver_t d = {0};
   wdmks_mic_t m = {0};
   int16_t loop[8] = {0};
   int16_t out = 0;
   unsigned calls;

   m.frame_bytes = m.out_bytes = sizeof(out);
   m.rate = RATE;
   m.rt_size = sizeof(loop);
   m.rt_buf = (unsigned char*)loop;
   m.stream.looped = m.running = true;
   capture_ring_init(&m.fifo, sizeof(loop));
   m.rt_event = CreateEvent(NULL, TRUE, TRUE, NULL);
   check(m.fifo.buffer && m.rt_event, "capture position wait fixture created");
   if (m.fifo.buffer && m.rt_event)
   {
      report_position = true;
      calls = ioctl_calls;
      check(wdmks_mic_read(&d, &m, &out, sizeof(out)) == 0
            && ioctl_calls - calls == 1 + WDMKS_WAIT_LAPS,
            "stalled capture read samples position once initially and once per wake");

      calls = ioctl_calls;
      check(wdmks_mic_wait_readable(&d, &m, 0) == 0 && ioctl_calls == calls + 1,
            "zero-length probe checks the empty capture device once");

      /* One captured frame reaches the end of the loop at position zero. */
      loop[7] = -321;
      m.rt_read = m.rt_last_pos = sizeof(loop) - sizeof(out);
      calls = ioctl_calls;
      check(wdmks_mic_wait_readable(&d, &m, sizeof(out)) == sizeof(out)
            && ioctl_calls == calls + 1,
            "one capture position query makes the wrapped frame readable");
      check(wdmks_mic_wait_readable(&d, &m, 0) == sizeof(out)
            && ioctl_calls == calls + 1, "buffered capture satisfies a zero-length probe");
      check(wdmks_mic_read(&d, &m, &out, sizeof(out)) == sizeof(out)
            && out == loop[7] && ioctl_calls == calls + 1,
            "reading the buffered frame needs no second position query");
      capture_ring_write(&m.fifo, &loop[7], sizeof(out));
      {
         const int16_t *loan = (const int16_t*)wdmks_mic_borrow(&m, sizeof(out));
         check(loan && *loan == loop[7] && m.fifo.used == sizeof(out),
               "borrow preserves the queued frame");
         check(!wdmks_mic_borrow(&m, 2 * sizeof(out)), "short FIFO declines loan");
         if (loan)
            wdmks_mic_release(&m, sizeof(out));
         check(!m.fifo.used, "release consumes the borrowed frame");
         capture_ring_write(&m.fifo, &loop[7], sizeof(out));
         retro_atomic_store_release_int(&m.discard_pending, 1);
         check(!wdmks_mic_borrow(&m, sizeof(out)) && !m.fifo.used,
               "the reader drops what predates a start");
         capture_ring_write(&m.fifo, &loop[7], sizeof(out));
      }
      position_error = ERROR_BUSY;
      check(wdmks_mic_wait_readable(&d, &m, 2 * sizeof(out)) == sizeof(out)
            && wdmks_mic_alive(&d, &m), "temporary position error keeps capture available");
      position_error = ERROR_DEVICE_NOT_CONNECTED;
      check(wdmks_mic_wait_readable(&d, &m, 2 * sizeof(out)) == sizeof(out)
            && !wdmks_mic_alive(&d, &m), "position disconnect leaves buffered capture readable");
      position_error = 0;
      calls = ioctl_calls;
      check(wdmks_mic_read(&d, &m, &out, sizeof(out)) == sizeof(out) && out == loop[7]
            && wdmks_mic_read(&d, &m, &out, sizeof(out)) == -1 && ioctl_calls == calls,
            "disconnected WaveRT capture drains the FIFO without another position query");
      report_position = false;
   }
   if (m.rt_event)
      CloseHandle(m.rt_event);
   free(m.fifo.buffer);
}

static void run_rejected_pause(void)
{
   wdmks_t w;
   loop_setup(&w);
   /* Model a running worker; a rejected pause must leave it untouched. */
   w.rt_thread = sthread_create(wdmks_rt_refill_thread, &w);
   check(w.rt_thread != NULL, "pause test has a joinable refill thread");
   if (w.rt_thread)
   {
      sthread_t *thread = w.rt_thread;
      reject_state_change = true;
      check(!wdmks_stop(&w) && w.running && w.rt_thread == thread,
            "rejected pause preserves the refill thread");
      reject_state_change = false;
      check(wdmks_stop(&w) && !w.running && !w.rt_thread,
            "successful pause retry releases the refill thread");
   }
   loop_teardown(&w);
}

static void run_cyclic_thread_restart(void)
{
   wdmks_t w;
   loop_setup(&w);
   w.rt_clock_probed = true;
   w.rt_event = CreateEvent(NULL, FALSE, FALSE, NULL);
   check(w.rt_event != NULL, "cyclic restart notification event created");
   if (w.rt_event)
   {
      wdmks_frames_consumed(&w);
      hw_play(3 * FRAME);
      check(wdmks_frames_consumed(&w) == 3, "direct playback counts three frames");
      w.rt_pos = NULL;
      report_position = false;
      check(wdmks_stop(&w) && wdmks_start(&w, false) && w.rt_thread
            && wdmks_frames_consumed(&w) == 3,
            "refill thread inherits the direct count before its first cursor reading");
      wdmks_stop(&w);
      CloseHandle(w.rt_event);
   }
   loop_teardown(&w);
}

static void run_no_refill_queue(void)
{
   wdmks_t w;
   unsigned char frame[FRAME] = {1, 2, 3, 4};
   loop_setup(&w);
   retro_spsc_free(&w.rt_ring);
   w.running = false;
   w.rt_clock_probed = true;
   check(wdmks_start(&w, false) && !w.rt_thread
         && wdmks_write(&w, frame, FRAME) == FRAME
         && !memcmp(w.rt_buf + w.rt_margin, frame, FRAME),
         "WaveRT starts and writes directly without a refill queue");
   check(wdmks_stop(&w) && wdmks_start(&w, false) && !w.rt_thread,
         "WaveRT restarts without a refill queue");
   check(region_is_silent(&w, 0, w.rt_size),
         "restarted device loop is silent before its first cursor sample");
   loop_teardown(&w);
}

static void run_stalled_loop_write(void)
{
   wdmks_t w;
   unsigned char frame[FRAME] = {0};
   unsigned calls;
   loop_setup(&w);
   w.nonblock = false;
   w.rt_pos = NULL;
   w.rt_event = CreateEvent(NULL, TRUE, TRUE, NULL);
   check(w.rt_event != NULL, "stalled loop notification event created");
   if (w.rt_event)
   {
      void *region = NULL;
      report_position = true;
      calls = ioctl_calls;
      check(!wdmks_write_begin(&w, FRAME - 1, &region) && !region
            && ioctl_calls == calls && w.rt_origin,
            "subframe direct lend skips the device query and preserves the cursor origin");
      /* Fill to the write limit, then wake without moving the device. */
      {
         size_t room = wdmks_rt_free(&w);
         w.rt_written_bytes += room;
         w.rt_write = (w.rt_write + room) % w.rt_size;
      }
      calls = ioctl_calls;
      check(wdmks_write(&w, frame, sizeof(frame)) == 0
            && ioctl_calls - calls == 1 + WDMKS_WAIT_LAPS,
            "stalled write samples position once initially and once per wake");
      report_position = false;
      w.rt_pos = &fake_pos;
      fake_pos = FRAME - 1;
      check(wdmks_write_avail(&w) == 0 && w.rt_played_bytes == FRAME - 1,
            "a sub-frame advance counts as played but offers no writable frame");
      fake_pos++;
      check(wdmks_write_avail(&w) == FRAME
            && wdmks_write(&w, frame, FRAME) == FRAME
            && wdmks_write_avail(&w) == 0,
            "the last byte frees exactly one writable frame");
      CloseHandle(w.rt_event);
      w.rt_event = NULL;
   }
   loop_teardown(&w);
}

static void run_lend_loop(void)
{
   static unsigned char tone[4096];
   wdmks_t  w;
   void    *region = NULL;
   size_t   got, at;
   uint64_t written;

   printf("-- lend pair, no refill thread --\n");
   loop_setup(&w);

   /* The margin from this mid-frame register value lands one byte
    * before wrap. The first lend starts at the next complete frame. */
   fake_pos = (ULONG)(w.rt_size - w.rt_margin - 1);
   fill_tone(tone, sizeof(tone), 11);
   got = wdmks_write_begin(&w, sizeof(tone), &region);
   at  = w.rt_write;
   check(at == 0 && w.rt_written_bytes - w.rt_played_bytes
         == w.rt_margin + 1,
         "mid-frame playback resync includes the alignment byte across wrap");
   check(region == (void*)(w.rt_buf + at),
         "the loop is lent at the write cursor");
   check(got && got <= sizeof(tone) && got % FRAME == 0
         && got <= w.rt_size - at,
         "a frame-aligned span, inside what was asked and the wrap");
   written = w.rt_written_bytes;
   memcpy(region, tone, got);
   check(wdmks_write_end(&w, got) == (ssize_t)got, "and publishes it");
   check(w.rt_write == (at + got) % w.rt_size
         && w.rt_written_bytes == written + got && w.rt_fed,
         "the cursor and the count move as the copy moves them");
   check(!memcmp(w.rt_buf + at, tone, got), "the audio is in the loop");

   {
      unsigned char silence[64] = {0};
      at  = w.rt_write;
      got = wdmks_write_begin(&w, sizeof(silence), &region);
      check(got == sizeof(silence) && region == w.rt_buf + at, "a second lend");
      if (got == sizeof(silence))
         memset(region, 0x55, got);
      check(wdmks_write_end(&w, 0) == 0 && w.rt_write == at
            && !memcmp(w.rt_buf + at, silence, sizeof(silence)),
            "abandoned samples are silenced without advancing the cursor");

      got = wdmks_write_begin(&w, sizeof(silence), &region);
      if (got == sizeof(silence))
         memcpy(region, tone, got);
      check(wdmks_write_end(&w, FRAME + 1) == FRAME && w.rt_write == at + FRAME
            && !memcmp(w.rt_buf + at, tone, FRAME)
            && !memcmp(w.rt_buf + at + FRAME, silence, sizeof(silence) - FRAME),
            "partial commit keeps the whole-frame prefix and silences the tail");
   }

   /* Two frames before the wrap: the span ends there, and the frames
    * past it come from the next lend at the top of the loop. */
   w.rt_write = w.rt_size - 2 * FRAME;
   got = wdmks_write_begin(&w, 64 * FRAME, &region);
   check(got == 2 * FRAME
         && region == (void*)(w.rt_buf + w.rt_size - 2 * FRAME),
         "a span stops at the wrap");
   wdmks_write_end(&w, got);
   check(w.rt_write == 0, "and the cursor wraps with it");
   got = wdmks_write_begin(&w, 64, &region);
   check(region == (void*)w.rt_buf, "the next lend is the loop's top");
   wdmks_write_end(&w, 0);

   /* The loop must never hold float the hardware could play */
   w.convert_to_s32 = true;
   check(!wdmks_write_begin(&w, 64, &region) && !region,
         "an integer pin refuses, and keeps the copy");
   {
      float input[16];
      int32_t expected[16];
      unsigned i;
      for (i = 0; i < 16; i++)
         input[i] = ((int)i - 7) / 8.0f;
      w.stream.fmt.bits = 24;
      convert_float_to_s32(expected, input, 16, 24);
      w.frame_bytes = 2 * sizeof(float);
      wdmks_rt_set_limits(&w, fifo_frames * FRAME);
      wdmks_rt_resync(&w, 1, false);
      check(w.rt_write == w.rt_margin + w.frame_bytes
            && w.rt_written_bytes - w.rt_played_bytes == w.rt_write - 1,
            "a byte-granular resync leaves the write cursor frame-aligned");
      w.rt_write = w.rt_size - 2 * FRAME;
      check(wdmks_write(&w, input, sizeof(input)) == sizeof(input)
            && !memcmp(w.rt_buf + w.rt_size - 2 * FRAME, expected, 2 * FRAME)
            && !memcmp(w.rt_buf, (unsigned char*)expected + 2 * FRAME,
                  sizeof(expected) - 2 * FRAME),
            "ordinary write converts on both sides of the mapped loop wrap");
      w.frame_bytes = FRAME;
      wdmks_rt_set_limits(&w, fifo_frames * FRAME);
   }
   w.convert_to_s32 = false;

   /* Full: room as the copy would see it, none */
   while (wdmks_write(&w, tone, sizeof(tone)) > 0) { }
   check(!wdmks_write_begin(&w, 64, &region) && !region,
         "a full loop refuses");
   check(!w.rt_lend_loop_bytes, "and leaves no lend open");

   loop_teardown(&w);
}

static void run_capture_submit_disconnect(void)
{
   wdmks_mic_t m = {0};
   unsigned calls;
   rejected_submission = &m.packets[1].overlapped;
   check(!wdmks_mic_start(NULL, &m) && m.packets[0].pending && !m.packets[1].pending,
         "capture disconnect preserves ownership of previously submitted packets");
   rejected_submission = NULL;
   calls = ioctl_calls;
   check(!wdmks_mic_start(NULL, &m) && ioctl_calls == calls,
         "disconnected capture pin rejects restart without further device requests");
}

static void run_capture_start_retry(void)
{
   wdmks_mic_t m = {0};
   ULONG state = RA_KSSTATE_STOP;
   unsigned calls;
   observed_state = &state;
   submission_error = ERROR_BUSY;
   rejected_submission = &m.packets[1].overlapped;
   check(!wdmks_mic_start(NULL, &m) && !m.running && state == RA_KSSTATE_PAUSE
         && m.packets[0].pending && !m.packets[1].pending,
         "failed capture submission leaves the partially queued pin paused");
   rejected_submission = &m.packets[0].overlapped;
   calls = ioctl_calls;
   check(wdmks_mic_start(NULL, &m) && m.running && state == RA_KSSTATE_RUN
         && m.packets[WDMKS_PACKETS - 1].pending,
         "capture retry fills the remaining packets without resubmitting the first");
   check(ioctl_calls - calls == WDMKS_PACKETS,
         "retry submits only the remaining packets and the RUN request");
   check(wdmks_mic_stop(NULL, &m) && state == RA_KSSTATE_PAUSE,
         "microphone pauses with its packets queued");
   calls = ioctl_calls;
   check(wdmks_mic_start(NULL, &m) && state == RA_KSSTATE_RUN && ioctl_calls == calls + 1,
         "resume from pause needs only the RUN request");
   rejected_submission = NULL;
   submission_error = ERROR_DEVICE_NOT_CONNECTED;
   observed_state = NULL;
}

static void run_capture_requeue_retry(bool restart)
{
   wdmks_mic_t m = {0};
   const int16_t *loan = NULL;
   int16_t samples[2] = {321, -456};
   int16_t captured[2] = {0};
   m.frame_bytes = m.out_bytes = m.packet_bytes = sizeof(int16_t);
   capture_ring_init(&m.fifo, sizeof(captured));
   check(m.fifo.buffer != NULL, "capture retry FIFO created");
   if (!m.fifo.buffer)
      return;
   m.packets[0].data = (unsigned char*)&samples[0];
   m.packets[1].data = (unsigned char*)&samples[1];
   /* Let the reader retire stale audio before completing the first
    * packet of the new capture session. */
   capture_ring_write(&m.fifo, captured, sizeof(int16_t));
   check(wdmks_mic_start(NULL, &m), "capture retry stream starts");
   check(!wdmks_mic_borrow(&m, sizeof(int16_t)) && !m.fifo.used,
         "first borrow discards audio queued before the start");
   m.packets[0].header.DataUsed = m.packets[1].header.DataUsed = sizeof(int16_t);
   submission_error = ERROR_BUSY;
   completed_packet = rejected_submission = &m.packets[0].overlapped;
   completion_polls = 1;
   check(!wdmks_mic_packets_drain(&m) && m.fifo.used == sizeof(int16_t),
         "failed requeue retains the completed sample");
   rejected_submission = NULL;
   submission_error = ERROR_DEVICE_NOT_CONNECTED;
   completed_packet = &m.packets[1].overlapped;
   if (restart)
   {
      loan = (const int16_t*)wdmks_mic_borrow(&m, sizeof(int16_t));
      check(loan && *loan == samples[0], "completed packet lent from FIFO");
      check(wdmks_mic_stop(NULL, &m) && wdmks_mic_start(NULL, &m),
            "paused stream restores the missing capture packet");
   }
   check(wdmks_mic_packets_drain(&m) && m.fifo.used == sizeof(captured),
         "capture continues with the next older pending packet");
   if (m.fifo.used == sizeof(captured))
   {
      if (loan)
      {
         captured[0] = *loan;
         wdmks_mic_release(&m, sizeof(int16_t));
         capture_ring_read(&m.fifo, captured + 1, sizeof(int16_t));
      }
      else
         capture_ring_read(&m.fifo, captured, sizeof(captured));
      check(!memcmp(captured, samples, sizeof(samples)), "capture retry preserves sample order");
   }
   completed_packet = NULL;
   free(m.fifo.buffer);
}

static void run_partial_capture_packet(bool stereo)
{
   wdmks_mic_driver_t d = {0};
   wdmks_mic_t m = {0};
   int16_t mono[] = {101, 202, 303};
   /* The final unpaired sample is an incomplete stereo frame. */
   int16_t pairs[] = {100, 102, 200, 204, 300, 306, -999};
   int16_t *packet = stereo ? pairs : mono;
   int16_t queued = -1;
   int16_t out[4] = {0};
   unsigned calls = ioctl_calls;
   capture_ring_init(&m.fifo, 2 * sizeof(queued));
   check(m.fifo.buffer != NULL, "partial packet capture FIFO created");
   if (!m.fifo.buffer)
      return;
   m.out_bytes = sizeof(queued);
   m.frame_bytes = stereo ? 2 * m.out_bytes : m.out_bytes;
   m.running = true;
   m.packet_bytes = stereo ? sizeof(pairs) : sizeof(mono);
   m.packets[0].data = (unsigned char*)packet;
   m.packets[0].pending = true;
   m.packets[0].header.DataUsed = (ULONG)m.packet_bytes;
   completed_packet = &m.packets[0].overlapped;
   completion_polls = 1;
   check(wdmks_mic_read(&d, &m, out, sizeof(queued) - 1) == 0
         && !m.fifo.used && completion_polls == 1
         && ioctl_calls == calls && !out[0],
         "sub-sample read leaves the empty FIFO and pending packet alone");
   capture_ring_write(&m.fifo, &queued, sizeof(queued));
   check(wdmks_mic_read(&d, &m, out, sizeof(queued) - 1) == 0
         && m.fifo.used == sizeof(queued) && !out[0],
         "sub-sample read preserves the queued sample");
   check(wdmks_mic_wait_readable(&d, &m, sizeof(out)) == 2 * sizeof(queued)
         && m.packet_read == m.frame_bytes && ioctl_calls == calls,
         "capture fills available FIFO space and retains the packet tail");
   m.packets[1].pending = true;
   completed_packet = &m.packets[1].overlapped;
   completion_polls = 0;
   check(wdmks_mic_read(&d, &m, out, sizeof(out)) == sizeof(out)
         && out[0] == queued && !memcmp(out + 1, mono, sizeof(mono))
         && m.next == 1 && !m.packet_read && ioctl_calls == calls + 1,
         stereo ? "resumed stereo capture averages each pair and drops the incomplete frame"
                : "read resumes the capture packet in order and resubmits it once");
   check(!completion_polls, "full FIFO defers the next packet completion poll");
   d.nonblock = true;
   check(wdmks_mic_read(&d, &m, out, sizeof(queued)) == 0
         && completion_polls == 1, "an empty FIFO polls the next packet on demand");
   completed_packet = NULL;
   free(m.fifo.buffer);
}

static void run_buffered_capture_error(void)
{
   wdmks_mic_driver_t d = {0};
   wdmks_mic_t m = {0};
   int16_t input[2] = {321, -456};
   int16_t output[3] = {0};
   m.out_bytes = m.frame_bytes = sizeof(int16_t);
   m.running = true;
   m.packets[0].pending = true;
   capture_ring_init(&m.fifo, sizeof(output));
   check(m.fifo.buffer != NULL, "capture FIFO created");
   if (!m.fifo.buffer)
      return;
   capture_ring_write(&m.fifo, input, sizeof(input));
   packet_result = ERROR_OPERATION_ABORTED;
   check(wdmks_mic_wait_readable(&d, &m, sizeof(output)) == sizeof(input),
         "wait reports buffered capture after a packet error");
   completed_packet = &m.packets[0].overlapped;
   completion_polls = 0;
   check(!wdmks_mic_alive(&d, &m) && !wdmks_mic_start(&d, &m) && m.packets[0].pending,
         "failed microphone retains the outstanding packet for teardown");
   check(wdmks_mic_read(&d, &m, output, sizeof(output)) == sizeof(input)
         && !memcmp(input, output, sizeof(input)),
         "oversized read returns the captured samples in order");
   check(wdmks_mic_read(&d, &m, output, sizeof(output)) == -1,
         "next read reports the error once buffered capture is exhausted");
   check(!completion_polls, "later reads skip polling the failed capture packet");
   capture_ring_write(&m.fifo, output, sizeof(output));
   completion_polls = 0;
   completed_packet = &m.packets[0].overlapped;
   check(wdmks_mic_wait_readable(&d, &m, sizeof(output) + sizeof(int16_t))
         == sizeof(output) && !completion_polls,
         "full capture FIFO satisfies an oversized wait without polling");
   check(wdmks_mic_read(&d, &m, output, sizeof(output) - 1) == 2 * sizeof(int16_t)
         && m.fifo.used == sizeof(int16_t) && !completion_polls,
         "odd-sized buffered read leaves the last whole sample queued");
   completed_packet = NULL;
   packet_result = ERROR_IO_INCOMPLETE;
   free(m.fifo.buffer);
}

static void run_packet_release(void)
{
   wdmks_packet_t packets[WDMKS_PACKETS] = {0};
   packets[0].pending = true;
   check(!wdmks_packets_release(packets),
         "outstanding packet keeps its enclosing stream alive");
   packet_result = ERROR_OPERATION_ABORTED;
   wdmks_packets_reclaim(INVALID_HANDLE_VALUE, packets, WDMKS_PACKETS);
   check(!packets[0].pending && wdmks_packets_release(packets),
         "confirmed cancellation releases the packet and stream");
   packet_result = ERROR_IO_INCOMPLETE;
}

static void run_packet_wait_wrap(void)
{
   wdmks_t w = {0};
   uint8_t input[8] = {1, 2, 3, 4, 5, 6, 7, 8};
   uint8_t last[4], first[4];
   HANDLE event = CreateEvent(NULL, TRUE, FALSE, NULL);

   check(event != NULL, "wrapped packet completion event created");
   if (!event)
      return;
   w.rate = 48000;
   w.frame_bytes = 4;
   w.packet_bytes = sizeof(first);
   w.next = WDMKS_PACKETS - 1;
   w.packets[w.next].data = last;
   w.packets[0].data = first;
   w.packets[0].pending = true;
   w.packets[0].overlapped.hEvent = event;
   w.packets[1].pending = true;

   check(wdmks_write_avail(&w) == sizeof(last),
         "only the final packet is reachable before wrap");
   check(wdmks_wait_writable(&w, sizeof(input)) == 0
         && w.packets[0].pending, "timeout leaves the wrapped packet held");
   SetEvent(event);
   completion_polls = 0;
   completed_packet = &w.packets[0].overlapped;
   check(wdmks_wait_writable(&w, sizeof(input)) == sizeof(input)
         && !w.packets[0].pending && w.packets[1].pending,
         "completion opens room across wrap up to the next held packet");
   w.nonblock = true;
   check(wdmks_write(&w, input, sizeof(input)) == sizeof(input)
         && w.next == 1 && !memcmp(last, input, sizeof(last))
         && !memcmp(first, input + sizeof(last), sizeof(first)),
         "write fills the reported room in submission order");
   w.next = 0;
   w.nonblock = false;
   completed_packet = &w.packets[1].overlapped;
   completion_polls = 0;
   check(wdmks_write(&w, input, sizeof(first) + 1) == sizeof(first)
         && !completion_polls && w.next == 1,
         "a trailing byte never polls the next held packet");
   completed_packet = NULL;
   packet_result = ERROR_OPERATION_ABORTED;
   w.next = 0;
   check(wdmks_write_avail(&w) == 0 && w.packets[1].pending,
         "failed completion invalidates room before the held packet");
   w.next = 1;
   retro_atomic_store_release_int(&w.dead, 0);
   w.nonblock = false;
   w.packets[1].overlapped.hEvent = event;
   check(wdmks_write(&w, input, sizeof(first)) == -1 && w.packets[1].pending,
         "failed completion on a signaled event stops a blocking write");
   packet_result = ERROR_IO_INCOMPLETE;
   CloseHandle(event);
}

static void run_pcm_submit_disconnect(void)
{
   wdmks_t w = {0};
   uint8_t input[8] = {0};
   uint8_t packets[2][4];
   unsigned calls;
   w.running = true;
   w.frame_bytes = w.packet_bytes = 4;
   w.packets[0].data = packets[0];
   w.packets[1].data = packets[1];
   rejected_submission = &w.packets[1].overlapped;
   check(wdmks_write(&w, input, sizeof(input)) == 4 && w.next == 1
         && !w.packets[1].pending, "disconnect returns only the submitted PCM prefix");
   rejected_submission = NULL;
   calls = ioctl_calls;
   check(!wdmks_alive(&w) && !wdmks_write_avail(&w)
         && wdmks_write(&w, input, 4) == -1 && ioctl_calls == calls,
         "disconnected packet stream offers no room or further submissions");
}

static void run_render_packet_sizes(void)
{
   /* Four packets at 48 kHz reach one 1536-frame burst at 128 ms. */
   check(wdmks_render_packet_bytes(127, 48000, 4, true) == 6096,
         "below one burst the carrier packet follows latency");
   check(wdmks_render_packet_bytes(128, 48000, 4, true) == 6144,
         "one burst fits exactly at the latency boundary");
   check(wdmks_render_packet_bytes(129, 48000, 4, true) == 6144,
         "above the boundary the carrier packet holds one burst");
   check(wdmks_render_packet_bytes(129, 48000, 4, false) == 6192,
         "PCM packets can grow beyond one carrier burst");
   check(wdmks_render_packet_bytes(0, 48000, 4, true) == 192,
         "minimum carrier packet holds one millisecond");
   check(wdmks_render_packet_bytes(9, 44100, 6, false) == 594,
         "PCM packet ends on a whole frame at 44.1 kHz");
   check(!wdmks_render_packet_bytes(UINT32_MAX, 48000, 4, false),
         "unrepresentable PCM packet size is rejected");
   check(wdmks_render_packet_bytes(UINT32_MAX, 48000, 4, true) == IEC61937_AC3_BURST_BYTES,
         "large latency still needs only one AC-3 burst per packet");
}

static void run_ac3_packets(void)
{
   wdmks_t w;
   float pcm[1536 * 2] = {0};
   float gather[1536 * 2 + RAC3_MAX_FRAME_BYTES / sizeof(float)];
   uint8_t expected[IEC61937_AC3_BURST_BYTES];
   uint8_t packets[WDMKS_PACKETS][IEC61937_AC3_BURST_BYTES];
   size_t packet_bytes = 1600;
   size_t tail_bytes = sizeof(expected) % packet_bytes;
   size_t i;

   for (i = 0; i < sizeof(pcm) / sizeof(*pcm); i++)
      pcm[i] = (float)((int)(i % 31) - 15) / 32.0f;

   memset(&w, 0, sizeof(w));
   memset(packets, 0x55, sizeof(packets));
   w.nonblock = true;
   w.frame_bytes = 4;
   w.ac3_frame_size = 2 * sizeof(float);
   w.ac3_encoded_capacity = RAC3_MAX_FRAME_BYTES;
   w.ac3_in = gather;
   for (i = 0; i < WDMKS_PACKETS; i++)
      w.packets[i].data = packets[i];
   w.ac3 = rac3_encoder_new(48000, 3, 448);
   wdmks_set_render_packet_bytes(&w, sizeof(expected));
   check(w.ac3 != NULL, "stereo AC-3 encoder created");
   if (!w.ac3)
      return;

   memset(gather, 0x55, sizeof(gather));
   check(wdmks_write(&w, pcm, sizeof(pcm)) == sizeof(pcm)
         && w.next == 1 && !w.ac3_burst_len && ((uint8_t*)gather)[0] == 0x55,
         "complete burst goes straight to the free packet");
   memcpy(expected, packets[0], sizeof(expected));
   check(expected[0] == 0x72 && expected[1] == 0xf8,
         "packet starts with the IEC61937 sync word");

   w.packets[1].overlapped.hEvent = CreateEvent(NULL, TRUE, TRUE, NULL);
   check(w.packets[1].overlapped.hEvent != NULL, "blocking AC-3 packet event created");
   if (w.packets[1].overlapped.hEvent)
   {
      w.nonblock = false;
      w.packets[1].pending = true;
      completed_packet = &w.packets[1].overlapped;
      completion_polls = 0;
      check(wdmks_write(&w, pcm, sizeof(pcm)) == sizeof(pcm)
            && completion_polls == 2 && w.next == 2 && !w.ac3_burst_len
            && ((uint8_t*)gather)[0] == 0x55
            && packets[1][0] == 0x72 && packets[1][1] == 0xf8,
            "blocking write wraps directly in the packet returned during its wait");
      completed_packet = NULL;
      CloseHandle(w.packets[1].overlapped.hEvent);
      w.packets[1].overlapped.hEvent = NULL;
      w.nonblock = true;
   }

   /* Start each encoder with the same history so the entire burst can
    * be compared with the aligned first write above. */
   for (i = 1; i < sizeof(float); i++)
   {
      float backing[1536 * 2 + 1];
      unsigned char *unaligned = (unsigned char*)backing + i;
      rac3_encoder_free(w.ac3);
      w.ac3 = rac3_encoder_new(48000, 3, 448);
      check(w.ac3 != NULL, "fresh encoder for unaligned input comparison");
      if (!w.ac3)
         return;
      w.next = 0;
      memcpy(unaligned, pcm, sizeof(pcm));
      memset(gather, 0x55, sizeof(gather));
      memset(packets[0], 0x55, sizeof(packets[0]));
      check(wdmks_write(&w, unaligned, sizeof(pcm)) == sizeof(pcm)
            && !memcmp(gather, pcm, sizeof(pcm))
            && !memcmp(packets[0], expected, sizeof(expected)),
            "unaligned complete input is gathered and produces the aligned burst");
   }

   rac3_encoder_free(w.ac3);
   w.ac3 = rac3_encoder_new(48000, 3, 448);
   if (!w.ac3)
   {
      check(false, "fresh encoder for direct payload comparison");
      return;
   }
   w.next = 0;
   wdmks_set_render_packet_bytes(&w, 4096);
   w.packets[0].pending = true;
   completed_packet = &w.packets[0].overlapped;
   completion_polls = 1;
   w.packets[1].pending = true;
   memset(packets, 0x55, sizeof(packets));
   memset(gather, 0x55, sizeof(gather));
   check(wdmks_write(&w, pcm, sizeof(pcm)) == sizeof(pcm)
         && w.ac3_burst_at == 4096 && ((uint8_t*)gather)[0] == 0x55
         && !memcmp(packets[0], expected, 4096),
         "completed first packet holds the complete payload without staging");
   completed_packet = NULL;
   w.packets[1].pending = false;
   w.packets[2].pending = true;
   check(wdmks_wait_writable(&w, sizeof(pcm)) == sizeof(pcm),
         "one free packet drains the padding and permits a nonblocking block");
   w.nonblock = false;
   check(wdmks_wait_writable(&w, sizeof(pcm) - w.ac3_frame_size)
         == sizeof(pcm) - w.ac3_frame_size,
         "blocking gather reserves its final frame after draining padding");
   w.packets[2].pending = false;
   w.packets[3].pending = true;
   check(wdmks_wait_writable(&w, 0) == sizeof(pcm) - w.ac3_frame_size,
         "a spare packet cannot finish the next two-packet burst in blocking mode");
   w.nonblock = true;
   check(wdmks_wait_writable(&w, 0) == sizeof(pcm),
         "a spare packet permits one nonblocking block after the tail");
   w.packets[3].pending = false;
   check(wdmks_wait_writable(&w, 0) == 2 * sizeof(pcm),
         "the full queue holds the tail, a complete burst and one gathered block");
   check(wdmks_write(&w, pcm, 0) == 0 && !w.ac3_burst_len
         && w.packets[1].header.DataUsed == 2048
         && !memcmp(packets[1], expected + 4096, 2048) && packets[1][2048] == 0x55,
         "retry writes only the remaining padding");
   w.packets[2].pending = true;
   completed_packet = &w.packets[2].overlapped;
   completion_polls = 0;
   check(wdmks_write(&w, pcm, sizeof(pcm)) == sizeof(pcm)
         && completion_polls == 1 && w.next == 2 && !w.ac3_burst_at
         && w.ac3_pending_frame_bytes && packets[2][0] == 0x55
         && ((uint8_t*)gather)[0] == 0x55,
         "busy payload packet retains only the encoded frame");
   {
      uint8_t reference[IEC61937_AC3_BURST_BYTES];
      check(iec61937_wrap_ac3((uint8_t*)gather + sizeof(pcm),
               w.ac3_pending_frame_bytes, 0, reference, sizeof(reference)) == sizeof(reference),
            "reference burst for deferred split payload");
      rejected_submission = &w.packets[3].overlapped;
      submission_error = ERROR_BUSY;
      check(wdmks_write(&w, pcm, 0) == 0 && !w.ac3_pending_frame_bytes
            && w.ac3_burst_at == 4096 && !memcmp(packets[2], reference, 4096),
            "retry packs the payload directly and retains the padding offset");
      rejected_submission = NULL;
      submission_error = ERROR_DEVICE_NOT_CONNECTED;
      check(wdmks_write(&w, pcm, 0) == 0 && !w.ac3_burst_len && !w.next
            && !memcmp(packets[3], reference + 4096, 2048),
            "remaining padding drains on the next completion");
   }
   completed_packet = NULL;

   rac3_encoder_free(w.ac3);
   w.ac3 = rac3_encoder_new(48000, 3, 448);
   check(w.ac3 != NULL, "fresh encoder for staged burst comparison");
   if (!w.ac3)
      return;
   w.next = 0;
   wdmks_set_render_packet_bytes(&w, packet_bytes);
   w.packets[1].pending = true;
   memset(packets, 0x55, sizeof(packets));
   check(wdmks_start(&w, false), "packet stream starts");
   check(wdmks_write(&w, pcm, sizeof(pcm) / 2) == sizeof(pcm) / 2,
         "half a PCM block is gathered before pause");
   check(wdmks_stop(&w) && wdmks_start(&w, false),
         "packet stream resumes with a partial PCM block");
   check(wdmks_write(&w, pcm + 1536, sizeof(pcm) / 2) == sizeof(pcm) / 2
         && w.ac3_burst_at == packet_bytes && w.ac3_burst_len == sizeof(expected)
         && !memcmp(packets[0], expected, packet_bytes),
         "short packet write retains the remaining burst tail");
   check(w.ac3_packed_bytes == 8 + 1792
         && !memcmp((uint8_t*)gather + w.ac3_packed_bytes,
               (uint8_t*)pcm + w.ac3_packed_bytes, sizeof(expected) - w.ac3_packed_bytes),
         "448 kbps at 48 kHz packs the frame without staging padding");
   check(wdmks_write_avail(&w) == 0,
         "free packets behind the held packet offer no write room");
   check(wdmks_write(&w, pcm, sizeof(pcm)) == 0 && w.next == 1
         && packets[1][0] == 0x55, "busy packet holds off new input");
   check(wdmks_stop(&w) && wdmks_start(&w, false),
         "packet stream resumes with a partially submitted burst");
   w.packets[1].pending = false;
   w.packets[2].pending = true;
   check(wdmks_wait_writable(&w, 0) == 0,
         "one packet cannot drain the held tail before accepting PCM");
   wdmks_set_render_packet_bytes(&w, 1024);
   check(wdmks_wait_writable(&w, 0) == 2 * w.packet_bytes,
         "a tail larger than the queue can still make partial progress");
   wdmks_set_render_packet_bytes(&w, packet_bytes);
   check(wdmks_write(&w, pcm, sizeof(pcm)) == 0 && w.next == 2
         && w.ac3_burst_at == 2 * packet_bytes && w.ac3_burst_len == sizeof(expected)
         && !w.ac3_in_frames && packets[2][0] == 0x55,
         "second short write advances the held burst without accepting new PCM");
   w.packets[2].pending = false;
   check(wdmks_write(&w, pcm, 0) == 0 && !w.ac3_pending_frame_bytes && !w.ac3_burst_len
         && !w.next, "resumed burst completes across the packet ring");
   for (i = 1; i < WDMKS_PACKETS; i++)
   {
      size_t used = i == WDMKS_PACKETS - 1 ? tail_bytes : packet_bytes;
      check(w.packets[i].header.DataUsed == used && packets[i][used] == 0x55
            && !memcmp(packets[i], expected + i * packet_bytes, used),
            "resumed packet contains its exact slice of the reference burst");
   }
   w.packets[(w.next + 1) % WDMKS_PACKETS].pending = true;
   check(wdmks_wait_writable(&w, sizeof(pcm)) == sizeof(pcm),
         "one reachable packet permits one nonblocking gather block");
   w.nonblock = false;
   check(wdmks_write(&w, pcm, sizeof(pcm) / 2) == sizeof(pcm) / 2
         && wdmks_wait_writable(&w, 0) == sizeof(pcm) / 2 - w.ac3_frame_size,
         "blocking room excludes gathered PCM and the frame that would wait");
   w.packets[1].pending = false;
   wdmks_set_render_packet_bytes(&w, 1024);
   check(wdmks_wait_writable(&w, 0) == sizeof(pcm) / 2,
         "a fully free undersized queue allows the first burst to start");
   w.ac3_in_frames = 0;
   w.nonblock = true;
   {
      unsigned calls = ioctl_calls;
      w.next = 0;
      wdmks_set_render_packet_bytes(&w, sizeof(expected));
      w.packets[0].pending = true;
      memset(gather, 0x55, sizeof(pcm));
      memset(expected, 0x55, sizeof(expected));
      packet_result = ERROR_OPERATION_ABORTED;
      check(wdmks_write(&w, pcm, sizeof(pcm)) == -1 && w.packets[0].pending
            && !memcmp(gather, expected, sizeof(expected)) && ioctl_calls == calls,
            "fatal packet completion stops AC-3 wrapping and submission");
      retro_atomic_store_release_int(&w.dead, 0);
      w.packets[0].pending = false;
      w.packets[1].pending = true;
      wdmks_set_render_packet_bytes(&w, packet_bytes);
      w.ac3_burst_at = 0;
      w.ac3_burst_len = sizeof(expected);
      check(wdmks_write(&w, pcm, sizeof(pcm)) == -1
            && w.ac3_burst_at == packet_bytes && !w.ac3_in_frames
            && ioctl_calls == calls + 1,
            "fatal completion after a staged packet rejects new PCM immediately");
      packet_result = ERROR_IO_INCOMPLETE;
   }
   rac3_encoder_free(w.ac3);
}

/* Mono's gather area is exactly one carrier burst. The compressed
 * frame starts immediately after it, including on a blocked write. */
static void run_mono_ac3_packets(bool blocking)
{
   wdmks_t w = {0};
   float pcm[1536] = {0};
   uint8_t packet[IEC61937_AC3_BURST_BYTES];
   size_t max_frame, capacity;
   uint8_t *storage;
   unsigned i;

   w.ac3 = rac3_encoder_new(44100, AUDIO_SPEAKER_FRONT_CENTER, 192);
   check(w.ac3 != NULL, "44.1 kHz mono encoder created");
   if (!w.ac3)
      return;
   max_frame = rac3_encoder_frame_bytes(w.ac3);
   capacity = sizeof(pcm) + max_frame;
   storage = (uint8_t*)malloc(capacity + 1);
   check(storage != NULL, "mono PCM and encoder frame storage allocated");
   if (storage)
   {
      storage[capacity] = 0xa5;
      w.ac3_encoded_capacity = max_frame;
      w.ac3_in = (float*)storage;
      w.ac3_frame_size = sizeof(float);
      w.nonblock = !blocking;
      w.rate = 44100;
      w.frame_bytes = 4;
      wdmks_set_render_packet_bytes(&w, sizeof(packet));
      for (i = 0; i < 2; i++)
      {
         unsigned calls = ioctl_calls;
         unsigned type = 0;
         size_t payload = 0;
         size_t expected = i ? max_frame : max_frame - 2;
         w.packets[i].data = packet;
         w.packets[i].pending = true;
         if (blocking)
         {
            w.packets[i].overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
            check(w.packets[i].overlapped.hEvent != NULL, "AC-3 timeout event created");
            if (!w.packets[i].overlapped.hEvent)
               break;
         }
         check(wdmks_wait_writable(&w, sizeof(float)) == sizeof(pcm) - (blocking ? sizeof(float) : 0)
               && w.packets[i].pending && ioctl_calls == calls,
               "a short PCM gather can proceed while the AC-3 packet is busy");
         check(wdmks_write(&w, pcm, sizeof(pcm) - sizeof(float)) == sizeof(pcm) - sizeof(float)
               && wdmks_wait_writable(&w, 0) == (blocking ? 0 : sizeof(float)),
               "only a nonblocking write can finish the block without a free packet");
         completed_packet = &w.packets[i].overlapped;
         completion_polls = 0;
         check(wdmks_write(&w, pcm + 1535, sizeof(float)) == sizeof(float)
               && w.ac3_pending_frame_bytes == expected && !memcmp(storage, pcm, sizeof(pcm)),
               "busy packet retains the encoded mono frame and leaves gathered PCM intact");
         check(completion_polls == 1 && ioctl_calls == calls && w.next == i
               && !w.ac3_burst_at && w.packets[i].pending,
               blocking ? "timed-out write retains the entire burst without submitting"
                        : "busy full-size AC-3 packet is polled once");
         w.packets[i + 1].pending = true;
         check(wdmks_wait_writable(&w, 0) == sizeof(pcm) - (blocking ? sizeof(float) : 0)
               && w.ac3_pending_frame_bytes == expected && ioctl_calls == calls,
               "one free packet serves the deferred burst before the next PCM block");
         w.packets[i + 1].pending = false;
         if (blocking)
            SetEvent(w.packets[i].overlapped.hEvent);
         check(wdmks_write(&w, pcm, 0) == 0 && !w.ac3_pending_frame_bytes && !w.ac3_burst_len
               && iec61937_probe(packet, sizeof(packet), &type, &payload)
               && type == IEC61937_AC3 && payload == expected,
               i ? "larger 44.1 kHz frame drains" : "smaller 44.1 kHz frame drains");
         check(wdmks_write(&w, pcm, 0) == 0 && ioctl_calls == calls + 1
               && w.next == i + 1, "retry submits the staged burst exactly once");
         if (blocking)
            CloseHandle(w.packets[i].overlapped.hEvent);
         completed_packet = NULL;
         check(storage[capacity] == 0xa5, "byte after mono frame storage is intact");
      }
      free(storage);
   }
   rac3_encoder_free(w.ac3);
}

static void run_ac3_queue_capacity(bool nonblock)
{
   wdmks_t w = {0};
   float pcm[WDMKS_PACKETS + 1][1536] = {0};
   float gather[1536 + RAC3_MAX_FRAME_BYTES / sizeof(float)];
   uint8_t packets[WDMKS_PACKETS][IEC61937_AC3_BURST_BYTES];
   size_t expected = sizeof(pcm) - (nonblock ? 0 : sizeof(float));
   unsigned i;
   w.ac3 = rac3_encoder_new(48000, AUDIO_SPEAKER_FRONT_CENTER, 192);
   check(w.ac3 != NULL, "queue capacity encoder created");
   if (!w.ac3)
      return;
   w.frame_bytes = 4;
   w.ac3_frame_size = sizeof(float);
   w.ac3_encoded_capacity = RAC3_MAX_FRAME_BYTES;
   w.ac3_in = gather;
   wdmks_set_render_packet_bytes(&w, sizeof(packets[0]));
   w.nonblock = nonblock;
   for (i = 0; i < WDMKS_PACKETS; i++)
      w.packets[i].data = packets[i];

   /* Keep the first submission in flight when the writer wraps. */
   rejected_submission = &w.packets[0].overlapped;
   submission_error = ERROR_IO_PENDING;
   check(wdmks_buffer_size(&w) == WDMKS_PACKETS * sizeof(pcm[0])
         && wdmks_wait_writable(&w, sizeof(pcm)) == expected,
         "AC-3 write room includes gather space beyond the packet queue");
   check(wdmks_write(&w, pcm, expected) == (ssize_t)expected
         && !w.next && w.packets[0].pending && !wdmks_wait_writable(&w, 0)
         && (nonblock ? w.ac3_pending_frame_bytes != 0 : w.ac3_in_frames == 1535),
         "advertised AC-3 room is consumed exactly when the ring wraps");
   rejected_submission = NULL;
   submission_error = ERROR_DEVICE_NOT_CONNECTED;
   rac3_encoder_free(w.ac3);
}

static void run_ac3_multiblock_write(bool reject_submit)
{
   wdmks_t w = {0};
   float pcm[3][1536], gather[1536 + RAC3_MAX_FRAME_BYTES / sizeof(float)];
   uint8_t packets[3][IEC61937_AC3_BURST_BYTES];
   uint8_t frame[RAC3_MAX_FRAME_BYTES], expected[IEC61937_AC3_BURST_BYTES];
   rac3_encoder_t *reference = rac3_encoder_new(48000, AUDIO_SPEAKER_FRONT_CENTER, 192);
   unsigned i, j;
   w.ac3 = rac3_encoder_new(48000, AUDIO_SPEAKER_FRONT_CENTER, 192);
   check(reference && w.ac3, "multi-block AC-3 encoders created");
   if (reference && w.ac3)
   {
      w.frame_bytes = 4;
      w.ac3_frame_size = sizeof(float);
      wdmks_set_render_packet_bytes(&w, sizeof(expected));
      w.ac3_encoded_capacity = RAC3_MAX_FRAME_BYTES;
      w.ac3_in = gather;
      w.nonblock = true;
      memset(packets, 0, sizeof(packets));
      for (i = 0; i < 3; i++)
      {
         w.packets[i].data = packets[i];
         for (j = 0; j < 1536; j++)
            pcm[i][j] = (float)((int)((i + 1) * j % 31) - 15) / 32.0f;
      }
      w.packets[1].pending = true;
      check(wdmks_write(&w, pcm, sizeof(pcm)) == 2 * sizeof(pcm[0])
            && w.next == 1 && w.ac3_pending_frame_bytes,
            "multi-block write accepts the submitted and staged blocks");
      check(wdmks_write(&w, pcm[2], sizeof(pcm[2])) == 0 && w.next == 1,
            "third block waits for the staged burst");
      w.packets[1].pending = false;
      if (reject_submit)
      {
         rejected_submission = &w.packets[1].overlapped;
         submission_error = ERROR_BUSY;
         check(wdmks_write(&w, pcm[2], sizeof(pcm[2])) == -1
               && w.next == 1 && w.ac3_pending_frame_bytes
               && !w.packets[1].pending && !w.dead,
               "rejected deferred burst retains its frame for retry");
         rejected_submission = NULL;
         submission_error = ERROR_DEVICE_NOT_CONNECTED;
      }
      check(wdmks_write(&w, pcm[2], sizeof(pcm[2])) == sizeof(pcm[2])
            && w.next == 3 && !w.ac3_pending_frame_bytes,
            "retry drains the staged burst before accepting the third block");
      for (i = 0; i < 3; i++)
      {
         size_t n = rac3_encode_frame(reference, pcm[i], frame, sizeof(frame));
         check(n && iec61937_wrap_ac3(frame, n, 0, expected, sizeof(expected))
               == sizeof(expected) && !memcmp(packets[i], expected, sizeof(expected)),
               "submitted packet matches the uninterrupted encoder sequence");
      }
      check(wdmks_start(&w, false) && wdmks_alive(&w),
            "packet stream is running before the fatal error");
      w.next = 0;
      w.packets[1].pending = !reject_submit;
      if (reject_submit)
         rejected_submission = &w.packets[1].overlapped;
      else
         packet_result = ERROR_OPERATION_ABORTED;
      check(wdmks_write(&w, pcm[0], sizeof(float)) == sizeof(float),
            "one input sample is accepted before the multi-block write");
      check(wdmks_write(&w, (const uint8_t*)pcm + sizeof(float),
               sizeof(pcm) - sizeof(float)) == sizeof(pcm[0]) - sizeof(float)
            && w.next == 1 && w.packets[1].pending == !reject_submit,
            "fatal second packet counts only newly accepted PCM from the first burst");
      rejected_submission = NULL;
      check(wdmks_write(&w, pcm[1], sizeof(pcm[1])) == -1,
            "next write reports the dead AC-3 stream");
      check(!wdmks_alive(&w) && !wdmks_start(&w, false),
            "fatal packet error ends playback even before stop");
      check(wdmks_stop(&w) && !wdmks_start(&w, false) && !wdmks_alive(&w),
            "stopping a failed packet stream does not make it resumable");
      packet_result = ERROR_IO_INCOMPLETE;
   }
   if (reference)
      rac3_encoder_free(reference);
   if (w.ac3)
      rac3_encoder_free(w.ac3);
}

int main(void)
{
   run_fragment_wait();
   run_lend();
   run_lend_loop();
   run_rejected_pause();
   run_cyclic_thread_restart();
   run_no_refill_queue();
   run_stalled_loop_write();
   run_capture_position_wait();
   run_capture_geometry();
   run_geometry_limit();
   run_large_ring_resync();
   run_render_position_wrap();
   run_missed_lap_clock(false);
   run_missed_lap_clock(true);
   run_presentation_gap(false);
   run_presentation_gap(true);
   run_packet_position();
   run_register_disconnect();
   run_clock_fit_restart();
   run_ranges();
   run_wide_pcm_pin();
   run_wide_register();
   run_capture_fold();
   run_packet_events();
   run_capture_submit_disconnect();
   run_capture_start_retry();
   run_capture_requeue_retry(false);
   run_capture_requeue_retry(true);
   run_partial_capture_packet(false);
   run_partial_capture_packet(true);
   run_buffered_capture_error();
   run_packet_release();
   run_packet_wait_wrap();
   run_pcm_submit_disconnect();
   run_render_packet_sizes();
   run_ac3_packets();
   run_ac3_queue_capacity(false);
   run_ac3_queue_capacity(true);
   run_ac3_multiblock_write(false);
   run_ac3_multiblock_write(true);
   run_mono_ac3_packets(false);
   run_mono_ac3_packets(true);
   run_capture_loop();
   run_held_ahead();
   run_geometry(2, 46);
   run_geometry(2, 0);
   run_geometry(8, 46);
   run_geometry(16, 480);
   run_refill_thread(true, false);
   run_refill_thread(true, true);
   run_refill_thread(false, false);
   fifo_frames = 0;
   run_contract("caller-driven loop, no FIFO report", put_direct, false);
   run_contract("refill thread pump, no FIFO report", put_pump, true);
   fifo_frames = 48;      /* 1 ms at 48 kHz, as an HDA codec reports */
   run_contract("caller-driven loop, 1 ms FIFO", put_direct, false);
   run_contract("refill thread pump, 1 ms FIFO", put_pump, true);
   fifo_frames = 480;     /* 10 ms: a FIFO past the fixed guess */
   run_contract("caller-driven loop, 10 ms FIFO", put_direct, false);
   printf("%u failure%s\n", failures, failures == 1 ? "" : "s");
   return failures ? 1 : 0;
}
