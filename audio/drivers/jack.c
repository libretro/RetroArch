/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include <jack/jack.h>
#include "../device_list.h"
#include <jack/types.h>
#include <jack/ringbuffer.h>

#include <boolean.h>
#include <compat/strl.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

#include "../../configuration.h"
#include "../audio_driver.h"
#include "../../verbosity.h"

#ifdef HAVE_DYLIB
#include <dynamic/dylib.h>
#endif

/* libjack, reached through this table. With dynamic loading it is
 * opened when the driver is first asked for, so the binary has no
 * link dependency on it and runs where the library is absent - a
 * runtime or distribution without JACK simply has no JACK driver.
 * Without dynamic loading the table holds the linked symbols. */
typedef struct ja_api
{
#ifdef HAVE_DYLIB
   dylib_t lib;
#endif
   jack_client_t *(*client_open)(const char *client_name,
         jack_options_t options, jack_status_t *status, ...);
   int (*client_close)(jack_client_t *client);
   int (*activate)(jack_client_t *client);
   int (*deactivate)(jack_client_t *client);
   int (*connect)(jack_client_t *client, const char *source_port,
         const char *destination_port);
   void (*free)(void *ptr);
   jack_nframes_t (*get_buffer_size)(jack_client_t *client);
   int (*get_cycle_times)(const jack_client_t *client,
         jack_nframes_t *current_frames, jack_time_t *current_usecs,
         jack_time_t *next_usecs, float *period_usecs);
   const char **(*get_ports)(jack_client_t *client,
         const char *port_name_pattern, const char *type_name_pattern,
         unsigned long flags);
   jack_nframes_t (*get_sample_rate)(jack_client_t *client);
   void (*on_shutdown)(jack_client_t *client,
         JackShutdownCallback shutdown_callback, void *arg);
   void *(*port_get_buffer)(jack_port_t *port, jack_nframes_t nframes);
   /* Optional: a weak export in JACK's own headers, absent from
    * servers older than the latency API. NULL reads as no latency. */
   void (*port_get_latency_range)(jack_port_t *port,
         jack_latency_callback_mode_t mode, jack_latency_range_t *range);
   const char *(*port_name)(const jack_port_t *port);
   jack_port_t *(*port_register)(jack_client_t *client,
         const char *port_name, const char *port_type,
         unsigned long flags, unsigned long buffer_size);
   int (*set_buffer_size_callback)(jack_client_t *client,
         JackBufferSizeCallback bufsize_callback, void *arg);
   int (*set_process_callback)(jack_client_t *client,
         JackProcessCallback process_callback, void *arg);
   int (*set_sample_rate_callback)(jack_client_t *client,
         JackSampleRateCallback srate_callback, void *arg);
   int (*set_xrun_callback)(jack_client_t *client,
         JackXRunCallback xrun_callback, void *arg);
   jack_ringbuffer_t *(*ringbuffer_create)(size_t sz);
   void (*ringbuffer_free)(jack_ringbuffer_t *rb);
   void (*ringbuffer_get_read_vector)(const jack_ringbuffer_t *rb,
         jack_ringbuffer_data_t *vec);
   int (*ringbuffer_mlock)(jack_ringbuffer_t *rb);
   void (*ringbuffer_read_advance)(jack_ringbuffer_t *rb, size_t cnt);
   size_t (*ringbuffer_write)(jack_ringbuffer_t *rb, const char *src,
         size_t cnt);
   size_t (*ringbuffer_write_space)(const jack_ringbuffer_t *rb);
   void (*ringbuffer_get_write_vector)(const jack_ringbuffer_t *rb,
         jack_ringbuffer_data_t *vec);
   void (*ringbuffer_write_advance)(jack_ringbuffer_t *rb, size_t cnt);
} ja_api_t;

#ifdef HAVE_DYLIB

/* Whoever loads first publishes; a loser of the race drops its copy.
 * The library is never closed: the server's threads run inside it
 * until a client is closed, and a client may still be open when the
 * frontend tears the driver down from another thread. */
#ifdef RETRO_ATOMIC_HAS_PTR
static retro_atomic_ptr_t ja_api_published;
#else
static ja_api_t          *ja_api_published;
#endif

/* The sizeof is never evaluated: it references no symbol, and makes
 * the compiler hold each field's type against libjack's prototype.
 * The bytes are copied rather than cast, as dbus_runtime.c does. */
#define JA_SYM(field, name) \
   (void)sizeof(t->field == name); \
   if (!(sym = dylib_proc(t->lib, #name))) \
      goto fail; \
   memcpy(&t->field, &sym, sizeof(sym))

static ja_api_t *ja_api_load(void)
{
   /* Homebrew on Apple silicon installs outside the default search
    * path, which a linked binary reached through its install name. */
   static const char *const names[] = {
#if defined(_WIN64)
      "libjack64.dll",
#elif defined(_WIN32)
      "libjack.dll",
#elif defined(__APPLE__)
      "libjack.0.dylib",
      "/opt/homebrew/lib/libjack.0.dylib",
#else
      "libjack.so.0",
#endif
      NULL
   };
   size_t i;
   function_t sym;
   ja_api_t *t = (ja_api_t*)calloc(1, sizeof(*t));

   if (!t)
      return NULL;
   for (i = 0; names[i] && !t->lib; i++)
      t->lib = dylib_load(names[i]);
   if (!t->lib)
   {
      free(t);
      return NULL;
   }

   JA_SYM(client_open,                jack_client_open);
   JA_SYM(client_close,               jack_client_close);
   JA_SYM(activate,                   jack_activate);
   JA_SYM(deactivate,                 jack_deactivate);
   JA_SYM(connect,                    jack_connect);
   JA_SYM(free,                       jack_free);
   JA_SYM(get_buffer_size,            jack_get_buffer_size);
   JA_SYM(get_cycle_times,            jack_get_cycle_times);
   JA_SYM(get_ports,                  jack_get_ports);
   JA_SYM(get_sample_rate,            jack_get_sample_rate);
   JA_SYM(on_shutdown,                jack_on_shutdown);
   JA_SYM(port_get_buffer,            jack_port_get_buffer);
   JA_SYM(port_name,                  jack_port_name);
   JA_SYM(port_register,              jack_port_register);
   JA_SYM(set_buffer_size_callback,   jack_set_buffer_size_callback);
   JA_SYM(set_process_callback,       jack_set_process_callback);
   JA_SYM(set_sample_rate_callback,   jack_set_sample_rate_callback);
   JA_SYM(set_xrun_callback,          jack_set_xrun_callback);
   JA_SYM(ringbuffer_create,          jack_ringbuffer_create);
   JA_SYM(ringbuffer_free,            jack_ringbuffer_free);
   JA_SYM(ringbuffer_get_read_vector, jack_ringbuffer_get_read_vector);
   JA_SYM(ringbuffer_mlock,           jack_ringbuffer_mlock);
   JA_SYM(ringbuffer_read_advance,    jack_ringbuffer_read_advance);
   JA_SYM(ringbuffer_write,           jack_ringbuffer_write);
   JA_SYM(ringbuffer_write_space,     jack_ringbuffer_write_space);
   JA_SYM(ringbuffer_get_write_vector, jack_ringbuffer_get_write_vector);
   JA_SYM(ringbuffer_write_advance,   jack_ringbuffer_write_advance);

   (void)sizeof(t->port_get_latency_range == jack_port_get_latency_range);
   if ((sym = dylib_proc(t->lib, "jack_port_get_latency_range")))
      memcpy(&t->port_get_latency_range, &sym, sizeof(sym));
   return t;

fail:
   dylib_close(t->lib);
   free(t);
   return NULL;
}

#undef JA_SYM

static const ja_api_t *ja_api_get(void)
{
   ja_api_t *t;
#ifdef RETRO_ATOMIC_HAS_PTR
   if ((t = (ja_api_t*)retro_atomic_load_acquire_ptr(&ja_api_published)))
      return t;
   if (!(t = ja_api_load()))
      return NULL;
   if (!retro_atomic_cas_ptr(&ja_api_published, NULL, t))
   {
      dylib_close(t->lib);
      free(t);
      return (const ja_api_t*)retro_atomic_load_acquire_ptr(&ja_api_published);
   }
   return t;
#else
   /* Without pointer atomics there are no threads to race. */
   if (!(t = ja_api_published))
      t = ja_api_published = ja_api_load();
   return t;
#endif
}

#else

static const ja_api_t ja_api_linked = {
   jack_client_open,
   jack_client_close,
   jack_activate,
   jack_deactivate,
   jack_connect,
   jack_free,
   jack_get_buffer_size,
   jack_get_cycle_times,
   jack_get_ports,
   jack_get_sample_rate,
   jack_on_shutdown,
   jack_port_get_buffer,
   jack_port_get_latency_range,
   jack_port_name,
   jack_port_register,
   jack_set_buffer_size_callback,
   jack_set_process_callback,
   jack_set_sample_rate_callback,
   jack_set_xrun_callback,
   jack_ringbuffer_create,
   jack_ringbuffer_free,
   jack_ringbuffer_get_read_vector,
   jack_ringbuffer_mlock,
   jack_ringbuffer_read_advance,
   jack_ringbuffer_write,
   jack_ringbuffer_write_space,
   jack_ringbuffer_get_write_vector,
   jack_ringbuffer_write_advance
};

static const ja_api_t *ja_api_get(void) { return &ja_api_linked; }

#endif

#define JACK_MAX_PORTS 8
#define FRAMES(x) (x / (sizeof(float) * jd->channels))

/* libjack keeps what its clients share with the server in globals, and a
 * client opened beside one whose server has died takes them from under
 * it: closing the dead one then crashes. So once a server is lost, every
 * client it leaves behind - playback's, the microphone's - is closed
 * before another is opened; an open refused here is tried again. Nor
 * does such a try start a server of its own: it would take the device
 * from the one being restarted. */
static retro_atomic_int_t ja_clients     = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t ja_server_lost = RETRO_ATOMIC_INT_INITIALIZER(0);

static jack_client_t *ja_client_open(const ja_api_t *jk, const char *name,
      jack_options_t options)
{
   jack_status_t status;
   jack_client_t *client;
   if (retro_atomic_load_acquire_int(&ja_server_lost))
   {
      if (retro_atomic_load_acquire_int(&ja_clients))
         return NULL;
      options = (jack_options_t)(options | JackNoStartServer);
   }
   if ((client = jk->client_open(name, options, &status)))
   {
      retro_atomic_store_release_int(&ja_server_lost, 0);
      retro_atomic_fetch_add_int(&ja_clients, 1);
   }
   return client;
}

static void ja_client_close(const ja_api_t *jk, jack_client_t *client)
{
   jk->client_close(client);
   retro_atomic_fetch_sub_int(&ja_clients, 1);
}

typedef struct jack
{
   const ja_api_t *jk;
   jack_client_t *client;
   jack_port_t *ports[JACK_MAX_PORTS];
   unsigned channels;   /* ports, and samples a frame in the ring */
   uint32_t layout;     /* the frontend's mask, one port a position */
   jack_ringbuffer_t *buffer;
   /* The frontend's reinit latch, taken on the main thread at init:
    * the server's callbacks run on its threads, where reaching for a
    * frontend singleton is the thing the worker-read audit exists to
    * catch. wasapi does the same at sthread_create. */
   retro_atomic_int_t *reinit_request;
#ifdef HAVE_THREADS
   /* Parked on by the writer; notified from JACK's process and
    * shutdown callbacks. An eventcount, not a lock and condition
    * variable: on the lock-free backend the notify is an atomic bump
    * and a gated wake, so the process callback - JACK's realtime
    * thread, where taking a lock risks priority inversion against
    * the very thread it wakes - never takes one, which the old
    * scond_signal could on the portable backend. The prepare/commit
    * window also closes the lost-single-wakeup race the shutdown
    * path's comment used to manage with timed waits alone. */
   retro_eventcount_t park;
#endif
   size_t buffer_size;
#ifdef HAVE_THREADS
   /* Bound for the blocking wait in ja_write, one process period.
    * See the note there. */
   int64_t wait_us;
#endif
   /* Frames the server has asked for since the client started, for the
    * sink rate estimate. ja_process_cb() is called once per period with
    * the period's length, so this counts the device's own clock -
    * silence during an underrun included, because the period elapsed
    * either way. Written only by the process callback, read by the
    * frontend through ja_frames_consumed(). */
   retro_atomic_size_t consumed;
   /* Periods the process callback could not fill from the ring: the
    * frontend starving this driver, which is not the same event as
    * the server missing its own deadline - that is counted next to
    * it, from the XRUN callback, because the answer to each is
    * different and a ring that is already big enough is not the fix
    * for the second. */
   retro_atomic_size_t underruns;
   retro_atomic_size_t xruns;

   /* The device clock, from the cycle times the server keeps.
    *
    * consumed above counts the frames the server asked for, which is
    * device-paced and is what the sink estimate uses - but it says
    * nothing about when those frames went out.
    * jack_get_cycle_times() does: it returns the frame time at the
    * start of the cycle together with the microsecond time of the same
    * instant, which is the pair this needs, and it is meant to be
    * called from the process callback.
    *
    * current_frames is 32 bits and wraps in about a day at 48 kHz, so
    * the difference is taken between cycles and accumulated, which is
    * correct across the wrap as long as a cycle is shorter than the
    * wrap - which it is by nine orders of magnitude.
    *
    * A fit over every cycle, not two points: noise on a single anchor
    * divides by the window and reads as drift. Touched only by the
    * process callback; the result is published as one int, in ppm.
    * Nothing here feeds rate control. */
   jack_nframes_t     clk_last_frames;
   uint64_t           clk_frames_total;
   uint64_t           clk_anchor_usec;
   int                clk_have_anchor;
   double             clk_sx, clk_sy, clk_sxx, clk_sxy, clk_n;
   unsigned           clk_rate;
   retro_atomic_int_t clk_ppm; /* AUDIO_CLOCK_PPM_NONE until known */
   /* The server's period this driver was sized for. */
   jack_nframes_t period;
   /* Written by the server's threads, read by the frontend's. Was a
    * volatile bool, which orders nothing between threads. */
   retro_atomic_int_t shutdown;
   retro_atomic_int_t is_paused;
   bool nonblock;
} jack_t;

static size_t ja_read_deinterleaved(jack_t *jd, float *dst[JACK_MAX_PORTS], jack_nframes_t dst_offset,
      jack_ringbuffer_data_t buf, jack_nframes_t nframes)
{
   unsigned i;
   jack_nframes_t j, frames_avail;
   const float *src = (const float *)buf.buf;

   if (nframes <= 0)
      return 0;

   frames_avail = FRAMES(buf.len);
   nframes = nframes < frames_avail ? nframes : frames_avail;

   for (j = 0; j < nframes; j++)
      for (i = 0; i < jd->channels; i++)
         dst[i][dst_offset + j] = *src++;

   return nframes;
}

/* Frames the server has taken since the client started. JACK calls the
 * process callback once per period and says how long the period is, so
 * counting what it asks for counts device time; there is no queue to
 * subtract, unlike ALSA, because the callback is the device consuming
 * the audio rather than a queue being filled. */
/* The server clock, for the statistics overlay. */
static bool ja_device_clock_ppm(void *data, double *ppm)
{
   jack_t *jd = (jack_t*)data;
   int v;
   if (!jd)
      return false;
   v = retro_atomic_load_acquire_int(&jd->clk_ppm);
   if (v == AUDIO_CLOCK_PPM_NONE)
      return false;
   *ppm = (double)v;
   return true;
}

static size_t ja_frames_consumed(void *data)
{
   jack_t *jd = (jack_t*)data;
   if (!jd)
      return 0;
   return retro_atomic_load_acquire_size(&jd->consumed);
}

static int ja_process_cb(jack_nframes_t nframes, void *data)
{
   jack_t        *jd = (jack_t*)data;
   unsigned       i;
   float         *dst[JACK_MAX_PORTS];
   jack_ringbuffer_data_t buf[2];
   jack_nframes_t read = 0;

   if (nframes > 0)
   {
      retro_atomic_fetch_add_size(&jd->consumed, (size_t)nframes);

      /* The device clock - see the note on the fields. Two reads and a
       * handful of flops, on a call meant for this thread. */
      {
         jack_nframes_t cur_f = 0;
         jack_time_t    cur_u = 0, next_u = 0;
         float          per_u = 0.0f;

         if (     jd->clk_rate
               && jd->jk->get_cycle_times(jd->client, &cur_f, &cur_u,
                     &next_u, &per_u) == 0)
         {
            if (!jd->clk_have_anchor)
            {
               jd->clk_last_frames  = cur_f;
               jd->clk_frames_total = 0;
               jd->clk_anchor_usec  = (uint64_t)cur_u;
               jd->clk_have_anchor  = 1;
               jd->clk_sx = jd->clk_sy = jd->clk_sxx = 0.0;
               jd->clk_sxy = jd->clk_n = 0.0;
            }
            else if ((uint64_t)cur_u > jd->clk_anchor_usec)
            {
               /* Wrap-safe in 32 bits, which is what the difference of
                * two jack_nframes_t is. */
               jack_nframes_t step = cur_f - jd->clk_last_frames;
               double x, y, d;

               jd->clk_last_frames   = cur_f;
               jd->clk_frames_total += (uint64_t)step;

               x = (double)((uint64_t)cur_u - jd->clk_anchor_usec)
                  / 1000000.0;
               y = (double)jd->clk_frames_total;

               jd->clk_sx  += x;
               jd->clk_sy  += y;
               jd->clk_sxx += x * x;
               jd->clk_sxy += x * y;
               jd->clk_n   += 1.0;

               d = jd->clk_n * jd->clk_sxx - jd->clk_sx * jd->clk_sx;
               if (x >= 1.0 && d > 0.0)
               {
                  double slope = (jd->clk_n * jd->clk_sxy
                        - jd->clk_sx * jd->clk_sy) / d;
                  double ppm   = (slope / (double)jd->clk_rate - 1.0)
                     * 1000000.0;
                  if (ppm > -100000.0 && ppm < 100000.0)
                  {
                     retro_atomic_store_release_int(&jd->clk_ppm, (int)ppm);
                  }
               }
            }
            else
            {
               jd->clk_last_frames  = cur_f;
               jd->clk_frames_total = 0;
               jd->clk_anchor_usec  = (uint64_t)cur_u;
               jd->clk_sx = jd->clk_sy = jd->clk_sxx = 0.0;
               jd->clk_sxy = jd->clk_n = 0.0;
            }
         }
      }

      for (i = 0; i < jd->channels; i++)
         dst[i] = (float *)jd->jk->port_get_buffer(jd->ports[i], nframes);

      /* Paused: silence out, and the ring left where it is. The
       * client stays live and connected - the graph, the scheduling
       * and the queued audio all survive a pause, and resuming is the
       * next period rather than a reconnection - but a pause that
       * went on reading would drain what is queued and then play
       * silence, which is not a pause. */
      if (retro_atomic_load_acquire_int(&jd->is_paused))
      {
         for (i = 0; i < jd->channels; i++)
            memset(dst[i], 0, (size_t)nframes * sizeof(float));
      }
      else
      {
         jd->jk->ringbuffer_get_read_vector(jd->buffer, buf);

         for (i = 0; i < 2; i++)
            read += ja_read_deinterleaved(jd, dst, read, buf[i], nframes - read);

         jd->jk->ringbuffer_read_advance(jd->buffer, read * sizeof(float) * jd->channels);

         if (read < nframes)
            retro_atomic_fetch_add_size(&jd->underruns, 1);

         for (; read < nframes; read++)
            for (i = 0; i < jd->channels; i++)
               dst[i][read] = 0.0f;
      }
   }
#ifdef HAVE_THREADS
   retro_eventcount_notify(&jd->park);
#endif
   return 0;
}

/* The server's rate or its period changing makes everything
 * downstream wrong: what the resampler produces, what the ring was
 * sized for, how long a write waits, and what latency was reported.
 * A rate change is the worse of the two - 48000 against 44100 is
 * nearly nine percent, where rate control moves half of one - and
 * nothing slow can recover it. Neither is repaired from the server's
 * own thread; the frontend is asked to build this driver again, on
 * its own thread, against whatever the server now is.
 *
 * Only for a change: JACK 2 calls both on every activation with the
 * values the client already has, and asking then had the frontend
 * build the driver again for as long as it ran. */
static int ja_sample_rate_cb(jack_nframes_t nframes, void *data)
{
   jack_t *jd = (jack_t*)data;
   if (jd && nframes != (jack_nframes_t)jd->clk_rate)
      retro_atomic_store_release_int(jd->reinit_request, 1);
   return 0;
}

static int ja_buffer_size_cb(jack_nframes_t nframes, void *data)
{
   jack_t *jd = (jack_t*)data;
   if (jd && nframes != jd->period)
      retro_atomic_store_release_int(jd->reinit_request, 1);
   return 0;
}

/* The server missing its own deadline, which is not this driver
 * starving it: counted apart from the ring's own underruns, because
 * a bigger ring is the answer to one and not the other. */
static int ja_xrun_cb(void *data)
{
   jack_t *jd = (jack_t*)data;
   if (jd)
      retro_atomic_fetch_add_size(&jd->xruns, 1);
   return 0;
}

static void ja_shutdown_cb(void *data)
{
   jack_t *jd = (jack_t*)data;

   if (!jd)
      return;

   retro_atomic_store_release_int(&ja_server_lost, 1);
   retro_atomic_store_release_int(&jd->shutdown, 1);
   retro_atomic_store_release_int(jd->reinit_request, 1);
#ifdef HAVE_THREADS
   /* One notify, never repeated: the eventcount's seq_cst pairing
    * makes it land against any writer mid-registration, which the
    * bare signal could lose. The timed waits stay as the lap
    * clock. */
   retro_eventcount_notify(&jd->park);
#endif
}

/* The two ports the setting may name, then the server's physical
 * inputs in order for the rest - which, past stereo, is where the
 * user's patchbay takes over. Returns the count filled; a server with
 * fewer physical inputs than the layout has positions leaves the
 * rest unconnected. */
static int ja_parse_ports(jack_t *jd, char **dest_ports, const char **jports)
{
   int i;
   int parsed               = 0;
   settings_t *settings     = config_get_ptr();
   const char *audio_device = settings->arrays.audio_device;
   const char *comma        = strchr(audio_device, ',');

   if (comma && comma != audio_device)
   {
      dest_ports[parsed++] = strldup(audio_device,
            (size_t)(comma - audio_device) + 1);
      if (*(comma + 1))
         dest_ports[parsed++] = strdup(comma + 1);
   }
   else if (*audio_device)
      dest_ports[parsed++] = strdup(audio_device);

   for (i = parsed; i < (int)jd->channels; i++)
   {
      int k;
      for (k = 0; k <= i && jports[k]; k++) ;
      if (k <= i)
         break;                 /* the server has no more physical inputs */
      dest_ports[i] = strdup(jports[i]);
   }

   return i;
}

static size_t ja_find_buffersize(jack_t *jd, int latency, unsigned out_rate)
{
   jack_latency_range_t range;
   int i, buffer_frames, min_buffer_frames;
   int jack_latency     = 0;
   int           frames = latency * out_rate / 1000;

   if (jd->jk->port_get_latency_range)
   {
      for (i = 0; i < (int)jd->channels; i++)
      {
         jd->jk->port_get_latency_range(jd->ports[i], JackPlaybackLatency, &range);
         if ((int)range.max > jack_latency)
            jack_latency = range.max;
      }
   }

   RARCH_LOG("[JACK] Jack latency is %d frames.\n", jack_latency);
   /* The graph's own stage behind the ring, for the statistics
    * overlay: what the port reports for playback, at the JACK rate the
    * driver runs at. */
   audio_driver_set_device_latency((size_t)jack_latency);

   buffer_frames     = frames - jack_latency;
   min_buffer_frames = jd->jk->get_buffer_size(jd->client) * 2;

   RARCH_LOG("[JACK] Minimum buffer size is %d frames.\n", min_buffer_frames);

   if (buffer_frames < min_buffer_frames)
      buffer_frames = min_buffer_frames;

   /* The ring holds interleaved float, a sample a channel a frame.
    * Sized at one sample a frame it held half the frames asked for, and
    * buffer_size() reported that half, so the rate control's setpoint -
    * half of it again - sat at a quarter of the latency setting. */
   return buffer_frames * jd->channels * sizeof(jack_default_audio_sample_t);
}

static void *ja_init(const char *device,
      unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   int i;
   char *dest_ports[JACK_MAX_PORTS];
   const char **jports = NULL;
   /* one output port a position of the frontend's layout, named for
    * the position, in the mask's ascending order */
   static const char *port_names[16] = {
      "front-left", "front-right", "front-center", "lfe",
      "rear-left", "rear-right", "front-left-of-center", "front-right-of-center",
      "rear-center", "side-left", "side-right", NULL, NULL, NULL, NULL, NULL };
   uint32_t layout   = audio_driver_requested_layout();
   unsigned channels = audio_layout_channels(layout);
   size_t       bufsize = 0;
   int           parsed = 0;
   jack_t           *jd = (jack_t*)calloc(1, sizeof(jack_t));

   if (!jd)
      return NULL;

   retro_atomic_size_init(&jd->consumed, 0);
   retro_atomic_size_init(&jd->underruns, 0);
   retro_atomic_size_init(&jd->xruns, 0);
   retro_atomic_int_init(&jd->shutdown, 0);
   /* Not paused, which is what the plain bool this replaced was
    * zero-initialised to: a driver that came up paused would be
    * silent for any path that does not call start(), and that is a
    * behaviour change this has no reason to make. Set before the
    * client is activated, since the process callback reads it. */
   retro_atomic_int_init(&jd->is_paused, 0);

#ifdef HAVE_THREADS
   if (!retro_eventcount_init(&jd->park))
      goto error;
#endif

   jd->reinit_request = &audio_state_get_ptr()->reinit_request;

   if (!(jd->jk = ja_api_get()))
   {
      RARCH_ERR("[JACK] libjack could not be loaded.\n");
      goto error;
   }

   jd->client = ja_client_open(jd->jk, "RetroArch", JackNullOption);
   if (!jd->client)
      goto error;

   *new_rate     = jd->jk->get_sample_rate(jd->client);
   jd->clk_rate  = *new_rate;
   jd->period    = jd->jk->get_buffer_size(jd->client);
   retro_atomic_int_init(&jd->clk_ppm, AUDIO_CLOCK_PPM_NONE);

   jd->jk->set_process_callback(jd->client, ja_process_cb, jd);
   /* Registered before activation, as JACK requires of a client that
    * depends on either - and this depends on both. */
   jd->jk->set_sample_rate_callback(jd->client, ja_sample_rate_cb, jd);
   jd->jk->set_buffer_size_callback(jd->client, ja_buffer_size_cb, jd);
   jd->jk->set_xrun_callback(jd->client, ja_xrun_cb, jd);
   jd->jk->on_shutdown(jd->client, ja_shutdown_cb, jd);

   if (channels < 2 || channels > JACK_MAX_PORTS)
   {
      layout   = AUDIO_LAYOUT_STEREO;
      channels = 2;
   }
   jd->layout   = layout;
   jd->channels = channels;
   if (channels == 2)
   {
      jd->ports[0] = jd->jk->port_register(jd->client, "left", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
      jd->ports[1] = jd->jk->port_register(jd->client, "right", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
   }
   else
   {
      unsigned bit, n = 0;
      for (bit = 0; bit < 16 && n < channels; bit++)
         if (layout & (1u << bit))
            jd->ports[n++] = jd->jk->port_register(jd->client, port_names[bit] ? port_names[bit] : "out",
                  JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
   }
   for (i = 0; i < (int)channels; i++)
      if (!jd->ports[i])
      {
         RARCH_ERR("[JACK] Failed to register ports.\n");
         goto error;
      }
   if (channels > 2)
      RARCH_LOG("[JACK] %u output ports for layout 0x%03x, named for their positions.\n", channels, layout);

   jports = jd->jk->get_ports(jd->client, NULL, NULL, JackPortIsPhysical | JackPortIsInput);
   if (!jports)
   {
      RARCH_ERR("[JACK] Failed to get ports.\n");
      goto error;
   }

   bufsize         = ja_find_buffersize(jd, latency, *new_rate);
   jd->buffer_size = bufsize;

#ifdef HAVE_THREADS
   /* One process-callback period, floored so a tiny JACK buffer does
    * not turn the bounded wait into a spin. */
   jd->wait_us     = *new_rate
      ? (int64_t)jd->period * 1000000 / *new_rate
      : 1000;
   if (jd->wait_us < 1000)
      jd->wait_us  = 1000;
#endif

   RARCH_LOG("[JACK] Internal buffer size: %d frames.\n", (int)(bufsize / (jd->channels * sizeof(jack_default_audio_sample_t))));

   jd->buffer = jd->jk->ringbuffer_create(bufsize);
   /* Kept out of the pager's reach: the process callback reads this
    * ring on a realtime thread, where a page fault is a missed
    * deadline. A system that will not allow it says so and audio
    * carries on - a restrictive memlock limit is a configuration, not
    * a failure. */
   if (jd->buffer && jd->jk->ringbuffer_mlock(jd->buffer) != 0)
      RARCH_WARN("[JACK] The ring could not be locked into memory; a page fault on the realtime thread will cost a period.\n");
   if (!jd->buffer)
   {
      RARCH_ERR("[JACK] Failed to create buffers.\n");
      goto error;
   }

   parsed = ja_parse_ports(jd, dest_ports, jports);

   if (jd->jk->activate(jd->client) < 0)
   {
      RARCH_ERR("[JACK] Failed to activate Jack.\n");
      goto error;
   }

   /* The first two must connect, as always; a position past stereo
    * with nowhere to go is left for the patchbay, and said so. */
   for (i = 0; i < parsed; i++)
   {
      if (jd->jk->connect(jd->client, jd->jk->port_name(jd->ports[i]), dest_ports[i]))
      {
         if (i < 2)
         {
            RARCH_ERR("[JACK] Failed to connect to Jack port.\n");
            goto error;
         }
         RARCH_WARN("[JACK] Port %s did not connect to %s; connect it in the patchbay.\n",
               jd->jk->port_name(jd->ports[i]), dest_ports[i]);
      }
   }
   if (parsed < (int)jd->channels)
      RARCH_WARN("[JACK] %u of %u ports left unconnected: the server has %d physical inputs. Connect them in the patchbay.\n",
            jd->channels - (unsigned)parsed, jd->channels, parsed);

   for (i = 0; i < parsed; i++)
      free(dest_ports[i]);

   jd->jk->free((void*)jports);
   return jd;

error:
   for (i = 0; i < parsed; i++)
      free(dest_ports[i]);
   if (jports)
      jd->jk->free((void*)jports);
   /* The client, ring, condition and lock are made before the server
    * is asked for anything; a server that is not there leaves all four
    * to release. */
   if (jd->client)
      ja_client_close(jd->jk, jd->client);
   if (jd->buffer)
      jd->jk->ringbuffer_free(jd->buffer);
#ifdef HAVE_THREADS
   retro_eventcount_free(&jd->park);
#endif
   free(jd);
   return NULL;
}

/* How many period-long waits a blocked write or wait_writable() may
 * take before it gives up on the server making room. The process
 * callback frees a period every period on a running graph; a graph
 * that has stopped running it - the client deactivated, the server
 * frozen - never does, and shutdown_cb is not called for that. */
#define JACK_WAIT_LAPS 8

static ssize_t ja_write(void *data, const void *buf_, size_t len)
{
   size_t _len = 0;
   jack_t      *jd = (jack_t*)data;
   const char *buf = (const char *)buf_;
   int laps        = JACK_WAIT_LAPS;

   while (len > 0)
   {
      size_t avail, to_write;

      if (retro_atomic_load_acquire_int(&jd->shutdown))
         return 0;

      avail = jd->jk->ringbuffer_write_space(jd->buffer);

      to_write = (len < avail) ? len : avail;
      /* Quantise to whole stereo frames, not single floats.  JACK's
       * ringbuffer holds size-1 bytes, so with frame-aligned usage the
       * free space is never frame-aligned: rounding to sizeof(float)
       * let the first ring-full write land on a half frame, after which
       * every sample was L/R-swapped (with a one-sample interchannel
       * skew) for the rest of the session.  The process callback reads
       * in whole frames, so the writer must feed whole frames. */
      to_write = (to_write / (jd->channels * sizeof(float))) * (jd->channels * sizeof(float));

      if (to_write > 0)
      {
         jd->jk->ringbuffer_write(jd->buffer, buf, to_write);
         buf     += to_write;
         len     -= to_write;
         _len    += to_write;
      }
      else if (!jd->nonblock)
      {
#ifdef HAVE_THREADS
         /* Timed, not indefinite: the timeout is the lap clock for
          * the graph-stalled bound below.  The predicate - the
          * ringbuffer's write space, and jd->shutdown - is re-checked
          * inside the eventcount's window, so the one notify that is
          * never repeated (ja_shutdown_cb's, after the server goes
          * away and ja_process_cb stops firing) can no longer fall
          * between the test and the park: a notify inside the window
          * makes the commit fall through. */
         {
            int key = retro_eventcount_prepare_wait(&jd->park);
            if (   retro_atomic_load_acquire_int(&jd->shutdown)
                || jd->jk->ringbuffer_write_space(jd->buffer)
                      >= jd->channels * sizeof(float))
               retro_eventcount_cancel_wait(&jd->park);
            else
               retro_eventcount_commit_wait_timeout(&jd->park, key,
                     jd->wait_us);
         }
         /* Bounded overall as well as per wait: a graph that never
          * makes room ends the write with what went. */
         if (--laps < 0)
            break;
#else
         break;
#endif
         continue;
      }
      else
         break;
   }

   return _len;
}

static bool ja_stop(void *data)
{
   jack_t *jd = (jack_t*)data;
   if (jd)
      retro_atomic_store_release_int(&jd->is_paused, 1);
   return true;
}

static bool ja_alive(void *data)
{
   jack_t *jd = (jack_t*)data;
   if (!jd)
      return false;
   /* A server that has gone is not alive, whatever the pause flag
    * says: the two were independent and only the pause was reported,
    * so a client whose server died read as playing. */
   if (retro_atomic_load_acquire_int(&jd->shutdown))
      return false;
   return !retro_atomic_load_acquire_int(&jd->is_paused);
}

static void ja_set_nonblock_state(void *data, bool state)
{
   jack_t *jd = (jack_t*)data;
   if (jd)
      jd->nonblock = state;
}

static bool ja_start(void *data, bool is_shutdown)
{
   jack_t *jd = (jack_t*)data;
   if (!jd)
      return false;
   /* Nothing to start on a client whose server has gone; saying so
    * lets the frontend take it up rather than play to nothing. */
   if (retro_atomic_load_acquire_int(&jd->shutdown))
      return false;
   retro_atomic_store_release_int(&jd->is_paused, 0);
   return true;
}

static void ja_free(void *data)
{
   jack_t *jd = (jack_t*)data;
   size_t  x;
   int     clk_ppm;

   retro_atomic_store_release_int(&jd->shutdown, 1);

   /* What the server's clock was doing against the wall. Logged, not
    * acted on: until these have been read off a range of hardware they
    * are measurements, and a clock estimate that is wrong is worse
    * than one that is absent. With a device driving the graph this is
    * that device; with something else driving it, it is that. */
   clk_ppm = retro_atomic_load_acquire_int(&jd->clk_ppm);
   if (clk_ppm != AUDIO_CLOCK_PPM_NONE)
      RARCH_LOG("[JACK] Server clock, fitted from the cycle times:"
            " %+d ppm against %u Hz.\n", clk_ppm, jd->clk_rate);
   else
      RARCH_LOG("[JACK] Server clock: not enough usable cycle times to"
            " fit one.\n");

   /* The server's own missed deadlines, said once, here. Kept apart
    * from this driver's underruns because the answers differ: a
    * bigger ring here fixes the one and does nothing for the other. */
   if ((x = retro_atomic_load_acquire_size(&jd->xruns)))
      RARCH_LOG("[JACK] The server missed its deadline %u time%s this session; that is the graph, not this driver's buffer.\n",
            (unsigned)x, x == 1 ? "" : "s");

   if (jd->client)
   {
      jd->jk->deactivate(jd->client);
      ja_client_close(jd->jk, jd->client);
   }

   if (jd->buffer)
      jd->jk->ringbuffer_free(jd->buffer);

#ifdef HAVE_THREADS
   retro_eventcount_free(&jd->park);
#endif
   free(jd);
}

static bool ja_use_float(void *data) { return true; }

/* The lend pair: the first part of the ringbuffer's write vector,
 * which the process callback deinterleaves from, in whole frames. */
static size_t ja_write_begin(void *data, size_t len, void **region)
{
   jack_t *jd = (jack_t*)data;
   jack_ringbuffer_data_t vec[2];
   size_t span, fb;
   *region = NULL;
   if (!jd || retro_atomic_load_acquire_int(&jd->shutdown))
      return 0;
   fb = jd->channels * sizeof(float);
   jd->jk->ringbuffer_get_write_vector(jd->buffer, vec);
   span = vec[0].len;
   if (span > len)
      span = len;
   span -= span % fb;
   if (!span)
      return 0;
   *region = vec[0].buf;
   return span;
}

static ssize_t ja_write_end(void *data, size_t len)
{
   jack_t *jd = (jack_t*)data;
   len       -= len % (jd->channels * sizeof(float));
   if (len)
      jd->jk->ringbuffer_write_advance(jd->buffer, len);
   return (ssize_t)len;
}

static size_t ja_write_avail(void *data)
{
   jack_t *jd = (jack_t*)data;
   return jd->jk->ringbuffer_write_space(jd->buffer);
}

static size_t ja_buffer_size(void *data)
{
   jack_t *jd = (jack_t*)data;
   return jd->buffer_size;
}

/* Sleep on the condition the process callback signals after every
 * cycle until at least len bytes fit in the ring, capped at half of it
 * so the wait always ends. Returns the free space then, or 0 once the
 * server has shut the client down. */
static size_t ja_wait_writable(void *data, size_t len)
{
   jack_t *jd = (jack_t*)data;
   size_t avail;

   int laps = JACK_WAIT_LAPS;

   if (len > jd->buffer_size / 2)
      len = jd->buffer_size / 2;

   for (;;)
   {
      if (retro_atomic_load_acquire_int(&jd->shutdown))
         return 0;
      avail = jd->jk->ringbuffer_write_space(jd->buffer);
      if (avail >= len)
         return avail;
#ifdef HAVE_THREADS
      /* Same window as ja_write's park: shutdown and space re-checked
       * inside it, the timeout as the lap clock. */
      {
         int key = retro_eventcount_prepare_wait(&jd->park);
         if (   retro_atomic_load_acquire_int(&jd->shutdown)
             || jd->jk->ringbuffer_write_space(jd->buffer) >= len)
            retro_eventcount_cancel_wait(&jd->park);
         else
            retro_eventcount_commit_wait_timeout(&jd->park, key,
                  jd->wait_us);
      }
      /* No room after this many periods: the graph is not running the
       * process callback, and the pass is handed back as no space
       * coming from this call rather than waited on further. */
      if (--laps < 0)
         return 0;
#else
      return 0;
#endif
   }
}

/* The device string is "left_port,right_port": physical input ports the
 * stream connects to. List every physical input port from a throwaway
 * client, without starting a server that is not already running. */
static struct audio_device_list *ja_enumerate_ports(unsigned long flags, const char *type)
{
   int i;
   jack_client_t *client   = NULL;
   const char   **ports    = NULL;
   const ja_api_t *jk      = ja_api_get();
   struct audio_device_list *sl  = NULL;

   if (!jk || !(sl = audio_device_list_new()))
      return NULL;

   client = ja_client_open(jk, "RetroArch-enum", JackNoStartServer);
   if (!client)
   {
      audio_device_list_free(sl);
      return NULL;
   }

   ports = jk->get_ports(client, NULL, type, flags);
   if (ports)
   {
      for (i = 0; ports[i]; i++)
         audio_device_list_append(sl, ports[i], 0);
      jk->free((void*)ports);
   }

   ja_client_close(jk, client);
   return sl;
}

static void *ja_device_list_new(void *data)
{
   return ja_enumerate_ports(JackPortIsPhysical | JackPortIsInput, NULL);
}

static void ja_device_list_free(void *data, void *array_list_data)
{
   struct audio_device_list *sl = (struct audio_device_list*)array_list_data;
   (void)data;
   if (sl)
      audio_device_list_free(sl);
}

/* What this driver failed to supply, which is what the frontend's
 * statistics are about. The server's own missed deadlines are logged
 * at teardown instead: they are not this driver starving, and
 * reporting them here would read as if they were. */
static size_t ja_underruns(void *data)
{
   jack_t *jd = (jack_t*)data;
   return jd ? retro_atomic_load_acquire_size(&jd->underruns) : 0;
}

static uint32_t ja_layout(void *data)
{
   jack_t *jd = (jack_t*)data;
   return jd ? jd->layout : AUDIO_LAYOUT_STEREO;
}

audio_driver_t audio_jack = {
   ja_init,
   ja_write,
   ja_stop,
   ja_start,
   ja_alive,
   ja_set_nonblock_state,
   ja_free,
   ja_use_float,
   "jack",
   ja_device_list_new,
   ja_device_list_free,
   ja_write_avail,
   ja_buffer_size,
   NULL, /* write_raw */
   ja_wait_writable,
   ja_frames_consumed,
   ja_underruns,
   ja_layout,
   NULL, /* frames_consumed_fallback */
   ja_device_clock_ppm,
   NULL, /* thread_grant */
   ja_write_begin,
   ja_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true  /* lend_complete */
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#include <retro_spsc.h>

typedef struct
{
   const ja_api_t *jk;
   jack_client_t *client;
   jack_port_t *port;

   retro_spsc_t ring;
#ifdef HAVE_THREADS
   retro_eventcount_t park;
#endif
   retro_atomic_size_t discard_until;
   retro_atomic_int_t discard_pending;
   retro_atomic_int_t offline;
   retro_atomic_int_t active;
} ja_mic_t;

static int ja_mic_process(jack_nframes_t frames, void *data)
{
   ja_mic_t *mic = (ja_mic_t*)data;
   const void *input = mic->jk->port_get_buffer(mic->port, frames);
   if (!input || !retro_spsc_write(&mic->ring, input, (size_t)frames * sizeof(float)))
      return 0;
#ifdef HAVE_THREADS
   retro_eventcount_notify(&mic->park);
#endif
   return 0;
}

static void ja_mic_shutdown(void *data)
{
   ja_mic_t *mic = (ja_mic_t*)data;
   retro_atomic_store_release_int(&ja_server_lost, 1);
   retro_atomic_store_release_int(&mic->offline, 1);
#ifdef HAVE_THREADS
   retro_eventcount_notify(&mic->park);
#endif
}

static void *ja_mic_init(void)
{
   return ja_api_get() ? &microphone_jack : NULL;
}

static void ja_mic_free(void *driver_context) {}

static void ja_mic_close(void *driver_context, void *context)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   if (!mic)
      return;
   if (mic->client)
      ja_client_close(mic->jk, mic->client);
#ifdef HAVE_THREADS
   retro_eventcount_free(&mic->park);
#endif
   retro_spsc_free(&mic->ring);
   free(mic);
}

static void *ja_mic_open(void *driver_context, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   unsigned native_rate;
   uint64_t frames;
   ja_mic_t *mic;
   size_t name_len = device ? strlen(device) : 0;
   if (name_len >= SIZE_MAX - sizeof(*mic))
      return NULL;
   if (!driver_context || !new_rate || !(mic = (ja_mic_t*)calloc(1, sizeof(*mic) + name_len + 1)))
      return NULL;
   mic->jk = ja_api_get();
#ifdef HAVE_THREADS
   if (!retro_eventcount_init(&mic->park))
   {
      free(mic);
      return NULL;
   }
#endif
   retro_atomic_int_init(&mic->offline, 0);
   retro_atomic_size_init(&mic->discard_until, 0);
   retro_atomic_int_init(&mic->discard_pending, 0);
   retro_atomic_int_init(&mic->active, 0);
   mic->client = ja_client_open(mic->jk, "RetroArch-mic", JackNoStartServer);
   if (!mic->client)
      goto error;
   if (name_len)
      memcpy(mic + 1, device, name_len + 1);
   native_rate = mic->jk->get_sample_rate(mic->client);
   frames = MAX((uint64_t)native_rate * latency / 1000,
         (uint64_t)mic->jk->get_buffer_size(mic->client) * 2);
   if (!native_rate || !frames || frames > INT_MAX / sizeof(float)
         || !retro_spsc_init_mirrored(&mic->ring, (size_t)frames * sizeof(float)))
      goto error;
   mic->port = mic->jk->port_register(mic->client, "input", JACK_DEFAULT_AUDIO_TYPE,
         JackPortIsInput, 0);
   if (!mic->port || mic->jk->set_process_callback(mic->client, ja_mic_process, mic))
      goto error;
   mic->jk->on_shutdown(mic->client, ja_mic_shutdown, mic);
   *new_rate = native_rate;
   return mic;
error:
   ja_mic_close(driver_context, mic);
   return NULL;
}

static bool ja_mic_start(void *driver_context, void *context)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   const char **physical = NULL;
   const char *source;
   bool ok = false;
   if (retro_atomic_load_acquire_int(&mic->offline))
      goto done;
   if (retro_atomic_load_acquire_int(&mic->active))
   {
      ok = true;
      goto done;
   }
   /* The producer is stopped. Only the reader can retire these bytes,
    * since it may still be converting a borrowed span. */
   retro_atomic_store_release_size(&mic->discard_until,
         retro_atomic_load_acquire_size(&mic->ring.head));
   retro_atomic_store_release_int(&mic->discard_pending, 1);
   if (mic->jk->activate(mic->client))
      goto done;
   source = (const char*)(mic + 1);
   if (!*source)
   {
      source = NULL;
      physical = mic->jk->get_ports(mic->client, NULL, JACK_DEFAULT_AUDIO_TYPE,
            JackPortIsOutput | JackPortIsPhysical);
      if (physical)
         source = physical[0];
   }
   /* With no physical source, leave the input available for manual routing. */
   if (source && mic->jk->connect(mic->client, source, mic->jk->port_name(mic->port)))
      mic->jk->deactivate(mic->client);
   else
   {
      retro_atomic_store_release_int(&mic->active, 1);
      ok = true;
   }
   if (physical)
      mic->jk->free((void*)physical);
done:
   return ok;
}

static bool ja_mic_stop(void *driver_context, void *context)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   bool ok;
   ok = !retro_atomic_load_acquire_int(&mic->active) || !mic->jk->deactivate(mic->client);
   if (ok)
      retro_atomic_store_release_int(&mic->active, 0);
   return ok;
}

static bool ja_mic_alive(const void *driver_context, const void *context)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   bool alive;
   alive = retro_atomic_load_acquire_int(&mic->active) && !retro_atomic_load_acquire_int(&mic->offline);
   return alive;
}

static bool ja_mic_reader_ready(ja_mic_t *mic)
{
   if (!ja_mic_alive(NULL, mic))
      return false;
   if (retro_atomic_load_acquire_int(&mic->discard_pending) &&
         retro_atomic_exchange_int(&mic->discard_pending, 0))
   {
      size_t stale = retro_atomic_load_acquire_size(&mic->discard_until)
                   - retro_atomic_load_relaxed_size(&mic->ring.tail);
      if (stale <= mic->ring.capacity)
         retro_spsc_skip(&mic->ring, stale);
   }
   return true;
}

static size_t ja_mic_available(ja_mic_t *mic, size_t want)
{
   size_t avail;
   if (!ja_mic_reader_ready(mic))
      return 0;
   avail = retro_spsc_read_avail(&mic->ring);
#ifdef HAVE_THREADS
   if (avail < want)
   {
      int key = retro_eventcount_prepare_wait(&mic->park);
      if (retro_spsc_read_avail(&mic->ring) != avail ||
            retro_atomic_load_acquire_int(&mic->offline))
         retro_eventcount_cancel_wait(&mic->park);
      else
         retro_eventcount_commit_wait_timeout(&mic->park, key, 10000);
      avail = ja_mic_reader_ready(mic) ? retro_spsc_read_avail(&mic->ring) : 0;
   }
#else
   (void)want;
#endif
   return avail;
}

static size_t ja_mic_wait(void *driver_context, void *context, size_t len)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   size_t avail;
   avail = ja_mic_available(mic, len);
   return avail;
}

static int ja_mic_read(void *driver_context, void *context, void *dst, size_t len)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   size_t avail;
   len = MIN(len, (size_t)INT_MAX) & ~(sizeof(float) - 1);
   avail = ja_mic_available(mic, len);
   len = retro_spsc_read(&mic->ring, dst, MIN(len, avail));
   return (int)len;
}

static const void *ja_mic_borrow(void *context, size_t len)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   const void *span;
   if (ja_mic_reader_ready(mic) && len
         && !(len % sizeof(float)) && retro_spsc_peek_span(&mic->ring, &span) >= len)
      return span;
   return NULL;
}

static void ja_mic_release(void *context, size_t len)
{
   ja_mic_t *mic = (ja_mic_t*)context;
   retro_spsc_read_end(&mic->ring, len);
}

static bool ja_mic_float(const void *driver_context, const void *context)
{
   return true;
}

static struct audio_device_list *ja_mic_devices(const void *driver_context)
{
   return ja_enumerate_ports(JackPortIsOutput, JACK_DEFAULT_AUDIO_TYPE);
}

static void ja_mic_devices_free(const void *driver_context, struct audio_device_list *devices)
{
   audio_device_list_free(devices);
}

microphone_driver_t microphone_jack = {
   ja_mic_init, ja_mic_free, ja_mic_read, "jack", ja_mic_devices, ja_mic_devices_free,
   ja_mic_open, ja_mic_close, ja_mic_alive, ja_mic_start, ja_mic_stop, ja_mic_float,
   ja_mic_wait, ja_mic_borrow, ja_mic_release
};
#endif
