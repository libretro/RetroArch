/* The ALSA driver's speaker order, against the null PCM.
 *
 * The frontend lays a frame out in ascending speaker-bit order; a card
 * takes its channels in the order its channel map gives, and a PCM
 * with no map in ALSA's own order (FL FR RL RR FC LFE SL SR). The
 * driver has to report the layout the card has and hand it the
 * frontend's channels in the card's order, by write() and through a
 * lent span alike. The map, the channel counts the card takes and the
 * write are scripted with -Wl,--wrap; everything else is the real
 * library. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <alsa/asoundlib.h>
#include <boolean.h>

#include "../../../audio/audio_driver.h"
#include "../../../configuration.h"

extern audio_driver_t audio_alsa;
extern uint32_t test_requested_layout;

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* the card */
static int stereo_float_only;
static unsigned scr_max_channels = 8;
static int      scr_map_n;            /* 0: no map */
static int      scr_map[8];
static int      check_period;
static int      scr_first_short;      /* the first writei takes one frame */
static int      scr_fake_hw;          /* type HW, so the mmap path opens */

/* what reached it */
static unsigned char got[4096];
static size_t        got_bytes;
static unsigned      frame_bytes;

/* Exercise a split at a contiguous-span boundary on the null PCM. */
static int one_frame_spans;
static int refuse_span;
static int refreshed_room = -1;
static snd_pcm_sframes_t startup_avail = -1;
static unsigned startup_calls;

int __real_snd_pcm_start(snd_pcm_t *pcm);
int __wrap_snd_pcm_start(snd_pcm_t *pcm)
{
   if (startup_avail < 0)
      return __real_snd_pcm_start(pcm);
   startup_calls++;
   return 0;
}

snd_pcm_sframes_t __real_snd_pcm_avail_update(snd_pcm_t *);
snd_pcm_sframes_t __wrap_snd_pcm_avail_update(snd_pcm_t *pcm)
{
   if (startup_avail >= 0)
      return startup_avail;
   return refreshed_room >= 0 ? 0 : __real_snd_pcm_avail_update(pcm);
}

snd_pcm_sframes_t __real_snd_pcm_avail(snd_pcm_t *);
snd_pcm_sframes_t __wrap_snd_pcm_avail(snd_pcm_t *pcm)
{
   if (refreshed_room >= 0)
      return refreshed_room;
   return __real_snd_pcm_avail(pcm);
}
static snd_pcm_uframes_t fallback_period, fallback_frames;

snd_pcm_sframes_t __real_snd_pcm_mmap_writei(snd_pcm_t *, const void *, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_mmap_writei(snd_pcm_t *pcm, const void *buf,
      snd_pcm_uframes_t frames)
{
   if (refuse_span)
   {
      snd_pcm_uframes_t buffer;
      CHECK(snd_pcm_get_params(pcm, &buffer, &fallback_period) == 0,
            "could not query the fallback period");
      CHECK(frames <= fallback_period, "fallback staged more than a period");
      if (refreshed_room >= 0)
      {
         size_t offset = fallback_frames * frame_bytes;
         size_t bytes  = frames * frame_bytes;
         CHECK(frames <= (snd_pcm_uframes_t)refreshed_room,
               "fallback staged more than the available frames");
         CHECK(offset + bytes <= got_bytes && !memcmp(buf, got + offset, bytes),
               "fallback samples differ from direct mmap playback");
         refreshed_room = 0;
      }
      fallback_frames += frames;
      return frames;
   }
   return __real_snd_pcm_mmap_writei(pcm, buf, frames);
}
static int prefixed_span;
static uint32_t prefixed_samples[7];
static int commit_error;
static const unsigned char *mapped;
int __real_snd_pcm_mmap_begin(snd_pcm_t *, const snd_pcm_channel_area_t **,
      snd_pcm_uframes_t *, snd_pcm_uframes_t *);
int __wrap_snd_pcm_mmap_begin(snd_pcm_t *pcm, const snd_pcm_channel_area_t **areas,
      snd_pcm_uframes_t *off, snd_pcm_uframes_t *frames)
{
   int rc;
   if (refuse_span)
      return -EAGAIN;
   if (one_frame_spans && *frames > 1)
      *frames = 1;
   rc = __real_snd_pcm_mmap_begin(pcm, areas, off, frames);
   if (!rc && *frames && prefixed_span)
   {
      static snd_pcm_channel_area_t shifted[6];
      unsigned i;
      for (i = 0; i < 6; i++)
      {
         shifted[i] = (*areas)[i];
         shifted[i].addr = prefixed_samples;
         shifted[i].first += prefixed_span == 3 ? 8 : 32;
      }
      if (prefixed_span == 2)
         shifted[1].first = shifted[0].first;
      *areas = shifted;
      CHECK(*off == 0, "prefixed span fixture requires the initial ring offset");
   }
   if (!rc && *frames)
      mapped = (const unsigned char*)(*areas)[0].addr + (*areas)[0].first / 8 + *off * frame_bytes;
   return rc;
}

snd_pcm_sframes_t __real_snd_pcm_mmap_commit(snd_pcm_t *, snd_pcm_uframes_t, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_mmap_commit(snd_pcm_t *pcm, snd_pcm_uframes_t off,
      snd_pcm_uframes_t frames)
{
   size_t bytes = frames * frame_bytes;
   if (commit_error)
   {
      mapped = NULL;
      __real_snd_pcm_mmap_commit(pcm, off, 0);
      return commit_error;
   }
   if (mapped && bytes <= sizeof(got) - got_bytes)
   {
      memcpy(got + got_bytes, mapped, bytes);
      got_bytes += bytes;
   }
   mapped = NULL;
   return __real_snd_pcm_mmap_commit(pcm, off, frames);
}

snd_pcm_chmap_t *__wrap_snd_pcm_get_chmap(snd_pcm_t *pcm)
{
   snd_pcm_chmap_t *m;
   int i;
   (void)pcm;
   if (!scr_map_n)
      return NULL;
   m = (snd_pcm_chmap_t*)malloc(sizeof(*m) + scr_map_n * sizeof(m->pos[0]));
   m->channels = scr_map_n;
   for (i = 0; i < scr_map_n; i++)
      m->pos[i] = scr_map[i];
   return m;
}

int __real_snd_pcm_hw_params_set_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, unsigned int val);
int __wrap_snd_pcm_hw_params_set_channels(snd_pcm_t *pcm, snd_pcm_hw_params_t *p, unsigned int val)
{
   snd_pcm_format_t format;
   if (stereo_float_only && val > 2
         && snd_pcm_hw_params_get_format(p, &format) == 0
         && format == SND_PCM_FORMAT_FLOAT)
      return -EINVAL;
   if (val > scr_max_channels)
      return -EINVAL;
   return __real_snd_pcm_hw_params_set_channels(pcm, p, val);
}

snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t *pcm, const void *buf, snd_pcm_uframes_t size)
{
   static const unsigned char *next;
   if (check_period)
   {
      snd_pcm_uframes_t buffer, period;
      CHECK(snd_pcm_get_params(pcm, &buffer, &period) == 0 && size <= period,
            "writei staged more than a period");
   }
   if (next)
   {
      CHECK(buf == next, "short-write retry did not advance to the remaining samples");
      next = NULL;
   }
   if (scr_first_short && size > 1)
   {
      scr_first_short = 0;
      next = (const unsigned char*)buf + frame_bytes;
      size = 1;
   }
   if (got_bytes + size * frame_bytes <= sizeof(got))
   {
      memcpy(got + got_bytes, buf, size * frame_bytes);
      got_bytes += size * frame_bytes;
   }
   return (snd_pcm_sframes_t)size;
}

static unsigned status_queries;
int __real_snd_pcm_status(snd_pcm_t *pcm, snd_pcm_status_t *status);
int __wrap_snd_pcm_status(snd_pcm_t *pcm, snd_pcm_status_t *status)
{
   status_queries++;
   return __real_snd_pcm_status(pcm, status);
}

snd_pcm_type_t __real_snd_pcm_type(snd_pcm_t *pcm);
snd_pcm_type_t __wrap_snd_pcm_type(snd_pcm_t *pcm)
{
   if (scr_fake_hw)
      return SND_PCM_TYPE_HW;
   return __real_snd_pcm_type(pcm);
}

/* sample k of frame f, from the frontend: f * 10 + k + 1 */
static float sample_at(const unsigned char *p, unsigned idx, bool flt)
{
   if (flt)
   {
      float v;
      memcpy(&v, p + idx * 4, 4);
      return v;
   }
   {
      int16_t v;
      memcpy(&v, p + idx * 2, 2);
      return (float)v;
   }
}

static void fill(unsigned char *p, unsigned frames, unsigned ch, bool flt)
{
   unsigned f, k;
   for (f = 0; f < frames; f++)
      for (k = 0; k < ch; k++)
      {
         float v = (float)(f * 10 + k + 1);
         if (flt)
            memcpy(p + (f * ch + k) * 4, &v, 4);
         else
         {
            int16_t s = (int16_t)v;
            memcpy(p + (f * ch + k) * 2, &s, 2);
         }
      }
}

/* Multiple periods through write(), the first writei short; the card's
 * channel k of frame f must carry frontend slot expect[k] of that
 * frame. */
static void run(const char *what, uint32_t asked, unsigned expect_ch,
      uint32_t expect_layout, const unsigned *expect)
{
   enum { frames = 128 };
   unsigned char in[frames * 8 * 4];
   unsigned new_rate = 0, f, k;
   bool flt;
   void *h;

   printf("   %s\n", what);
   test_requested_layout = asked;
   got_bytes             = 0;
   scr_first_short       = 1;
   h = audio_alsa.init("null", 48000, 4, &new_rate);
   CHECK(h != NULL, "init failed");
   if (!h)
      return;
   flt         = audio_alsa.use_float(h);
   CHECK(audio_alsa.layout(h) == expect_layout, "layout 0x%03x, 0x%03x expected",
         audio_alsa.layout(h), expect_layout);
   frame_bytes = expect_ch * (flt ? 4 : 2);
   check_period = 0;
   for (k = 0; k < expect_ch; k++)
      if (expect[k] != k)
         check_period = 1;
   fill(in, frames, expect_ch, flt);
   CHECK(audio_alsa.write(h, in, frames * frame_bytes) == (ssize_t)(frames * frame_bytes),
         "multi-period write was incomplete");
   CHECK(got_bytes == frames * frame_bytes, "%u bytes reached the card, %u expected",
         (unsigned)got_bytes, frames * frame_bytes);
   for (f = 0; f < frames && got_bytes == frames * frame_bytes; f++)
      for (k = 0; k < expect_ch; k++)
      {
         float v = sample_at(got, f * expect_ch + k, flt);
         CHECK(v == (float)(f * 10 + expect[k] + 1),
               "frame %u, card channel %u carries %g, slot %u expected", f, k, v, expect[k]);
      }
   check_period = 0;
   audio_alsa.free(h);
}

/* The same through a lent span: the frontend writes the frame in its
 * order into the card's buffer, and the commit leaves it in the
 * card's. */
static void run_lend(void)
{
   static const unsigned alsa51[6] = { 0, 1, 4, 5, 2, 3 };
   unsigned new_rate = 0, k;
   void *region = NULL;
   size_t span;
   bool flt;
   void *h;

   printf("   a lent span on a card without a map: permuted in place\n");
   config_get_ptr()->bools.audio_threaded_pipeline = true;
   scr_fake_hw           = 1;
   scr_map_n             = 0;
   scr_max_channels      = 6;
   test_requested_layout = AUDIO_LAYOUT_5POINT1;
   h = audio_alsa.init("null", 48000, 64, &new_rate);
   CHECK(h != NULL, "init failed");
   if (h)
   {
      flt         = audio_alsa.use_float(h);
      frame_bytes = 6 * (flt ? 4 : 2);
      prefixed_span = 2;
      span = audio_alsa.write_begin(h, frame_bytes, &region);
      CHECK(!span && !region, "lent a prefixed area with overlapping channels");
      if (span)
         audio_alsa.write_end(h, 0);
      prefixed_span = 3;
      span = audio_alsa.write_begin(h, frame_bytes, &region);
      CHECK(!span && !region, "lent misaligned prefixed samples");
      if (span)
         audio_alsa.write_end(h, 0);
      prefixed_samples[0] = 0x55aa55aa;
      prefixed_span = 1;
      span = audio_alsa.write_begin(h, frame_bytes, &region);
      CHECK(span == frame_bytes && region == prefixed_samples + 1,
            "did not lend the packed samples after a byte-aligned prefix");
      if (span)
      {
         got_bytes = 0;
         fill(region, 1, 6, flt);
         CHECK(audio_alsa.write_end(h, frame_bytes) == (ssize_t)frame_bytes,
               "prefixed commit failed");
         CHECK(prefixed_samples[0] == 0x55aa55aa && got_bytes == frame_bytes,
               "prefixed commit changed padding or size");
         for (k = 0; k < 6; k++)
            CHECK(sample_at(got, k, flt) == (float)(alsa51[k] + 1),
                  "prefixed channel %u out of order", k);
      }
      prefixed_span = 0;
      span = audio_alsa.write_begin(h, frame_bytes, &region);
      if (!span)
         printf("      [skip] the null PCM lends no span here\n");
      else
      {
         unsigned char input[3 * 6 * sizeof(float)];
         unsigned f;
         snd_pcm_sframes_t capacity = audio_alsa.buffer_size(h) / frame_bytes;
         got_bytes = 0;
         fill((unsigned char*)region, 1, 6, flt);
         startup_avail = capacity + 1;
         CHECK(audio_alsa.write_end(h, frame_bytes) == (ssize_t)frame_bytes,
               "the commit did not take the frame");
         CHECK(!startup_calls, "out-of-range availability started playback");
         startup_avail = -1;
         for (k = 0; k < 6; k++)
         {
            float v = sample_at(got, k, flt);
            CHECK(v == (float)(alsa51[k] + 1),
                  "card channel %u carries %g, slot %u expected", k, v, alsa51[k]);
         }
         got_bytes = 0;
         one_frame_spans = 1;
         fill(input, 3, 6, flt);
         CHECK(audio_alsa.write(h, input, 3 * frame_bytes) == (ssize_t)(3 * frame_bytes),
               "ordinary mmap write did not take three frames");
         one_frame_spans = 0;
         CHECK(got_bytes == 3 * frame_bytes, "expected three frames in direct mmap commits");
         for (f = 0; f < 3; f++)
            for (k = 0; k < 6; k++)
               CHECK(sample_at(got, f * 6 + k, flt) == (float)(f * 10 + alsa51[k] + 1),
                     "wrong mapped sample at frame %u, channel %u", f, k);

         span = audio_alsa.write_begin(h, frame_bytes, &region);
         CHECK(span >= frame_bytes, "could not borrow threshold test frame");
         if (span)
         {
            fill(region, 1, 6, flt);
            startup_calls = 0;
            startup_avail = capacity - capacity / 2;
            CHECK(audio_alsa.write_end(h, frame_bytes) == (ssize_t)frame_bytes,
                  "threshold test commit failed");
            CHECK(startup_calls == 1, "threshold equality did not start playback");
            startup_avail = -1;
         }

         /* Replay the same samples through fallback with room for just
          * the first frame, then resume at the unaccepted suffix. */
         refuse_span = 1;
         audio_alsa.set_nonblock_state(h, true);
         refreshed_room = 1;
         CHECK(audio_alsa.write(h, input, 3 * frame_bytes) == (ssize_t)frame_bytes,
               "fallback did not return the accepted prefix");
         refreshed_room = 2;
         CHECK(audio_alsa.write(h, input + frame_bytes, 2 * frame_bytes) == (ssize_t)(2 * frame_bytes),
               "fallback did not resume the remaining frames");
         CHECK(fallback_frames == 3, "expected three fallback frames");
         refreshed_room = -1;
         fallback_frames = 0;
         audio_alsa.set_nonblock_state(h, false);
         refuse_span = 0;
         span = audio_alsa.write_begin(h, frame_bytes, &region);
         CHECK(span >= frame_bytes, "could not borrow another frame to cancel");
         if (span)
         {
            unsigned before = status_queries;
            CHECK(audio_alsa.write_end(h, 0) == 0, "cancel accepted frames");
            CHECK(status_queries == before, "cancel sampled the playback clock");
         }
         {
            static const int errors[] = { -EAGAIN, -EPIPE, -ENODEV };
            unsigned i;
            for (i = 0; i < sizeof(errors) / sizeof(errors[0]); i++)
            {
               span = audio_alsa.write_begin(h, frame_bytes, &region);
               CHECK(span >= frame_bytes, "could not borrow frame for commit error");
               if (!span)
                  break;
               fill(region, 1, 6, flt);
               commit_error = errors[i];
               CHECK(audio_alsa.write_end(h, frame_bytes) == (commit_error == -ENODEV ? -1 : 0),
                     "incorrect mmap commit result for error %d", commit_error);
               commit_error = 0;
            }
         }
      }
      {
         size_t bytes = audio_alsa.buffer_size(h);
         void *input = calloc(1, bytes);
         CHECK(input && bytes, "could not allocate fallback test input");
         if (input && bytes)
         {
            refuse_span = 1;
            audio_alsa.set_nonblock_state(h, true);
            refreshed_room = 0;
            CHECK(audio_alsa.write(h, input, bytes) == 0 && !fallback_frames,
                  "full PCM attempted a staged transfer");
            refreshed_room = -1;
            audio_alsa.set_nonblock_state(h, false);
            fallback_frames = 0;
            CHECK(audio_alsa.write(h, input, bytes) == (ssize_t)bytes,
                  "fallback did not finish a full buffer");
            CHECK(fallback_frames == bytes / frame_bytes && fallback_frames > fallback_period,
                  "expected multiple fallback periods");
            refuse_span = 0;
         }
         free(input);
      }
      audio_alsa.free(h);
   }
   config_get_ptr()->bools.audio_threaded_pipeline = false;
   scr_fake_hw = 0;
}

int main(void)
{
   static const unsigned same[8]   = { 0, 1, 2, 3, 4, 5, 6, 7 };
   static const unsigned alsa51[6] = { 0, 1, 4, 5, 2, 3 };
   static const unsigned alsa71[8] = { 0, 1, 4, 5, 2, 3, 6, 7 };

   printf("alsa speaker order:\n");

   {
      unsigned rate = 0;
      void *h;
      stereo_float_only = 1;
      config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_FLOAT;
      test_requested_layout = AUDIO_LAYOUT_5POINT1;
      h = audio_alsa.init("null", 48000, 4, &rate);
      CHECK(h && audio_alsa.layout(h) == AUDIO_LAYOUT_5POINT1 && !audio_alsa.use_float(h),
            "lost six-channel S16 playback to stereo float");
      if (h)
         audio_alsa.free(h);
      config_get_ptr()->uints.audio_format_negotiation = AUDIO_FORMAT_NEGOTIATION_INT16;
      stereo_float_only = 0;
   }

   scr_map_n = 0; scr_max_channels = 2;
   run("a stereo card", AUDIO_LAYOUT_5POINT1, 2, AUDIO_LAYOUT_STEREO, same);

   scr_map_n = 0; scr_max_channels = 6;
   run("a 5.1 card without a map, 7.1 asked for: 5.1 in ALSA's order",
         AUDIO_LAYOUT_7POINT1, 6, AUDIO_LAYOUT_5POINT1, alsa51);

   scr_map_n = 0; scr_max_channels = 8;
   run("a 7.1 card without a map: ALSA's order",
         AUDIO_LAYOUT_7POINT1, 8, AUDIO_LAYOUT_7POINT1, alsa71);

   scr_max_channels = 8; scr_map_n = 6;
   scr_map[0] = SND_CHMAP_FL; scr_map[1] = SND_CHMAP_FR; scr_map[2] = SND_CHMAP_RL;
   scr_map[3] = SND_CHMAP_RR; scr_map[4] = SND_CHMAP_FC; scr_map[5] = SND_CHMAP_LFE;
   run("an HDA map, FL FR RL RR FC LFE", AUDIO_LAYOUT_5POINT1, 6, AUDIO_LAYOUT_5POINT1, alsa51);

   scr_map[2] = SND_CHMAP_FC; scr_map[3] = SND_CHMAP_LFE;
   scr_map[4] = SND_CHMAP_SL; scr_map[5] = SND_CHMAP_SR;
   run("a USB map, FL FR FC LFE SL SR: 5.1 (side), as it is",
         AUDIO_LAYOUT_5POINT1, 6, AUDIO_LAYOUT_5POINT1_SURROUND, same);

   scr_max_channels = 4; scr_map_n = 0;
   run("a quad card, 7.1 asked for", AUDIO_LAYOUT_7POINT1, 4, AUDIO_LAYOUT_QUAD, same);

   run_lend();

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("alsa speaker order: the card gets its own order, by write and by lend\n");
   return 0;
}
