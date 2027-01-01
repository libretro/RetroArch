/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <stdlib.h>

#include <boolean.h>

#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <retro_atomic.h>

#include "../audio_driver.h"
#include "../../verbosity.h"
#include "rsound.h"

typedef struct rsd
{
   rsound_t *rd;

   /* Single producer (the core thread in rs_write), single consumer
    * (librsound's worker in rsound_audio_cb): a lock-free retro_spsc
    * ring, so the handoff between them needs nothing of librsound's.
    * retro_spsc rounds capacity up to a power of two; fifo_size is the
    * size asked for and the producer never fills past it. */
   retro_spsc_t   ring;
   bool           ring_init;
   /* Only the bounded waits a full ring puts the writer into; the ring
    * above is a retro_spsc and carries the data on its own.
    *
    * An eventcount rather than a lock and a condition variable, and
    * here that is a fix rather than a tidy-up. Neither callback held
    * the lock when it signalled, so a signal raised between the
    * writer's test and its wait reached no waiter - and rsound_err_cb
    * is the last signal that will ever be raised, because librsound
    * calls it and returns from its worker thread. Losing that one left
    * the writer parked with nothing alive to wake it, and only the
    * bound got it out. prepare_wait registers before the re-check, so
    * the window is closed and the bound goes back to being what it is
    * named for. */
   retro_eventcount_t park;
   /* The other direction: librsound's worker, short of audio with time
    * in hand, parks here and the writer notifies as it adds frames. */
   retro_eventcount_t fill;

   /* Bound for the blocking wait in rs_write, one network chunk's
    * playing time - the worker frees room a chunk at a time. See the
    * note there. */
   int64_t wait_us;
   /* The fifo's capacity in bytes: what buffer_size() reports. */
   size_t fifo_size;

   bool nonblock;
   bool is_paused;
   bool fill_init;
   /* Set by rsound_err_cb on librsound's worker thread and read by the
    * writer, including inside its wait window: an atomic, because
    * volatile orders nothing between threads and the re-check below
    * has to see the store that came before the notify. */
   retro_atomic_int_t has_error;
} rsd_t;

#define RS_FRAME_BYTES (2 * sizeof(int16_t))

/* Room in the ring against the size asked for, in whole frames: the
 * physical room less the capacity beyond fifo_size (retro_spsc rounds
 * up to a power of two). */
static size_t rs_ring_room(const rsd_t *rsd)
{
   size_t room   = retro_spsc_write_avail(&rsd->ring);
   size_t excess = rsd->ring.capacity - rsd->fifo_size;
   room          = room > excess ? room - excess : 0;
   return room - room % RS_FRAME_BYTES;
}

/* librsound's worker borrows whole frames of the fifo where they lie
 * and sends them from there: no copy between the writer and the
 * socket. */
static ssize_t rsound_borrow_cb(const void **first, size_t *first_bytes,
      const void **second, size_t bytes, void *userdata)
{
   rsd_t *rsd = (rsd_t*)userdata;
   size_t got = retro_spsc_read_begin_pair(&rsd->ring, first, first_bytes,
         second, bytes - bytes % RS_FRAME_BYTES);

   got -= got % RS_FRAME_BYTES;
   if (!got)
   {
      retro_spsc_read_end(&rsd->ring, 0);
      *first       = NULL;
      *second      = NULL;
      *first_bytes = 0;
      return 0;
   }
   if (*first_bytes >= got)
   {
      *first_bytes = got;
      *second      = NULL;
   }
   return (ssize_t)got;
}

/* What went out is room again for the writer. */
static void rsound_release_cb(size_t bytes, void *userdata)
{
   rsd_t *rsd = (rsd_t*)userdata;
   retro_spsc_read_end(&rsd->ring, bytes);
   if (bytes)
      retro_eventcount_notify(&rsd->park);
}

/* The worker has nothing to send and time before the next chunk is
 * due: parked until the writer adds a frame. Timed only as a watchdog
 * for a writer that has stopped. */
static void rsound_wait_cb(int64_t timeout_us, void *userdata)
{
   rsd_t *rsd = (rsd_t*)userdata;
   int    key = retro_eventcount_prepare_wait(&rsd->fill);
   if (retro_spsc_read_avail(&rsd->ring) >= RS_FRAME_BYTES)
      retro_eventcount_cancel_wait(&rsd->fill);
   else
      retro_eventcount_commit_wait_timeout(&rsd->fill, key, timeout_us);
}

static void rsound_err_cb(void *userdata)
{
   rsd_t *rsd = (rsd_t*)userdata;
   /* Published before the notify, so a writer released by it sees the
    * error rather than parking again on a callback that will not
    * come. */
   retro_atomic_store_release_int(&rsd->has_error, 1);
   retro_eventcount_notify(&rsd->park);
}

/* The writer's wait bound: one network chunk's playing time, as the
 * server named it on connecting. Floored so a high sample rate does
 * not turn the bounded wait into a spin. */
static void rs_set_wait_bound(rsd_t *rsd, unsigned rate)
{
   size_t chunk = rsd->rd->backend_info.chunk_size;
   rsd->wait_us = rate
      ? (int64_t)(chunk / RS_FRAME_BYTES) * 1000000 / rate
      : 1000;
   if (rsd->wait_us < 1000)
      rsd->wait_us = 1000;
}

static void *rs_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   int channels, format;
   rsound_t *rd  = NULL;
   rsd_t *rsd    = (rsd_t*)calloc(1, sizeof(rsd_t));
   if (!rsd)
      return NULL;

   if (rsd_init(&rd) < 0)
      goto error;

   retro_atomic_int_init(&rsd->has_error, 0);
   /* Checked: on a backend that parks through a condition variable the
    * init allocates, and a failure leaves an object whose commit_wait
    * would hand scond_wait a NULL cond. */
   if (!retro_eventcount_init(&rsd->park))
      goto error;
   if (!(rsd->fill_init = retro_eventcount_init(&rsd->fill)))
      goto error;

   channels       = 2;
   format         = RSD_S16_NE;

   /* Two stages: the fifo here, which the writer fills and rate control
    * measures and holds half full, and librsound's own buffer behind
    * it, which its worker keeps full by sending straight out of the
    * fifo. The fifo
    * holds the latency setting, in bytes of int16 stereo, and is what
    * is reported; librsound is asked for what is left of the setting
    * after half the fifo - half of it, floored at 16 ms or the setting
    * - so the two add up to the setting. The fifo was a fixed 4 KiB,
    * 21 ms at 48 kHz, whatever the setting, and librsound was asked
    * for the whole setting on top of it. */
   {
      unsigned server_latency = latency / 2;
      unsigned floor_ms       = latency < 16 ? latency : 16;
      if (server_latency < floor_ms)
         server_latency       = floor_ms;
      rsd->fifo_size          = ((size_t)rate * latency / 1000)
            * channels * sizeof(int16_t);
      if (rsd->fifo_size < 1024 * 4)
         rsd->fifo_size       = 1024 * 4;
      rsd->ring_init          = retro_spsc_init_mirrored(&rsd->ring, rsd->fifo_size);
      if (!rsd->ring_init)
         goto error;
      rsd_set_param(rd, RSD_CHANNELS, &channels);
      rsd_set_param(rd, RSD_SAMPLERATE, &rate);
      rsd_set_param(rd, RSD_LATENCY, &server_latency);
      RARCH_LOG("[RSound] %u ms setting: a %u-byte fifo (%u ms, rate control holds it about half full) in front of a %u ms server buffer; about %u ms from write to the server.\n",
            latency, (unsigned)rsd->fifo_size,
            (unsigned)(rsd->fifo_size / (channels * sizeof(int16_t)) * 1000 / rate),
            server_latency,
            (unsigned)(rsd->fifo_size / (channels * sizeof(int16_t)) * 1000 / rate / 2 + server_latency));
   }

   if (device)
      rsd_set_param(rd, RSD_HOST, (void*)device);

   rsd_set_param(rd, RSD_FORMAT, &format);

   rsd_set_callback(rd, rsound_borrow_cb, rsound_release_cb,
         rsound_wait_cb, rsound_err_cb, rsd);

   if (rsd_start(rd) < 0)
      goto error;

   rsd->rd = rd;
   rs_set_wait_bound(rsd, rate);
   return rsd;

error:
   /* Everything allocated so far: the ring (if its init got that far),
    * the park, librsound's handle (rsd_free is NULL-safe on
    * the rsd_init-failed path) and the driver struct.  The old code
    * freed only the handle. */
   if (rsd->ring_init)
      retro_spsc_free(&rsd->ring);
   if (rsd->fill_init)
      retro_eventcount_free(&rsd->fill);
   retro_eventcount_free(&rsd->park);
   rsd_free(rd);
   free(rsd);
   return NULL;
}

/* How many period-long waits a blocked write or wait_writable() may
 * take before giving up on the server making room. rsound_err_cb
 * covers a server that fails; this covers one that merely stops. */
#define RSOUND_WAIT_LAPS 8

static size_t rs_write_begin(void *data, size_t len, void **region)
{
   rsd_t *rsd = (rsd_t*)data;
   void *ptr  = NULL;
   size_t room, span;
   *region    = NULL;
   if (retro_atomic_load_acquire_int(&rsd->has_error))
      return 0;
   room = rs_ring_room(rsd);
   span = retro_spsc_write_begin(&rsd->ring, &ptr);
   if (span > room)
      span = room;
   if (span > len)
      span = len;
   span -= span % RS_FRAME_BYTES;
   if (!span || !ptr)
   {
      retro_spsc_write_end(&rsd->ring, 0);
      return 0;
   }
   *region = ptr;
   return span;
}

static ssize_t rs_write_end(void *data, size_t len)
{
   rsd_t *rsd = (rsd_t*)data;
   len       -= len % RS_FRAME_BYTES;
   retro_spsc_write_end(&rsd->ring, len);
   if (len)
      retro_eventcount_notify(&rsd->fill);
   return (ssize_t)len;
}

static ssize_t rs_write(void *data, const void *buf, size_t len)
{
   size_t _len;
   rsd_t *rsd = (rsd_t*)data;

   if (retro_atomic_load_acquire_int(&rsd->has_error))
      return -1;

   if (rsd->nonblock)
   {
      size_t avail = rs_ring_room(rsd);
      _len         = avail > len ? len : avail;

      retro_spsc_write(&rsd->ring, buf, _len);
      if (_len)
         retro_eventcount_notify(&rsd->fill);
      return (ssize_t)_len;
   }
   else
   {
      int laps = RSOUND_WAIT_LAPS;

      _len = 0;
      while (_len < len && !retro_atomic_load_acquire_int(&rsd->has_error))
      {
         size_t avail = rs_ring_room(rsd);

         if (avail == 0)
         {
            if (!retro_atomic_load_acquire_int(&rsd->has_error))
            {
               /* Registered before room and the error flag are read
                * again, so neither a pull nor the error callback can
                * be missed from here on - and the error callback is
                * the one that matters, being the last notify librsound
                * will ever raise before its worker returns.
                *
                * Still timed: a server that stops draining without
                * erroring raises nothing at all, and the laps below
                * are what ends the write then. */
               int key = retro_eventcount_prepare_wait(&rsd->park);
               if (     rs_ring_room(rsd)
                     || retro_atomic_load_acquire_int(&rsd->has_error))
                  retro_eventcount_cancel_wait(&rsd->park);
               else
                  retro_eventcount_commit_wait_timeout(&rsd->park, key,
                        rsd->wait_us);
               /* And bounded overall: a server that stops draining
                * without erroring ends the write with what went. */
               if (--laps < 0)
                  break;
            }
         }
         else
         {
            size_t write_amt = len - _len > avail ? avail : len - _len;
            retro_spsc_write(&rsd->ring, (const char*)buf + _len, write_amt);
            retro_eventcount_notify(&rsd->fill);
            _len += write_amt;
         }
      }
      return _len;
   }
}

static bool rs_stop(void *data)
{
   rsd_t *rsd = (rsd_t*)data;
   rsd_stop(rsd->rd);
   rsd->is_paused = true;

   return true;
}

static void rs_set_nonblock_state(void *data, bool state)
{
   rsd_t *rsd    = (rsd_t*)data;
   rsd->nonblock = state;
}

static bool rs_alive(void *data)
{
   rsd_t *rsd = (rsd_t*)data;
   if (rsd)
      return !rsd->is_paused;
   return false;
}

static bool rs_start(void *data, bool is_shutdown)
{
   rsd_t *rsd = (rsd_t*)data;
   if (rsd_start(rsd->rd) < 0)
      return false;
   rs_set_wait_bound(rsd, rsd->rd->rate);
   rsd->is_paused = false;

   return true;
}

static void rs_free(void *data)
{
   rsd_t *rsd = (rsd_t*)data;

   rsd_stop(rsd->rd);
   rsd_free(rsd->rd);

   if (rsd->ring_init)
      retro_spsc_free(&rsd->ring);
   retro_eventcount_free(&rsd->fill);
   retro_eventcount_free(&rsd->park);

   free(rsd);
}

static size_t rs_write_avail(void *data)
{
   rsd_t *rsd = (rsd_t*)data;

   if (retro_atomic_load_acquire_int(&rsd->has_error))
      return 0;
   return rs_ring_room(rsd);
}

/* TODO/FIXME - implement? */
/* The fifo: the stage the writer fills and write_avail() measures.
 * librsound's buffer behind it is kept full by its callback and adds
 * on top. */
static size_t rs_buffer_size(void *data)
{
   rsd_t *rsd = (rsd_t*)data;
   return rsd ? rsd->fifo_size : 0;
}

/* Park on the eventcount librsound's worker notifies as each chunk it
 * borrowed goes out, until at least len bytes fit in the fifo, capped at half
 * the reported buffer so the wait always ends.
 *
 * Still timed, but no longer for the reason it used to be: the error
 * callback's announcement could be lost to the gap between the test
 * and the wait, and it is the last one librsound ever makes. That gap
 * is closed - the wait window is opened before the predicate is read
 * again. What the bound is for now is the other failure, where the
 * server stops draining without erroring and neither callback runs at
 * all, so there is nothing to be notified by.
 *
 * Returns the free space then, or 0 once librsound has reported an
 * error. */
static size_t rs_wait_writable(void *data, size_t len)
{
   rsd_t *rsd = (rsd_t*)data;
   size_t avail;
   int laps = RSOUND_WAIT_LAPS;

   if (len > rs_buffer_size(data) / 2)
      len = rs_buffer_size(data) / 2;

   for (;;)
   {
      if (retro_atomic_load_acquire_int(&rsd->has_error))
         return 0;
      avail = rs_ring_room(rsd);
      if (avail >= len)
         return avail;
      {
         int key = retro_eventcount_prepare_wait(&rsd->park);
         if (     rs_ring_room(rsd) >= len
               || retro_atomic_load_acquire_int(&rsd->has_error))
            retro_eventcount_cancel_wait(&rsd->park);
         else
            retro_eventcount_commit_wait_timeout(&rsd->park, key,
                  rsd->wait_us);
      }
      /* No room after this many waits: the server is not draining and
       * has not said so; the pass is handed back rather than waited
       * on further. */
      if (--laps < 0)
         return 0;
   }
}
static bool rs_use_float(void *data) { return false; }

static size_t rs_underruns(void *data)
{
   rsd_t *rsd = (rsd_t*)data;
   return rsd ? retro_atomic_load_acquire_size(&rsd->rd->underruns) : 0;
}

static bool rs_lost(void *data)
{
   return retro_atomic_load_acquire_int(&((rsd_t*)data)->has_error) != 0;
}

audio_driver_t audio_rsound = {
   rs_init,
   rs_write,
   rs_stop,
   rs_start,
   rs_alive,
   rs_set_nonblock_state,
   rs_free,
   rs_use_float,
   "rsound",
   NULL,
   NULL,
   rs_write_avail,
   rs_buffer_size,
   NULL, /* write_raw */
   rs_wait_writable,
   NULL, /* frames_consumed */
   rs_underruns,
   NULL, /* layout */
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   rs_write_begin,
   rs_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   rs_lost
};
