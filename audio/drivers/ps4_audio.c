/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Ali Bouhlel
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

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <retro_atomic.h>

#include <libSceAudioOut.h>
#include <defines/ps4_defines.h>

#include "../audio_driver.h"

typedef struct ps4_audio
{
   /* The ring, followed by one period of silence for the worker
    * to output when the ring runs short. */
   uint8_t *buffer;

   sthread_t *worker_thread;
   /* The writer's park; the worker notifies after every period it
    * frees. Gated: the steady state, writer ahead and never waiting,
    * costs the worker nothing per period, where the old
    * signal-every-iteration took cond_lock each time. */
   retro_eventcount_t park;

   /* For the sink rate estimate and the statistics overlay.
    * Only the worker writes either. */
   retro_atomic_size_t consumed;
   retro_atomic_size_t underruns;

   int port;
   int rate;
   /* int16 frames of the layout's channels: stereo, or 7.1 */
   uint32_t layout;
   unsigned frame_bytes;

   /* Frames the ring holds. Set before the worker starts, and
    * fixed for the life of the driver. */
   unsigned ring;

   /* The ring's index pair, the SPSC discipline by hand because the
    * worker consumes in place - ps4->buffer_u32 + read_pos goes straight
    * into the output syscall, and a retro_spsc would add a bounce
    * copy per period. Producer publishes write_pos with release
    * after the samples land; consumer publishes read_pos with
    * release after the syscall returns; each side reads the other's
    * index with acquire and its own relaxed. fifo_lock guarded
    * nothing else, and is gone. */
   retro_atomic_int_t read_pos;
   retro_atomic_int_t write_pos;

   retro_atomic_int_t running;
   bool nonblock;
} ps4_audio_t;

#define AUDIO_OUT_COUNT 512u

/* The ring is what the latency setting asks for, so it is a whole
 * number of periods rather than a power of two and the wrap is a
 * compare. The window the device is playing stays inside the ring
 * as held until the output call after it returns (see the worker),
 * so the writer's room is the ring less that window less one frame.
 * Six periods is the floor: five of room, which holds a delivery of
 * a video frame of audio - 1600 frames for 30 Hz content at 48 kHz -
 * beside the window in flight without dipping under a period each
 * refill. Anything at or above the default is unaffected. */
#define AUDIO_RING_MIN  (AUDIO_OUT_COUNT * 6u)
#define AUDIO_RING_MAX  (AUDIO_OUT_COUNT * 64u)

/* Frames held, and frames the writer may still place - one short of
 * the ring, so a full ring and an empty one do not both read as
 * write_pos == read_pos. */
#define RING_HELD(w, r, n) \
   ((unsigned)((w) >= (r) ? (w) - (r) : (n) - (r) + (w)))
#define RING_FREE(w, r, n) ((n) - 1u - RING_HELD((w), (r), (n)))

/* Bound on any wait for the audio thread to consume: one wait, and how
 * many of them before the caller gets the pass back. The thread
 * consumes a period every period while the device runs. */
#define PS4_AUDIO_WAIT_US   100000
#define PS4_AUDIO_WAIT_LAPS 8

/* The only rate sceAudioOut opens at. */
#define PS4_AUDIO_RATE 48000

/* sceAudioOut's int16 eight-channel format, FL FR FC LFE BL BR SL SR:
 * the frontend's 7.1 order. */
#define PS4_AUDIO_PARAM_FORMAT_S16_8CH 2

/* The ring the latency setting asks for: that many milliseconds at
 * the rate the device opened at, in whole periods so no window the
 * worker hands over crosses the ring's end. The window the device is
 * playing is inside it, so this is the whole of the driver's
 * buffering and what buffer_size() reports. */
static unsigned ps4_ring_frames(unsigned rate, unsigned latency)
{
   unsigned frames = rate * latency / 1000u;
   frames = ((frames + AUDIO_OUT_COUNT - 1u) / AUDIO_OUT_COUNT)
      * AUDIO_OUT_COUNT;
   if (frames < AUDIO_RING_MIN)
      return AUDIO_RING_MIN;
   if (frames > AUDIO_RING_MAX)
      return AUDIO_RING_MAX;
   return frames;
}

/* Return port used. A wider layout asked for opens the eight-channel
 * port, which the system mixes down to the speakers it has; a port it
 * refuses is stereo. */
static int ps4_configure_audio(unsigned rate, unsigned *new_rate,
      uint32_t *layout)
{
   int port;
   /* Every other rate is refused, which leaves the session with no
    * audio at all; open at the one it takes and tell the frontend to
    * resample to it. */
   if (rate != PS4_AUDIO_RATE)
      *new_rate = PS4_AUDIO_RATE;
   if (audio_driver_requested_layout() != AUDIO_LAYOUT_STEREO)
   {
      if ((port = sceAudioOutOpen(0xff,
               SCE_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_OUT_COUNT,
               PS4_AUDIO_RATE, PS4_AUDIO_PARAM_FORMAT_S16_8CH)) >= 0)
      {
         *layout = AUDIO_LAYOUT_7POINT1;
         return port;
      }
   }
   *layout = AUDIO_LAYOUT_STEREO;
   return sceAudioOutOpen(0xff,
         SCE_AUDIO_OUT_PORT_TYPE_MAIN, 0, AUDIO_OUT_COUNT,
         PS4_AUDIO_RATE, SCE_AUDIO_OUT_MODE_STEREO);
}

static void ps4_audio_mainloop(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   /* The worker's own cursor: the next window to hand over. The
    * published read_pos runs one window behind it while a ring
    * window is in flight. The output call returns once the window
    * handed to the previous call has been output, and with this
    * call's window queued and still to be read by the hardware -
    * the SDKs document passing NULL as the way to wait for that
    * last window - so the window a call hands over is the device's
    * until the call after it returns, and is released there. */
   uint16_t play_pos = (uint16_t)
         retro_atomic_load_relaxed_int(&ps4->read_pos);

   while (retro_atomic_load_acquire_int(&ps4->running))
   {
      bool cond           = false;
      uint16_t next_pos   = play_pos;
      uint16_t write_pos  = (uint16_t)
            retro_atomic_load_acquire_int(&ps4->write_pos);

      /* A period in hand is a period to play. Holding one back
       * as a reserve only hands the device silence while the
       * ring has audio in it. */
      cond                = RING_HELD(write_pos, play_pos, ps4->ring)
            < AUDIO_OUT_COUNT;

      if (!cond)
      {
         next_pos      += AUDIO_OUT_COUNT;
         if (next_pos  >= ps4->ring)
            next_pos    = 0;
      }
      else
         retro_atomic_fetch_add_size(&ps4->underruns, 1);

      sceAudioOutOutput(ps4->port, ps4->buffer
            + (size_t)(cond ? ps4->ring : play_pos) * ps4->frame_bytes);

      retro_atomic_fetch_add_size(&ps4->consumed, AUDIO_OUT_COUNT);

      /* The previous call's window has been output; this call's is
       * the one in flight, so everything before play_pos is the
       * writer's. When this call handed over silence, play_pos is
       * where read_pos already stands. */
      retro_atomic_store_release_int(&ps4->read_pos, play_pos);
      play_pos = next_pos;

      retro_eventcount_notify(&ps4->park);
   }

   return;
}

static void *ps4_audio_init(const char *device,
      unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   int port;
   uint32_t layout;
   ps4_audio_t *ps4 = (ps4_audio_t*)calloc(1, sizeof(ps4_audio_t));

   if (!ps4)
      return NULL;

   /* The library is what opens the port, so it comes up first. */
   sceAudioOutInit();

   if ((port = ps4_configure_audio(rate, new_rate, &layout)) < 0)
   {
      free(ps4);
      return NULL;
   }

   ps4->rate          = *new_rate ? *new_rate : rate;
   ps4->ring          = ps4_ring_frames(ps4->rate, latency);
   ps4->layout        = layout;
   ps4->frame_bytes   = audio_layout_channels(layout) * sizeof(int16_t);

   /* Cache aligned, not necessary but helpful. */
   /* The ring, and one period of silence past its end. */
   ps4->buffer        = (uint8_t*)calloc(ps4->ring + AUDIO_OUT_COUNT,
         ps4->frame_bytes);

   retro_atomic_size_init(&ps4->consumed, 0);
   retro_atomic_size_init(&ps4->underruns, 0);
   retro_atomic_int_init(&ps4->read_pos, 0);
   retro_atomic_int_init(&ps4->write_pos, 0);
   ps4->port          = port;

   if (   !ps4->buffer
       || !retro_eventcount_init(&ps4->park))
   {
      sceAudioOutClose(port);
      free(ps4->buffer);
      free(ps4);
      return NULL;
   }

   ps4->nonblock      = false;
   /* running has to be set before the worker starts, so a worker that
    * never starts leaves a driver reporting itself alive with nothing
    * consuming the ring: writes wait out their laps and return zero,
    * and teardown acts on a state that was never true. */
   retro_atomic_int_init(&ps4->running, 1);
   if (!(ps4->worker_thread = sthread_create(ps4_audio_mainloop, ps4)))
   {
      retro_eventcount_free(&ps4->park);
      sceAudioOutClose(port);
      free(ps4->buffer);
      free(ps4);
      return NULL;
   }

   return ps4;
}

static void ps4_audio_free(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (!ps4)
      return;

   if (retro_atomic_load_acquire_int(&ps4->running))
   {
      if (ps4->worker_thread)
      {
         retro_atomic_store_release_int(&ps4->running, 0);
         sthread_join(ps4->worker_thread);
      }
   }
   retro_eventcount_free(&ps4->park);
   free(ps4->buffer);
   ps4->worker_thread = NULL;

   sceAudioOutClose(ps4->port);

   free(ps4);

}

static ssize_t ps4_audio_write(void *data, const void *s, size_t len)
{
   ps4_audio_t* ps4      = (ps4_audio_t*)data;
   uint16_t write_pos    = (uint16_t)
         retro_atomic_load_relaxed_int(&ps4->write_pos);
   /* Frames, and wide enough for them: narrowed to uint16_t, a write of
    * more than 65535 frames wrapped to a small count that the room check
    * then waved through, and the copy below took len bytes for it. The
    * ring holds one frame short of its length, so no wait can free room
    * for more than that at once - take what fits and report the short
    * write rather than spending the laps on room that will not come. A
    * len that is not whole frames carries the frames it has. */
   size_t   sample_count = len / ps4->frame_bytes;

   if (!retro_atomic_load_acquire_int(&ps4->running))
      return -1;
   if (!sample_count)
      return 0;
   if (sample_count > (size_t)(ps4->ring - 1u))
      sample_count = ps4->ring - 1u;
   len = sample_count * ps4->frame_bytes;

   /* The ring is counted in frames (write_pos, read_pos,
    * ring); len is bytes.  Both room checks below used to
    * compare the frame count against len, i.e. demanded four times the
    * room actually needed: non-blocking writes were refused - the audio
    * dropped - with plenty of space free, and blocking ones waited for
    * space that rate control was not trying to free.  ps4_write_avail()
    * and ps4_wait_writable() already convert; compare frames to
    * frames here too. */
   if (ps4->nonblock)
   {
      if (RING_FREE(write_pos, (uint16_t)
               retro_atomic_load_acquire_int(&ps4->read_pos),
               ps4->ring) < sample_count)
         return 0;
   }

   {
      /* The audio thread notifies every period it consumes. One that
       * has stopped consuming - the device suspended, the thread gone
       * - notifies nothing; each wait is bounded, the loop is
       * lap-bounded, and the write then returns having written
       * nothing rather than holding the caller. Room and liveness
       * are re-checked inside the eventcount's window, so a period
       * freed between the check and the park costs nothing. */
      int laps = PS4_AUDIO_WAIT_LAPS;
      while (RING_FREE(write_pos, (uint16_t)
         retro_atomic_load_acquire_int(&ps4->read_pos),
         ps4->ring) < sample_count)
      {
         int key;
         if (--laps < 0 || !retro_atomic_load_acquire_int(&ps4->running))
            return 0;
         key = retro_eventcount_prepare_wait(&ps4->park);
         if (   (RING_FREE(write_pos, (uint16_t)
                  retro_atomic_load_acquire_int(&ps4->read_pos),
                  ps4->ring) >= sample_count)
             || !retro_atomic_load_acquire_int(&ps4->running))
         {
            retro_eventcount_cancel_wait(&ps4->park);
            continue;
         }
         if (!retro_eventcount_commit_wait_timeout(&ps4->park, key,
                  PS4_AUDIO_WAIT_US))
            continue;
      }
   }

   if ((write_pos + sample_count) > ps4->ring)
   {
      size_t head = (size_t)(ps4->ring - write_pos) * ps4->frame_bytes;
      memcpy(ps4->buffer + (size_t)write_pos * ps4->frame_bytes, s, head);
      memcpy(ps4->buffer, (const uint8_t*)s + head, len - head);
   }
   else
      memcpy(ps4->buffer + (size_t)write_pos * ps4->frame_bytes, s, len);

   write_pos       = (uint16_t)(write_pos + sample_count);
   if (write_pos  >= ps4->ring)
      write_pos   -= ps4->ring;
   /* Release: the samples land before the index that publishes
    * them. */
   retro_atomic_store_release_int(&ps4->write_pos, write_pos);
   return len;
}

static size_t ps4_audio_write_begin(void *data, size_t len, void **region)
{
   ps4_audio_t *ps4      = (ps4_audio_t*)data;
   uint16_t write_pos = (uint16_t)
         retro_atomic_load_relaxed_int(&ps4->write_pos);
   size_t frames      = len / ps4->frame_bytes;
   size_t room;
   *region            = NULL;
   if (!retro_atomic_load_acquire_int(&ps4->running))
      return 0;
   room = RING_FREE(write_pos, (uint16_t)
         retro_atomic_load_acquire_int(&ps4->read_pos), ps4->ring);
   if (frames > room)
      frames = room;
   if (frames > (size_t)(ps4->ring - write_pos))
      frames = ps4->ring - write_pos;
   if (!frames)
      return 0;
   *region = ps4->buffer + (size_t)write_pos * ps4->frame_bytes;
   return frames * ps4->frame_bytes;
}

static ssize_t ps4_audio_write_end(void *data, size_t len)
{
   ps4_audio_t *ps4      = (ps4_audio_t*)data;
   uint16_t write_pos = (uint16_t)
         retro_atomic_load_relaxed_int(&ps4->write_pos);
   size_t frames      = len / ps4->frame_bytes;
   write_pos          = (uint16_t)(write_pos + frames);
   if (write_pos >= ps4->ring)
      write_pos      -= ps4->ring;
   retro_atomic_store_release_int(&ps4->write_pos, write_pos);
   return (ssize_t)(frames * ps4->frame_bytes);
}

static bool ps4_audio_alive(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (!ps4)
      return false;
   return retro_atomic_load_acquire_int(&ps4->running) != 0;
}

static bool ps4_audio_stop(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;

   if (ps4)
   {
      retro_atomic_store_release_int(&ps4->running, 0);
      /* A writer parked on the ring must see the flag drop; the
       * worker may already be gone and notify nothing further. */
      retro_eventcount_notify(&ps4->park);

      if (ps4->worker_thread)
      {
         sthread_join(ps4->worker_thread);
         ps4->worker_thread = NULL;
      }
   }
   return true;
}

static bool ps4_audio_start(void *data, bool is_shutdown)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;

   if (ps4 && !retro_atomic_load_acquire_int(&ps4->running))
   {
      if (!ps4->worker_thread)
      {
         retro_atomic_store_release_int(&ps4->running, 1);
         if (!(ps4->worker_thread = sthread_create(ps4_audio_mainloop, ps4)))
         {
            retro_atomic_store_release_int(&ps4->running, 0);
            return false;
         }
      }
   }

   return true;
}

static void ps4_audio_set_nonblock_state(void *data, bool toggle)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (ps4)
      ps4->nonblock = toggle;
}

static size_t ps4_write_avail(void *data)
{
   size_t _len;
   ps4_audio_t* ps4 = (ps4_audio_t*)data;

   if (!ps4 || !retro_atomic_load_acquire_int(&ps4->running))
      return 0;
   _len = RING_FREE((uint16_t)
         retro_atomic_load_relaxed_int(&ps4->write_pos), (uint16_t)
         retro_atomic_load_acquire_int(&ps4->read_pos), ps4->ring);
   return _len * ps4->frame_bytes;
}

/* Sleep on the condition the output thread signals after every block
 * until the fifo has room for len, in the same units ps4_audio_write()
 * compares against, capped at half the fifo so the wait always ends.
 * Returns the free space as ps4_write_avail() reports it, or 0 when
 * the output thread is not running. */
static size_t ps4_wait_writable(void *data, size_t len)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   size_t avail;
   int laps         = PS4_AUDIO_WAIT_LAPS;
   /* len arrives in bytes; the ring is counted in frames. */
   size_t want      = len / ps4->frame_bytes;

   if (want > ps4->ring / 2)
      want = ps4->ring / 2;

   for (;;)
   {
      int key;
      if (!retro_atomic_load_acquire_int(&ps4->running))
         return 0;
      avail = RING_FREE((uint16_t)
            retro_atomic_load_relaxed_int(&ps4->write_pos), (uint16_t)
            retro_atomic_load_acquire_int(&ps4->read_pos), ps4->ring);
      if (avail >= want)
         break;
      /* Bounded per wait and overall: a thread that has stopped
       * consuming hands the pass back as no space coming from this
       * call. The room is re-checked inside the window. */
      if (--laps < 0)
         return 0;
      key = retro_eventcount_prepare_wait(&ps4->park);
      if (RING_FREE((uint16_t)
               retro_atomic_load_relaxed_int(&ps4->write_pos), (uint16_t)
               retro_atomic_load_acquire_int(&ps4->read_pos),
               ps4->ring) >= want
            || !retro_atomic_load_acquire_int(&ps4->running))
      {
         retro_eventcount_cancel_wait(&ps4->park);
         continue;
      }
      if (!retro_eventcount_commit_wait_timeout(&ps4->park, key,
               PS4_AUDIO_WAIT_US))
         continue;
   }
   return avail * ps4->frame_bytes;
}

/* sceAudioOut is opened for 16-bit PCM; float output would need a
 * different port mode. */
static bool ps4_audio_use_float(void *data) { return false; }
static size_t ps4_buffer_size(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (!ps4)
      return 0;
   /* In bytes: the ring, in int16 frames of the layout. The window
    * the device is playing is held inside it. */
   return ps4->ring * ps4->frame_bytes;
}

/* Frames the device has taken since init: the output call returns
 * when it has taken the one before, so the worker counts a period
 * per completed call. */
static size_t ps4_frames_consumed(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (!ps4)
      return 0;
   return retro_atomic_load_acquire_size(&ps4->consumed);
}

/* Periods played as silence for want of audio. */
static size_t ps4_underruns(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   if (!ps4)
      return 0;
   return retro_atomic_load_acquire_size(&ps4->underruns);
}

static uint32_t ps4_layout(void *data)
{
   ps4_audio_t* ps4 = (ps4_audio_t*)data;
   return ps4 ? ps4->layout : AUDIO_LAYOUT_STEREO;
}

audio_driver_t audio_ps4 = {
   ps4_audio_init,
   ps4_audio_write,
   ps4_audio_stop,
   ps4_audio_start,
   ps4_audio_alive,
   ps4_audio_set_nonblock_state,
   ps4_audio_free,
   ps4_audio_use_float,
   "orbis",
   NULL,
   NULL,
   ps4_write_avail,
   ps4_buffer_size,
   NULL, /* write_raw */
   ps4_wait_writable,
   ps4_frames_consumed,
   ps4_underruns,
   ps4_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   ps4_audio_write_begin,
   ps4_audio_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true  /* lend_complete */
};
