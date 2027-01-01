/* The embedded ALSA driver in audio/drivers/alsa.c against a scripted
 * PCM device.
 *
 * It talks to the kernel's PCM ABI through one seam - open, ioctl,
 * close, poll - so a device that answers the way a card does is
 * enough to run it here, and unlike a card it can be told to refuse a
 * rate, a format, a channel count or a period size. That negotiation
 * is the part with nothing else to check it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <string/stdstring.h>
#include "ealsa_mock.h"

/* the seam, before the driver is included */
#define EALSA_SYSCALLS 1
#define ealsa_open_dev(path, flags) ealsa_mock_open((path), (flags))
#define ealsa_ioctl(fd, req, arg)   ealsa_mock_ioctl((fd), (unsigned long)(req), (void*)(arg))
#define ealsa_close(fd)             ealsa_mock_close((fd))
#define ealsa_poll(fds, n, timeout) ealsa_mock_poll((void*)(fds), (n), (timeout))

#include "../ealsa/device_dir_test.h"
#include "../../../configuration.h"
#include "../../../audio/drivers/alsa.c"

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static uint32_t want_layout = AUDIO_LAYOUT_STEREO;
uint32_t audio_driver_requested_layout(void) { return want_layout; }

static uint8_t frame[8192];

/* One frame of the frontend's, slot k holding k + 1, written to a
 * device opened for 'asked'; what reaches the device has to be the
 * device's own order: its channel k carrying expect[k]. */
static void check_order(const char *what, audio_driver_t *drv,
      ealsa_mock_caps_t *c, uint32_t asked,
      unsigned expect_ch, uint32_t expect_layout, const float *expect)
{
   /* Cross the 64-frame period boundary with one-frame transfers. */
   enum { frames = 65 };
   float    in[frames * 8], out[frames * 8];
   size_t   bytes = frames * expect_ch * sizeof(float);
   unsigned new_rate = 0, k;
   void    *h;
   printf("   %s\n", what);
   c->max_write_frames = 1;
   ealsa_mock_reset(c);
   want_layout = asked;
   h = drv->init("0,0", 48000, 4, &new_rate);
   want_layout = AUDIO_LAYOUT_STEREO;
   CHECK(h != NULL, "init failed");
   if (!h)
      return;
   CHECK(ealsa_mock_period() == 64, "expected a 64-frame period");
   CHECK(ealsa_mock_channels() == expect_ch, "%u channels opened, %u expected",
         ealsa_mock_channels(), expect_ch);
   CHECK(drv->layout(h) == expect_layout, "the driver reports 0x%x, 0x%x expected",
         drv->layout(h), expect_layout);
   CHECK(drv->buffer_size(h) == (size_t)ealsa_mock_buffer() * expect_ch * sizeof(float),
         "buffer_size %u is not %u channels of %u frames",
         (unsigned)drv->buffer_size(h), expect_ch, ealsa_mock_buffer());
   for (k = 0; k < frames * expect_ch; k++)
      in[k] = (float)(k + 1);
   CHECK(drv->write(h, in, bytes) == (ssize_t)(bytes),
         "one-frame transfers stopped early");
   CHECK(ealsa_mock_first_bytes(out, bytes) == bytes,
         "the device did not receive all frames");
   for (k = 0; k < frames * expect_ch; k++)
   {
      float wanted = expect[k % expect_ch] + (k / expect_ch) * expect_ch;
      CHECK(out[k] == wanted, "device sample %u is %g, expected %g", k, out[k], wanted);
   }
   CHECK(ealsa_mock_open_fds() == 1, "%d descriptor(s) open; the control was not closed",
         ealsa_mock_open_fds());
   drv->free(h);
}

static void caps_default(ealsa_mock_caps_t *c)
{
   memset(c, 0, sizeof(*c));
   c->rate_min = 8000;  c->rate_max = 192000;
   c->channels_min = 1; c->channels_max = 8;
   c->allow_float = 1;  c->allow_s16 = 1;
   c->period_min = 32;  c->period_max = 8192;
   c->period_granularity = 1;
   c->can_pause = 1;
}

int main(void)
{
   audio_driver_t *drv = &audio_tinyalsa;
   void *h;
   unsigned new_rate;
   ealsa_mock_caps_t c;
   size_t i;

   config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_FLOAT;

   {
      microphone_driver_t *capture = &microphone_tinyalsa;
      void *context = capture->init();
      int16_t samples[32];
      int pass;
      ealsa_mock_reset(NULL);
      config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_INT16;
      h = capture->open_mic(context, "0,3", 48000, 32, &new_rate);
      CHECK(h && new_rate == 48000, "mono capture open");
      if (h)
      {
         for (pass = 0; pass < 2; pass++)
         {
            CHECK(capture->start_mic(context, h), "capture start");
            CHECK(capture->bounded_device_read, "worker uses bounded PCM read");
            CHECK(capture->read(context, h, samples, sizeof(samples)) == sizeof(samples)
                  && samples[0] == 0 && samples[31] == 31, "capture PCM transfer");
            {
               unsigned before = ealsa_mock_polls();
               ealsa_mock_inject_poll(0, 1);
               capture->drop_queued(context, h);
               CHECK(ealsa_mock_polls() - before <= 130, "drop is bounded");
               CHECK(capture->mic_alive(context, h), "drop leaves capture running");
            }
            ealsa_mock_inject_xruns(1, 0);
            CHECK(!capture->read(context, h, samples, sizeof(samples)),
                  "xrun returned without restarting on the reader");
            if (!pass)
               CHECK(capture->mic_alive(context, h) &&
                     capture->read(context, h, samples, sizeof(samples)) == sizeof(samples),
                     "control recovered capture after xrun");
            CHECK(capture->stop_mic(context, h) && !capture->mic_alive(context, h),
                  "capture stopped");
         }
         capture->close_mic(context, h);
      }
      capture->free(context);
      CHECK(!ealsa_mock_open_fds(), "capture teardown");
      config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_FLOAT;
   }

   printf("embedded alsa:\n");

   CHECK(alsa_ready_timeout_ms(UINT64_MAX, 48000, 20, 200) == 200,
         "oversized period did not saturate");
   CHECK(alsa_ready_timeout_ms(768, 0, 20, 200) == 32,
         "unknown rate did not use 48 kHz");

   {
      static const struct { unsigned rate, latency; int timeout; } cases[] = {
         { 192000, 1, 2 }, { 48000, 64, 32 }, { 48000, 256, 100 }
      };
      for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      {
         caps_default(&c);
         ealsa_mock_reset(&c);
         h = drv->init("0,0", cases[i].rate, cases[i].latency, &new_rate);
         CHECK(h && ((ealsa_t*)h)->ready_timeout_ms == cases[i].timeout,
               "expected %d ms readiness timeout at %u Hz", cases[i].timeout, cases[i].rate);
         if (h)
            drv->free(h);
      }
   }

   caps_default(&c);
   c.period_max = 2000000;
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 192000, 22400, &new_rate);
   CHECK(h && ealsa_mock_period() == 1075200 && ealsa_mock_buffer() == 4300800,
         "large rate-latency product wrapped during negotiation");
   if (h)
      drv->free(h);

   caps_default(&c);
   ealsa_mock_reset(&c);
   config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_INT16;
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h && !drv->use_float(h) && ealsa_mock_format() ==
         (is_little_endian() ? EALSA_FMT_S16_LE : EALSA_FMT_S16_BE),
         "explicit Int16 request did not open an S16 PCM");
   if (h)
      drv->free(h);
   config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_FLOAT;

   {
      static const char *const rejected[] = {
         ",1", "0,bad", "0,0extra", "0,0,1", "4294967296,0", "bogus"
      };
      static const char *const accepted[] = {
         NULL, "", "default", "0", "0,", ",0", "0,0"
      };
      caps_default(&c);
      ealsa_mock_reset(&c);
      for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
      {
         h = drv->init(rejected[i], 48000, 64, &new_rate);
         CHECK(!h, "selector '%s' opened the mock 0,0 device", rejected[i]);
         if (h)
            drv->free(h);
      }
      for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++)
      {
         h = drv->init(accepted[i], 48000, 64, &new_rate);
         CHECK(h, "valid default-device selector failed");
         if (h)
            drv->free(h);
      }
   }

   printf("   a cooperative card: the asked-for rate, float, stereo\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   new_rate = 0;
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed");
   if (!h) { printf("%u failure(s)\n", failures); return 1; }
   printf("      device took %u Hz, %u channels, format %d, period %u, buffer %u frames\n",
         ealsa_mock_rate(), ealsa_mock_channels(), ealsa_mock_format(),
         ealsa_mock_period(), ealsa_mock_buffer());
   CHECK(ealsa_mock_rate() == 48000, "the device was set to %u Hz", ealsa_mock_rate());
   CHECK(new_rate == 48000, "new_rate is %u", new_rate);
   CHECK(ealsa_mock_opened_nonblocking(), "PCM descriptor can block before the bounded poll");
   CHECK(drv->use_float(h), "float was available and not taken");
   CHECK(drv->layout(h) == AUDIO_LAYOUT_STEREO, "layout is 0x%x", drv->layout(h));
   CHECK(ealsa_mock_channels() == 2, "%u channels opened", ealsa_mock_channels());
   /* the buffer has to hold the latency that was asked for: a card
    * settles an interval at its minimum, so a request that is only a
    * range opens the smallest buffer the card has */
   printf("      64 ms asked for; the buffer holds %.1f ms\n",
         ealsa_mock_buffer() * 1000.0 / 48000.0);
   CHECK(ealsa_mock_buffer() * 1000 / 48000 >= 48,
         "a 64 ms request opened a %u-frame buffer, %.1f ms",
         ealsa_mock_buffer(), ealsa_mock_buffer() * 1000.0 / 48000.0);
   /* the driver's idea of the buffer must be the device's */
   CHECK(drv->buffer_size(h) == (size_t)ealsa_mock_buffer() * 2 * sizeof(float),
         "buffer_size reports %u bytes, the device took %u frames of 8",
         (unsigned)drv->buffer_size(h), ealsa_mock_buffer());
   /* the software parameters: never auto-started, never auto-stopped */
   printf("      start threshold %lu (buffer %u), stop threshold %lu, boundary %lu\n",
         ealsa_mock_start_threshold(), ealsa_mock_buffer(),
         ealsa_mock_stop_threshold(), ealsa_mock_boundary());
   CHECK(ealsa_mock_start_threshold() > ealsa_mock_buffer(),
         "the kernel would start the stream by itself");
   CHECK(ealsa_mock_boundary() > 0 && ealsa_mock_boundary() % ealsa_mock_buffer() == 0,
         "the boundary %lu is not a multiple of the buffer %u",
         ealsa_mock_boundary(), ealsa_mock_buffer());
   CHECK(ealsa_mock_stop_threshold() >= ealsa_mock_boundary(),
         "the stream would stop on an underrun");
   drv->free(h);
   CHECK(ealsa_mock_open_fds() == 0, "free left %d descriptor(s) open", ealsa_mock_open_fds());

   printf("   a card with one rate: the frontend is told what it got\n");
   caps_default(&c);
   c.rate_min = c.rate_max = 44100;
   ealsa_mock_reset(&c);
   new_rate = 0;
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed on a 44.1 kHz-only card");
   if (h)
   {
      printf("      asked 48000, device took %u, frontend told %u\n", ealsa_mock_rate(), new_rate);
      CHECK(ealsa_mock_rate() == 44100, "the device runs at %u", ealsa_mock_rate());
      CHECK(new_rate == 44100, "the frontend was told %u: everything would play at the wrong pitch", new_rate);
      drv->free(h);
   }

   printf("   a card without float: s16, and the frame size follows\n");
   caps_default(&c);
   c.allow_float = 0;
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed on an s16-only card");
   if (h)
   {
      CHECK(!drv->use_float(h), "float was reported on a card that refused it");
      CHECK(drv->buffer_size(h) == (size_t)ealsa_mock_buffer() * 2 * sizeof(int16_t),
            "buffer_size %u does not match %u s16 stereo frames",
            (unsigned)drv->buffer_size(h), ealsa_mock_buffer());
      drv->free(h);
   }

   printf("   a card that counts periods its own way\n");
   caps_default(&c);
   c.period_min = 512; c.period_max = 4096; c.period_granularity = 512;
   c.periods_fixed = 2;
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed on a card with its own period sizes (device refused: %s)", ealsa_mock_refine_why());
   if (h)
   {
      printf("      asked a 768-frame period and 4 of them; device gave %u x %u = %u frames\n",
            ealsa_mock_period(), ealsa_mock_buffer() / (ealsa_mock_period() ? ealsa_mock_period() : 1),
            ealsa_mock_buffer());
      CHECK(ealsa_mock_period() % 512 == 0, "the period %u is not the device's multiple", ealsa_mock_period());
      CHECK(ealsa_mock_buffer() * 1000 / 48000 >= 32,
            "on a card with its own grid a 64 ms request opened %.1f ms",
            ealsa_mock_buffer() * 1000.0 / 48000.0);
      /* the driver's own numbers have to be the device's, or every
       * byte count it reports is wrong */
      CHECK(drv->buffer_size(h) == (size_t)ealsa_mock_buffer() * 2 * sizeof(float),
            "buffer_size %u against the device's %u frames",
            (unsigned)drv->buffer_size(h), ealsa_mock_buffer());
      CHECK(drv->write_avail(h) == drv->buffer_size(h),
            "an empty device reports %u of %u bytes free",
            (unsigned)drv->write_avail(h), (unsigned)drv->buffer_size(h));
      drv->free(h);
   }

   printf("   a stereo-only card with 5.1 asked for: stereo, and it says so\n");
   caps_default(&c);
   c.channels_max = 2;
   ealsa_mock_reset(&c);
   want_layout = AUDIO_LAYOUT_5POINT1;
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed when the layout was refused");
   if (h)
   {
      CHECK(ealsa_mock_channels() == 2, "%u channels opened", ealsa_mock_channels());
      CHECK(drv->layout(h) == AUDIO_LAYOUT_STEREO,
            "the driver reports 0x%x on a stereo device", drv->layout(h));
      drv->free(h);
   }

   printf("   a 5.1 card with 5.1 asked for: six channels\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed on a 5.1 card");
   if (h)
   {
      CHECK(ealsa_mock_channels() == 6, "%u channels opened", ealsa_mock_channels());
      CHECK(drv->layout(h) == AUDIO_LAYOUT_5POINT1, "the driver reports 0x%x", drv->layout(h));
      CHECK(drv->buffer_size(h) == (size_t)ealsa_mock_buffer() * 6 * sizeof(float),
            "buffer_size %u is not six channels of %u frames",
            (unsigned)drv->buffer_size(h), ealsa_mock_buffer());
      drv->free(h);
   }
   want_layout = AUDIO_LAYOUT_STEREO;

   {
      /* FL FR FC LFE BL BR SL SR, the frontend's slots 1..8 */
      static const float alsa51[6] = { 1, 2, 5, 6, 3, 4 };
      static const float alsa71[8] = { 1, 2, 5, 6, 3, 4, 7, 8 };
      static const float quad[4]   = { 1, 2, 3, 4 };
      static const float same6[6]  = { 1, 2, 3, 4, 5, 6 };

      caps_default(&c);
      c.channels_min = c.channels_max = 6;
      c.allow_s16 = 0;
      check_order("a float-only six-channel PCM with no stereo mode", drv, &c,
            AUDIO_LAYOUT_7POINT1, 6, AUDIO_LAYOUT_5POINT1, alsa51);

      caps_default(&c);
      c.channels_max = 6;
      check_order("a 5.1 card with 7.1 asked for: 5.1, in ALSA's order", drv, &c,
            AUDIO_LAYOUT_7POINT1, 6, AUDIO_LAYOUT_5POINT1, alsa51);

      caps_default(&c);
      c.channels_max = 4;
      check_order("a quad card with 7.1 asked for: quad", drv, &c,
            AUDIO_LAYOUT_7POINT1, 4, AUDIO_LAYOUT_QUAD, quad);

      caps_default(&c);
      check_order("a 7.1 card with no channel map: ALSA's order", drv, &c,
            AUDIO_LAYOUT_7POINT1, 8, AUDIO_LAYOUT_7POINT1, alsa71);

      /* a USB card's map is its descriptor's, the frontend's own order */
      caps_default(&c);
      c.chmap_n = 6;
      c.chmap[0] = 3; c.chmap[1] = 4; c.chmap[2] = 7;
      c.chmap[3] = 8; c.chmap[4] = 5; c.chmap[5] = 6;
      check_order("a card whose map is FL FR FC LFE RL RR: no permutation", drv, &c,
            AUDIO_LAYOUT_5POINT1, 6, AUDIO_LAYOUT_5POINT1, same6);
      CHECK(ealsa_mock_chmap_reads() == 1, "the map was read %u times", ealsa_mock_chmap_reads());

      caps_default(&c);
      c.chmap_n = 6;
      c.chmap[0] = 3; c.chmap[1] = 4; c.chmap[2] = 7;
      c.chmap[3] = 8; c.chmap[4] = 9; c.chmap[5] = 10;
      check_order("a card whose map puts the pair at the sides: 5.1 (side)", drv, &c,
            AUDIO_LAYOUT_5POINT1, 6, AUDIO_LAYOUT_5POINT1_SURROUND, same6);

      caps_default(&c);
      c.chmap_n = 6;
      c.chmap[0] = 3; c.chmap[1] = 4; c.chmap[2] = 5;
      c.chmap[3] = 6; c.chmap[4] = 7; c.chmap[5] = 8;
      check_order("a card whose map is HDA's FL FR RL RR FC LFE", drv, &c,
            AUDIO_LAYOUT_5POINT1, 6, AUDIO_LAYOUT_5POINT1, alsa51);
   }

   printf("   a card that is not there\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   h = drv->init("3,1", 48000, 64, &new_rate);
   CHECK(h == NULL, "init returned %p for a device that does not exist", h);
   CHECK(ealsa_mock_open_fds() == 0, "a failed init left %d descriptor(s) open", ealsa_mock_open_fds());
   caps_default(&c);
   c.refine_fails = 1;
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h == NULL, "init returned %p for a device with no usable parameters", h);
   CHECK(ealsa_mock_open_fds() == 0, "a refused device left %d descriptor(s) open", ealsa_mock_open_fds());

   printf("   writing: the device gets the frames, and is started once\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed");
   if (h)
   {
      size_t frame_bytes = 2 * sizeof(float);
      size_t chunk       = 256 * frame_bytes;
      size_t sent        = 0;
      CHECK(drv->start(h, false), "start");
      drv->set_nonblock_state(h, false);
      for (i = 0; i < 64; i++)
      {
         ssize_t w = drv->write(h, frame, chunk);
         CHECK(w == (ssize_t)chunk, "write %u returned %ld", (unsigned)i, (long)w);
         if (w > 0) sent += w / frame_bytes;
         ealsa_mock_drain(256);
      }
      printf("      %u frames written, %u reached the device, started %d time(s)\n",
            (unsigned)sent, (unsigned)ealsa_mock_written(), ealsa_mock_started());
      CHECK(ealsa_mock_written() == sent, "%u frames were accepted and %u reached the device",
            (unsigned)sent, (unsigned)ealsa_mock_written());
      CHECK(ealsa_mock_started() == 1, "the stream was not started");
      /* frames_consumed: what the device has played, never more than
       * what it was given */
      {
         size_t played = drv->frames_consumed(h);
         printf("      frames_consumed %u with %u still queued of %u written\n",
               (unsigned)played, (unsigned)ealsa_mock_queued(), (unsigned)ealsa_mock_written());
         CHECK(played == ealsa_mock_written() - ealsa_mock_queued(),
               "frames_consumed %u, device played %u",
               (unsigned)played, (unsigned)(ealsa_mock_written() - ealsa_mock_queued()));
         CHECK(played <= ealsa_mock_written(), "frames_consumed is ahead of what was written");

         CHECK(drv->write(h, frame, chunk) == (ssize_t)chunk, "queue position test frames");
         ealsa_mock_delay_error(EINTR, 1);
         CHECK(drv->frames_consumed(h) == played, "failed delay advanced playback position");
         ealsa_mock_negative_delay_once();
         CHECK(drv->frames_consumed(h) == played, "negative delay advanced position");
         ealsa_mock_drain(32);
         ealsa_mock_delay_error(0, 0);
         CHECK(drv->frames_consumed(h) == played + 32, "position did not resume at the device");
      }

      {
         size_t room = drv->write_avail(h);
         CHECK(room >= chunk, "insufficient room for interrupted readiness test");
         ealsa_mock_delay_error(EINTR, 1);
         CHECK(drv->write_avail(h) == room, "interrupted query hid writable frames");
         ealsa_mock_delay_error(EINTR, 2);
         CHECK(drv->wait_writable(h, chunk) == room, "interrupted wait missed available room");
         ealsa_mock_delay_error(EINTR, 64);
         CHECK(drv->wait_writable(h, chunk) == 0, "readiness retried past its signal budget");
         ealsa_mock_delay_error(0, 0);
      }

      printf("   a full device: non-blocking comes back short, blocking waits\n");
      drv->set_nonblock_state(h, true);
      {
         size_t total = 0; ssize_t w; unsigned tries = 0;
         do { w = drv->write(h, frame, chunk); if (w > 0) total += w; tries++; }
         while (w == (ssize_t)chunk && tries < 256);
         printf("      accepted %u bytes over %u writes before refusing\n", (unsigned)total, tries);
         CHECK(tries < 256, "non-blocking writes never came back short");
         CHECK(drv->write_avail(h) == 0, "a full device reports %u bytes free",
               (unsigned)drv->write_avail(h));
      }
      drv->set_nonblock_state(h, false);
      {
         ssize_t w;
         size_t  before = ealsa_mock_written();
         /* the device is full and not draining: the write has to hand
          * the pass back rather than spin */
         w = drv->write(h, frame, chunk);
         printf("      a blocking write to a full, stalled device returned %ld\n", (long)w);
         CHECK(w >= 0 && w < (ssize_t)chunk, "it took %ld of %u bytes", (long)w, (unsigned)chunk);
         CHECK(ealsa_mock_written() == before, "%u frames went into a full device",
               (unsigned)(ealsa_mock_written() - before));
      }

      {
         unsigned mode;
         ealsa_mock_drain(ealsa_mock_queued());
         for (mode = 0; mode < 2; mode++)
         {
            size_t before = ealsa_mock_written();
            drv->set_nonblock_state(h, mode != 0);
            ealsa_mock_interrupt_writes(3);
            CHECK(drv->write(h, frame, chunk) == (ssize_t)chunk,
                  "interrupted writes failed to complete");
            CHECK(ealsa_mock_written() - before == chunk / frame_bytes,
                  "interrupted writes duplicated or lost frames");
            ealsa_mock_interrupt_writes(16);
            CHECK(drv->write(h, frame, chunk) == 0,
                  "persistent interruptions did not return a short write");
         }
         ealsa_mock_interrupt_writes(0);
      }

      printf("   an underrun is prepared and the frames go out\n");
      {
         int before = ealsa_mock_prepares();
         size_t got;
         ealsa_mock_drain(ealsa_mock_queued());   /* it played everything */
         ealsa_mock_inject_xruns(1, 0);
         got = ealsa_mock_written();
         drv->write(h, frame, chunk);
         printf("      prepares %d -> %d, %u frames written after\n",
               before, ealsa_mock_prepares(), (unsigned)(ealsa_mock_written() - got));
         CHECK(ealsa_mock_prepares() > before, "the device was not prepared after the underrun");
         CHECK(ealsa_mock_written() > got, "nothing reached the device after the underrun");
      }

      {
         int before = ealsa_mock_prepares();
         ealsa_mock_inject_xruns(16, 1);
         CHECK(drv->write(h, frame, chunk) == (ssize_t)frame_bytes,
               "repeated underruns lost the accepted frame");
         CHECK(ealsa_mock_prepares() - before == 8,
               "expected eight prepares without progress");
         ealsa_mock_inject_xruns(1, 1);
         ealsa_mock_fail_next_prepare();
         CHECK(drv->write(h, frame, chunk) == (ssize_t)frame_bytes,
               "failed recovery lost the accepted frame");
         ealsa_mock_inject_xruns(1, 0);
         ealsa_mock_fail_next_prepare();
         CHECK(drv->write(h, frame, chunk) < 0,
               "failed recovery before any transfer did not report an error");
      }

      printf("   stop pauses, start resumes\n");
      CHECK(drv->stop(h), "stop");
      CHECK(ealsa_mock_paused() == 1, "stop did not pause the device");
      CHECK(!drv->alive(h), "alive after stop");
      CHECK(drv->start(h, false), "start");
      CHECK(ealsa_mock_paused() == 0, "start did not resume the device");
      CHECK(drv->alive(h), "not alive after start");
      drv->free(h);
      CHECK(ealsa_mock_open_fds() == 0, "free left a descriptor open");
   }

   printf("   a card that cannot pause: stop drops and start prepares\n");
   caps_default(&c);
   c.can_pause = 0;
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed on a card that cannot pause");
   if (h)
   {
      size_t chunk = 256 * 2 * sizeof(float);
      int prep;
      CHECK(drv->start(h, false), "start");
      drv->write(h, frame, chunk);
      prep = ealsa_mock_prepares();
      CHECK(drv->stop(h), "stop");
      CHECK(ealsa_mock_paused() == 0, "a card that cannot pause was paused");
      CHECK(ealsa_mock_started() == 0, "the stream was left running after stop");
      CHECK(drv->start(h, false), "start after stop");
      CHECK(ealsa_mock_prepares() >= prep, "the stream was not prepared again");
      CHECK(drv->write(h, frame, chunk) > 0, "no audio after a stop and start");
      drv->free(h);
   }

   device_dir_fixture(1);
   printf("   the device list is what the kernel exposes\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   {
      struct audio_device_list *list = (struct audio_device_list*)drv->device_list_new(NULL);
      CHECK(list != NULL, "no device list");
      if (list)
      {
         printf("      %u device(s): %s\n", (unsigned)list->size,
               list->size ? list->entries[0].name : "none");
         CHECK(list->size == 4 && !strcmp(list->entries[0].name, "0,0")
               && !strcmp(list->entries[1].name, "0,2") && !strcmp(list->entries[2].name, "0,12")
               && !strcmp(list->entries[3].name, "10,9"), "incorrect playback device list");
         drv->device_list_free(NULL, list);
      }
      CHECK(ealsa_mock_open_fds() == 0, "the listing left %d descriptor(s) open", ealsa_mock_open_fds());
   }
   device_dir_fixture(0);

   /* The write and wait loops in the states no real card gives on
    * demand. These cases came from tinyalsa_write_test, which drove
    * the driver this one replaced; the loops are new code but the
    * properties are the same, and they are the ones a device that is
    * full, stalled or signalling can break. */
   printf("   the write and wait loops against a device that will not take\n");
   caps_default(&c);
   ealsa_mock_reset(&c);
   h = drv->init("0,0", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed");
   if (h)
   {
      size_t chunk = 256 * 2 * sizeof(float);
      ssize_t w;
      unsigned before;

      CHECK(drv->start(h, false), "start");

      /* Filled first, and then left to stop draining: a device that
       * refuses while still reporting room is not a device. */
      drv->set_nonblock_state(h, true);
      while ((w = drv->write(h, frame, chunk)) == (ssize_t)chunk)
         ;
      ealsa_mock_freeze(1);

      /* A full device, non-blocking: what it managed, and no more. */
      w = drv->write(h, frame, chunk);
      printf("      non-blocking at a device taking nothing: %ld of %u bytes\n",
            (long)w, (unsigned)chunk);
      CHECK(w == 0, "a device taking nothing accepted %ld bytes", (long)w);

      /* Blocking against a device that never signals: bounded. */
      drv->set_nonblock_state(h, false);
      before = ealsa_mock_polls();
      w = drv->write(h, frame, chunk);
      printf("      blocking at a device that never signals: %ld bytes after %u poll(s)\n",
            (long)w, ealsa_mock_polls() - before);
      CHECK(w >= 0 && w < (ssize_t)chunk, "it took %ld of %u bytes", (long)w, (unsigned)chunk);
      CHECK(ealsa_mock_polls() > before, "it never waited on the device at all");

      /* wait_writable at the same device: nothing, within its bound. */
      CHECK(drv->wait_writable(h, chunk) == 0,
            "wait_writable found room at a device taking nothing");

      ealsa_mock_delay_error(ENODEV, 2);
      before = ealsa_mock_polls();
      CHECK(drv->write_avail(h) == 0, "disconnected PCM advertised space");
      CHECK(drv->wait_writable(h, chunk) == 0, "disconnected PCM reported ready");
      CHECK(ealsa_mock_polls() == before, "polled after device loss");
      ealsa_mock_delay_error(0, 0);

      /* A poll cut short by a signal is not a refusal. The device is
       * still full, so the write comes back short either way; what
       * says the signals were retried rather than taken for an answer
       * is that the loop polled past them. */
      ealsa_mock_inject_eintr(3);
      before = ealsa_mock_polls();
      w = drv->write(h, frame, chunk);
      printf("      three signals at a full device: %u poll(s), %ld bytes\n",
            ealsa_mock_polls() - before, (long)w);
      CHECK(ealsa_mock_polls() - before > 3,
            "the write stopped at the first of three signals (%u poll(s))",
            ealsa_mock_polls() - before);

      /* Only one frame fits. Repeated writable notifications for the
       * now-full device must hand the accepted prefix back to the caller. */
      ealsa_mock_freeze(0);
      ealsa_mock_drain(1);
      ealsa_mock_inject_poll(POLLOUT, 32);
      before = ealsa_mock_polls();
      w = drv->write(h, frame, chunk);
      CHECK(w == (ssize_t)(2 * sizeof(float)), "stale readiness: %ld bytes", (long)w);
      CHECK(ealsa_mock_polls() - before == 8,
            "stale readiness: %u consecutive waits", ealsa_mock_polls() - before);

      {
         static const int errors[] = { -EIO, POLLNVAL, POLLHUP | POLLOUT };
         unsigned j;
         for (j = 0; j < sizeof(errors) / sizeof(errors[0]); j++)
         {
            ealsa_mock_inject_poll(errors[j], 8);
            before = ealsa_mock_polls();
            CHECK(drv->wait_writable(h, chunk) == 0, "fatal poll reported space");
            CHECK(ealsa_mock_polls() - before == 1, "readiness retried a fatal poll");

            ealsa_mock_inject_poll(errors[j], 2);
            before = ealsa_mock_polls();
            CHECK(drv->write(h, frame, chunk) < 0, "fatal poll without progress returned success");
            ealsa_mock_drain(1);
            CHECK(drv->write(h, frame, chunk) == (ssize_t)(2 * sizeof(float)),
                  "fatal poll lost the accepted frame");
            CHECK(ealsa_mock_polls() - before == 2, "retried a fatal poll");
         }
      }

      /* The first write on a started device reports what it took, or
       * the caller sends the opening chunk twice. */
      ealsa_mock_reset(&c);
      drv->free(h);
      h = drv->init("0,0", 48000, 64, &new_rate);
      CHECK(h != NULL, "re-init failed");
      if (h)
      {
         drv->set_nonblock_state(h, false);
         drv->start(h, false);
         ealsa_mock_start_error(EIO, 1);
         CHECK(drv->write(h, frame, chunk) < 0, "failed START reported playable frames");
         CHECK(!ealsa_mock_queued(), "failed START left the opening audio queued");
         ealsa_mock_start_error(EINTR, 2);
         w = drv->write(h, frame, chunk);
         printf("      the first write reported %ld of %u bytes\n", (long)w, (unsigned)chunk);
         CHECK(w == (ssize_t)chunk, "the first write reported %ld of %u bytes", (long)w, (unsigned)chunk);
         CHECK(ealsa_mock_started() && ealsa_mock_queued() == chunk / (2 * sizeof(float)),
               "interrupted START did not play exactly one opening chunk");
         drv->free(h);
      }
   }

   if (failures) { printf("%u failure(s)\n", failures); return 1; }
   printf("embedded alsa: the driver negotiates what the card offers and reports it\n");
   return 0;
}
