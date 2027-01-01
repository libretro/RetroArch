/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2023-2025 - Jesse Talavera-Greenberg
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* Two drivers live here, and a build may have either or both.
 *
 * "alsa" talks to alsa-lib, which is what a desktop Linux has. It is
 * everything below, up to the embedded section.
 *
 * "tinyalsa" talks to the kernel's PCM character devices directly -
 * the ioctls of <sound/asound.h> - and needs no library at all, which
 * is what an embedded build wants. It is the section at the end of
 * this file, under HAVE_TINYALSA, and its includes are its own: a
 * build with only HAVE_TINYALSA never sees an alsa-lib header. */

#include <stdlib.h>
#include <string.h>

#include "../device_list.h"
#include <retro_atomic.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_ALSA
/* Developer instrumentation. Opt in with -DALSA_PLAYBACK_DIAGNOSTICS. */
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
#include <time.h>
#endif
#include <alsa/asoundlib.h>
#include <alsa/pcm.h>
#endif
#include <errno.h>

#include "../audio_driver.h"
#ifdef HAVE_ALSA
#include "../common/alsa.h"
#endif
#include "../../verbosity.h"

#if defined(HAVE_ALSA) || defined(HAVE_TINYALSA)
/* PCM formats negotiated by these drivers have whole-byte frames. */
static INLINE size_t alsa_bytes_to_frames(size_t bytes, unsigned frame_bytes)
{
   return bytes / frame_bytes;
}

static INLINE size_t alsa_frames_to_bytes(size_t frames, unsigned frame_bytes)
{
   return frames * frame_bytes;
}

/* Accept only queue depths consistent with forward playback. */
static INLINE void alsa_update_consumed(uint64_t written, int64_t delay,
      uint64_t *last)
{
   if (delay >= 0 && (uint64_t)delay <= written - *last)
      *last = written - (uint64_t)delay;
}

/* Called at setup. Both backends cap the wait below one second. */
static int alsa_ready_timeout_ms(uint64_t period_frames, unsigned rate,
      unsigned min_ms, unsigned max_ms)
{
   uint64_t ms;
   if (!rate)
      rate = 48000;
   if (period_frames >= rate)
      return (int)max_ms;
   ms = period_frames * 2000 / rate;
   if (ms < min_ms)
      return (int)min_ms;
   return (int)(ms > max_ms ? max_ms : ms);
}
#endif

#ifdef HAVE_ALSA
/* Unrecovered errors in a row that make a device a lost one. */
#define ALSA_LOST_FAILURES 8

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"

typedef struct alsa_microphone_handle
{
   snd_pcm_t *pcm;
   snd_pcm_uframes_t period_frames;
   unsigned frame_bits;
   int timeout_ms;
   bool has_float;
   /* Nonzero while the frontend has the microphone on. Set on the
    * main thread, read by the capture worker. */
   retro_atomic_int_t on;
   retro_atomic_int_t lost; /* set by the reader; the frontend reopens */
   unsigned failures;       /* the reader's: see alsa_microphone_note() */
} alsa_microphone_handle_t;

/* The microphone driver context carries nothing of its own: what
 * init() and free() set up and tear down is ALSA's global state, and
 * the frontend only needs a handle to hand back. The driver itself is
 * that handle. */
extern microphone_driver_t microphone_alsa;

static void *alsa_microphone_init(void)
{
   RARCH_LOG("[ALSA] Using ALSA version %s.\n", snd_asoundlib_version());

   return (void*)&microphone_alsa;
}

static void alsa_microphone_close_mic(void *driver_context, void *mic_context);
static void alsa_microphone_free(void *driver_context)
{
   /* The mic frontend should've closed all mics before calling free(). */
   if (driver_context)
      snd_config_update_free_global();
}

static bool alsa_microphone_start_mic(void *driver_context, void *mic_context);

/* Bounded like the playback side's, and for the same reason: a stalled
 * capture must cost a dropped slice rather than a parked worker. */
#define ALSA_WAIT_READABLE_LAPS 8

/* A stop can race the transition out of PREPARED. Check the frontend
 * flag on both sides of start, as stop may have found nothing to pause. */
static int alsa_microphone_start_prepared(alsa_microphone_handle_t *mic)
{
   int rc;
   if (     !retro_atomic_load_acquire_int(&mic->on)
         || snd_pcm_state(mic->pcm) != SND_PCM_STATE_PREPARED)
      return 0;
   if ((rc = snd_pcm_start(mic->pcm)) < 0)
      return rc;
   if (!retro_atomic_load_acquire_int(&mic->on))
      alsa_stop_pcm(mic->pcm);
   return 0;
}

/* As alsa_note_result() for playback: a plugin whose server is gone may
 * only go on failing, in a state that never reads as disconnected. */
static void alsa_microphone_note(alsa_microphone_handle_t *mic,
      snd_pcm_sframes_t rc)
{
   if (rc >= 0)
      mic->failures = 0;
   else if (rc == -ENODEV || rc == -ENXIO || ++mic->failures >= ALSA_LOST_FAILURES)
      retro_atomic_store_release_int(&mic->lost, 1);
}

static int alsa_microphone_recover(alsa_microphone_handle_t *mic, int err)
{
   int rc = snd_pcm_recover(mic->pcm, err, 1);
   if (rc >= 0)
      rc = alsa_microphone_start_prepared(mic);
   if (rc < 0)
      alsa_microphone_note(mic, rc);
   return rc;
}

static int alsa_microphone_read(void *driver_context, void *mic_context, void *s, size_t len)
{
   snd_pcm_sframes_t size;
   snd_pcm_state_t state;
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   uint8_t *buf                  = (uint8_t*)s;
   snd_pcm_sframes_t read        = 0;
   int errnum                    = 0;
   int  laps                     = ALSA_WAIT_READABLE_LAPS;

   if (!driver_context || !mic || !buf)
      return -1;

   size = alsa_bytes_to_frames(len, mic->frame_bits / 8);
   if (!size || !retro_atomic_load_acquire_int(&mic->on))
      return 0;

   /* A capture the caller has not read in time overruns and stops; one
    * the system suspended stops too. Either is prepared again by
    * snd_pcm_recover() before it can start - snd_pcm_start() refuses
    * it otherwise. A stream the frontend paused, or one that is gone,
    * is not this read's to start. Nothing is logged: this is the
    * frame's read, and the frontend counts the reads that fail. */
   state = snd_pcm_state(mic->pcm);
   if (state != SND_PCM_STATE_RUNNING)
   {
      if (state == SND_PCM_STATE_XRUN)
         errnum = snd_pcm_recover(mic->pcm, -EPIPE, 1);
      else if (state == SND_PCM_STATE_SUSPENDED)
         errnum = snd_pcm_recover(mic->pcm, -ESTRPIPE, 1);
      else if (state != SND_PCM_STATE_PREPARED)
         return -1;

      /* A resume can bring it straight back to RUNNING; only a
       * prepared stream is started. */
      if (errnum >= 0)
         errnum = alsa_microphone_start_prepared(mic);
      if (errnum < 0)
      {
         alsa_microphone_note(mic, errnum);
         return -1;
      }
   }

   while (size && retro_atomic_load_acquire_int(&mic->on))
   {
      /* Capture is opened nonblocking. Drain ready frames directly,
       * including those the worker has already waited for. */
      snd_pcm_sframes_t frames = snd_pcm_readi(mic->pcm, buf, size);
      int rc;
      if (frames > 0)
      {
         alsa_microphone_note(mic, frames);
         read += frames;
         buf  += alsa_frames_to_bytes(frames, mic->frame_bits / 8);
         size -= frames;
         continue;
      }

      if (frames == -EPIPE || frames == -ESTRPIPE || frames == -EINTR)
      {
         if (alsa_microphone_recover(mic, (int)frames) < 0)
            goto error;
         break;
      }
      if (frames < 0 && frames != -EAGAIN)
      {
         alsa_microphone_note(mic, frames);
         goto error;
      }
      if (laps-- <= 0 || !retro_atomic_load_acquire_int(&mic->on))
         break;

      rc = snd_pcm_wait(mic->pcm, mic->timeout_ms);
      if (rc == -EPIPE || rc == -ESTRPIPE || rc == -EINTR)
      {
         if (alsa_microphone_recover(mic, rc) < 0)
            goto error;
      }
      else if (rc < 0)
         goto error;
   }

   return (int)alsa_frames_to_bytes(read, mic->frame_bits / 8);

error:
   /* The caller owns every complete frame read before the failure. */
   return read ? (int)alsa_frames_to_bytes(read, mic->frame_bits / 8) : -1;
}

static bool alsa_microphone_mic_alive(const void *driver_context, const void *mic_context)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   (void)driver_context;

   if (     !mic || !retro_atomic_load_acquire_int(&mic->on)
         || retro_atomic_load_acquire_int(&mic->lost))
      return false;

   /* An overrun or a suspend stops the stream until the next read
    * brings it back, and the frontend asks here before it reads. */
   switch (snd_pcm_state(mic->pcm))
   {
      case SND_PCM_STATE_RUNNING:
      case SND_PCM_STATE_PREPARED:
      case SND_PCM_STATE_XRUN:
      case SND_PCM_STATE_SUSPENDED:
         return true;
      default:
         break;
   }
   return false;
}

static struct audio_device_list *alsa_microphone_device_list_new(const void *data)
{
   return alsa_device_list_type_new("Input");
}

static void alsa_microphone_device_list_free(const void *driver_context, struct audio_device_list *devices)
{
   audio_device_list_free(devices);
   /* Does nothing if devices is NULL */
}

static void *alsa_microphone_open_mic(void *driver_context,
   const char *device,
   unsigned rate,
   unsigned latency,
   unsigned *new_rate)
{
   alsa_stream_info_t info = {0};
   alsa_microphone_handle_t *mic = NULL;

   if (!driver_context) /* If we weren't given a valid ALSA context... */
      return NULL;

   /* If the microphone context couldn't be allocated... */
   if (!(mic = (alsa_microphone_handle_t*)calloc(1, sizeof(alsa_microphone_handle_t))))
      return NULL;
   retro_atomic_int_init(&mic->on, 0);
   retro_atomic_int_init(&mic->lost, 0);

   /* channels hardcoded to 1, because we only support mono mic input */
   if (alsa_init_pcm(&mic->pcm, device, SND_PCM_STREAM_CAPTURE, rate, latency, 1,
            &info, new_rate, SND_PCM_NONBLOCK) < 0)
      goto error;

   mic->period_frames = info.period_frames;
   mic->frame_bits    = info.frame_bits;
   mic->has_float     = info.has_float;
   mic->timeout_ms    = alsa_ready_timeout_ms(info.period_frames, info.rate, 20, 200);
   return mic;

error:
   RARCH_ERR("[ALSA] Failed to initialize microphone.\n");

   alsa_microphone_close_mic(driver_context, mic);

   return NULL;

}
static void alsa_microphone_close_mic(void *driver_context, void *mic_context)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   (void)driver_context;

   if (mic)
   {
      alsa_free_pcm(mic->pcm);
      free(mic);
   }
}

static bool alsa_microphone_start_mic(void *driver_context, void *mic_context)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   bool started;
   if (!mic)
      return false;
   started = alsa_start_pcm(mic->pcm);
   if (started)
      retro_atomic_store_release_int(&mic->lost, 0);
   retro_atomic_store_release_int(&mic->on, started);
   return started;
}

static bool alsa_microphone_stop_mic(void *driver_context, void *mic_context)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   if (!mic)
      return false;
   retro_atomic_store_release_int(&mic->on, 0);
   return alsa_stop_pcm(mic->pcm);
}

/* Sleeps until the microphone has samples, then says how many. The
 * counterpart of alsa_wait_writable(): snd_pcm_avail() on a capture
 * stream reports frames ready to read rather than room to write.
 * Unlike playback, it never starts a prepared stream: the capture
 * worker calls this while the core has the microphone off, and
 * starting it here would record anyway. Bounded by
 * two periods per wait and ALSA_WAIT_READABLE_LAPS waits, so a device
 * that has stopped delivering returns 0 and the caller retries later
 * rather than parking the capture thread. */
static size_t alsa_microphone_wait_readable(void *driver_context,
      void *mic_context, size_t len)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   snd_pcm_sframes_t want;
   int laps       = ALSA_WAIT_READABLE_LAPS;

   if (!mic || !mic->pcm)
      return 0;

   want = alsa_bytes_to_frames(len, mic->frame_bits / 8);
   if (want > (snd_pcm_sframes_t)mic->period_frames)
      want = (snd_pcm_sframes_t)mic->period_frames;

   for (;;)
   {
      int rc;
      snd_pcm_sframes_t avail = snd_pcm_avail(mic->pcm);

      if (avail == -EPIPE || avail == -ESTRPIPE || avail == -EINTR)
      {
         if (alsa_microphone_recover(mic, (int)avail) < 0)
            return 0;
         if (--laps < 0)
            return 0;
         continue;
      }
      if (avail < 0)
      {
         alsa_microphone_note(mic, avail);
         return 0;
      }
      if (avail >= want)
         return alsa_frames_to_bytes(avail, mic->frame_bits / 8);

      rc = snd_pcm_wait(mic->pcm, mic->timeout_ms);
      if (rc == 0)
         return 0;
      if (rc == -EPIPE || rc == -ESTRPIPE || rc == -EINTR)
      {
         if (alsa_microphone_recover(mic, rc) < 0)
            return 0;
      }
      else if (rc < 0)
         return 0;

      if (--laps < 0)
         return 0;
   }
}

static bool alsa_microphone_mic_use_float(const void *driver_context, const void *mic_context)
{
   alsa_microphone_handle_t *mic = (alsa_microphone_handle_t*)mic_context;
   return mic->has_float;
}

microphone_driver_t microphone_alsa = {
        alsa_microphone_init,
        alsa_microphone_free,
        alsa_microphone_read,
        "alsa",
        alsa_microphone_device_list_new,
        alsa_microphone_device_list_free,
        alsa_microphone_open_mic,
        alsa_microphone_close_mic,
        alsa_microphone_mic_alive,
        alsa_microphone_start_mic,
        alsa_microphone_stop_mic,
        alsa_microphone_mic_use_float,
        alsa_microphone_wait_readable
};
#endif

#ifdef HAVE_RAC3
#include <formats/rac3.h>
#include <formats/iec61937.h>
#include <limits.h>
#define ALSA_AC3_FRAMES (IEC61937_AC3_BURST_BYTES / 4)
#define ALSA_AC3_STOPPED INT_MIN


typedef struct
{
   rac3_encoder_t *encoder;
   unsigned stride;
   snd_pcm_uframes_t capacity;
   uint8_t *encoded;
   size_t encoded_size;
   unsigned fill, pending;
   /* Gathered input frames, negative pending carrier frames, or ALSA_AC3_STOPPED. */
   retro_atomic_int_t buffered;
   float input[];
} alsa_ac3_t;

#endif

typedef struct alsa
{
#ifdef HAVE_RAC3
   alsa_ac3_t *ac3;
#endif
   snd_pcm_t *pcm;
   /* The frontend's frames in the device's channel order, where the
    * two differ and the write is not lent (stream_info.permute). */
   uint8_t *stage;
   snd_pcm_uframes_t stage_frames;
   alsa_stream_info_t stream_info;
   int ready_timeout_ms;
   int write_timeout_ms;
   uint32_t requested_layout;
   /* Frames snd_pcm_writei() accepted since open; less what the device
    * still holds, it is what the device has consumed. */
   uint64_t frames_written;
   uint64_t last_consumed;
   uint64_t presentation_epoch, presentation_first;
   /* Xruns the device reported on the write path: -EPIPE is the
    * device having run out of audio, which -EINTR and -ESTRPIPE
    * beside it are not. */
   retro_atomic_size_t underruns;
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
   /* Playback writer totals, reported after the writer stops. */
   uint64_t mapped_frames, copied_mmap_frames, writei_frames;
   uint64_t recovered_xruns, wake_samples;
   uint64_t xrun_start_us, max_restart_us, timed_restarts;
   snd_pcm_uframes_t max_wake_avail;
#endif
   /* Where the outstanding lend sits in the device's buffer. */
   snd_pcm_uframes_t lend_off;
   void *lend_region;
   bool nonblock;
   /* Stopped, as the frontend sees it: alive() is its inverse. Held
    * says how: the stream paused with its buffer kept, or dropped,
    * its buffer discarded, to be prepared again on start. */
   bool is_paused;
   bool held;

   /* The device clock, fitted from what snd_pcm_status() reports.
    *
    * frames_consumed() below is this driver's own write count less
    * what the device still holds - close, and what the sink estimator
    * has always used, but an inference either way. snd_pcm_status()
    * hands over the delay and a timestamp for it in one snapshot, and
    * the slope of position against that timestamp is the rate the
    * hardware is really running at.
    *
    * Where the driver fills in an audio timestamp as well - the DMA or
    * link clock, which is the hardware counting itself rather than
    * anything inferred - the ratio of that against the system
    * timestamp is the same number more directly, and it is taken in
    * preference. Plenty of devices leave it at zero; the null PCM
    * does, which is what the harness sees.
    *
    * A fit over every sample, not two points: noise on a single anchor
    * divides by the window and reads as drift, fifty parts per million
    * for half a millisecond at a ten-second window. Sums in seconds
    * and frames relative to the anchor, because a fit on raw
    * nanoseconds loses its answer to cancellation.
    *
    * Sampled from the writer thread, which is the only thread that
    * touches any of it. Nothing here feeds rate control. */
   uint64_t clk_anchor_pos;
   uint64_t clk_anchor_ns;
   int      clk_have_anchor;
   double   clk_sx, clk_sy, clk_sxx, clk_sxy, clk_n;
   int      clk_ppm;
   int      clk_valid;
   /* The same from the audio timestamp, where the driver provides one. */
   uint64_t clk_a_anchor_audio_ns;
   uint64_t clk_a_anchor_sys_ns;
   int      clk_a_have_anchor;
   double   clk_a_sx, clk_a_sy, clk_a_sxx, clk_a_sxy, clk_a_n;
   int      clk_a_ppm;
   int      clk_a_valid;
   /* Raised wherever the device stops and starts again - a pause, a
    * resume, an xrun recovery - from whichever thread that happens on.
    * Its position stood still meanwhile while time did not, so both
    * fits start again from the writer's next sample; the last
    * published estimate stands until the new window publishes one. */
   retro_atomic_int_t clk_rebase;
   retro_atomic_int_t lost; /* set by the writer, read by alsa_lost() */
   unsigned failures;       /* the writer's: see alsa_note_result() */
} alsa_t;

static void alsa_presentation_reset(alsa_t *alsa)
{
   if (alsa->presentation_epoch != (uint64_t)-1)
      alsa->presentation_epoch++;
   alsa->presentation_first = alsa->frames_written;
}

#ifdef ALSA_PLAYBACK_DIAGNOSTICS
static uint64_t alsa_monotonic_us(void)
{
#ifdef CLOCK_MONOTONIC
   struct timespec ts;
   if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
      return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
   return 0;
}

static void alsa_note_restart(alsa_t *alsa)
{
   if (alsa->xrun_start_us)
   {
      uint64_t now = alsa_monotonic_us();
      if (now >= alsa->xrun_start_us)
      {
         uint64_t elapsed = now - alsa->xrun_start_us;
         if (elapsed > alsa->max_restart_us)
            alsa->max_restart_us = elapsed;
         alsa->timed_restarts++;
      }
      alsa->xrun_start_us = 0;
   }
}

#endif
/* What a transfer or a recovery came back with. A removed device says so;
 * a plugin whose server is gone may only go on failing. */
static void alsa_note_result(alsa_t *alsa, snd_pcm_sframes_t rc)
{
   if (rc >= 0)
      alsa->failures = 0;
   else if (rc == -ENODEV || rc == -ENXIO || ++alsa->failures >= ALSA_LOST_FAILURES)
      retro_atomic_store_release_int(&alsa->lost, 1);
}

static int alsa_recover(alsa_t *alsa, int err)
{
   int rc;
   retro_atomic_store_release_int(&alsa->clk_rebase, 1);
   if (err != -EINTR) alsa_presentation_reset(alsa);
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
   if (err == -EPIPE)
   {
      if (!alsa->xrun_start_us)
         alsa->xrun_start_us = alsa_monotonic_us();
      retro_atomic_fetch_add_size(&alsa->underruns, 1);
      rc = snd_pcm_recover(alsa->pcm, err, 1);
      if (rc >= 0)
         alsa->recovered_xruns++;
      else
         alsa_note_result(alsa, rc);
      return rc;
   }
#endif
   if ((rc = snd_pcm_recover(alsa->pcm, err, 1)) < 0)
      alsa_note_result(alsa, rc);
   return rc;
}

/* The layout the device actually has, from its channel map or ALSA's
 * order for its count; the requested one where neither gave one;
 * stereo where the device would not open wider. */
static uint32_t alsa_layout(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   if (!alsa || alsa->stream_info.channels <= 2)
      return AUDIO_LAYOUT_STEREO;
   if (alsa->stream_info.layout)
      return alsa->stream_info.layout;
   if (alsa->stream_info.channels == audio_layout_channels(alsa->requested_layout))
      return alsa->requested_layout;
   return AUDIO_LAYOUT_STEREO;
}

static bool alsa_use_float(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   return alsa->stream_info.has_float;
}

#ifdef HAVE_RAC3
/* Each complete carrier burst frees the gather buffer for another
 * input block. A short carrier write leaves that buffer unavailable
 * to the next write until the pending burst has drained. */
static size_t alsa_ac3_input_frames(size_t carrier_room)
{
   return carrier_room - carrier_room % ALSA_AC3_FRAMES + ALSA_AC3_FRAMES;
}

static bool alsa_ac3_open_carrier(alsa_t *alsa, const char *name, unsigned rate,
      unsigned latency, snd_pcm_uframes_t *capacity, snd_pcm_uframes_t *period)
{
   if (snd_pcm_open(&alsa->pcm, name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK
          | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT) < 0 ||
       snd_pcm_set_params(alsa->pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
          2, rate, 0, (latency < 64 ? 64 : latency) * 1000) < 0 ||
       snd_pcm_get_params(alsa->pcm, capacity, period) < 0 || *capacity < ALSA_AC3_FRAMES)
      return false;
   {
      snd_pcm_sw_params_t *sw;
      snd_pcm_sw_params_alloca(&sw);
      if (snd_pcm_sw_params_current(alsa->pcm, sw) < 0 ||
          snd_pcm_sw_params_set_start_threshold(alsa->pcm, sw, ALSA_AC3_FRAMES) < 0 ||
          snd_pcm_sw_params(alsa->pcm, sw) < 0)
      {
         return false;
      }
   }
   return true;
}

static bool alsa_ac3_init(alsa_t *alsa, const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   char name[256];
   uint32_t layout = alsa->requested_layout;
   unsigned channels, kbps;
   snd_pcm_uframes_t capacity, period;
   rac3_encoder_t *encoder;
   size_t encoded_size;
   alsa_ac3_t *a;
   if (rate != 32000 && rate != 44100)
      rate = 48000;
   if (!alsa_ac3_device(device, rate, name, sizeof(name)))
   {
      RARCH_ERR("[ALSA AC-3] Select an iec958, spdif or hdmi playback device.\n");
      return false;
   }
   if (layout == AUDIO_LAYOUT_5POINT1 || layout == AUDIO_LAYOUT_7POINT1)
      layout = AUDIO_LAYOUT_5POINT1_SURROUND;
   channels = audio_layout_channels(layout);
   if (!channels || channels > 6)
      return false;
   if (latency > UINT_MAX / 1000)
      return false;
   if (!alsa_ac3_open_carrier(alsa, name, rate, latency, &capacity, &period))
   {
      if (rate == 48000)
         goto carrier_error;
      RARCH_LOG("[ALSA AC-3] %s refused %u Hz; trying 48000 Hz.\n", name, rate);
      if (alsa->pcm)
         snd_pcm_close(alsa->pcm);
      alsa->pcm = NULL;
      rate = 48000;
      if (!alsa_ac3_device(device, rate, name, sizeof(name)) ||
          !alsa_ac3_open_carrier(alsa, name, rate, latency, &capacity, &period))
         goto carrier_error;
   }
   kbps = channels >= 5 ? 640 : channels >= 3 ? 448 : 256;
   encoder = rac3_encoder_new(rate, layout == AUDIO_LAYOUT_QUAD
         ? AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT
         : layout, kbps);
   if (!encoder)
      return false;
   encoded_size = rac3_encoder_frame_bytes(encoder);
   a = (alsa_ac3_t*)calloc(1, sizeof(*a) +
         ALSA_AC3_FRAMES * channels * sizeof(float) + encoded_size);
   if (!a)
   {
      rac3_encoder_free(encoder);
      return false;
   }
   alsa->ac3       = a;
   a->encoder      = encoder;
   a->capacity     = capacity;
   a->stride       = channels * sizeof(float);
   a->encoded      = (uint8_t*)(a->input + ALSA_AC3_FRAMES * channels);
   a->encoded_size = encoded_size;
   retro_atomic_int_init(&a->buffered, 0);
   if (new_rate)
      *new_rate = rate;
   alsa->stream_info.channels = channels;
   alsa->stream_info.layout = layout;
   alsa->stream_info.has_float = true;
   alsa->stream_info.rate = rate;
   alsa->stream_info.frame_bits = a->stride * 8;
   alsa->stream_info.period_frames = period;
   alsa->stream_info.buffer_frames = a->capacity;
   alsa->stream_info.buffer_size = alsa_ac3_input_frames(a->capacity) * a->stride;
   return true;

carrier_error:
   RARCH_ERR("[ALSA AC-3] Could not configure %s for the %u Hz carrier.\n", name, rate);
   return false;
}

/* Return positive once the whole burst is queued, zero under backpressure.
 * A prepare discards the old carrier fragment: restart at the preamble. */
static int alsa_ac3_flush(alsa_t *alsa)
{
   alsa_ac3_t *a = alsa->ac3;
   unsigned retries = 0;
   while (a->pending)
   {
      snd_pcm_sframes_t n = snd_pcm_writei(alsa->pcm,
            (uint8_t*)a->input + (ALSA_AC3_FRAMES - a->pending) * 4, a->pending);
      if (n > 0)
      {
         alsa->frames_written += (uint64_t)n;
         alsa_note_result(alsa, n);
         a->pending -= (unsigned)n;
         continue;
      }
      if (!n || n == -EAGAIN)
      {
         if (alsa->nonblock || retries++ >= 3)
            return 0;
         n = snd_pcm_wait(alsa->pcm, 100);
         if (!n)
            return 0;
         if (n > 0 || n == -EINTR)
            continue;
      }
      else if (n == -EINTR)
      {
         if (retries++ >= 3)
            return 0;
         continue;
      }
      if (n != -EPIPE && n != -ESTRPIPE)
      {
         alsa_note_result(alsa, n);
         return -1;
      }
      if (n == -EPIPE)
         retro_atomic_fetch_add_size(&alsa->underruns, 1);
      if ((n = snd_pcm_prepare(alsa->pcm)) < 0)
      {
         alsa_note_result(alsa, n);
         return -1;
      }
      a->pending = ALSA_AC3_FRAMES;
      if (retries++ >= 3)
         return 0;
   }
   return 1;
}

static ssize_t alsa_ac3_write(alsa_t *alsa, const void *buf, size_t len)
{
   alsa_ac3_t *a = alsa->ac3;
   const uint8_t *src = (const uint8_t*)buf;
   size_t done = 0;
   int rc = 1;
   if (alsa->is_paused || len < a->stride)
      return 0;
   while (!alsa->is_paused)
   {
      const float *pcm = a->input;
      size_t take, bytes;
      if (a->pending && (rc = alsa_ac3_flush(alsa)) <= 0)
         break;
      take = (len - done) / a->stride;
      if (!take)
         break;
      if (take > ALSA_AC3_FRAMES - a->fill)
         take = ALSA_AC3_FRAMES - a->fill;
      bytes = take * a->stride;
      if (take == ALSA_AC3_FRAMES && !((uintptr_t)(src + done) % sizeof(float)))
         pcm = (const float*)(src + done);
      else if (src + done != (uint8_t*)a->input + a->fill * a->stride)
         memcpy((uint8_t*)a->input + a->fill * a->stride, src + done, bytes);
      a->fill += (unsigned)take;
      if (a->fill == ALSA_AC3_FRAMES)
      {
         size_t n = rac3_encode_frame(a->encoder, pcm, a->encoded, a->encoded_size);
         a->fill = 0;
         /* The encoder has consumed the input. Even a mono block of
          * floats holds one burst, and no new input is lent or copied
          * here until the pending carrier frames have drained. */
         if (!n || !iec61937_wrap_ac3(a->encoded, n, 0, (uint8_t*)a->input,
                  (size_t)ALSA_AC3_FRAMES * a->stride))
         {
            rc = -1;
            break;
         }
         a->pending = ALSA_AC3_FRAMES;
      }
      done += bytes;
   }
   retro_atomic_store_release_int(&a->buffered, a->pending ? -(int)a->pending : (int)a->fill);
   return !done && rc < 0 ? -1 : (ssize_t)done;
}

static size_t alsa_ac3_avail(alsa_t *alsa, bool *can_wait)
{
   alsa_ac3_t *a = alsa->ac3;
   snd_pcm_sframes_t n;
   int buffered = retro_atomic_load_acquire_int(&a->buffered);
   if (buffered == ALSA_AC3_STOPPED)
      return 0;
   n = snd_pcm_avail_update(alsa->pcm);
   if (n == -EPIPE || n == -ESTRPIPE)
   {
      n = a->capacity;
      if (buffered < 0)
         buffered = -ALSA_AC3_FRAMES; /* recovery restarts at the preamble */
   }
   else if (n < 0)
   {
      if (can_wait)
         *can_wait = n == -EAGAIN || n == -EINTR;
      return 0;
   }
   else if ((snd_pcm_uframes_t)n > a->capacity)
      n = a->capacity;
   if (buffered < 0)
   {
      if (n < -buffered)
         return 0;
      n += buffered;
      buffered = 0;
   }
   return (alsa_ac3_input_frames((size_t)n) - buffered) * a->stride;
}

static size_t alsa_ac3_wait(alsa_t *alsa, size_t len)
{
   alsa_ac3_t *a = alsa->ac3;
   size_t avail;
   bool can_wait = true;
   if (alsa->is_paused)
      return 0;
   /* The device writer also drives a short carrier transfer to completion
    * when the frontend waits before its next PCM submission. */
   if (a->pending)
   {
      int rc = alsa_ac3_flush(alsa);
      retro_atomic_store_release_int(&a->buffered, -(int)a->pending);
      if (rc <= 0)
         return 0;
   }
   avail = alsa_ac3_avail(alsa, &can_wait);
   if (avail < len && !alsa->nonblock && can_wait)
   {
      int rc = snd_pcm_wait(alsa->pcm, 100);
      /* An xrun can be recovered by the writer. A disconnected device
       * cannot accept input even if the gather buffer still has room. */
      if (rc < 0 && rc != -EPIPE && rc != -ESTRPIPE && rc != -EINTR)
         return 0;
      avail = alsa_ac3_avail(alsa, NULL);
   }
   return avail;
}

static size_t alsa_ac3_begin(alsa_t *alsa, size_t len, void **region)
{
   alsa_ac3_t *a = alsa->ac3;
   size_t frames = len / a->stride;
   *region = NULL;
   if (alsa->is_paused || a->pending || !frames)
      return 0;
   if (frames > ALSA_AC3_FRAMES - a->fill)
      frames = ALSA_AC3_FRAMES - a->fill;
   *region = (uint8_t*)a->input + a->fill * a->stride;
   return frames * a->stride;
}

static ssize_t alsa_ac3_end(alsa_t *alsa, size_t len)
{
   alsa_ac3_t *a = alsa->ac3;
   if (!len)
      return 0;
   return alsa_ac3_write(alsa, (uint8_t*)a->input + a->fill * a->stride, len);
}

#endif

static void alsa_free(void *data);
static void alsa_clock_sample(alsa_t *alsa);
static void *alsa_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   alsa_t *alsa = (alsa_t*)calloc(1, sizeof(alsa_t));

   if (!alsa)
   {
      RARCH_ERR("[ALSA] Failed to allocate driver context.\n");
      return NULL;
   }
   retro_atomic_int_init(&alsa->lost, 0);

   RARCH_LOG("[ALSA] Using ALSA version %s.\n", snd_asoundlib_version());

   alsa->requested_layout = audio_driver_requested_layout();
   if (device && !strncmp(device, "ac3:", 4))
   {
#ifdef HAVE_RAC3
      if (alsa_ac3_init(alsa, device + 4, rate, latency, new_rate))
         return alsa;
#else
      RARCH_ERR("[ALSA] AC-3 encoding is unavailable in this build.\n");
#endif
      goto error;
   }
   if (alsa_init_pcm(&alsa->pcm, device, SND_PCM_STREAM_PLAYBACK, rate,
            latency, audio_layout_channels(alsa->requested_layout),
            &alsa->stream_info, new_rate, SND_PCM_NONBLOCK) < 0)
      goto error;

   alsa->ready_timeout_ms = alsa_ready_timeout_ms(alsa->stream_info.period_frames,
         alsa->stream_info.rate, 20, 200);
   alsa->write_timeout_ms = 100;
   if (alsa->stream_info.buffer_frames && alsa->stream_info.rate)
      alsa->write_timeout_ms = (int)((uint64_t)alsa->stream_info.buffer_frames
            * 1000 / alsa->stream_info.rate) + 1;

   if (alsa->stream_info.permute)
   {
      alsa->stage_frames = alsa->stream_info.buffer_frames;
      if (!alsa->stage_frames)
         alsa->stage_frames = 1024;
      /* Drain one reordered period at a time for writei and mmap fallback. */
      if (alsa->stream_info.period_frames
            && alsa->stream_info.period_frames < alsa->stage_frames)
         alsa->stage_frames = alsa->stream_info.period_frames;
      if (!(alsa->stage = (uint8_t*)malloc(alsa->stage_frames
                  * (alsa->stream_info.frame_bits / 8))))
         goto error;
   }

   return alsa;

error:
   RARCH_ERR("[ALSA] Failed to initialize.\n");

   alsa_free(alsa);

   return NULL;
}

/* Stopped is a state of this driver, not of the hardware: alive() is
 * false after stop() and true after start() on every device. A device
 * that can pause holds its buffer across the stop; one that cannot,
 * or whose pause fails when asked - a USB gadget, the Pulse and
 * PipeWire plugins - has its buffer dropped, and the stream is
 * prepared again on start and started by the first write. The
 * frontend's ring is the source of truth for what was queued. */
static bool alsa_start(void *data, bool is_shutdown)
{
   alsa_t *alsa = (alsa_t*)data;
   int ret;
   if (!alsa->is_paused)
      return true;

   if (alsa->held)
      ret = snd_pcm_pause(alsa->pcm, 0);
   else
   {
      alsa_presentation_reset(alsa);
      ret = snd_pcm_prepare(alsa->pcm);
   }
   if (ret < 0)
   {
      RARCH_ERR("[ALSA] Failed to %s: %s.\n",
            alsa->held ? "unpause" : "prepare", snd_strerror(ret));
      return false;
   }
   alsa->is_paused = false;
#ifdef HAVE_RAC3
   if (alsa->ac3)
      retro_atomic_store_release_int(&alsa->ac3->buffered, 0);
#endif
   alsa->held      = false;
   retro_atomic_store_release_int(&alsa->clk_rebase, 1);
   return true;
}

static size_t alsa_write_begin(void *data, size_t len, void **region);

static int alsa_start_queued_pcm(snd_pcm_t *pcm)
{
   unsigned retries = 0;
   int rc;
   do
      rc = snd_pcm_start(pcm);
   while (rc == -EINTR && retries++ < 8);
   return rc;
}

static void alsa_mmap_start_if_ready(alsa_t *alsa)
{
   if (snd_pcm_state(alsa->pcm) == SND_PCM_STATE_PREPARED)
   {
      snd_pcm_sframes_t avail = snd_pcm_avail_update(alsa->pcm);
      if (     avail >= 0
            && (snd_pcm_uframes_t)avail <= alsa->stream_info.buffer_frames
               - alsa->stream_info.start_frames)
         alsa_start_queued_pcm(alsa->pcm);
   }
}

/* Only the current write owns these staged frames. A short transfer
 * consumes a prefix, and EAGAIN leaves the entire suffix available. */
typedef struct
{
   const uint8_t *next;
   snd_pcm_uframes_t remaining;
} alsa_staged_write_t;

static INLINE snd_pcm_sframes_t alsa_writei(alsa_t *alsa, const void *buf,
      snd_pcm_uframes_t size, alsa_staged_write_t *stage)
{
   snd_pcm_sframes_t frames;
   if (alsa->stream_info.permute)
   {
      if (!stage->remaining)
      {
         /* For a packed mmap span, reorder straight into the PCM. Keep
          * the staged path for devices that cannot lend this region. */
         if (alsa->stream_info.mmap)
         {
            size_t fb = alsa->stream_info.frame_bits / 8;
            void *region;
            size_t bytes = alsa_write_begin(alsa, size * fb, &region);
            if (bytes)
            {
               snd_pcm_uframes_t count = bytes / fb;
               audio_layout_permute(region, buf, count,
                     alsa->stream_info.channels, alsa->stream_info.order,
                     alsa->stream_info.has_float ? sizeof(float) : sizeof(int16_t));
               frames = snd_pcm_mmap_commit(alsa->pcm, alsa->lend_off, count);
               if (frames > 0)
               {
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
                  alsa->mapped_frames += frames;
#endif
                  alsa_mmap_start_if_ready(alsa);
               }
               return frames ? frames : -EAGAIN;
            }
            /* A refused span can mean a stale hardware position. Refresh
             * it before reordering only what the fallback can accept. */
            frames = snd_pcm_avail(alsa->pcm);
            if (frames <= 0)
               return frames ? frames : -EAGAIN;
            if (size > (snd_pcm_uframes_t)frames)
               size = (snd_pcm_uframes_t)frames;
         }
         if (size > alsa->stage_frames)
            size = alsa->stage_frames;
         audio_layout_permute(alsa->stage, buf, size,
               alsa->stream_info.channels, alsa->stream_info.order,
               alsa->stream_info.has_float ? sizeof(float) : sizeof(int16_t));
         stage->next      = alsa->stage;
         stage->remaining = size;
      }
      buf  = stage->next;
      size = stage->remaining;
   }
   if (alsa->stream_info.mmap)
      frames = snd_pcm_mmap_writei(alsa->pcm, buf, size);
   else
      frames = snd_pcm_writei(alsa->pcm, buf, size);
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
   if (frames > 0)
   {
      if (alsa->stream_info.mmap)
         alsa->copied_mmap_frames += frames;
      else
         alsa->writei_frames += frames;
   }
#endif
   if (stage->remaining && frames > 0)
   {
      stage->next      += alsa_frames_to_bytes(frames, alsa->stream_info.frame_bits / 8);
      stage->remaining -= frames;
   }
   /* A PCM that accepts nothing needs the same bounded wait or short
    * return as EAGAIN. Retrying immediately cannot advance the cursor. */
   return frames ? frames : -EAGAIN;
}

static ssize_t alsa_write(void *data, const void *buf_, size_t len)
{
   alsa_staged_write_t stage = { NULL, 0 };
   ssize_t _len = 0;
   alsa_t *alsa           = (alsa_t*)data;
   const uint8_t *buf     = (const uint8_t*)buf_;
   snd_pcm_sframes_t size = alsa_bytes_to_frames(len, alsa->stream_info.frame_bits / 8);

#ifdef HAVE_RAC3
   if (alsa->ac3)
      return alsa_ac3_write(alsa, buf_, len);
#endif
   /* Workaround buggy menu code.
    * If a write happens while we're paused, we might never progress. */
   if (alsa->is_paused && !alsa_start(alsa, false))
      return -1;

   if (alsa->nonblock)
   {
      while (size)
      {
         snd_pcm_sframes_t frames = alsa_writei(alsa, buf, size, &stage);

         if (frames == -EPIPE || frames == -EINTR || frames == -ESTRPIPE)
         {
#ifndef ALSA_PLAYBACK_DIAGNOSTICS
            if (frames == -EPIPE)
               retro_atomic_fetch_add_size(&alsa->underruns, 1);
#endif
            if (alsa_recover(alsa, (int)frames) < 0)
               goto error;

            break;
         }
         else if (frames == -EAGAIN)
            break;
         alsa_note_result(alsa, frames);
         if (frames < 0)
            goto error;

         _len  += alsa_frames_to_bytes(frames, alsa->stream_info.frame_bits / 8);
         alsa->frames_written += (uint64_t)frames;
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
         alsa_note_restart(alsa);
#endif
         alsa_clock_sample(alsa);
         buf   += alsa_frames_to_bytes(frames, alsa->stream_info.frame_bits / 8);
         size  -= frames;
      }
   }
   else
   {
      /* Write first; the device usually has the room, and a wait
       * before every write was a syscall and a scheduler round trip
       * for nothing. Wait only when it says EAGAIN, and then for a
       * bounded time - one buffer's worth - so a device that stops
       * draining costs a bounded pause and a short write, never the
       * audio thread. A wait that returns without space, twice, is
       * that device. */
      unsigned waits = 0;

      while (size)
      {
         snd_pcm_sframes_t frames = alsa_writei(alsa, buf, size, &stage);

         if (frames == -EPIPE || frames == -EINTR || frames == -ESTRPIPE)
         {
#ifndef ALSA_PLAYBACK_DIAGNOSTICS
            if (frames == -EPIPE)
               retro_atomic_fetch_add_size(&alsa->underruns, 1);
#endif
            if (alsa_recover(alsa, (int)frames) < 0)
               goto error;
            break;
         }
         else if (frames == -EAGAIN)
         {
            int rc;
            if (waits++ >= 2)
               break;
            rc = snd_pcm_wait(alsa->pcm, alsa->write_timeout_ms);
            if (rc == -EPIPE || rc == -ESTRPIPE || rc == -EINTR)
            {
               if (alsa_recover(alsa, rc) < 0)
                  goto error;
            }
            else if (rc < 0)
            {
               alsa_note_result(alsa, rc);
               goto error;
            }
            continue;
         }
         alsa_note_result(alsa, frames);
         if (frames < 0)
            goto error;

         waits = 0;
         _len += alsa_frames_to_bytes(frames, alsa->stream_info.frame_bits / 8);
         alsa->frames_written += (uint64_t)frames;
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
         alsa_note_restart(alsa);
#endif
         alsa_clock_sample(alsa);
         buf  += alsa_frames_to_bytes(frames, alsa->stream_info.frame_bits / 8);
         size -= frames;
      }
   }

   return _len;

error:
   /* The PCM already owns the accepted prefix of this write. */
   return _len ? _len : -1;
}

static bool alsa_alive(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   if (!alsa)
      return false;
   return !alsa->is_paused;
}

static bool alsa_stop(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   int ret;
   if (alsa->is_paused)
      return true;

   if (alsa->stream_info.can_pause && snd_pcm_pause(alsa->pcm, 1) == 0)
   {
      alsa->is_paused = true;
      alsa->held      = true;
      retro_atomic_store_release_int(&alsa->clk_rebase, 1);
      return true;
   }
   ret = snd_pcm_drop(alsa->pcm);
   if (ret < 0)
   {
      RARCH_ERR("[ALSA] Failed to stop: %s.\n", snd_strerror(ret));
      return false;
   }
   alsa->is_paused = true;
#ifdef HAVE_RAC3
   if (alsa->ac3)
   {
      alsa->ac3->fill = alsa->ac3->pending = 0;
      retro_atomic_store_release_int(&alsa->ac3->buffered, ALSA_AC3_STOPPED);
   }
#endif
   alsa->held      = false;
   alsa_presentation_reset(alsa);
   retro_atomic_store_release_int(&alsa->clk_rebase, 1);
   return true;
}

static void alsa_set_nonblock_state(void *data, bool state)
{
   alsa_t *alsa = (alsa_t*)data;
   alsa->nonblock = state;
}

static void alsa_free(void *data)
{
   alsa_t *alsa = (alsa_t*)data;

   if (alsa)
   {
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
#ifdef HAVE_RAC3
      if (!alsa->ac3)
#endif
      {
         RARCH_LOG("[ALSA] PCM frames: mapped commit %llu, mmap_writei %llu, writei %llu; recovered xruns %llu.\n",
               (unsigned long long)alsa->mapped_frames,
               (unsigned long long)alsa->copied_mmap_frames,
               (unsigned long long)alsa->writei_frames,
               (unsigned long long)alsa->recovered_xruns);
         if (alsa->timed_restarts)
            RARCH_LOG("[ALSA] Across %llu restarts: longest observed xrun to next accepted PCM frame %llu us.\n",
                  (unsigned long long)alsa->timed_restarts,
                  (unsigned long long)alsa->max_restart_us);
         if (alsa->wake_samples)
            RARCH_LOG("[ALSA] Across %llu readiness wakes: max writable %lu frames, min queued estimate %lu frames.\n",
                  (unsigned long long)alsa->wake_samples,
                  (unsigned long)alsa->max_wake_avail,
                  (unsigned long)(alsa->stream_info.buffer_frames - alsa->max_wake_avail));
      }
#endif
      /* What the device clock was doing, against the rate this driver
       * asked for. Logged, not acted on: until these have been read
       * off a range of hardware they are measurements, and a clock
       * estimate that is wrong is worse than one that is absent.
       * Where both appear they should agree, and a disagreement is
       * the result worth having. */
      if (alsa->clk_a_valid)
         RARCH_LOG("[ALSA] Device clock, from the driver's audio"
               " timestamp: %+d ppm.\n", alsa->clk_a_ppm);
      if (alsa->clk_valid)
         RARCH_LOG("[ALSA] Device clock, fitted from the position and"
               " its timestamp: %+d ppm against %u Hz.\n",
               alsa->clk_ppm, alsa->stream_info.rate);
      else if (!alsa->clk_a_valid)
         RARCH_LOG("[ALSA] Device clock: not enough usable timestamps"
               " to fit one.\n");

#ifdef HAVE_RAC3
      if (alsa->ac3)
      {
         rac3_encoder_free(alsa->ac3->encoder);
         free(alsa->ac3);
      }
#endif
      alsa_free_pcm(alsa->pcm);

      snd_config_update_free_global();
      free(alsa->stage);
      free(alsa);
   }
}

static INLINE size_t alsa_writable_bytes(const alsa_t *alsa, snd_pcm_uframes_t avail)
{
   if (avail >= alsa->stream_info.buffer_frames)
      return alsa->stream_info.buffer_size;
   return alsa_frames_to_bytes(avail, alsa->stream_info.frame_bits / 8);
}

static size_t alsa_write_avail(void *data)
{
   alsa_t *alsa            = (alsa_t*)data;
   snd_pcm_sframes_t avail;
   unsigned retries = 0;
#ifdef HAVE_RAC3
   if (alsa->ac3)
      return alsa_ac3_avail(alsa, NULL);
#endif
   do
      avail = snd_pcm_avail(alsa->pcm);
   while (avail == -EINTR && retries++ < 8);
   /* Let the writer reach its underrun or suspend recovery path. */
   if (avail == -EPIPE || avail == -ESTRPIPE)
      return alsa->stream_info.buffer_size;
   if (avail < 0)
      return 0;

   return alsa_writable_bytes(alsa, avail);
}

static size_t alsa_buffer_size(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   return alsa->stream_info.buffer_size;
}

/* Iteration cap for alsa_wait_writable(): bounds recovery storms and
 * wakes that deliver no space, so one call costs at most this many
 * bounded waits before it hands the pass back to the caller. */
#define ALSA_WAIT_WRITABLE_LAPS 8

/* Sleep in snd_pcm_wait() until at least len bytes fit, capped at one
 * period: the wait wakes at period granularity (avail_min), and the
 * write's own loop takes care of the rest as it frees. A prepared but
 * not yet running stream reports its whole buffer free and returns at
 * once, which is what lets the first writes reach the start
 * threshold. Every wait is bounded to two periods' worth of time and
 * the loop to ALSA_WAIT_WRITABLE_LAPS, so on a device that stalls,
 * vanishes, or wakes without delivering space this returns 0 - skip
 * the pass, retry on a later wake - and the audio thread keeps
 * servicing its messages. A prepared stream that is short of space is
 * started here: it drains nothing and arms no poll on its own, and an
 * empty start's immediate underrun recovers to a prepared stream
 * reporting a full buffer. */
static size_t alsa_wait_writable(void *data, size_t len)
{
   alsa_t *alsa            = (alsa_t*)data;
   snd_pcm_sframes_t want  = alsa_bytes_to_frames(len, alsa->stream_info.frame_bits / 8);
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
   bool woke = false;
#endif
   int laps                = ALSA_WAIT_WRITABLE_LAPS;
#ifdef HAVE_RAC3
   if (alsa->ac3)
      return alsa_ac3_wait(alsa, len);
#endif
   if (want > (snd_pcm_sframes_t)alsa->stream_info.period_frames)
      want = (snd_pcm_sframes_t)alsa->stream_info.period_frames;

   for (;;)
   {
      int rc;
      snd_pcm_sframes_t avail = snd_pcm_avail(alsa->pcm);

#ifdef ALSA_PLAYBACK_DIAGNOSTICS
      if (woke && avail >= 0 && (snd_pcm_uframes_t)avail <= alsa->stream_info.buffer_frames)
      {
         alsa->wake_samples++;
         if ((snd_pcm_uframes_t)avail > alsa->max_wake_avail)
            alsa->max_wake_avail = avail;
      }
      woke = false;
#endif
      if (avail == -EPIPE || avail == -ESTRPIPE || avail == -EINTR)
      {
         if (alsa_recover(alsa, (int)avail) < 0)
            return 0;
         if (--laps < 0)
            return 0;
         continue;
      }
      if (avail < 0)
      {
         alsa_note_result(alsa, avail);
         return 0;
      }
      if (avail >= want)
         return alsa_writable_bytes(alsa, avail);

      if (snd_pcm_state(alsa->pcm) == SND_PCM_STATE_PREPARED)
      {
         rc = snd_pcm_start(alsa->pcm);
         if (rc == -EPIPE || rc == -ESTRPIPE || rc == -EINTR)
         {
            if (alsa_recover(alsa, rc) < 0 || --laps < 0)
               return 0;
            continue;
         }
         else if (rc < 0)
            return 0;
      }

      if (alsa->nonblock)
         return alsa_writable_bytes(alsa, avail);

      rc = snd_pcm_wait(alsa->pcm, alsa->ready_timeout_ms);
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
      woke = rc > 0;
#endif
      if (rc == 0)
         return 0;
      if (rc == -EPIPE || rc == -ESTRPIPE || rc == -EINTR)
      {
         if (alsa_recover(alsa, rc) < 0)
            return 0;
      }
      else if (rc < 0)
         return 0;
      if (--laps < 0)
         return 0;
   }
}

void *alsa_device_list_new(void *data)
{
   return alsa_device_list_type_new("Output");
}

void alsa_device_list_free(void *data, void *array_list_data)
{
   struct audio_device_list *s = (struct audio_device_list*)array_list_data;

   if (s)
      audio_device_list_free(s);
}

/* What the device has consumed: frames accepted, less the frames still
 * queued in front of it. snd_pcm_delay() is that queue when the stream
 * runs; while it does not - paused, or recovering from an underrun -
 * the count holds. */
/* One step of a least-squares fit of y against x, returning the slope
 * once there is a second of span to take it across. The two clock
 * estimates below are the same fit on different pairs. */
static bool alsa_clk_fit(double *sx, double *sy, double *sxx, double *sxy,
      double *n, double x, double y, double *slope)
{
   double d;
   *sx  += x;
   *sy  += y;
   *sxx += x * x;
   *sxy += x * y;
   *n   += 1.0;
   d     = *n * *sxx - *sx * *sx;
   if (x < 1.0 || d <= 0.0)
      return false;
   *slope = (*n * *sxy - *sx * *sy) / d;
   return true;
}

static INLINE uint64_t alsa_ts_ns(snd_htimestamp_t t)
{
   return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}

/* Samples the device clock. Called from the writer, which is the only
 * thread that touches this state. Measured and logged, never acted
 * on - see the note on the fields. */
static void alsa_clock_sample(alsa_t *alsa)
{
   snd_pcm_status_t *status = NULL;
   snd_htimestamp_t  sys, aud;
   snd_pcm_sframes_t delay;
   uint64_t          sys_ns, aud_ns, pos;
   unsigned          rate = alsa->stream_info.rate;

   if (!alsa->pcm || !rate)
      return;

   snd_pcm_status_alloca(&status);
   if (snd_pcm_status(alsa->pcm, status) < 0)
      return;

   snd_pcm_status_get_htstamp(status, &sys);
   snd_pcm_status_get_audio_htstamp(status, &aud);
   delay  = snd_pcm_status_get_delay(status);
   sys_ns = alsa_ts_ns(sys);
   aud_ns = alsa_ts_ns(aud);

   if (!sys_ns)
      return;

   /* A load and a store rather than an exchange, which the volatile
    * fallback of retro_atomic lacks: a raise landing between the two
    * is one that has just been served. */
   if (retro_atomic_load_acquire_int(&alsa->clk_rebase))
   {
      retro_atomic_store_relaxed_int(&alsa->clk_rebase, 0);
      alsa->clk_have_anchor   = 0;
      alsa->clk_a_have_anchor = 0;
   }

   /* The hardware's own clock against the system's, where the driver
    * counts one. This needs no rate and no delay - it is two clocks
    * compared directly. */
   if (aud_ns)
   {
      if (!alsa->clk_a_have_anchor)
      {
         alsa->clk_a_anchor_audio_ns = aud_ns;
         alsa->clk_a_anchor_sys_ns   = sys_ns;
         alsa->clk_a_have_anchor     = 1;
         alsa->clk_a_sx = alsa->clk_a_sy = alsa->clk_a_sxx = 0.0;
         alsa->clk_a_sxy = alsa->clk_a_n = 0.0;
      }
      else if (     sys_ns > alsa->clk_a_anchor_sys_ns
                 && aud_ns >= alsa->clk_a_anchor_audio_ns)
      {
         double slope = 0.0;
         double x = (double)(sys_ns - alsa->clk_a_anchor_sys_ns) / 1000000000.0;
         double y = (double)(aud_ns - alsa->clk_a_anchor_audio_ns) / 1000000000.0;
         if (alsa_clk_fit(&alsa->clk_a_sx, &alsa->clk_a_sy, &alsa->clk_a_sxx,
                  &alsa->clk_a_sxy, &alsa->clk_a_n, x, y, &slope))
         {
            double ppm = (slope - 1.0) * 1000000.0;
            if (ppm > -100000.0 && ppm < 100000.0)
            {
               alsa->clk_a_ppm   = (int)ppm;
               alsa->clk_a_valid = 1;
            }
         }
      }
      else
      {
         alsa->clk_a_anchor_audio_ns = aud_ns;
         alsa->clk_a_anchor_sys_ns   = sys_ns;
         alsa->clk_a_sx = alsa->clk_a_sy = alsa->clk_a_sxx = 0.0;
         alsa->clk_a_sxy = alsa->clk_a_n = 0.0;
      }
   }

   /* And the position against the timestamp it was taken with, which
    * every device can answer. An error in the delay shifts the whole
    * line and leaves its slope alone, which is why this is worth
    * fitting even though the position itself is inferred. */
   if (delay < 0 || (uint64_t)delay > alsa->frames_written)
      return;
   pos = alsa->frames_written - (uint64_t)delay;

   if (!alsa->clk_have_anchor)
   {
      alsa->clk_anchor_pos  = pos;
      alsa->clk_anchor_ns   = sys_ns;
      alsa->clk_have_anchor = 1;
      alsa->clk_sx = alsa->clk_sy = alsa->clk_sxx = 0.0;
      alsa->clk_sxy = alsa->clk_n = 0.0;
   }
   else if (sys_ns > alsa->clk_anchor_ns && pos >= alsa->clk_anchor_pos)
   {
      double slope = 0.0;
      double x = (double)(sys_ns - alsa->clk_anchor_ns) / 1000000000.0;
      double y = (double)(pos - alsa->clk_anchor_pos);
      if (alsa_clk_fit(&alsa->clk_sx, &alsa->clk_sy, &alsa->clk_sxx,
               &alsa->clk_sxy, &alsa->clk_n, x, y, &slope))
      {
         double ppm = (slope / (double)rate - 1.0) * 1000000.0;
         if (ppm > -100000.0 && ppm < 100000.0)
         {
            alsa->clk_ppm   = (int)ppm;
            alsa->clk_valid = 1;
         }
      }
   }
   else
   {
      alsa->clk_anchor_pos = pos;
      alsa->clk_anchor_ns  = sys_ns;
      alsa->clk_sx = alsa->clk_sy = alsa->clk_sxx = 0.0;
      alsa->clk_sxy = alsa->clk_n = 0.0;
   }
}

/* The device clock, for the statistics overlay. The audio timestamp
 * where the driver counts one, since it is two clocks compared
 * directly; the fitted position otherwise. */
static bool alsa_device_clock_ppm(void *data, double *ppm)
{
   alsa_t *alsa = (alsa_t*)data;
   if (!alsa)
      return false;
   if (alsa->clk_a_valid)
   {
      *ppm = (double)alsa->clk_a_ppm;
      return true;
   }
   if (alsa->clk_valid)
   {
      *ppm = (double)alsa->clk_ppm;
      return true;
   }
   return false;
}

static bool alsa_presentation_position(void *data,
      audio_presentation_position_t *position)
{
   alsa_t *alsa = (alsa_t*)data;
   snd_pcm_sframes_t delay = 0;
   snd_pcm_state_t state;
#ifdef HAVE_RAC3
   if (alsa && alsa->ac3)
      return false;
#endif
   if (!alsa || !alsa->pcm || !position) return false;
   memset(position, 0, sizeof(*position));
   position->epoch = alsa->presentation_epoch + 1;
   position->written = alsa->frames_written;
   state = snd_pcm_state(alsa->pcm);
   position->failed = state == SND_PCM_STATE_DISCONNECTED
      || alsa->presentation_epoch == (uint64_t)-1;
   if (position->failed) return true;
   /* Virtual and mmap PCMs may accept the start threshold while still
    * reporting a completely writable buffer. Start natively before claiming
    * presentation, rather than deadlocking a clocked stream in PREPARED. */
   if (state == SND_PCM_STATE_PREPARED && !alsa->is_paused
         && alsa->stream_info.start_frames
         && alsa->frames_written - alsa->presentation_first >= alsa->stream_info.start_frames)
   {
      int rc = alsa_start_queued_pcm(alsa->pcm);
      if (rc < 0)
      {
         position->failed = rc != -EINTR;
         return true;
      }
      state = snd_pcm_state(alsa->pcm);
   }
   if (state != SND_PCM_STATE_RUNNING && state != SND_PCM_STATE_PAUSED) return true;
   if (snd_pcm_delay(alsa->pcm, &delay) < 0 || delay < 0
         || (uint64_t)delay > alsa->frames_written - alsa->presentation_first) return true;
   position->played = alsa->frames_written - (uint64_t)delay;
   position->valid = alsa->frames_written > alsa->presentation_first;
   position->drained = position->valid && !delay;
   return true;
}

static size_t alsa_frames_consumed(void *data)
{
   alsa_t *alsa            = (alsa_t*)data;
   snd_pcm_sframes_t delay = 0;
   if (!alsa || !alsa->pcm)
      return 0;
   if (snd_pcm_delay(alsa->pcm, &delay) >= 0)
      alsa_update_consumed(alsa->frames_written, delay, &alsa->last_consumed);
   return (size_t)alsa->last_consumed;
}

static size_t alsa_underruns(void *data)
{
   alsa_t *alsa = (alsa_t*)data;
   return alsa ? retro_atomic_load_acquire_size(&alsa->underruns) : 0;
}

/* The lend pair, on a PCM opened for mmap: the contiguous span of the
 * device's own buffer at the application pointer. A commit never
 * starts the stream, so the end starts it at the threshold a write
 * would have. A paused stream or an xrun refuses; write() recovers. */
static size_t alsa_write_begin(void *data, size_t len, void **region)
{
   alsa_t *alsa = (alsa_t*)data;
   const snd_pcm_channel_area_t *areas;
   snd_pcm_uframes_t off, frames;
   snd_pcm_sframes_t avail;
   size_t fb;
#ifdef HAVE_RAC3
   if (alsa && alsa->ac3)
      return alsa_ac3_begin(alsa, len, region);
#endif
   *region = NULL;
   if (!alsa || !alsa->stream_info.mmap || alsa->is_paused)
      return 0;
   fb     = alsa->stream_info.frame_bits / 8;
   avail  = snd_pcm_avail_update(alsa->pcm);
   if (avail <= 0 || !fb)
      return 0;
   frames = len / fb;
   if (frames > (snd_pcm_uframes_t)avail)
      frames = (snd_pcm_uframes_t)avail;
   if (!frames || snd_pcm_mmap_begin(alsa->pcm, &areas, &off, &frames) < 0)
      return 0;
   if (!frames || areas[0].step != alsa->stream_info.frame_bits)
      goto refuse;
   alsa->lend_region = (uint8_t*)areas[0].addr + off * fb;
   if (areas[0].first)
   {
      unsigned ch;
      unsigned sample_bits = alsa->stream_info.has_float ? 32 : 16;
      if (areas[0].first % 8)
         goto refuse;
      alsa->lend_region = (uint8_t*)alsa->lend_region + areas[0].first / 8;
      if ((uintptr_t)alsa->lend_region % (sample_bits / 8))
         goto refuse;
      for (ch = 1; ch < alsa->stream_info.channels; ch++)
         if (areas[ch].addr != areas[0].addr || areas[ch].step != areas[0].step
               || areas[ch].first < areas[0].first
               || areas[ch].first - areas[0].first != ch * sample_bits)
            goto refuse;
   }
   alsa->lend_off = off;
   *region           = alsa->lend_region;
   return frames * fb;

refuse:
   snd_pcm_mmap_commit(alsa->pcm, off, 0);
   return 0;
}

static ssize_t alsa_write_end(void *data, size_t len)
{
   alsa_t           *alsa = (alsa_t*)data;
   size_t            fb   = alsa->stream_info.frame_bits / 8;
   snd_pcm_sframes_t c;
#ifdef HAVE_RAC3
   if (alsa->ac3)
      return alsa_ac3_end(alsa, len);
#endif
   /* the lent span holds the frontend's order; the device's, in place */
   if (alsa->stream_info.permute && len)
      audio_layout_permute(alsa->lend_region, alsa->lend_region, len / fb,
            alsa->stream_info.channels, alsa->stream_info.order,
            alsa->stream_info.has_float ? sizeof(float) : sizeof(int16_t));
   c = snd_pcm_mmap_commit(alsa->pcm, alsa->lend_off, len / fb);
   if (c == -EAGAIN)
      return 0;
   if (c < 0)
   {
#ifndef ALSA_PLAYBACK_DIAGNOSTICS
      if (c == -EPIPE)
         retro_atomic_fetch_add_size(&alsa->underruns, 1);
#endif
      return alsa_recover(alsa, (int)c) < 0 ? -1 : 0;
   }
   /* A zero-frame commit releases the lend without advancing playback. */
   if (!c)
      return 0;
   alsa_note_result(alsa, c);
   alsa_mmap_start_if_ready(alsa);
#ifdef ALSA_PLAYBACK_DIAGNOSTICS
   alsa_note_restart(alsa);
   alsa->mapped_frames += c;
#endif
   alsa->frames_written += (uint64_t)c;
   alsa_clock_sample(alsa);
   return (ssize_t)c * (ssize_t)fb;
}

static bool alsa_lost(void *data)
{
   return retro_atomic_load_acquire_int(&((alsa_t*)data)->lost) != 0;
}

audio_driver_t audio_alsa = {
   alsa_init,
   alsa_write,
   alsa_stop,
   alsa_start,
   alsa_alive,
   alsa_set_nonblock_state,
   alsa_free,
   alsa_use_float,
   "alsa",
   alsa_device_list_new,
   alsa_device_list_free,
   alsa_write_avail,
   alsa_buffer_size,
   NULL, /* write_raw */
   alsa_wait_writable,
   alsa_frames_consumed,
   alsa_underruns,
   alsa_layout,
   NULL, /* frames_consumed_fallback */
   alsa_device_clock_ppm,
   NULL, /* thread_grant */
   alsa_write_begin,
   alsa_write_end,
   alsa_presentation_position,
   NULL,  /* set_pass_bytes */
   false, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   alsa_lost
};

#endif /* HAVE_ALSA */



/* ================= the embedded driver: "tinyalsa" =================
 *
 * The kernel's PCM devices, spoken to directly: /dev/snd/pcmC<card>D<dev>p
 * and the ioctls of <sound/asound.h>. No library, which is the point -
 * an embedded build has the kernel and nothing else.
 *
 * Written against that header, which carries the Linux-syscall-note
 * exception so userspace may use it. It replaces a vendored copy of
 * Android's tinyalsa; the driver keeps its "tinyalsa" ident so no
 * configuration changes, but the implementation is RetroArch's and
 * can therefore take what the rest of the audio stack now expects:
 * float output, a channel layout, the frames the device has consumed,
 * and a bounded wait for writable space.
 *
 * The parameter negotiation is the one part of this that is not
 * obvious from the structs. A hw_params carries a mask per masked
 * parameter (access, format, subformat) and an interval per numeric
 * one (channels, rate, period size, buffer size, ...). The caller
 * fills every mask with every bit and every interval with its widest
 * range, narrows the ones it cares about, sets rmask to say which it
 * touched, and asks the kernel to refine: the kernel intersects each
 * with what the hardware can do and hands the result back. Refining
 * with a single value in an interval is how a specific rate is asked
 * for; refining with a range is how the hardware is asked what it
 * supports. HW_PARAMS then commits a fully determined set. */

#ifdef HAVE_TINYALSA

#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <limits.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "../../configuration.h"
#include "../audio_upmix.h"

/* The kernel's PCM ABI, spelled out rather than included.
 *
 * <sound/asound.h> is where these come from, and it is not included
 * for two reasons: an embedded toolchain need not carry it, which is
 * the whole point of this driver; and where alsa-lib is also present
 * the two headers define the same names differently and cannot both
 * be in one translation unit. The layouts are an ABI - the kernel
 * will not move them - so a copy is safe in a way a copy of an
 * interface never is. Everything below is prefixed so nothing here
 * can collide with alsa-lib's names above. */

typedef unsigned long ealsa_uframes_t;
typedef signed long   ealsa_sframes_t;

#define EALSA_MASK_MAX          256
#define EALSA_P_ACCESS          0
#define EALSA_P_FORMAT          1
#define EALSA_P_SUBFORMAT       2
#define EALSA_P_FIRST_MASK      EALSA_P_ACCESS
#define EALSA_P_LAST_MASK       EALSA_P_SUBFORMAT
#define EALSA_P_SAMPLE_BITS     8
#define EALSA_P_CHANNELS        10
#define EALSA_P_RATE            11
#define EALSA_P_PERIOD_SIZE     13
#define EALSA_P_PERIODS         15
#define EALSA_P_BUFFER_SIZE     17
#define EALSA_P_TICK_TIME       19
#define EALSA_P_FIRST_INTERVAL  EALSA_P_SAMPLE_BITS
#define EALSA_P_LAST_INTERVAL   EALSA_P_TICK_TIME

#define EALSA_ACCESS_RW_INTERLEAVED 3
#define EALSA_FMT_S16_LE            2
#define EALSA_FMT_S16_BE            3
#define EALSA_FMT_FLOAT_LE          14
#define EALSA_FMT_FLOAT_BE          15

#define EALSA_INFO_PAUSE            0x00080000
#define EALSA_TSTAMP_NONE           0

struct ealsa_interval
{
   unsigned int min, max;
   unsigned int openmin:1, openmax:1, integer:1, empty:1;
};

struct ealsa_mask
{
   uint32_t bits[(EALSA_MASK_MAX + 31) / 32];
};

struct ealsa_hw_params
{
   unsigned int flags;
   struct ealsa_mask     masks[EALSA_P_LAST_MASK - EALSA_P_FIRST_MASK + 1];
   struct ealsa_mask     mres[5];
   struct ealsa_interval intervals[EALSA_P_LAST_INTERVAL - EALSA_P_FIRST_INTERVAL + 1];
   struct ealsa_interval ires[9];
   unsigned int rmask, cmask, info, msbits, rate_num, rate_den;
   ealsa_uframes_t fifo_size;
   unsigned char reserved[64];
};

struct ealsa_sw_params
{
   int tstamp_mode;
   unsigned int period_step;
   unsigned int sleep_min;
   ealsa_uframes_t avail_min;
   ealsa_uframes_t xfer_align;
   ealsa_uframes_t start_threshold;
   ealsa_uframes_t stop_threshold;
   ealsa_uframes_t silence_threshold;
   ealsa_uframes_t silence_size;
   ealsa_uframes_t boundary;
   unsigned int proto;
   unsigned int tstamp_type;
   unsigned char reserved[56];
};

struct ealsa_xferi
{
   ealsa_sframes_t result;
   void           *buf;
   ealsa_uframes_t frames;
};

/* The control device, for one element: the PCM's channel map. */
#define EALSA_CTL_ELEM_IFACE_PCM    3
#define EALSA_CTL_ELEM_ID_NAME_MAX  44

struct ealsa_ctl_elem_id
{
   unsigned int  numid;
   int           iface;
   unsigned int  device;
   unsigned int  subdevice;
   unsigned char name[EALSA_CTL_ELEM_ID_NAME_MAX];
   unsigned int  index;
};

struct ealsa_ctl_elem_value
{
   struct ealsa_ctl_elem_id id;
   unsigned int indirect:1;
   union
   {
      long          integer[128];
      long long     integer64[64];
      unsigned int  enumerated[128];
      unsigned char bytes[512];
   } value;
   unsigned char reserved[128];
};

#define EALSA_IOCTL_HW_REFINE     _IOWR('A', 0x10, struct ealsa_hw_params)
#define EALSA_IOCTL_HW_PARAMS     _IOWR('A', 0x11, struct ealsa_hw_params)
#define EALSA_IOCTL_SW_PARAMS     _IOWR('A', 0x13, struct ealsa_sw_params)
#define EALSA_IOCTL_DELAY         _IOR('A', 0x21, ealsa_sframes_t)
#define EALSA_IOCTL_PREPARE       _IO('A', 0x40)
#define EALSA_IOCTL_START         _IO('A', 0x42)
#define EALSA_IOCTL_DROP          _IO('A', 0x43)
#define EALSA_IOCTL_PAUSE         _IOW('A', 0x45, int)
#define EALSA_IOCTL_CTL_ELEM_READ _IOWR('U', 0x12, struct ealsa_ctl_elem_value)
#define EALSA_IOCTL_WRITEI_FRAMES _IOW('A', 0x50, struct ealsa_xferi)

/* The seam the harness replaces: everything this driver does to a
 * device goes through these. */
#ifndef EALSA_SYSCALLS
#define ealsa_open_dev(path, flags)  open((path), (flags))
#define ealsa_ioctl(fd, req, arg)    ioctl((fd), (req), (arg))
#define ealsa_close(fd)              close((fd))
#define ealsa_poll(fds, n, timeout)  poll((fds), (n), (timeout))
#endif

#define EALSA_FORMAT_S16   0
#define EALSA_FORMAT_FLOAT 1

typedef struct ealsa
{
   int      fd;
   unsigned rate;
   unsigned channels;
   uint32_t layout;
   unsigned frame_bytes;
   int      ready_timeout_ms;
   size_t   buffer_size;      /* bytes */
   size_t   period_frames;
   size_t   buffer_frames;
   uint64_t frames_written;   /* handed to the device since it opened */
   uint64_t last_consumed;    /* last usable device position */
   /* Xruns the device reported on the write path: EPIPE is the device
    * having run out of audio, which the ESTRPIPE beside it - a resume
    * after a suspend - is not. */
   retro_atomic_size_t underruns;
   bool     nonblock;
   bool     has_float;
   bool     can_pause;
   /* Device channel k takes the frontend's slot order[k]; a write
    * goes through stage in that order when permute says it differs. */
   uint8_t *stage;
   uint8_t  order[8];
   bool     permute;
   bool     is_paused;
   bool     running;
} ealsa_t;

/* ---- the parameter set ---------------------------------------- */

static INLINE struct ealsa_mask *ealsa_mask(struct ealsa_hw_params *p,
      unsigned param)
{
   return &p->masks[param - EALSA_P_FIRST_MASK];
}

static INLINE struct ealsa_interval *ealsa_interval(struct ealsa_hw_params *p,
      unsigned param)
{
   return &p->intervals[param - EALSA_P_FIRST_INTERVAL];
}

/* Every mask full and every interval as wide as it goes: the set the
 * kernel narrows. rmask names every parameter, so a refine returns
 * what the hardware can do with all of them. */
static void ealsa_params_any(struct ealsa_hw_params *p)
{
   unsigned i;
   memset(p, 0, sizeof(*p));
   for (i = EALSA_P_FIRST_MASK; i <= EALSA_P_LAST_MASK; i++)
      memset(ealsa_mask(p, i)->bits, 0xff, sizeof(ealsa_mask(p, i)->bits));
   for (i = EALSA_P_FIRST_INTERVAL; i <= EALSA_P_LAST_INTERVAL; i++)
   {
      struct ealsa_interval *iv = ealsa_interval(p, i);
      iv->min = 0;
      iv->max = UINT_MAX;
   }
   p->rmask = ~0u;
   p->cmask = 0;
   p->info  = ~0u;
}

static void ealsa_mask_only(struct ealsa_hw_params *p, unsigned param,
      unsigned bit)
{
   struct ealsa_mask *m = ealsa_mask(p, param);
   memset(m->bits, 0, sizeof(m->bits));
   m->bits[bit >> 5] = 1u << (bit & 31);
}

static void ealsa_interval_exact(struct ealsa_hw_params *p, unsigned param,
      unsigned value)
{
   struct ealsa_interval *iv = ealsa_interval(p, param);
   iv->min     = value;
   iv->max     = value;
   iv->integer = 1;
   iv->openmin = 0;
   iv->openmax = 0;
}

/* A parameter the device may settle anywhere within. HW_PARAMS
 * refines and then chooses, so a range is a request the card can meet
 * its own way - which an exact value is not: a card whose periods
 * come in twos, or whose period size is a multiple of 512, refuses an
 * exact 4 x 768 outright and the open fails. */
static void ealsa_interval_range(struct ealsa_hw_params *p, unsigned param,
      unsigned lo, unsigned hi)
{
   struct ealsa_interval *iv = ealsa_interval(p, param);
   iv->min     = lo;
   iv->max     = hi;
   iv->integer = 1;
}

static unsigned ealsa_interval_min(const struct ealsa_hw_params *p, unsigned param)
{
   return p->intervals[param - EALSA_P_FIRST_INTERVAL].min;
}

static unsigned ealsa_interval_max(const struct ealsa_hw_params *p, unsigned param)
{
   return p->intervals[param - EALSA_P_FIRST_INTERVAL].max;
}

/* The kernel's format numbers for what this driver offers. */
static unsigned ealsa_format_bit(int format)
{
   if (format == EALSA_FORMAT_FLOAT)
      return is_little_endian() ? EALSA_FMT_FLOAT_LE
                                : EALSA_FMT_FLOAT_BE;
   return is_little_endian() ? EALSA_FMT_S16_LE
                             : EALSA_FMT_S16_BE;
}

static unsigned ealsa_format_bits(int format)
{
   return (format == EALSA_FORMAT_FLOAT) ? 32 : 16;
}

/* Does the hardware take this format at this channel count and rate?
 * A refine that comes back without an error says yes, and says what
 * it would settle on. */
static bool ealsa_probe(int fd, int format, unsigned channels, unsigned rate)
{
   struct ealsa_hw_params p;
   ealsa_params_any(&p);
   ealsa_mask_only(&p, EALSA_P_ACCESS, EALSA_ACCESS_RW_INTERLEAVED);
   ealsa_mask_only(&p, EALSA_P_FORMAT, ealsa_format_bit(format));
   ealsa_interval_exact(&p, EALSA_P_CHANNELS, channels);
   ealsa_interval_exact(&p, EALSA_P_RATE, rate);
   return ealsa_ioctl(fd, EALSA_IOCTL_HW_REFINE, &p) == 0;
}

/* Format support may change with the channel count. */
static bool ealsa_choose_format(int fd, unsigned channels, unsigned rate, int *format)
{
   if (config_get_ptr()->uints.audio_format_negotiation != AUDIO_FORMAT_NEGOTIATION_INT16
         && ealsa_probe(fd, EALSA_FORMAT_FLOAT, channels, rate))
      *format = EALSA_FORMAT_FLOAT;
   else if (ealsa_probe(fd, EALSA_FORMAT_S16, channels, rate))
      *format = EALSA_FORMAT_S16;
   else
      return false;
   return true;
}

/* ---- open and setup -------------------------------------------- */

static bool ealsa_set_params(ealsa_t *ea, int format, unsigned channels,
      unsigned rate, unsigned latency_ms, bool capture)
{
   struct ealsa_hw_params hw;
   struct ealsa_sw_params sw;
   const unsigned periods = 4;
   uint64_t requested_frames = (uint64_t)rate * latency_ms / 1000;
   unsigned period_frames;

   if (requested_frames > UINT_MAX)
      return false;

   /* A period of a quarter of the asked-for latency, so the device
    * wakes four times across a buffer that holds the latency. */
   period_frames = (unsigned)requested_frames / periods;
   if (period_frames < 64)
      period_frames = 64;

   ealsa_params_any(&hw);
   ealsa_mask_only(&hw, EALSA_P_ACCESS, EALSA_ACCESS_RW_INTERLEAVED);
   ealsa_mask_only(&hw, EALSA_P_FORMAT, ealsa_format_bit(format));
   ealsa_interval_exact(&hw, EALSA_P_CHANNELS, channels);
   ealsa_interval_exact(&hw, EALSA_P_RATE, rate);
   /* The period and the buffer, asked for as "no smaller than this".
    *
    * An exact value is refused outright by a card whose periods come
    * in twos or whose period size is a multiple of 512 - the refine
    * narrows to nothing and the open fails. A range is met, but the
    * kernel settles every interval at its minimum, so a range alone
    * opens the smallest buffer the card has: eight milliseconds where
    * sixty-four were asked for, which underruns on every frame. So
    * the range is refined first to see what the card can do, the
    * smallest value at or above what was wanted is taken from the
    * result, and that is committed. */
   ealsa_interval_range(&hw, EALSA_P_PERIOD_SIZE, period_frames, UINT_MAX);
   ealsa_interval_range(&hw, EALSA_P_PERIODS, 2, 16);
   if (ealsa_ioctl(ea->fd, EALSA_IOCTL_HW_REFINE, &hw) < 0)
      return false;
   period_frames = ealsa_interval_min(&hw, EALSA_P_PERIOD_SIZE);
   if (!period_frames)
      return false;
   ealsa_interval_exact(&hw, EALSA_P_PERIOD_SIZE, period_frames);

   /* The buffer the latency asks for, rounded up to a whole number of
    * the period the card settled on, then asked for exactly so the
    * card picks the count that makes it. A card that cannot make that
    * buffer keeps the range it refined and the kernel chooses. */
   {
      struct ealsa_hw_params want = hw;
      uint64_t n = (requested_frames + period_frames - 1) / period_frames;
      if (n < 2)
         n = 2;
      if (n * period_frames <= UINT_MAX)
      {
         ealsa_interval_exact(&want, EALSA_P_BUFFER_SIZE, (unsigned)(n * period_frames));
         if (ealsa_ioctl(ea->fd, EALSA_IOCTL_HW_REFINE, &want) == 0)
            hw = want;
      }
   }

   if (ealsa_ioctl(ea->fd, EALSA_IOCTL_HW_PARAMS, &hw) < 0)
      return false;

   ea->period_frames = ealsa_interval_min(&hw, EALSA_P_PERIOD_SIZE);
   ea->buffer_frames = ealsa_interval_min(&hw, EALSA_P_BUFFER_SIZE);
   if (!ea->period_frames)
      ea->period_frames = period_frames;
   if (ea->buffer_frames < ea->period_frames)
   {
      unsigned count = ealsa_interval_min(&hw, EALSA_P_PERIODS);
      if (!count)
         count = periods;
      if (ea->period_frames > UINT_MAX / count)
         return false;
      ea->buffer_frames = ea->period_frames * count;
   }
   /* Bound readiness polls using the period the device accepted. */
   ea->ready_timeout_ms = alsa_ready_timeout_ms(ea->period_frames, rate, 2, 100);
   ea->can_pause     = (hw.info & EALSA_INFO_PAUSE) != 0;
   ea->rate          = rate;
   ea->channels      = channels;
   ea->has_float     = (format == EALSA_FORMAT_FLOAT);
   ea->frame_bytes   = (ealsa_format_bits(format) / 8) * channels;
   if (ea->buffer_frames > SIZE_MAX / ea->frame_bytes)
      return false;
   ea->buffer_size   = alsa_frames_to_bytes(ea->buffer_frames, ea->frame_bytes);

   memset(&sw, 0, sizeof(sw));
   sw.tstamp_mode       = EALSA_TSTAMP_NONE;
   sw.avail_min         = ea->period_frames;
   /* Started explicitly, so the first write does not begin playing a
    * buffer that is not yet full. */
   sw.start_threshold   = ea->buffer_frames + 1;
   /* Never stopped on an underrun: an xrun is recovered by the write
    * path, and a stopped stream would need a prepare the caller did
    * not ask for. */
   sw.stop_threshold    = ULONG_MAX;
   sw.silence_threshold = 0;
   sw.silence_size      = 0;
   /* The pointer wrap: the largest multiple of the buffer that fits,
    * which is what the kernel compares the application pointer
    * against. The test is on the value before doubling, so the
    * doubling cannot overflow - testing the doubled value wraps it to
    * zero at the top and the loop never ends. */
   sw.boundary          = ea->buffer_frames;
   while (sw.boundary <= (ULONG_MAX >> 2))
      sw.boundary *= 2;
   sw.stop_threshold    = capture ? ea->buffer_frames : sw.boundary;
   if (ealsa_ioctl(ea->fd, EALSA_IOCTL_SW_PARAMS, &sw) < 0)
      return false;
   return ealsa_ioctl(ea->fd, EALSA_IOCTL_PREPARE, NULL) == 0;
}

/* Frames the device still holds. DELAY rather than STATUS: the status
 * struct carries timespecs whose layout has moved between kernel
 * versions. Writable frames are the buffer less what the device holds. */
static ealsa_sframes_t ealsa_avail(ealsa_t *ea)
{
   ealsa_sframes_t d = 0;
   unsigned retries = 0;
   while (ealsa_ioctl(ea->fd, EALSA_IOCTL_DELAY, &d) < 0)
   {
      if (errno == EINTR && retries++ < 8)
         continue;
      /* A write can recover a stopped or suspended stream. */
      if (errno == EPIPE || errno == ESTRPIPE)
         return ea->buffer_frames;
      return -1;
   }
   if (d <= 0)
      return ea->buffer_frames;
   if ((size_t)d >= ea->buffer_frames)
      return 0;
   return ea->buffer_frames - (size_t)d;
}

static bool ealsa_recover(ealsa_t *ea)
{
   if (ealsa_ioctl(ea->fd, EALSA_IOCTL_PREPARE, NULL) < 0)
      return false;
   ea->running = false;
   return true;
}

/* ---- the driver ------------------------------------------------ */

/* ---- the channel order ----------------------------------------- */

/* The positions the card's channel map control gives the stream, read
 * once its parameters are set. False where the card has no such
 * control, the stream is on another subdevice than the first, or the
 * map names a position the frontend has no bit for. */
static bool ealsa_chmap_positions(unsigned card, unsigned device,
      unsigned channels, uint32_t *pos)
{
   /* SNDRV_CHMAP_FL (3) through SNDRV_CHMAP_FRC (13) */
   static const uint32_t bits[11] = {
      AUDIO_SPEAKER_FRONT_LEFT,   AUDIO_SPEAKER_FRONT_RIGHT,
      AUDIO_SPEAKER_BACK_LEFT,    AUDIO_SPEAKER_BACK_RIGHT,
      AUDIO_SPEAKER_FRONT_CENTER, AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_SPEAKER_SIDE_LEFT,    AUDIO_SPEAKER_SIDE_RIGHT,
      AUDIO_SPEAKER_BACK_CENTER,
      AUDIO_SPEAKER_FRONT_LEFT_OF_CENTER, AUDIO_SPEAKER_FRONT_RIGHT_OF_CENTER };
   static const char name[] = "Playback Channel Map";
   struct ealsa_ctl_elem_value *v;
   char path[64];
   bool ok = false;
   int  fd;
   unsigned i;

   if (channels > AUDIO_LAYOUT_ORDER_MAX)
      return false;
   snprintf(path, sizeof(path), "/dev/snd/controlC%u", card);
   if ((fd = ealsa_open_dev(path, O_RDONLY)) < 0)
      return false;
   if ((v = (struct ealsa_ctl_elem_value*)calloc(1, sizeof(*v))))
   {
      v->id.iface  = EALSA_CTL_ELEM_IFACE_PCM;
      v->id.device = device;
      memcpy(v->id.name, name, sizeof(name));
      if (ealsa_ioctl(fd, EALSA_IOCTL_CTL_ELEM_READ, v) == 0)
      {
         ok = true;
         for (i = 0; i < channels; i++)
         {
            long p = v->value.integer[i];
            if (p < 3 || p > 13)
            {
               ok = false;
               break;
            }
            pos[i] = bits[p - 3];
         }
      }
      free(v);
   }
   ealsa_close(fd);
   return ok;
}

typedef struct ealsa tinyalsa_t;

static void tinyalsa_free(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   if (!ea)
      return;
   if (ea->fd >= 0)
   {
      ealsa_ioctl(ea->fd, EALSA_IOCTL_DROP, NULL);
      ealsa_close(ea->fd);
   }
   free(ea->stage);
   free(ea);
}

/* An omitted component selects index zero. */
static bool ealsa_parse_index(const char **cursor, unsigned *index)
{
   const char *p = *cursor;
   unsigned value = 0;
   while (*p >= '0' && *p <= '9')
   {
      unsigned digit = (unsigned)(*p++ - '0');
      if (value > (UINT_MAX - digit) / 10)
         return false;
      value = value * 10 + digit;
   }
   *index = value;
   *cursor = p;
   return true;
}

static bool ealsa_parse_device(const char *devicestr, unsigned *card, unsigned *device)
{
   /* "<card>,<device>", either part optional. */
   if (devicestr && strcmp(devicestr, "default") != 0)
   {
      const char *p = devicestr;
      if (!ealsa_parse_index(&p, card))
         return false;
      if (*p == ',')
      {
         p++;
         if (!ealsa_parse_index(&p, device))
            return false;
      }
      if (*p)
         return false;
   }

   return true;
}

static void *tinyalsa_init(const char *devicestr, unsigned rate,
      unsigned latency,  unsigned *new_rate)
{
   char     path[64];
   unsigned card = 0, device = 0, want_channels, ch;
   uint32_t want_layout = audio_driver_requested_layout();
   int      format      = EALSA_FORMAT_S16;
   ealsa_t *ea          = (ealsa_t*)calloc(1, sizeof(*ea));

   if (!ea)
      return NULL;
   ea->fd = -1;

   if (!ealsa_parse_device(devicestr, &card, &device))
      goto invalid_device;

   snprintf(path, sizeof(path), "/dev/snd/pcmC%uD%up", card, device);
   /* Blocking writes wait in the bounded poll loop after EAGAIN. */
   if ((ea->fd = ealsa_open_dev(path, O_RDWR | O_NONBLOCK)) < 0)
   {
      RARCH_ERR("[TINYALSA] Cannot open %s.\n", path);
      goto error;
   }
   RARCH_LOG("[TINYALSA] Using card %u, device %u.\n", card, device);

   /* The rate the device will take: asked for first, and if it is
    * refused, the nearest end of what the hardware reports. The
    * frontend is told through new_rate either way. */
   {
      struct ealsa_hw_params p;
      ealsa_params_any(&p);
      ealsa_mask_only(&p, EALSA_P_ACCESS, EALSA_ACCESS_RW_INTERLEAVED);
      if (ealsa_ioctl(ea->fd, EALSA_IOCTL_HW_REFINE, &p) < 0)
      {
         RARCH_ERR("[TINYALSA] The device reports no usable parameters.\n");
         goto error;
      }
      {
         unsigned min = ealsa_interval_min(&p, EALSA_P_RATE);
         unsigned max = ealsa_interval_max(&p, EALSA_P_RATE);
         if (rate < min || rate > max)
         {
            RARCH_WARN("[TINYALSA] %u Hz is outside the device's %u-%u Hz.\n",
                  rate, min, max);
            rate = (rate < min) ? min : max;
         }
      }
   }

   /* The layout the frontend asked for, if the device has that many
    * channels; the widest of 6 and 4 below it the device takes;
    * stereo otherwise. */
   want_channels = audio_layout_channels(want_layout);
   if (want_channels < 2 || !audio_layout_supported(want_layout))
   {
      want_channels = 2;
      want_layout   = AUDIO_LAYOUT_STEREO;
   }
   for (ch = want_channels; ch >= 2; ch -= 2)
   {
      if (ealsa_choose_format(ea->fd, ch, rate, &format))
         break;
      if (ch == 2)
      {
         RARCH_ERR("[TINYALSA] The device takes neither the layout nor stereo.\n");
         goto error;
      }
   }
   if (ch != want_channels)
      RARCH_WARN("[TINYALSA] %u channels refused; opening %u.\n", want_channels, ch);

   if (!latency)
      latency = 64;
   if (!ealsa_set_params(ea, format, ch, rate, latency, false))
   {
      RARCH_ERR("[TINYALSA] The device refused the parameters.\n");
      goto error;
   }

   /* Wider than stereo: the positions the card's channel map gives,
    * or ALSA's order for the count - the surround40, surround51 and
    * surround71 order the kernel's drivers default to. The frontend's
    * frames are permuted into it where the two differ. */
   ea->layout = AUDIO_LAYOUT_STEREO;
   if (ch > 2)
   {
      static const uint32_t alsa_order[8] = {
         AUDIO_SPEAKER_FRONT_LEFT,   AUDIO_SPEAKER_FRONT_RIGHT,
         AUDIO_SPEAKER_BACK_LEFT,    AUDIO_SPEAKER_BACK_RIGHT,
         AUDIO_SPEAKER_FRONT_CENTER, AUDIO_SPEAKER_LOW_FREQUENCY,
         AUDIO_SPEAKER_SIDE_LEFT,    AUDIO_SPEAKER_SIDE_RIGHT };
      uint32_t map[AUDIO_LAYOUT_ORDER_MAX];
      uint32_t layout   = 0;
      bool     identity = true;
      bool     from_map = ealsa_chmap_positions(card, device, ch, map);
      if (     !audio_layout_order(from_map ? map : alsa_order, ch,
                  &layout, ea->order, &identity)
            || !audio_layout_supported(layout))
      {
         RARCH_WARN("[TINYALSA] No usable speaker order for %u channels; opening stereo.\n", ch);
         ealsa_ioctl(ea->fd, EALSA_IOCTL_DROP, NULL);
         ch = 2;
         if (!ealsa_choose_format(ea->fd, ch, rate, &format)
               || !ealsa_set_params(ea, format, ch, rate, latency, false))
         {
            RARCH_ERR("[TINYALSA] The device refused the parameters.\n");
            goto error;
         }
      }
      else
      {
         ea->layout  = layout;
         ea->permute = !identity;
         RARCH_LOG("[TINYALSA] Speaker order from %s%s.\n",
               from_map ? "the card's channel map" : "ALSA's default",
               identity ? "" : ", permuted from the frontend's order");
         if (ea->permute)
         {
            /* Refill one period at a time as short writes drain it. */
            if (!(ea->stage = (uint8_t*)malloc(ea->period_frames
                        * ea->frame_bytes)))
               goto error;
         }
      }
   }

   if (new_rate)
      *new_rate = ea->rate;

   RARCH_LOG("[TINYALSA] %u Hz, %u channels, %s, layout 0x%x.\n",
         ea->rate, ea->channels, ea->has_float ? "float" : "s16",
         (unsigned)ea->layout);
   RARCH_LOG("[TINYALSA] Period %u frames, buffer %u frames (%u bytes).\n",
         (unsigned)ea->period_frames, (unsigned)ea->buffer_frames,
         (unsigned)ea->buffer_size);
   RARCH_LOG("[TINYALSA] Can pause: %s.\n", ea->can_pause ? "yes" : "no");
   return ea;

invalid_device:
   RARCH_ERR("[TINYALSA] Invalid device selector \"%s\"; expected card,device.\n", devicestr);
error:
   tinyalsa_free(ea);
   return NULL;
}

static ssize_t tinyalsa_write(void *data, const void *buf, size_t len)
{
   ealsa_t *ea      = (ealsa_t*)data;
   const uint8_t *p = (const uint8_t*)buf;
   size_t   frames  = alsa_bytes_to_frames(len, ea->frame_bytes);
   size_t   written = 0;
   size_t   staged  = 0;
   unsigned retries = 0;
   const uint8_t *next_staged = NULL;

   while (frames)
   {
      struct ealsa_xferi x;
      x.buf    = (void*)p;
      x.frames = frames;
      x.result = 0;
      if (ea->permute)
      {
         /* Keep the unaccepted suffix in device order across short
          * transfers and retries within this write. */
         if (!staged)
         {
            staged = frames > ea->period_frames ? ea->period_frames : frames;
            audio_layout_permute(ea->stage, p, staged, ea->channels,
                  ea->order, ea->has_float ? sizeof(float) : sizeof(int16_t));
            next_staged = ea->stage;
         }
         x.frames = staged;
         x.buf    = (void*)next_staged;
      }

      if (ealsa_ioctl(ea->fd, EALSA_IOCTL_WRITEI_FRAMES, &x) < 0)
      {
         if (errno == EINTR)
         {
            if (retries++ >= 8)
               break;
            continue;
         }
         if (errno == EAGAIN)
         {
            /* A ready or interrupted poll need not lead to a transfer.
             * Bound consecutive waits and renew the budget on progress. */
            if (ea->nonblock || retries++ >= 8)
               break;
            {
               struct pollfd pfd;
               int           pr;
               pfd.fd      = ea->fd;
               pfd.events  = POLLOUT;
               pfd.revents = 0;
               pr          = ealsa_poll(&pfd, 1, 100);
               /* A signal is not the device saying no: RetroArch takes
                * them for its timers, and treating one as a refusal
                * returned a short write for no reason. */
               if (pr < 0 && errno == EINTR)
                  continue;
               if (pr < 0 || (pfd.revents & (POLLHUP | POLLNVAL)))
                  goto error;
               if (!pr)
                  break;
               /* POLLERR can signal an underrun. Retry the ioctl to
                * obtain the PCM error and run the usual recovery. */
            }
            continue;
         }
         if (errno == EPIPE || errno == ESTRPIPE)
         {
            /* An underrun, or a resume after a suspend: prepared
             * again and the frames go out on the next turn. */
            if (errno == EPIPE)
               retro_atomic_fetch_add_size(&ea->underruns, 1);
            if (retries++ >= 8)
               break;
            if (ealsa_recover(ea))
               continue;
         }
         goto error;
      }
      if (x.result <= 0)
         break;
      /* The kernel does not auto-start this stream. Count the opening
       * transfer only once it can play; discard it if START fails. */
      if (!ea->running && !ea->is_paused)
      {
         unsigned attempts = 0;
         int rc;
         do
            rc = ealsa_ioctl(ea->fd, EALSA_IOCTL_START, NULL);
         while (rc < 0 && errno == EINTR && ++attempts < 9);
         if (rc < 0)
         {
            ealsa_ioctl(ea->fd, EALSA_IOCTL_DROP, NULL);
            ealsa_recover(ea);
            goto error;
         }
         ea->running = true;
      }
      retries = 0;
      if (staged)
      {
         staged      -= x.result;
         next_staged += alsa_frames_to_bytes((size_t)x.result, ea->frame_bytes);
      }
      p                   += alsa_frames_to_bytes((size_t)x.result, ea->frame_bytes);
      frames              -= x.result;
      written             += x.result;
      ea->frames_written  += x.result;
   }
   return (ssize_t)(alsa_frames_to_bytes(written, ea->frame_bytes));

error:
   return written ? (ssize_t)(alsa_frames_to_bytes(written, ea->frame_bytes)) : -1;
}

/* Frames the device has played: what was handed to it, less what it
 * still holds. The sink rate estimate reads this. */
static size_t tinyalsa_frames_consumed(void *data)
{
   ealsa_t        *ea = (ealsa_t*)data;
   ealsa_sframes_t delay = 0;
   if (ealsa_ioctl(ea->fd, EALSA_IOCTL_DELAY, &delay) == 0)
      alsa_update_consumed(ea->frames_written, delay, &ea->last_consumed);
   return (size_t)ea->last_consumed;
}

static size_t tinyalsa_write_avail(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   ealsa_sframes_t avail = ealsa_avail(ea);
   return avail > 0 ? alsa_frames_to_bytes((size_t)avail, ea->frame_bytes) : 0;
}

static size_t tinyalsa_buffer_size(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   return ea->buffer_size;
}

/* Waits until the device can take @len bytes, bounded so a device
 * that has stopped draining hands the pass back. */
static size_t tinyalsa_wait_writable(void *data, size_t len)
{
   ealsa_t *ea    = (ealsa_t*)data;
   size_t   want  = alsa_bytes_to_frames(len, ea->frame_bytes);
   unsigned laps  = 8;
   if (want > ea->buffer_frames)
      want = ea->buffer_frames;
   while (laps--)
   {
      struct pollfd pfd;
      ealsa_sframes_t avail = ealsa_avail(ea);
      if (avail < 0)
         return 0;
      if ((size_t)avail >= want)
         return alsa_frames_to_bytes((size_t)avail, ea->frame_bytes);
      if (ea->nonblock || ea->is_paused)
         break;
      pfd.fd      = ea->fd;
      pfd.events  = POLLOUT;
      pfd.revents = 0;
      {
         int pr = ealsa_poll(&pfd, 1, ea->ready_timeout_ms);
         if (pr < 0 && errno == EINTR)
            continue;      /* a signal, not a device short of room */
         if (pr < 0 || (pfd.revents & (POLLHUP | POLLNVAL)))
            return 0;
         if (!pr)
            break;
      }
   }
   return tinyalsa_write_avail(ea);
}

static bool tinyalsa_stop(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   if (ea->is_paused)
      return true;
   if (ea->can_pause && ea->running)
   {
      int on = 1;
      if (ealsa_ioctl(ea->fd, EALSA_IOCTL_PAUSE, &on) == 0)
      {
         ea->is_paused = true;
         return true;
      }
   }
   /* No pause, or it was refused: dropped, and prepared again so the
    * next start has somewhere to begin. */
   ealsa_ioctl(ea->fd, EALSA_IOCTL_DROP, NULL);
   ea->running   = false;
   ea->is_paused = ealsa_ioctl(ea->fd, EALSA_IOCTL_PREPARE, NULL) == 0;
   return ea->is_paused;
}

static bool tinyalsa_start(void *data, bool is_shutdown)
{
   ealsa_t *ea = (ealsa_t*)data;
   (void)is_shutdown;
   if (!ea->is_paused)
      return true;
   if (ea->can_pause && ea->running)
   {
      int off = 0;
      if (ealsa_ioctl(ea->fd, EALSA_IOCTL_PAUSE, &off) < 0)
         return false;
   }
   ea->is_paused = false;
   return true;
}

static bool tinyalsa_alive(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   return ea && !ea->is_paused;
}

static void tinyalsa_set_nonblock_state(void *data, bool state)
{
   ealsa_t *ea = (ealsa_t*)data;
   ea->nonblock = state;
}

static bool tinyalsa_use_float(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   return ea->has_float;
}

static uint32_t tinyalsa_layout(void *data)
{
   ealsa_t *ea = (ealsa_t*)data;
   return ea ? ea->layout : AUDIO_LAYOUT_STEREO;
}

/* Keep the device picker in numeric card/device order. */
static int ealsa_compare_devices(const void *a, const void *b)
{
   const char *left = ((const struct audio_device_entry*)a)->name;
   const char *right = ((const struct audio_device_entry*)b)->name;
   unsigned lc = 0, rc = 0, ld = 0, rd = 0;
   ealsa_parse_index(&left, &lc);
   ealsa_parse_index(&right, &rc);
   if (lc != rc)
      return lc < rc ? -1 : 1;
   left++;
   right++;
   ealsa_parse_index(&left, &ld);
   ealsa_parse_index(&right, &rd);
   return ld < rd ? -1 : ld > rd;
}

#ifndef EALSA_DEVICE_DIR
#define EALSA_DEVICE_DIR "/dev/snd"
#endif

static struct audio_device_list *ealsa_devices(const char *suffix)
{
   struct audio_device_list *list = audio_device_list_new();
   struct dirent *entry;
   DIR *dir;
   if (!list)
      return NULL;
   if (!(dir = opendir(EALSA_DEVICE_DIR)))
      return list;
   while ((entry = readdir(dir)))
   {
      const char *p = entry->d_name;
      unsigned card, device;
      char label[32];
      if (strncmp(p, "pcmC", 4))
         continue;
      p += 4;
      if (*p < '0' || *p > '9' || !ealsa_parse_index(&p, &card) || *p++ != 'D'
            || *p < '0' || *p > '9' || !ealsa_parse_index(&p, &device) || strcmp(p, suffix))
         continue;
      snprintf(label, sizeof(label), "%u,%u", card, device);
      if (!audio_device_list_append(list, label, 0))
      {
         audio_device_list_free(list);
         closedir(dir);
         return NULL;
      }
   }
   closedir(dir);
   if (list->size > 1)
      qsort(list->entries, list->size, sizeof(*list->entries), ealsa_compare_devices);
   return list;
}

static void *tinyalsa_device_list_new(void *data)
{
   return ealsa_devices("p");
}

static void tinyalsa_device_list_free(void *data, void *array_list_data)
{
   struct audio_device_list *s = (struct audio_device_list*)array_list_data;
   (void)data;
   if (s)
      audio_device_list_free(s);
}

static size_t tinyalsa_underruns(void *data)
{
   tinyalsa_t *ea = (tinyalsa_t*)data;
   return ea ? retro_atomic_load_acquire_size(&ea->underruns) : 0;
}

/* An unplugged card's descriptor answers every request with ENODEV. */
static bool tinyalsa_lost(void *data)
{
   ealsa_sframes_t d = 0;
   return ealsa_ioctl(((ealsa_t*)data)->fd, EALSA_IOCTL_DELAY, &d) < 0
         && (errno == ENODEV || errno == ENXIO);
}

audio_driver_t audio_tinyalsa = {
   tinyalsa_init,
   tinyalsa_write,
   tinyalsa_stop,
   tinyalsa_start,
   tinyalsa_alive,
   tinyalsa_set_nonblock_state,
   tinyalsa_free,
   tinyalsa_use_float,
   "tinyalsa",
   tinyalsa_device_list_new,
   tinyalsa_device_list_free,
   tinyalsa_write_avail,
   tinyalsa_buffer_size,
   NULL, /* write_raw */
   tinyalsa_wait_writable,
   tinyalsa_frames_consumed,
   tinyalsa_underruns,
   tinyalsa_layout,
   NULL,  /* frames_consumed_fallback */
   NULL,  /* device_clock_ppm */
   NULL,  /* thread_grant */
   NULL,  /* write_begin */
   NULL,  /* write_end */
   NULL,  /* presentation_position */
   NULL,  /* set_pass_bytes */
   false, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   tinyalsa_lost
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"

#define EALSA_IOCTL_READI_FRAMES _IOR('A', 0x51, struct ealsa_xferi)

/* Control owns PREPARE, START and DROP. The reader only transfers
 * samples and reports an error for the take that encountered it.
 * The descriptor stays open until the capture worker has joined. */
enum ealsa_capture_state
{
   EALSA_MIC_STOPPED,
   EALSA_MIC_RUNNING,
   EALSA_MIC_XRUN,
   EALSA_MIC_LOST
};

typedef struct
{
   ealsa_t pcm;
   retro_atomic_int_t take; /* upper bits generation, low two state */
} ealsa_mic_t;

static void *ealsa_mic_init(void) { return &microphone_tinyalsa; }
static void ealsa_mic_free(void *driver_context) {}

static void ealsa_mic_close(void *driver_context, void *handle)
{
   ealsa_mic_t *mic = (ealsa_mic_t*)handle;
   if (!mic)
      return;
   tinyalsa_free(mic);
}

static void *ealsa_mic_open(void *context, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   char path[64];
   unsigned card = 0, index = 0;
   int format;
   ealsa_mic_t *mic;
   if (!context || !rate || !new_rate || !ealsa_parse_device(device, &card, &index))
      return NULL;
   mic = (ealsa_mic_t*)calloc(1, sizeof(*mic));
   if (!mic)
      return NULL;
   snprintf(path, sizeof(path), "/dev/snd/pcmC%uD%uc", card, index);
   mic->pcm.fd = ealsa_open_dev(path, O_RDONLY | O_NONBLOCK);
   if (mic->pcm.fd < 0)
      goto error;
   retro_atomic_int_init(&mic->take, EALSA_MIC_STOPPED);
   if (!ealsa_choose_format(mic->pcm.fd, 1, rate, &format))
   {
      rate = 48000;
      if (!ealsa_choose_format(mic->pcm.fd, 1, rate, &format))
      {
         rate = 44100;
         if (!ealsa_choose_format(mic->pcm.fd, 1, rate, &format))
            goto error;
      }
   }
   if (!ealsa_set_params(&mic->pcm, format, 1, rate, latency ? latency : 64, true))
      goto error;
   *new_rate = rate;
   return mic;
error:
   ealsa_mic_close(context, mic);
   return NULL;
}

static bool ealsa_mic_start(void *context, void *handle)
{
   ealsa_mic_t *mic = (ealsa_mic_t*)handle;
   int take, next;
   if (!mic)
      return false;
   take = retro_atomic_load_acquire_int(&mic->take);
   if ((take & 3) == EALSA_MIC_RUNNING)
      return true;
   if (ealsa_ioctl(mic->pcm.fd, EALSA_IOCTL_PREPARE, NULL) < 0 ||
         ealsa_ioctl(mic->pcm.fd, EALSA_IOCTL_START, NULL) < 0)
      return false;
   next = (int)(((unsigned)take + 4) & (unsigned)(INT_MAX - 3));
   retro_atomic_store_release_int(&mic->take, next | EALSA_MIC_RUNNING);
   return true;
}

static bool ealsa_mic_stop(void *context, void *handle)
{
   ealsa_mic_t *mic = (ealsa_mic_t*)handle;
   int take;
   if (!mic)
      return false;
   take = retro_atomic_load_acquire_int(&mic->take);
   if ((take & 3) == EALSA_MIC_STOPPED)
      return true;
   if ((take & 3) != EALSA_MIC_LOST &&
         ealsa_ioctl(mic->pcm.fd, EALSA_IOCTL_DROP, NULL) < 0)
      return false;
   retro_atomic_store_release_int(&mic->take, take & ~3);
   return true;
}

static bool ealsa_mic_alive(const void *context, const void *handle)
{
   const ealsa_mic_t *mic = (const ealsa_mic_t*)handle;
   int state;
   if (!mic)
      return false;
   state = retro_atomic_load_acquire_int(&mic->take) & 3;
   if (state == EALSA_MIC_XRUN)
      return ealsa_mic_start(NULL, (void*)handle);
   return state == EALSA_MIC_RUNNING;
}

static int ealsa_mic_read(void *context, void *handle, void *dst, size_t len)
{
   ealsa_mic_t *mic = (ealsa_mic_t*)handle;
   struct ealsa_xferi x;
   struct pollfd pfd;
   int take, rc, err;
   if (!mic || !dst)
      return -1;
   take = retro_atomic_load_acquire_int(&mic->take);
   if ((take & 3) != EALSA_MIC_RUNNING)
      return 0;
   x.frames = MIN(MIN(len, (size_t)INT_MAX) / mic->pcm.frame_bytes,
         mic->pcm.buffer_frames);
   if (!x.frames)
      return 0;
   pfd.fd = mic->pcm.fd;
   pfd.events = POLLIN;
   pfd.revents = 0;
   rc = ealsa_poll(&pfd, 1, mic->pcm.ready_timeout_ms);
   if (rc <= 0 || retro_atomic_load_acquire_int(&mic->take) != take)
      return 0;
   x.buf = dst;
   x.result = 0;
   if (pfd.revents & (POLLHUP | POLLNVAL))
      err = ENODEV;
   else
   {
      rc = ealsa_ioctl(mic->pcm.fd, EALSA_IOCTL_READI_FRAMES, &x);
      err = rc < 0 ? errno : (x.result < 0 ? (int)-x.result : 0);
   }
   if (err == EPIPE || err == ESTRPIPE || err == ENODEV)
      retro_atomic_cas_int(&mic->take, take, (take & ~3) |
            (err == ENODEV ? EALSA_MIC_LOST : EALSA_MIC_XRUN));
   if (retro_atomic_load_acquire_int(&mic->take) != take)
      return 0;
   if (err)
      return err == EAGAIN || err == EINTR ? 0 : -1;
   return (ealsa_uframes_t)x.result <= x.frames ?
         (int)(x.result * mic->pcm.frame_bytes) : -1;
}

static bool ealsa_mic_float(const void *context, const void *handle)
{
   const ealsa_mic_t *mic = (const ealsa_mic_t*)handle;
   return mic && mic->pcm.has_float;
}

static struct audio_device_list *ealsa_mic_devices(const void *context)
{
   return ealsa_devices("c");
}

static void ealsa_mic_devices_free(const void *context, struct audio_device_list *list)
{
   audio_device_list_free(list);
}

static void ealsa_mic_drop(void *context, void *handle)
{
   ealsa_mic_t *mic = (ealsa_mic_t*)handle;
   unsigned char scratch[2048];
   unsigned i;
   for (i = 0; i < 64; i++)
   {
      struct pollfd pfd;
      pfd.fd      = mic->pcm.fd;
      pfd.events  = POLLIN;
      pfd.revents = 0;
      /* The read waits for a device that is not ready. */
      if (     ealsa_poll(&pfd, 1, 0) <= 0
            || ealsa_mic_read(context, handle, scratch, sizeof(scratch)) <= 0)
         break;
   }
}

microphone_driver_t microphone_tinyalsa = {
   ealsa_mic_init, ealsa_mic_free, ealsa_mic_read, "tinyalsa",
   ealsa_mic_devices, ealsa_mic_devices_free, ealsa_mic_open, ealsa_mic_close,
   ealsa_mic_alive, ealsa_mic_start, ealsa_mic_stop, ealsa_mic_float, NULL, NULL, NULL, true,
   NULL, ealsa_mic_drop
};
#endif

#endif /* HAVE_TINYALSA */
