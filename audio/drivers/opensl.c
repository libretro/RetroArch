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

#include <SLES/OpenSLES.h>
#ifdef ANDROID
#include <SLES/OpenSLES_Android.h>
#endif

#include <string.h>

#include <retro_atomic.h>
#include <retro_math.h>
#include <rthreads/retro_eventcount.h>

#include "../audio_driver.h"
#include "../../verbosity.h"

/* Upper bound on how long a blocking write will wait for the buffer
 * queue callback before giving up and reporting a short write.  Never
 * reached in normal operation - the callback fires as each enqueued
 * block finishes - so the value only decides how long a device that
 * has stopped consuming takes to be noticed.  Matches the flat
 * bail-out timeouts in sdl2_audio.c and wasapi.c. */
#ifndef OPENSL_STALL_TIMEOUT_US
#define OPENSL_STALL_TIMEOUT_US 256000
#endif

/* Audio the core may hand a restarted player that plays none of it
 * before the player is taken for lost: a slow output coming back
 * (Bluetooth, an HDMI resync) plays within it. Counted in the frames
 * handed over, so no clock is read. */
#define OPENSL_LOST_MS     1000
/* Players opened in turn for one lost track before the driver gives
 * up until the next stop and start. */
#define OPENSL_REOPEN_MAX  3

#define SL_FLAG_WAS_STOPPED (1u << 0)
#define SL_FLAG_RESTARTED   (1u << 1)
#define SL_FLAG_REOPENED    (1u << 2)
#define SL_FLAG_LOST        (1u << 3)
#define SL_FLAG_STALLED     (1u << 4)

#define SL_BLOCK(sl, i) ((sl)->buffer_chunk + (size_t)(i) * (sl)->buf_size)

/* Helper macros, COM-style. */
#define SLObjectItf_Realize(a, ...) ((*(a))->Realize(a, __VA_ARGS__))
#define SLObjectItf_GetInterface(a, ...) ((*(a))->GetInterface(a, __VA_ARGS__))
#define SLObjectItf_Destroy(a) ((*(a))->Destroy((a)))

#define SLEngineItf_CreateOutputMix(a, ...) ((*(a))->CreateOutputMix(a, __VA_ARGS__))
#define SLEngineItf_CreateAudioPlayer(a, ...) ((*(a))->CreateAudioPlayer(a, __VA_ARGS__))

#define SLPlayItf_SetPlayState(a, ...) ((*(a))->SetPlayState(a, __VA_ARGS__))
#define SLPlayItf_GetPlayState(a, ...) ((*(a))->GetPlayState(a, __VA_ARGS__))

typedef struct sl
{
   /* The blocks, one arena: block i at i * buf_size. */
   uint8_t *buffer_chunk;
   retro_atomic_int_t *reinit_request;

   SLObjectItf engine_object;
   SLEngineItf engine;

   SLObjectItf output_mix;
   SLObjectItf buffer_queue_object;
   SLAndroidSimpleBufferQueueItf buffer_queue;
   SLPlayItf player;

   unsigned buf_size;
   unsigned buf_count;
   unsigned buffer_index;
   unsigned buffer_ptr;
   /* The player was created with a float PCM_EX format (Android, API
    * level 21+); blocks then hold 32-bit float frames and the frontend
    * skips its float-to-int16 pass. */
   bool use_float;
   /* The layout asked for, and the channels the player was created
    * with. They agree unless the wider format was refused. */
   uint32_t layout;
   unsigned channels;
   bool nonblock;
   bool is_paused;
   unsigned flags;
   size_t consumed_at_start;
   size_t stall_mark;
   size_t dropped;
   size_t lost_bytes;
} sl_t;

/* What the callback reaches.  Android dispatches into a player after
 * Destroy has returned (#19561), so none of this can live in the
 * handle sl_free() releases: it is static, the driver being one
 * instance at a time, and it is never freed.  Nothing is allocated
 * until the driver is first initialized, and nothing grows across
 * init/free cycles - on Android the eventcount is a bare futex word
 * with no allocation at all. */
typedef struct sl_shared
{
   /* Zero from the moment sl_free() starts, so a dispatch that
    * arrives after it touches nothing.  Published with release: the
    * fields below are written before it is set. */
   retro_atomic_int_t live;
   /* The queue whose player owns this session.  A dispatch from a
    * player that has been replaced carries the old interface and is
    * dropped, so it cannot spend the new player's credit. */
   SLAndroidSimpleBufferQueueItf bq;
   /* Blocks currently enqueued on the device.  Decremented by
    * opensl_callback on the OpenSL engine thread, incremented and
    * read by the writer thread.  Android is always weakly-ordered
    * ARM/AArch64, so the reads need acquire semantics to pair with
    * the acq_rel RMWs - the previous plain volatile reads had none. */
   retro_atomic_int_t buffered_blocks;
   /* Writers park here when the queue is full or unmoved. */
   retro_eventcount_t park;
   /* Frames the device has finished with, for the sink rate estimate.
    * The callback fires once per block the device has played, so it is
    * the device's own clock ticking - the same thing the WASAPI pump
    * and the ASIO callback count. Written only by the callback, read by
    * the frontend through sl_frames_consumed(). */
   retro_atomic_size_t consumed;
   /* Callbacks that left the queue empty: the device has nothing to
    * play next and goes quiet until the writer enqueues again. */
   retro_atomic_size_t underruns;
   unsigned frames_per_block;
   /* Players opened for a lost track since one last played; kept
    * across the free and init that open them. */
   unsigned reopens;
   bool park_ready;
} sl_shared_t;

static sl_shared_t sl_shared;

/* Fully lock-free, no sleep, no clock: the writer parks on a
 * retro_eventcount, which on this driver's one real platform is a
 * futex - no lock at all, a relative timeout as the stall bound, so
 * no deadline arithmetic and no wall clock in the hot path - and
 * whose prepare/commit window removes the lost-wakeup race the old
 * condition variable had to tolerate. The construct's other
 * backends keep the file honest if it ever compiles elsewhere. The
 * driver owns no mutex any thread could ever touch after free
 * (#19561's poisoned mutex is libwilhelm's own; see sl_free), and
 * the callback's notify makes no syscall unless a writer is
 * actually parked - the eventcount gates that itself, with the
 * seq_cst pairing a hand-rolled waiter flag gets subtly wrong. */
static void opensl_callback(SLAndroidSimpleBufferQueueItf bq, void *ctx)
{
   sl_shared_t *sh = (sl_shared_t*)ctx;
   /* A player torn down, or replaced, since this was dispatched. */
   if (!retro_atomic_load_acquire_int(&sh->live) || bq != sh->bq)
      return;
   if (retro_atomic_fetch_sub_int(&sh->buffered_blocks, 1) == 1)
      retro_atomic_fetch_add_size(&sh->underruns, 1);
   /* A block the device has played: device time, whatever the writer
    * managed to supply. */
   retro_atomic_fetch_add_size(&sh->consumed, sh->frames_per_block);
   /* Wake a parked writer; with none parked this is one atomic
    * bump and one load, no syscall. */
   retro_eventcount_notify(&sh->park);
}

/* Frames the device has taken since the player started. Counting the
 * blocks it has finished with counts device time; there is no queue to
 * subtract, unlike ALSA, because a block is only handed back once it
 * has been played. */
static size_t sl_frames_consumed(void *data)
{
   sl_t *sl = (sl_t*)data;
   if (!sl)
      return 0;
   return retro_atomic_load_acquire_size(&sl_shared.consumed);
}

#define GOTO_IF_FAIL(x) do { \
   if ((res = (x)) != SL_RESULT_SUCCESS) \
      goto error; \
} while (0)

static void sl_free(void *data)
{
   sl_t *sl = (sl_t*)data;
   if (!sl)
      return;

   /* Before anything is torn down, so a dispatch already on its way
    * spends nothing and wakes nobody. */
   retro_atomic_store_release_int(&sl_shared.live, 0);

   /* Teardown ordering hardened for #19561: libwilhelm's AudioTrack
    * thread crashing in pthread_mutex_lock on 0x55-poisoned memory,
    * every frame of the stack inside libwilhelm - its own object
    * mutex, freed by our Destroy while its callback thread was still
    * in flight.  The spec makes Destroy synchronize with callbacks,
    * but Android's implementation has raced that when torn down from
    * PLAYING with buffers still queued.  So: stop and clear the queue
    * before any Destroy.  libwilhelm stores the STOPPED state before
    * SetPlayState returns, so there is no transition to wait out; a
    * dispatch still in flight past Destroy finds the live gate above
    * closed and the shared state it touches never freed. */
   if (sl->player)
   {
      SLPlayItf_SetPlayState(sl->player, SL_PLAYSTATE_STOPPED);
      if (sl->buffer_queue)
         (*sl->buffer_queue)->Clear(sl->buffer_queue);
   }

   if (sl->buffer_queue_object)
      SLObjectItf_Destroy(sl->buffer_queue_object);

   if (sl->output_mix)
      SLObjectItf_Destroy(sl->output_mix);

   if (sl->engine_object)
      SLObjectItf_Destroy(sl->engine_object);

   /* sl_shared.park is not freed here: the callback that outlives the
    * player notifies it. It is initialized once and reused. */
   free(sl->buffer_chunk);
   free(sl);
}

static void *sl_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   unsigned i;
   unsigned frames_per_block;
   unsigned channels;
   unsigned frame_size                             = 2 * sizeof(int16_t);
   SLDataFormat_PCM fmt_pcm                        = {0};
#if defined(ANDROID) && defined(__ANDROID_API__) && (__ANDROID_API__ >= 21)
   SLAndroidDataFormat_PCM_EX fmt_pcm_ex           = {0};
#endif
   SLDataSource audio_src                          = {0};
   SLDataSink audio_sink                           = {0};
   SLDataLocator_AndroidSimpleBufferQueue loc_bufq = {0};
   SLDataLocator_OutputMix loc_outmix              = {0};
   SLresult res                                    = 0;
   SLInterfaceID                                id = SL_IID_ANDROIDSIMPLEBUFFERQUEUE;
   SLboolean                                req    = SL_BOOLEAN_TRUE;
   sl_t                                        *sl = (sl_t*)calloc(1, sizeof(sl_t));

   (void)device;
   if (!sl)
      goto error;

   sl->reinit_request = &audio_state_get_ptr()->reinit_request;
   if (sl_shared.reopens)
      sl->flags |= SL_FLAG_REOPENED;

   /* calloc zero-fill is not a portable initializer for an atomic -
    * initialize it explicitly before anything can touch it. */
   retro_atomic_int_init(&sl_shared.live, 0);
   retro_atomic_int_init(&sl_shared.buffered_blocks, 0);
   retro_atomic_size_init(&sl_shared.consumed, 0);
   sl_shared.bq = NULL;
   /* Once for the process: the previous session's callback may still
    * be parked against it, and a second init would leak the first. */
   if (!sl_shared.park_ready)
   {
      if (!retro_eventcount_init(&sl_shared.park))
         goto error;
      sl_shared.park_ready = true;
   }

   RARCH_LOG("[OpenSL] Requested audio latency: %u ms.\n", latency);

   /* Anything wider than stereo needs the PCM_EX format below, which
    * is API level 21 and up; without it the count is not one this
    * driver can ask for and the stereo path is what runs. */
   sl->layout = audio_driver_requested_layout();
   channels   = audio_layout_channels(sl->layout);
   if (channels < 2 || channels > 8)
      channels = 2;

   GOTO_IF_FAIL(slCreateEngine(&sl->engine_object, 0, NULL, 0, NULL, NULL));
   GOTO_IF_FAIL(SLObjectItf_Realize(sl->engine_object, SL_BOOLEAN_FALSE));
   GOTO_IF_FAIL(SLObjectItf_GetInterface(sl->engine_object, SL_IID_ENGINE, &sl->engine));

   GOTO_IF_FAIL(SLEngineItf_CreateOutputMix(sl->engine, &sl->output_mix, 0, NULL, NULL));
   GOTO_IF_FAIL(SLObjectItf_Realize(sl->output_mix, SL_BOOLEAN_FALSE));

   /* Sizes in frames first; the byte size follows the format chosen.
    *
    * The device's burst is a granularity, not a block size: a queue
    * whose blocks are not a multiple of it leaves the fast mixer,
    * which costs latency rather than saving it. So the block is the
    * burst where the platform reports one, and the latency decides
    * how many - the same shape every other driver has, where the
    * frontend asks in milliseconds and the driver rounds it to what
    * the device can do. Where nothing is reported, the block is
    * derived from the latency as before. */
   {
      unsigned burst   = audio_driver_device_block_frames();
      frames_per_block = burst ? burst : next_pow2(32 * latency) / 4;
   }
   if (frames_per_block < 2)
      frames_per_block = 2;

   sl->buf_count    = (latency * rate + 500) / 1000;
   sl->buf_count    = (sl->buf_count + frames_per_block / 2) / frames_per_block;

   /* Two at least: the block being filled is the block the device is
    * playing, so a queue of one cannot be written to at all. This is
    * the floor of the buffer-queue path - a latency below two bursts
    * is not reachable, and the buffer_size() this driver reports says
    * so rather than pretending otherwise. */
   if (sl->buf_count < 2)
      sl->buf_count = 2;

   loc_bufq.locatorType   = SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE;
   loc_bufq.numBuffers    = sl->buf_count;

   loc_outmix.locatorType = SL_DATALOCATOR_OUTPUTMIX;
   loc_outmix.outputMix   = sl->output_mix;

   audio_src.pLocator     = &loc_bufq;
   audio_sink.pLocator    = &loc_outmix;

#if defined(ANDROID) && defined(__ANDROID_API__) && (__ANDROID_API__ >= 21)
   /* The layout the frontend wants, where the player takes it. The
    * frontend's mask is the channel mask OpenSL asks for - both are
    * the WAVEFORMATEXTENSIBLE bits - so it goes across as it is, and
    * the frames arrive in its ascending-bit order either way. Refused,
    * this falls through to the stereo attempts below unchanged. */
   if (channels > 2)
   {
      fmt_pcm_ex.formatType     = SL_ANDROID_DATAFORMAT_PCM_EX;
      fmt_pcm_ex.numChannels    = channels;
      fmt_pcm_ex.sampleRate     = rate * 1000; /* milli-Hz */
      fmt_pcm_ex.bitsPerSample  = 32;
      fmt_pcm_ex.containerSize  = 32;
      fmt_pcm_ex.channelMask    = sl->layout;
      fmt_pcm_ex.endianness     = SL_BYTEORDER_LITTLEENDIAN;
      fmt_pcm_ex.representation = SL_ANDROID_PCM_REPRESENTATION_FLOAT;
      audio_src.pFormat         = &fmt_pcm_ex;

      res = SLEngineItf_CreateAudioPlayer(sl->engine, &sl->buffer_queue_object,
            &audio_src, &audio_sink, 1, &id, &req);
      if (res == SL_RESULT_SUCCESS)
      {
         sl->use_float = true;
         sl->channels  = channels;
         frame_size    = channels * sizeof(float);
         RARCH_LOG("[OpenSL] Float output, %u channels.\n", channels);
      }
      else
      {
         sl->buffer_queue_object = NULL;
         RARCH_LOG("[OpenSL] %u channels refused (0x%x), using stereo.\n",
               channels, (unsigned)res);
      }
   }

   /* Float first. API level 21 added SLAndroidDataFormat_PCM_EX; a
    * runtime that refuses it (older device, or a libOpenSLES built
    * without it) fails player creation, and the 16-bit format below is
    * tried in that case. */
   if (!sl->use_float)
   {
   fmt_pcm_ex.formatType     = SL_ANDROID_DATAFORMAT_PCM_EX;
   fmt_pcm_ex.numChannels    = 2;
   fmt_pcm_ex.sampleRate     = rate * 1000; /* milli-Hz */
   fmt_pcm_ex.bitsPerSample  = 32;
   fmt_pcm_ex.containerSize  = 32;
   fmt_pcm_ex.channelMask    = SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT;
   fmt_pcm_ex.endianness     = SL_BYTEORDER_LITTLEENDIAN;
   fmt_pcm_ex.representation = SL_ANDROID_PCM_REPRESENTATION_FLOAT;
   audio_src.pFormat         = &fmt_pcm_ex;

   res = SLEngineItf_CreateAudioPlayer(sl->engine, &sl->buffer_queue_object,
         &audio_src, &audio_sink, 1, &id, &req);
   if (res == SL_RESULT_SUCCESS)
   {
      sl->use_float = true;
      sl->channels  = 2;
      frame_size    = 2 * sizeof(float);
      RARCH_LOG("[OpenSL] Float output.\n");
   }
   else
   {
      sl->buffer_queue_object = NULL;
      RARCH_LOG("[OpenSL] Float output refused (0x%x), using 16-bit.\n",
            (unsigned)res);
   }
   }
#endif

   if (!sl->use_float)
   {
      fmt_pcm.formatType     = SL_DATAFORMAT_PCM;
      fmt_pcm.numChannels    = 2;
      fmt_pcm.samplesPerSec  = rate * 1000; /* Samplerate is in milli-Hz. */
      fmt_pcm.bitsPerSample  = 16;
      fmt_pcm.containerSize  = 16;
      fmt_pcm.channelMask    = SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT;
      fmt_pcm.endianness     = SL_BYTEORDER_LITTLEENDIAN; /* Android only. */
      audio_src.pFormat      = &fmt_pcm;

      GOTO_IF_FAIL(SLEngineItf_CreateAudioPlayer(sl->engine, &sl->buffer_queue_object,
               &audio_src, &audio_sink,
               1, &id, &req));
      sl->channels           = 2;
      frame_size             = 2 * sizeof(int16_t);
   }
   GOTO_IF_FAIL(SLObjectItf_Realize(sl->buffer_queue_object, SL_BOOLEAN_FALSE));

   sl->buf_size               = frames_per_block * frame_size;
   sl->lost_bytes             = (size_t)rate * OPENSL_LOST_MS / 1000 * frame_size;
   sl_shared.frames_per_block = frames_per_block;

   sl->buffer_chunk = (uint8_t*)calloc(sl->buf_count, sl->buf_size);
   if (!sl->buffer_chunk)
      goto error;

   RARCH_LOG("[OpenSL] Setting audio latency: Block size = %u, Blocks = %u, Total = %u...\n",
         sl->buf_size, sl->buf_count, sl->buf_size * sl->buf_count);

   GOTO_IF_FAIL(SLObjectItf_GetInterface(sl->buffer_queue_object, SL_IID_ANDROIDSIMPLEBUFFERQUEUE,
            &sl->buffer_queue));


   (*sl->buffer_queue)->RegisterCallback(sl->buffer_queue, opensl_callback,
         &sl_shared);

   /* Enqueue a bit to get stuff rolling. */
   sl_shared.bq           = sl->buffer_queue;
   retro_atomic_store_release_int(&sl_shared.buffered_blocks,
         (int)sl->buf_count);
   /* Last, and before the first enqueue can be played back: a dispatch
    * that sees this sees everything above it. */
   retro_atomic_store_release_int(&sl_shared.live, 1);
   sl->buffer_index       = 0;

   for (i = 0; i < sl->buf_count; i++)
      (*sl->buffer_queue)->Enqueue(sl->buffer_queue, SL_BLOCK(sl, i), sl->buf_size);

   GOTO_IF_FAIL(SLObjectItf_GetInterface(sl->buffer_queue_object, SL_IID_PLAY, &sl->player));
   GOTO_IF_FAIL(SLPlayItf_SetPlayState(sl->player, SL_PLAYSTATE_PLAYING));

   return sl;

error:
   RARCH_ERR("[OpenSL] Couldn't initialize OpenSL ES driver. Error code: %d.\n", (int)res);
   sl_free(sl);
   return NULL;
}

static bool sl_stop(void *data)
{
   sl_t      *sl = (sl_t*)data;
   sl->is_paused = (SLPlayItf_SetPlayState(sl->player, SL_PLAYSTATE_STOPPED)
         == SL_RESULT_SUCCESS) ? true : false;
   if (sl->is_paused)
      sl->flags |= SL_FLAG_WAS_STOPPED;

   return sl->is_paused ? true : false;
}

static bool sl_alive(void *data)
{
   sl_t *sl = (sl_t*)data;
   if (!sl)
      return false;
   return !sl->is_paused;
}

static void sl_set_nonblock_state(void *data, bool state)
{
   sl_t *sl = (sl_t*)data;
   if (sl)
      sl->nonblock = state;
}

static bool sl_start(void *data, bool is_shutdown)
{
   sl_t      *sl = (sl_t*)data;
   sl->is_paused = (SLPlayItf_SetPlayState(sl->player, SL_PLAYSTATE_PLAYING)
         == SL_RESULT_SUCCESS) ? false : true;
   if (sl->flags & SL_FLAG_WAS_STOPPED)
   {
      sl->flags        |= SL_FLAG_RESTARTED;
      sl_shared.reopens = 0;
   }
   else
      sl->flags        &= ~SL_FLAG_RESTARTED;
   sl->flags            &= ~(SL_FLAG_WAS_STOPPED | SL_FLAG_STALLED);
   sl->consumed_at_start = retro_atomic_load_acquire_size(&sl_shared.consumed);
   return sl->is_paused ? false : true;
}

/* The filled block at the index onto the device. A block the device
 * refused is not on the device: it is not counted, and the index
 * stays on it. */
static bool sl_enqueue(sl_t *sl)
{
   SLresult res = (*sl->buffer_queue)->Enqueue(sl->buffer_queue,
         SL_BLOCK(sl, sl->buffer_index), sl->buf_size);
   if (res != SL_RESULT_SUCCESS)
   {
      RARCH_ERR("[OpenSL] Failed to write. Error: 0x%x.\n", (unsigned)res);
      return false;
   }
   sl->buffer_index = (sl->buffer_index + 1) % sl->buf_count;
   retro_atomic_fetch_add_int(&sl_shared.buffered_blocks, 1);
   return true;
}

/* A whole queue played: the track came back, as blocks still in
 * flight at the stop cannot add up to that much. */
static bool sl_disarm_if_played(sl_t *sl, size_t played)
{
   size_t base = (sl->flags & SL_FLAG_RESTARTED) ? sl->consumed_at_start : 0;
   if (played - base < (size_t)sl->buf_count * sl_shared.frames_per_block)
      return false;
   sl->flags        &= ~(SL_FLAG_RESTARTED | SL_FLAG_REOPENED);
   sl_shared.reopens = 0;
   return true;
}

/* The watchdog ran out: nothing waits on the device again until it
 * plays, so a device gone quiet holds no thread up. */
static void sl_stalled(sl_t *sl)
{
   sl->flags     |= SL_FLAG_STALLED;
   sl->stall_mark = retro_atomic_load_acquire_size(&sl_shared.consumed);
   sl->dropped    = 0;
}

static bool sl_still_stalled(sl_t *sl)
{
   if (!(sl->flags & SL_FLAG_STALLED))
      return false;
   if (retro_atomic_load_acquire_size(&sl_shared.consumed) == sl->stall_mark)
      return true;
   sl->flags &= ~SL_FLAG_STALLED;
   return false;
}

/* Restarted after a stop and still taking nothing: Android can bring
 * the track back paused behind the player (sleep and wake over HDMI),
 * where no play state reaches it. Only a new player plays, so the
 * frontend is asked to open one, as for an AAudio disconnect. */
static void sl_drop(sl_t *sl, size_t len)
{
   if (     sl->is_paused
         || !(sl->flags & (SL_FLAG_RESTARTED | SL_FLAG_REOPENED))
         || sl_disarm_if_played(sl, sl->stall_mark))
      return;
   sl->dropped += len;
   if (     sl->dropped < sl->lost_bytes
         || sl_shared.reopens >= OPENSL_REOPEN_MAX)
      return;
   sl_shared.reopens++;
   sl->flags |= SL_FLAG_LOST;
   retro_atomic_store_release_int(sl->reinit_request, 1);
}

static ssize_t sl_write(void *data, const void *s, size_t len)
{
   size_t _len = 0;
   sl_t           *sl = (sl_t*)data;
   const uint8_t *buf = (const uint8_t*)s;

   /* A lost or stalled player takes everything, waiting on nothing,
    * until it is replaced or plays again. */
   if (sl->flags & SL_FLAG_LOST)
      return (ssize_t)len;
   if (sl_still_stalled(sl))
   {
      sl_drop(sl, len);
      return (ssize_t)len;
   }
   if (sl->flags & (SL_FLAG_RESTARTED | SL_FLAG_REOPENED))
      sl_disarm_if_played(sl,
            retro_atomic_load_acquire_size(&sl_shared.consumed));

   while (len)
   {
      size_t avail_write;

      if (sl->nonblock)
      {
         if (retro_atomic_load_acquire_int(&sl_shared.buffered_blocks)
               == (int)sl->buf_count)
            break;
      }
      else
      {
         /* The driver's only throttle: the eventcount's documented
          * loop, predicate re-checked inside the prepare/commit
          * window so a callback landing there cancels the park
          * instead of being lost.  The timeout is the stall bound,
          * needed because a dead device sends no callback, no
          * shutdown or error signal exists anywhere in this driver,
          * and an unbounded wait parked the thread the core runs on
          * for good. */
         bool stalled = false;
         while (retro_atomic_load_acquire_int(&sl_shared.buffered_blocks)
               == (int)sl->buf_count)
         {
            int key = retro_eventcount_prepare_wait(&sl_shared.park);
            if (retro_atomic_load_acquire_int(&sl_shared.buffered_blocks)
                  != (int)sl->buf_count)
            {
               retro_eventcount_cancel_wait(&sl_shared.park);
               break;
            }
            if (!retro_eventcount_commit_wait_timeout(&sl_shared.park, key,
                     OPENSL_STALL_TIMEOUT_US))
            {
               sl_stalled(sl);
               stalled = true;
               break;
            }
         }

         /* Report what was enqueued so far, exactly as the nonblock
          * path above does when the queue is full.  Any partial block
          * stays in sl->buffer_ptr for the next call. */
         if (stalled)
            break;
      }

      avail_write = MIN(sl->buf_size - sl->buffer_ptr, len);

      if (avail_write)
      {
         memcpy(SL_BLOCK(sl, sl->buffer_index) + sl->buffer_ptr, buf, avail_write);
         sl->buffer_ptr += avail_write;
         buf            += avail_write;
         len            -= avail_write;
         _len           += avail_write;
      }

      if (sl->buffer_ptr >= sl->buf_size)
      {
         if (!sl_enqueue(sl))
            return -1;
         sl->buffer_ptr = 0;
      }
   }

   return _len;
}

/* The lend pair: the blocks are one arena, so the span runs from the
 * fill point through every block the device does not hold, to the
 * arena's end - the buffers the device plays from. The end enqueues
 * each block it completes, as a write does. */
static size_t sl_write_begin(void *data, size_t len, void **region)
{
   sl_t  *sl = (sl_t*)data;
   size_t free_blocks, span;
   *region = NULL;
   if (     !sl || !sl->buffer_chunk || (sl->flags & SL_FLAG_LOST)
         || sl_still_stalled(sl))
      return 0;
   if (sl->flags & (SL_FLAG_RESTARTED | SL_FLAG_REOPENED))
      sl_disarm_if_played(sl,
            retro_atomic_load_acquire_size(&sl_shared.consumed));
   free_blocks = sl->buf_count
      - (size_t)retro_atomic_load_acquire_int(&sl_shared.buffered_blocks);
   if (!free_blocks)
      return 0;
   span = free_blocks * sl->buf_size - sl->buffer_ptr;
   if (span > (size_t)(sl->buf_count - sl->buffer_index) * sl->buf_size
            - sl->buffer_ptr)
      span = (size_t)(sl->buf_count - sl->buffer_index) * sl->buf_size
            - sl->buffer_ptr;
   if (span > len)
      span = len;
   if (!span)
      return 0;
   *region = SL_BLOCK(sl, sl->buffer_index) + sl->buffer_ptr;
   return span;
}

static ssize_t sl_write_end(void *data, size_t len)
{
   sl_t  *sl  = (sl_t*)data;
   size_t _len = len;
   sl->buffer_ptr += (unsigned)len;
   while (sl->buffer_ptr >= sl->buf_size)
   {
      if (!sl_enqueue(sl))
         return -1;
      sl->buffer_ptr -= sl->buf_size;
   }
   return (ssize_t)_len;
}

/* Sleep on the condition the buffer-done callback signals until at
 * least len bytes fit, capped at half the queue so the wait always
 * ends. Returns the free space then, or 0 after the stall timeout. */
static size_t sl_wait_writable(void *data, size_t len)
{
   sl_t *sl     = (sl_t*)data;
   size_t total = (size_t)sl->buf_size * sl->buf_count;
   size_t avail;

   if (len > total / 2)
      len = total / 2;
   if ((sl->flags & SL_FLAG_LOST) || sl_still_stalled(sl))
      return len;

   for (;;)
   {
      int buffered = retro_atomic_load_acquire_int(&sl_shared.buffered_blocks);
      /* Whole blocks not on the device, less the one being filled,
       * plus what is left of that one. With every block enqueued there
       * is no block to fill and the space is nil; said so, rather than
       * left to the unsigned arithmetic that only came to zero because
       * buffer_ptr is always zero in that state. */
      if (buffered >= (int)sl->buf_count)
         avail = 0;
      else
         avail = ((size_t)(sl->buf_count - buffered - 1) * sl->buf_size
               + (sl->buf_size - sl->buffer_ptr));
      if (avail >= len)
         return avail;
      /* Same parking as sl_write's throttle: block until the counter
       * moves off the value just sampled, stalled after the same
       * timeout, with the change-since-sample race closed by the
       * prepare/commit window. */
      while (retro_atomic_load_acquire_int(&sl_shared.buffered_blocks)
            == buffered)
      {
         int key = retro_eventcount_prepare_wait(&sl_shared.park);
         if (retro_atomic_load_acquire_int(&sl_shared.buffered_blocks)
               != buffered)
         {
            retro_eventcount_cancel_wait(&sl_shared.park);
            break;
         }
         if (!retro_eventcount_commit_wait_timeout(&sl_shared.park, key,
                  OPENSL_STALL_TIMEOUT_US))
         {
            sl_stalled(sl);
            return 0;
         }
      }
   }
}

static size_t sl_write_avail(void *data)
{
   sl_t *sl     = (sl_t*)data;
   int buffered = retro_atomic_load_acquire_int(&sl_shared.buffered_blocks);
   return ((sl->buf_count - buffered - 1) * sl->buf_size + (sl->buf_size - (int)sl->buffer_ptr));
}

static size_t sl_buffer_size(void *data)
{
   sl_t *sl = (sl_t*)data;
   return sl->buf_size * sl->buf_count;
}

/* True when init managed to create the player with a float format
 * (Android API level 21+); false on the 16-bit path every other build
 * and runtime takes. */
static bool sl_use_float(void *data)
{
   sl_t *sl = (sl_t*)data;
   return sl->use_float;
}

static size_t sl_underruns(void *data)
{
   sl_t *sl = (sl_t*)data;
   if (!sl)
      return 0;
   return retro_atomic_load_acquire_size(&sl_shared.underruns);
}

static uint32_t sl_layout(void *data)
{
   sl_t *sl = (sl_t*)data;
   if (!sl || sl->channels != audio_layout_channels(sl->layout))
      return AUDIO_LAYOUT_STEREO;
   return sl->layout;
}

audio_driver_t audio_opensl = {
   sl_init,
   sl_write,
   sl_stop,
   sl_start,
   sl_alive,
   sl_set_nonblock_state,
   sl_free,
   sl_use_float,
   "opensl",
   NULL,
   NULL,
   sl_write_avail,
   sl_buffer_size,
   NULL, /* write_raw */
   sl_wait_writable,
   sl_frames_consumed,
   sl_underruns,
   sl_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   sl_write_begin,
   sl_write_end
};

#if defined(HAVE_MICROPHONE) && defined(ANDROID)
#include "../microphone_driver.h"
#include "../common/android_audio.h"

#define SL_MIC_SLOTS 4

typedef struct sl_mic
{
   SLObjectItf engine;
   SLObjectItf recorder;
   SLRecordItf record;
   SLAndroidSimpleBufferQueueItf queue;
   size_t block;
   size_t offset;
   unsigned first;
   int submitted[SL_MIC_SLOTS];
   retro_atomic_int_t take; /* Odd while recording. */
   retro_atomic_int_t failed;
} sl_mic_t;

/* A late completion only wakes a reader. Queue ownership is determined
 * from the live recorder's GetState, never from a callback count. */
static retro_eventcount_t sl_mic_park;
static bool sl_mic_park_ready;

static void sl_mic_callback(SLAndroidSimpleBufferQueueItf queue, void *ctx)
{
   retro_eventcount_notify(&sl_mic_park);
}

static void *sl_mic_init(void)
{
   if (!sl_mic_park_ready)
      sl_mic_park_ready = retro_eventcount_init(&sl_mic_park);
   return sl_mic_park_ready ? &microphone_opensl : NULL;
}

static void sl_mic_free(void *ctx) {}

static void sl_mic_close(void *ctx, void *handle)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   if (!m)
      return;
   if (m->record)
      (*m->record)->SetRecordState(m->record, SL_RECORDSTATE_STOPPED);
   if (m->queue)
      (*m->queue)->Clear(m->queue);
   if (m->recorder)
      SLObjectItf_Destroy(m->recorder);
   if (m->engine)
      SLObjectItf_Destroy(m->engine);
   free(m);
}

static unsigned char *sl_mic_slot(sl_mic_t *m, unsigned i)
{
   return (unsigned char*)(m + 1) + i * m->block;
}

static void *sl_mic_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   SLEngineItf engine;
   const SLInterfaceID iid = SL_IID_ANDROIDSIMPLEBUFFERQUEUE;
   const SLboolean required = SL_BOOLEAN_TRUE;
   SLDataLocator_IODevice input = { SL_DATALOCATOR_IODEVICE,
      SL_IODEVICE_AUDIOINPUT, SL_DEFAULTDEVICEID_AUDIOINPUT, NULL };
   SLDataLocator_AndroidSimpleBufferQueue queue = {
      SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, SL_MIC_SLOTS };
   SLDataFormat_PCM format = { SL_DATAFORMAT_PCM, 1, 0,
      SL_PCMSAMPLEFORMAT_FIXED_16, SL_PCMSAMPLEFORMAT_FIXED_16,
      SL_SPEAKER_FRONT_CENTER, SL_BYTEORDER_LITTLEENDIAN };
   SLDataSource src = { &input, NULL };
   SLDataSink sink = { &queue, &format };
   sl_mic_t *m;
   unsigned i;
   size_t frames;
   if (!ctx || !new_rate || !rate || rate > 192000 ||
         (device && *device && strcmp(device, "default")) ||
         !frontend_android_microphone_permission())
      return NULL;
   frames = MAX((size_t)1, (size_t)rate * MIN(latency ? latency : 32, 256u)
         / (1000 * SL_MIC_SLOTS));
   m = (sl_mic_t*)calloc(1, sizeof(*m) + SL_MIC_SLOTS * frames * sizeof(int16_t));
   if (!m)
      return NULL;
   m->block = frames * sizeof(int16_t);
   retro_atomic_int_init(&m->take, 0);
   retro_atomic_int_init(&m->failed, 0);
   format.samplesPerSec = rate * 1000;
   if (slCreateEngine(&m->engine, 0, NULL, 0, NULL, NULL) != SL_RESULT_SUCCESS ||
         SLObjectItf_Realize(m->engine, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
         SLObjectItf_GetInterface(m->engine, SL_IID_ENGINE, &engine) != SL_RESULT_SUCCESS ||
         (*engine)->CreateAudioRecorder(engine, &m->recorder, &src, &sink, 1,
               &iid, &required) != SL_RESULT_SUCCESS ||
         SLObjectItf_Realize(m->recorder, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS ||
         SLObjectItf_GetInterface(m->recorder, SL_IID_RECORD, &m->record) != SL_RESULT_SUCCESS ||
         SLObjectItf_GetInterface(m->recorder, iid, &m->queue) != SL_RESULT_SUCCESS ||
         (*m->queue)->RegisterCallback(m->queue, sl_mic_callback, NULL) != SL_RESULT_SUCCESS)
      goto error;
   for (i = 0; i < SL_MIC_SLOTS; i++)
   {
      m->submitted[i] = 1;
      if ((*m->queue)->Enqueue(m->queue, sl_mic_slot(m, i), m->block) != SL_RESULT_SUCCESS)
         goto error;
   }
   *new_rate = rate;
   return m;
error:
   sl_mic_close(ctx, m);
   return NULL;
}

static bool sl_mic_alive(const void *ctx, const void *handle)
{
   const sl_mic_t *m = (const sl_mic_t*)handle;
   return m && (retro_atomic_load_acquire_int(&m->take) & 1) &&
         !retro_atomic_load_acquire_int(&m->failed);
}

static bool sl_mic_state(void *handle, bool active)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   int take;
   if (!m || retro_atomic_load_acquire_int(&m->failed))
      return false;
   take = retro_atomic_load_acquire_int(&m->take);
   if ((bool)(take & 1) == active)
      return true;
   if ((*m->record)->SetRecordState(m->record,
            active ? SL_RECORDSTATE_RECORDING : SL_RECORDSTATE_STOPPED) != SL_RESULT_SUCCESS)
      return false;
   retro_atomic_store_release_int(&m->take, (take + 1u) & INT_MAX);
   retro_eventcount_notify(&sl_mic_park);
   return true;
}

static bool sl_mic_start(void *ctx, void *handle) { return sl_mic_state(handle, true); }
static bool sl_mic_stop(void *ctx, void *handle) { return sl_mic_state(handle, false); }

/* Reader owns first and offset. A completed slot stays out of the
 * device queue through the final release, even if control restarts. */
static void sl_mic_release(void *handle, size_t len)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   unsigned i = m->first;
   m->offset += len;
   if (m->offset != m->block)
      return;
   m->submitted[i] = retro_atomic_load_acquire_int(&m->take);
   if ((*m->queue)->Enqueue(m->queue, sl_mic_slot(m, i), m->block) != SL_RESULT_SUCCESS)
      retro_atomic_store_release_int(&m->failed, 1);
   m->first = (i + 1) % SL_MIC_SLOTS;
   m->offset = 0;
}

static size_t sl_mic_available(sl_mic_t *m)
{
   SLAndroidSimpleBufferQueueState state;
   unsigned ready;
   int take = retro_atomic_load_acquire_int(&m->take);
   if (!(take & 1) || retro_atomic_load_acquire_int(&m->failed) ||
         (*m->queue)->GetState(m->queue, &state) != SL_RESULT_SUCCESS ||
         state.count > SL_MIC_SLOTS)
      return 0;
   ready = SL_MIC_SLOTS - state.count;
   while (ready && m->submitted[m->first] != take)
   {
      sl_mic_release(m, m->block - m->offset);
      ready--;
   }
   return ready ? m->block - m->offset : 0;
}

static const void *sl_mic_borrow(void *handle, size_t *len)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   size_t avail = m ? sl_mic_available(m) : 0;
   *len = MIN(*len, avail) & ~(sizeof(int16_t) - 1);
   return *len ?
         sl_mic_slot(m, m->first) + m->offset : NULL;
}

static size_t sl_mic_wait(void *ctx, void *handle, size_t len)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   size_t avail;
   if (!m)
      return 0;
   avail = sl_mic_available(m);
   if (!avail && sl_mic_alive(ctx, m))
   {
      int key = retro_eventcount_prepare_wait(&sl_mic_park);
      avail = sl_mic_available(m);
      if (avail || !sl_mic_alive(ctx, m))
         retro_eventcount_cancel_wait(&sl_mic_park);
      else
      {
         retro_eventcount_commit_wait_timeout(&sl_mic_park, key, 10000);
         avail = sl_mic_available(m);
      }
   }
   return avail;
}

static int sl_mic_read(void *ctx, void *handle, void *dst, size_t len)
{
   sl_mic_t *m = (sl_mic_t*)handle;
   size_t avail;
   if (!m || !dst)
      return -1;
   avail = sl_mic_available(m);
   len = MIN(len, avail) & ~(size_t)1;
   if (len)
   {
      memcpy(dst, sl_mic_slot(m, m->first) + m->offset, len);
      sl_mic_release(m, len);
   }
   return (int)len;
}

microphone_driver_t microphone_opensl = {
   sl_mic_init, sl_mic_free, sl_mic_read, "opensl", NULL, NULL,
   sl_mic_open, sl_mic_close, sl_mic_alive, sl_mic_start, sl_mic_stop,
   NULL, sl_mic_wait, NULL, sl_mic_release, true, sl_mic_borrow
};
#endif
