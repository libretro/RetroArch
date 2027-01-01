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
#include <retro_atomic.h>
#include <string.h>
#include <time.h>

#ifdef __APPLE__
/* Apple marks all of OpenAL deprecated from macOS 10.15 / iOS 13 but
 * still ships it on every release; the headers take an empty marker,
 * as the GL ones take GL_SILENCE_DEPRECATION. */
#ifndef OPENAL_DEPRECATED
#define OPENAL_DEPRECATED
#endif
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#else
#include <AL/al.h>
#include <AL/alc.h>
#endif

#ifdef _WIN32
#include <windows.h>
#endif

#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include "../device_list.h"
#include <string/stdstring.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif

#include "../audio_driver.h"
#include "../../verbosity.h"

/* AL_SOFT_events, declared here rather than through alext.h, which
 * Apple's framework does not ship. Resolved through alGetProcAddress()
 * at init, so a library without it (that framework, which has its own
 * notification below; older builds) does without and nothing here
 * refers to a symbol it lacks. The mixer thread raises BUFFER_COMPLETED the moment a
 * queued buffer has played, which is the wake this driver otherwise
 * has to poll for. */
#define AL_EVENT_TYPE_BUFFER_COMPLETED_SOFT 0x19A4
#define AL_EVENT_TYPE_DISCONNECTED_SOFT     0x19A6
typedef void (AL_APIENTRY *al_event_proc_t)(ALenum event_type, ALuint object,
      ALuint param, ALsizei length, const ALchar *message, void *user);
typedef void (AL_APIENTRY *al_event_control_t)(ALsizei count,
      const ALenum *types, ALboolean enable);
typedef void (AL_APIENTRY *al_event_callback_t)(al_event_proc_t callback,
      void *user);

/* AL_EXT_SOURCE_NOTIFICATIONS, Apple's (MacOSX_OALExtensions.h, Mac OS
 * X 10.7 on): a procedure OpenAL calls on its own thread as a source
 * finishes with a buffer - the wake its framework gives in place of
 * AL_SOFT_events. Resolved through alGetProcAddress() the same way, so
 * nothing here refers to a symbol a library lacks. */
typedef ALvoid (*al_source_notification_proc_t)(ALuint sid,
      ALuint notification, ALvoid *user);
typedef ALenum (*al_source_add_notification_t)(ALuint sid,
      ALuint notification, al_source_notification_proc_t proc,
      ALvoid *user);
typedef ALvoid (*al_source_remove_notification_t)(ALuint sid,
      ALuint notification, al_source_notification_proc_t proc,
      ALvoid *user);

/* ALC_SOFT_device_clock, declared here for the same reason and
 * resolved the same way: the device's own clock, in nanoseconds. Core
 * OpenAL has nothing of the kind and Apple's framework does not carry
 * this extension, so a library without it simply reports no clock and
 * nothing here refers to a symbol it lacks. */
#define ALC_DEVICE_CLOCK_SOFT 0x1600
typedef int64_t al_clock_int64_t;
typedef void (ALC_APIENTRY *al_get_integer64v_t)(ALCdevice *device,
      ALCenum pname, ALsizei size, al_clock_int64_t *values);

/* AL_EXT_STATIC_BUFFER: a buffer that plays the application's memory
 * where it is, instead of a copy AL makes of it. OpenAL Soft has it
 * from 1.22 on and Apple's framework has long had it; resolved through
 * alGetProcAddress() like the others, so nothing here refers to a
 * symbol a library lacks. */
typedef void (AL_APIENTRY *al_buffer_data_static_t)(const ALuint buffer,
      ALenum format, ALvoid *data, ALsizei size, ALsizei freq);

/* The unit queued to the source: 1024 bytes for stereo, as it always
 * was, made a multiple of the frame for a wider layout (3072 for six
 * channels), since a buffer's size must be whole frames. */
#define OPENAL_BUFSIZE_BASE 1024
#define OPENAL_BUFSIZE (al->bufsize)

#ifndef ALC_CONNECTED
#define ALC_CONNECTED 0x313
#endif

typedef struct al
{
   ALuint source;
   ALuint *buffers;
   ALuint *res_buf;
   ALCdevice *handle;
   ALCcontext *ctx;
#ifdef HAVE_THREADS
   /* Notified from the mixer thread's event callback; parked on in
    * al_wait_free() when events are present. The old generation
    * counter is gone: the eventcount's own epoch is that generation,
    * and its prepare/commit window is the read-then-wait-if-unchanged
    * protocol this file used to spell out with a mutex. No AL call is
    * ever made inside the window. */
   retro_eventcount_t park;
   /* What al_wait_free() parks on: park, or al_notify_park while Apple's
    * source notification is the wake */
   retro_eventcount_t *wait_park;
   /* Set by the callback on AL_EVENT_TYPE_DISCONNECTED_SOFT, read by
    * the waiter: release/acquire atomic, no lock. */
   retro_atomic_int_t disconnected_atomic;
#endif
   al_event_control_t  event_control;
   al_event_callback_t event_callback;
   /* Set while Apple's source notification is registered */
   al_source_remove_notification_t notify_remove;
   /* AL_EXT_STATIC_BUFFER, where the library has it: every buffer
    * plays its own slice of static_mem, allocated once at init, in
    * the order of buffers[], and write() copies into the slice - the
    * one copy alBufferData() makes - so AL keeps no storage of its
    * own. alBufferData() in OpenAL Soft allocates a buffer new
    * storage, zero-filled, copies the old over and frees it, each
    * time a write's size differs from the buffer's last, which the
    * short last chunk of every write that is not whole buffers sees.
    * NULL without the extension: alBufferData().
    *
    * Not lent to the frontend: OpenAL is fed a buffer at a time, and
    * the queueing and source calls per buffer cost a few hundred ns
    * against the tens the copy of one does - a lend measured no
    * cheaper. */
   al_buffer_data_static_t static_data;
   uint8_t *static_mem;
   size_t res_ptr;
   size_t lend_bytes;
   ALuint lend_buffer;
   ALsizei num_buffers;
   int rate;
   ALenum format;
   unsigned bufsize;     /* bytes per queued buffer, whole frames */
   unsigned frame_size;  /* bytes per frame at the opened format */
   uint32_t layout;      /* the frontend's mask the source plays */
   bool nonblock;
   bool is_paused;
   bool events;
   bool reports_loss;    /* ALC_EXT_disconnect */

   /* The device clock, where the implementation counts one.
    *
    * ALC_SOFT_device_clock is an OpenAL Soft extension - core OpenAL
    * has nothing of the kind, and Apple's implementation does not
    * carry it - so it is asked for at open and simply absent where it
    * is not offered. It reports the device's own clock in
    * nanoseconds, which paired against the frames this driver has
    * seen consumed is the rate the hardware is really running at.
    *
    * The frame count is quantised to a queued buffer, since that is
    * when a buffer is reported processed. That shifts the line and
    * leaves its slope alone, which is what the fit reads, so it costs
    * nothing here - the same reason ALSA can fit a delay-corrected
    * position.
    *
    * A fit over every sample, not two points: noise on a single
    * anchor divides by the window and reads as drift. Touched from
    * the frontend thread that calls frames_consumed(), and nowhere
    * else. Nothing acts on it. */
   al_get_integer64v_t clk_get;
   al_clock_int64_t    clk_anchor_ns;
   size_t       clk_anchor_frames;
   int          clk_have_anchor;
   double       clk_sx, clk_sy, clk_sxx, clk_sxy, clk_n;
   int          clk_ppm;
   int          clk_valid;
   /* Raised by the DISCONNECTED event: the device is not coming back,
    * so no wait for it has anything to wait for. */
   /* Frames the source has finished playing, for the sink rate
    * estimate; see al_frames_consumed(). */
   retro_atomic_size_t consumed;
   /* The frames in each buffer on the source, oldest first: a ring of
    * num_buffers counts, pushed as write() queues a buffer and popped
    * as al_unqueue_buffers() takes it back, which the source does in
    * the order they were queued. What a buffer played is what went
    * into it - the short last chunk of a write included - not a full
    * buffer's worth. The writer's thread alone touches it. */
   uint32_t *queued_frames;
   size_t    queued_head;
   size_t    queued_count;
   /* Times the source was found STOPPED with a write to make: it had
    * played its queue out and the device went quiet for want of
    * audio. INITIAL is the first write, which has not started it. */
   retro_atomic_size_t underruns;
} al_t;

#ifdef HAVE_THREADS
/* What Apple's source notification wakes. Its removal is not said to
 * wait for a call already on its way, so the call touches nothing the
 * driver frees: this lives as long as the process, made once. */
static retro_eventcount_t al_notify_park;
static bool               al_notify_park_live;

/* Apple's source notification, on OpenAL's own thread: only wakes
 * whoever is waiting for a buffer, as al_event_cb does */
static ALvoid al_source_notify_cb(ALuint sid, ALuint notification,
      ALvoid *user)
{
   (void)sid;
   (void)user;
   if (notification == AL_BUFFERS_PROCESSED)
      retro_eventcount_notify(&al_notify_park);
}
#endif

static void al_free(void *data)
{
   al_t *al = (al_t*)data;

   if (!al)
      return;

   /* What the device clock was doing against the rate the source
    * played at. Logged, never acted on, as with the other drivers. */
   if (al->clk_valid)
      RARCH_LOG("[OpenAL] Device clock, fitted from ALC_SOFT_device_clock:"
            " %+d ppm against %d Hz.\n", al->clk_ppm, al->rate);

   /* Before the source and context go: the mixer thread may call back
    * until the callback is cleared. */
   if (al->events && al->event_callback)
      al->event_callback(NULL, NULL);
#ifdef HAVE_THREADS
   if (al->notify_remove)
      al->notify_remove(al->source, AL_BUFFERS_PROCESSED,
            al_source_notify_cb, NULL);
#endif

   alSourceStop(al->source);
   alDeleteSources(1, &al->source);

   if (al->buffers)
      alDeleteBuffers(al->num_buffers, al->buffers);

   /* After the buffers that pointed into it */
   free(al->static_mem);
   free(al->buffers);
   free(al->res_buf);
   free(al->queued_frames);
   alcMakeContextCurrent(NULL);

   if (al->ctx)
      alcDestroyContext(al->ctx);
   if (al->handle)
      alcCloseDevice(al->handle);
#ifdef HAVE_THREADS
   retro_eventcount_free(&al->park);
#endif
   free(al);
}

#ifdef HAVE_THREADS
/* Runs on the mixer thread. Takes no AL call - the extension forbids
 * it here - and only wakes whoever is waiting for a buffer. */
static void AL_APIENTRY al_event_cb(ALenum event_type, ALuint object,
      ALuint param, ALsizei length, const ALchar *message, void *user)
{
   al_t *al = (al_t*)user;
   (void)object; (void)param; (void)length; (void)message;

   if (     event_type != AL_EVENT_TYPE_BUFFER_COMPLETED_SOFT
         && event_type != AL_EVENT_TYPE_DISCONNECTED_SOFT)
      return;

   if (event_type == AL_EVENT_TYPE_DISCONNECTED_SOFT)
      retro_atomic_store_release_int(&al->disconnected_atomic, 1);
   retro_eventcount_notify(&al->park);
}

/* Resolves and arms AL_SOFT_events on the current context. Leaves
 * al->events false, and the sleep-poll in use, on any library that
 * lacks it or refuses it. */
static void al_init_events(al_t *al)
{
   ALenum types[2];
   union { void *p; al_event_control_t  f; } ctl;
   union { void *p; al_event_callback_t f; } cb;

   if (!alIsExtensionPresent("AL_SOFT_events"))
      return;
   ctl.p = alGetProcAddress("alEventControlSOFT");
   cb.p  = alGetProcAddress("alEventCallbackSOFT");
   if (!ctl.p || !cb.p)
      return;
   retro_atomic_int_init(&al->disconnected_atomic, 0);
   if (!retro_eventcount_init(&al->park))
      return;

   al->event_control  = ctl.f;
   al->event_callback = cb.f;
   al->wait_park      = &al->park;
   types[0] = AL_EVENT_TYPE_BUFFER_COMPLETED_SOFT;
   types[1] = AL_EVENT_TYPE_DISCONNECTED_SOFT;
   alGetError();
   al->event_control(2, types, AL_TRUE);
   al->event_callback(al_event_cb, al);
   if (alGetError() != AL_NO_ERROR)
   {
      al->event_control  = NULL;
      al->event_callback = NULL;
      return;
   }
   al->events = true;
   RARCH_LOG("[OpenAL] Buffer completion events available; waiting on them rather than polling.\n");
}

/* Where AL_SOFT_events is not offered, Apple's source notification on
 * the source once it exists: the same wake, through the same park. */
static void al_init_source_notification(al_t *al)
{
   union { void *p; al_source_add_notification_t    f; } add;
   union { void *p; al_source_remove_notification_t f; } rem;

   if (al->events)
      return;
   add.p = alGetProcAddress("alSourceAddNotification");
   rem.p = alGetProcAddress("alSourceRemoveNotification");
   if (!add.p || !rem.p)
      return;
   retro_atomic_int_init(&al->disconnected_atomic, 0);
   if (!al_notify_park_live)
   {
      if (!retro_eventcount_init(&al_notify_park))
         return;
      al_notify_park_live = true;
   }
   if (add.f(al->source, AL_BUFFERS_PROCESSED, al_source_notify_cb, NULL)
         != AL_NO_ERROR)
      return;
   al->notify_remove = rem.f;
   al->wait_park     = &al_notify_park;
   al->events        = true;
   RARCH_LOG("[OpenAL] Source notifications available; waiting on them rather than polling.\n");
}
#endif

static void *al_list_new(void *u)
{
   const char *audio_out_device_list;
   struct audio_device_list *sl = audio_device_list_new();

   if (!sl)
      return NULL;


   if (alcIsExtensionPresent(NULL, "ALC_ENUMERATE_ALL_EXT"))
      audio_out_device_list = alcGetString(NULL, ALC_ALL_DEVICES_SPECIFIER);
   else
      audio_out_device_list = alcGetString(NULL, ALC_DEVICE_SPECIFIER);

   if (audio_out_device_list)
   {
      while (*audio_out_device_list)
      {
         audio_device_list_append(sl, audio_out_device_list, 0);
         audio_out_device_list += strlen(audio_out_device_list) + 1;
      }
   }

   return sl;
}


static void *al_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   size_t _latency;
   char *dev_id = NULL;
   al_t *al     = (al_t*)calloc(1, sizeof(al_t));
   if (!al)
      return NULL;

   retro_atomic_size_init(&al->consumed, 0);

   if (device)
   {
      struct audio_device_list *list = (struct audio_device_list*)al_list_new(NULL);

       /* Search for device name first */
      if (list && list->entries)
      {
         int32_t idx_found = -1;
         if (list->entries)
         {
            size_t i;
            for (i = 0; i < list->size; i++)
            {
               if (string_is_equal(device, list->entries[i].name))
               {
                  RARCH_DBG("[OpenAL] Found device #%d: \"%s\".\n", i, list->entries[i].name);
                  idx_found = (int32_t)i;
                  dev_id    = strdup(list->entries[i].name);
                  break;
               }
            }
            /* Index was not found yet based on name string,
             * just assume id is a one-character number index. */

            if (idx_found == -1 && isdigit(device[0]))
            {
               idx_found = (int32_t)strtoul(device, NULL, 0);
               RARCH_LOG("[OpenAL] Fallback, device index is a single number index instead: %d.\n", idx_found);

               if (idx_found != -1)
               {
                  if (idx_found < (int32_t)list->size)
                  {
                     RARCH_LOG("[OpenAL] Corresponding name: %s.\n", list->entries[idx_found].name);
                     dev_id    = strdup(list->entries[idx_found].name);
                  }
               }
            }
         }
      }

      audio_device_list_free(list);
   }

   al->handle = alcOpenDevice(dev_id);
   if (dev_id)
      free(dev_id);
   dev_id = NULL;
   if (!al->handle)
      goto error;
   al->reports_loss = alcIsExtensionPresent(al->handle, "ALC_EXT_disconnect");

   /* The device clock, where this implementation counts one. An
    * OpenAL Soft extension, so asked for rather than assumed: core
    * OpenAL has nothing of the kind and Apple's does not carry it. */
   if (alcIsExtensionPresent(al->handle, "ALC_SOFT_device_clock"))
   {
      /* Through a union, as al_init_events() resolves its own: an
       * object pointer cast to a function pointer is not legal C. */
      union { void *p; al_get_integer64v_t f; } clk;
      clk.p = alcGetProcAddress(al->handle, "alcGetInteger64vSOFT");
      if (clk.p)
         al->clk_get = clk.f;
   }
   RARCH_LOG("[OpenAL] Device clock: %s.\n",
         al->clk_get ? "reported by the implementation (ALC_SOFT_device_clock)"
                     : "not offered by this implementation");

   al->ctx = alcCreateContext(al->handle, NULL);
   if (!al->ctx)
      goto error;

   alcMakeContextCurrent(al->ctx);
#ifdef HAVE_THREADS
   al_init_events(al);
#endif

   al->rate  = rate;
   *new_rate = rate;

   /* The layout the frontend asked for. AL_EXT_MCFORMATS gives quad,
    * 5.1 and 7.1 formats in the WAV order (FL FR FC LFE BL BR SL SR),
    * the frontend's mask order with the rear pair at the back, so
    * those are what is reported; anything else, or a library without
    * the extension, is stereo. */
   {
      bool     have_float = alIsExtensionPresent("AL_EXT_FLOAT32");
      bool     have_mc    = alIsExtensionPresent("AL_EXT_MCFORMATS");
      uint32_t want       = audio_driver_requested_layout();
      unsigned channels   = audio_layout_channels(want);
      const char *name    = NULL;
      al->layout          = AUDIO_LAYOUT_STEREO;
      if (have_mc && channels == 8)
      {
         name       = have_float ? "AL_FORMAT_71CHN32" : "AL_FORMAT_71CHN16";
         al->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY
               | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT;
      }
      else if (have_mc && (channels == 6 || channels == 5 || channels == 7))
      {
         name       = have_float ? "AL_FORMAT_51CHN32" : "AL_FORMAT_51CHN16";
         al->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY
               | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT;
      }
      else if (have_mc && channels == 4)
      {
         name       = have_float ? "AL_FORMAT_QUAD32" : "AL_FORMAT_QUAD16";
         al->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT;
      }
      else if (channels > 2)
         RARCH_LOG("[OpenAL] Layout 0x%03x asked for %u channels; %s, opening stereo.\n",
               want, channels, have_mc ? "no format for that count" : "the library has no AL_EXT_MCFORMATS");
      al->format = 0;
      if (name)
      {
         al->format = alGetEnumValue(name);
         if (al->format == 0 || al->format == -1)
         {
            RARCH_WARN("[OpenAL] %s is not known to this library; opening stereo.\n", name);
            al->layout = AUDIO_LAYOUT_STEREO;
            al->format = 0;
         }
      }
      if (!al->format)
      {
         if (have_float)
            al->format = alGetEnumValue("AL_FORMAT_STEREO_FLOAT32");
         else
            al->format = AL_FORMAT_STEREO16;
      }
      if (have_float)
         RARCH_LOG("[OpenAL] Device supports float sample format\n");
      al->frame_size = audio_layout_channels(al->layout) * (have_float ? sizeof(float) : sizeof(int16_t));
      al->bufsize    = OPENAL_BUFSIZE_BASE;
      while (al->bufsize % al->frame_size)
         al->bufsize += OPENAL_BUFSIZE_BASE;
      if (al->layout != AUDIO_LAYOUT_STEREO)
         RARCH_LOG("[OpenAL] Opened %s: layout 0x%03x.\n", name, al->layout);
      _latency = latency * rate * al->frame_size;
   }

   al->num_buffers = (ALsizei)(_latency / (1000 * OPENAL_BUFSIZE));
   if (al->num_buffers < 2)
      al->num_buffers = 2;

   RARCH_LOG("[OpenAL] Using %u buffers of %u bytes (%s format).\n", (unsigned)al->num_buffers, OPENAL_BUFSIZE, (al->frame_size == audio_layout_channels(al->layout) * sizeof(int16_t)) ? "integer" : "float");

   al->buffers = (ALuint*)calloc(al->num_buffers, sizeof(ALuint));
   al->res_buf = (ALuint*)calloc(al->num_buffers, sizeof(ALuint));
   al->queued_frames = (uint32_t*)calloc(al->num_buffers, sizeof(uint32_t));
   if (!al->buffers || !al->res_buf || !al->queued_frames)
      goto error;

   alGenSources(1, &al->source);
   alSourcei(al->source, AL_LOOPING, AL_FALSE);
   alGenBuffers(al->num_buffers, al->buffers);
#ifdef HAVE_THREADS
   al_init_source_notification(al);
#endif

   memcpy(al->res_buf, al->buffers, al->num_buffers * sizeof(ALuint));

   al->res_ptr = al->num_buffers;

   /* Static buffers, where the library has them: their memory is
    * taken here, once. A library without them, or no memory, keeps
    * alBufferData(). */
   if (alIsExtensionPresent("AL_EXT_STATIC_BUFFER"))
   {
      union { void *p; al_buffer_data_static_t f; } sd;
      sd.p = alGetProcAddress("alBufferDataStatic");
      if (sd.p && (al->static_mem = (uint8_t*)malloc(
                  (size_t)al->num_buffers * OPENAL_BUFSIZE)))
         al->static_data = sd.f;
   }
   RARCH_LOG("[OpenAL] Buffers: %s.\n", al->static_data
         ? "static, played in place (AL_EXT_STATIC_BUFFER)"
         : "copied by the library");

   return al;

error:
   al_free(al);
   return NULL;
}

/* The device may have gone (a disconnected default device, a lost
 * context), in which case AL_BUFFERS_PROCESSED is never delivered.
 * Bound the wait in al_get_buffer() so a write against such a device
 * returns short rather than never. */
#define OPENAL_GET_BUFFER_WAIT_MS 200
/* Granularity of the event wait: an event ends it early, so this is
 * only how often a device that sends none is re-checked. */
#define OPENAL_WAIT_STEP_MS 50

static bool al_unqueue_buffers(al_t *al)
{
   ALint val = 0;
   ALsizei room;

   alGetError();
   alGetSourcei(al->source, AL_BUFFERS_PROCESSED, &val);

   /* On a failed query val is whatever it was, so it starts at zero
    * and the error is checked; and the count is capped to the slots
    * left in res_buf, which the processed count can never exceed on a
    * healthy source but which no query result is allowed to overrun. */
   if (alGetError() != AL_NO_ERROR || val <= 0)
      return false;
   room = al->num_buffers - (ALsizei)al->res_ptr;
   if (val > room)
      val = room;
   if (val <= 0)
      return false;

   alSourceUnqueueBuffers(al->source, val, &al->res_buf[al->res_ptr]);
   if (alGetError() != AL_NO_ERROR)
      return false;
   al->res_ptr += val;
   /* Buffers the source has finished with are frames the device has
    * played. Counted here, where they are collected, rather than from
    * a callback OpenAL does not offer - as many frames as each held. */
   {
      size_t frames = 0;
      while (val-- > 0 && al->queued_count)
      {
         frames          += al->queued_frames[al->queued_head];
         al->queued_head  = (al->queued_head + 1) % (size_t)al->num_buffers;
         al->queued_count--;
      }
      retro_atomic_fetch_add_size(&al->consumed, frames);
   }
   return true;
}

/* Until at least want buffers are free in res_buf, or until the bound.
 * With AL_SOFT_events or Apple's source notification, OpenAL's thread
 * wakes this the moment a buffer completes. A library with neither -
 * OpenAL Soft before 1.21, Creative's old drivers - offers nothing to
 * wake on: the one exception, it sleeps out what is left of the buffer
 * playing, the only way there. Returns false on the bound, on a
 * disconnected device, or at once in non-blocking mode. */
static bool al_wait_free(al_t *al, size_t want)
{
#ifdef HAVE_THREADS
   int waited_ms = 0;
#endif

   if (al->res_ptr >= want)
      return true;
   al_unqueue_buffers(al);
   if (al->res_ptr >= want)
      return true;
   if (al->nonblock)
      return false;

#ifdef HAVE_THREADS
   if (al->events)
   {
      for (;;)
      {
         /* The eventcount's prepare/commit window is the old
          * read-generation-then-wait-if-unchanged protocol without
          * the mutex: an event landing after prepare bumps the epoch
          * and the commit falls straight through instead of being
          * missed. The AL calls happen inside the window, which is
          * fine - the window is bookkeeping, not a lock, and rule 2
          * of the eventcount's contract only asks that it be
          * answered. */
         int key = retro_eventcount_prepare_wait(al->wait_park);

         al_unqueue_buffers(al);
         if (al->res_ptr >= want)
         {
            retro_eventcount_cancel_wait(al->wait_park);
            return true;
         }
         if (   retro_atomic_load_acquire_int(&al->disconnected_atomic)
             || waited_ms >= OPENAL_GET_BUFFER_WAIT_MS)
         {
            retro_eventcount_cancel_wait(al->wait_park);
            return false;
         }

         if (!retro_eventcount_commit_wait_timeout(al->wait_park, key,
                  (int64_t)OPENAL_WAIT_STEP_MS * 1000))
            waited_ms += OPENAL_WAIT_STEP_MS;
      }
   }
#endif

   /* No events to wait on. What frees a buffer is the source reaching
    * the end of the one it is playing, and how far it has to go is
    * known: the offset into that buffer against its length, at the
    * rate. Sleep exactly that long, then look - instead of looking
    * every millisecond. A device that processes nothing within the
    * bound has stopped, and the caller gets what it managed. */
   {
      ALint   buf_frames = (ALint)(OPENAL_BUFSIZE / al->frame_size);
      int64_t waited_us  = 0;

      while (al->res_ptr < want)
      {
         ALint   offset = 0;
         int64_t wait_us;

         if (waited_us >= (int64_t)OPENAL_GET_BUFFER_WAIT_MS * 1000)
            return false;

         alGetSourcei(al->source, AL_SAMPLE_OFFSET, &offset);
         if (offset < 0 || offset >= buf_frames)
            offset = 0;
         wait_us = ((int64_t)(buf_frames - offset) * 1000000)
            / (al->rate ? al->rate : 48000);
         if (wait_us < 1)
            wait_us = 1;
         if (waited_us + wait_us > (int64_t)OPENAL_GET_BUFFER_WAIT_MS * 1000)
            wait_us = (int64_t)OPENAL_GET_BUFFER_WAIT_MS * 1000 - waited_us;

         retro_sleep_us((unsigned)wait_us);
         waited_us += wait_us;
         al_unqueue_buffers(al);
      }
   }
   return true;
}

static bool al_get_buffer(al_t *al, ALuint *buffer)
{
   if (!al_wait_free(al, 1))
      return false;
   *buffer = al->res_buf[--al->res_ptr];
   return true;
}

/* A buffer's slice of static_mem: its place in buffers[], which holds
 * a latency's worth of names - a handful - so a scan */
static uint8_t *al_static_slice(al_t *al, ALuint buffer)
{
   ALsizei i;
   for (i = 0; i < al->num_buffers; i++)
      if (al->buffers[i] == buffer)
         return al->static_mem + (size_t)i * OPENAL_BUFSIZE;
   return NULL;
}

static void al_queue_buffer(al_t *al, ALuint buffer, size_t rc)
{
   alSourceQueueBuffers(al->source, 1, &buffer);
   if (al->queued_count < (size_t)al->num_buffers)
      al->queued_frames[(al->queued_head + al->queued_count++)
            % (size_t)al->num_buffers] = (uint32_t)(rc / al->frame_size);
}

static void al_kick(al_t *al)
{
   ALint val;
   alGetSourcei(al->source, AL_SOURCE_STATE, &val);
   if (val != AL_PLAYING)
   {
      if (val == AL_STOPPED)
         retro_atomic_fetch_add_size(&al->underruns, 1);
      alSourcePlay(al->source);
   }
}

static size_t al_write_begin(void *data, size_t len, void **region)
{
   al_t *al = (al_t*)data;
   size_t n = MIN(len, OPENAL_BUFSIZE);
   *region = NULL;
   n -= n % al->frame_size;
   if (!n || !al->static_data || al->lend_bytes || al->is_paused)
      return 0;
   if (!al->res_ptr)
      al_unqueue_buffers(al);
   if (!al->res_ptr)
      return 0;
   al->lend_buffer = al->res_buf[al->res_ptr - 1];
   *region = al_static_slice(al, al->lend_buffer);
   if (!*region)
      return 0;
   al->res_ptr--;
   al->lend_bytes = n;
   return n;
}

static ssize_t al_write_end(void *data, size_t len)
{
   al_t *al = (al_t*)data;
   ALuint buffer = al->lend_buffer;
   if (!al->lend_bytes)
      return 0;
   len = MIN(len, al->lend_bytes);
   len -= len % al->frame_size;
   al->lend_bytes = 0;
   if (!len)
      al->res_buf[al->res_ptr++] = buffer;
   else
   {
      al->static_data(buffer, al->format, al_static_slice(al, buffer),
            (ALsizei)len, al->rate);
      al_queue_buffer(al, buffer, len);
      al_kick(al);
   }
   return (ssize_t)len;
}

static ssize_t al_write(void *data, const void *s, size_t len)
{
   al_t           *al = (al_t*)data;
   const uint8_t *buf = (const uint8_t*)s;
   size_t        _len = 0;

   while (len)
   {
      ALuint buffer;
      size_t rc    = MIN(OPENAL_BUFSIZE, len);

      if (!al_get_buffer(al, &buffer))
         break;

      if (al->static_data)
      {
         /* One copy, into the buffer's own slice: the copy
          * alBufferData() would make, without its storage */
         uint8_t *slice = al_static_slice(al, buffer);
         memcpy(slice, buf, rc);
         al->static_data(buffer, al->format, slice, (ALsizei)rc, al->rate);
      }
      else
         alBufferData(buffer, al->format, buf, (ALsizei)rc, al->rate);
      al_queue_buffer(al, buffer, rc);

      _len           += rc;
      buf            += rc;
      len            -= rc;
   }

   /* Kick the source once, after everything is queued, rather than
    * once per OPENAL_BUFSIZE chunk.  Queueing onto a stopped source
    * does not start it, so the restart still happens before this call
    * returns; it just happens with the whole write already queued
    * instead of partway through it.  Skipped entirely when nothing was
    * queued, which is what the per-chunk form did too. */
   if (_len)
      al_kick(al);

   return _len;
}

static bool al_stop(void *data)
{
   al_t *al = (al_t*)data;
   if (al)
      al->is_paused = true;
   return true;
}

static bool al_alive(void *data)
{
   al_t *al = (al_t*)data;
   return al && !al->is_paused;
}

static void al_set_nonblock_state(void *data, bool state)
{
   al_t *al = (al_t*)data;
   if (al)
      al->nonblock = state;
}

static bool al_start(void *data, bool is_shutdown)
{
   al_t *al = (al_t*)data;
   if (al)
      al->is_paused = false;
   return true;
}

static size_t al_write_avail(void *data)
{
   al_t *al = (al_t*)data;
   al_unqueue_buffers(al);
   return al->res_ptr * OPENAL_BUFSIZE;
}

static size_t al_buffer_size(void *data)
{
   al_t *al = (al_t*)data;
   return (al->num_buffers) * OPENAL_BUFSIZE;
}

/* Sleep until at least len bytes fit, capped at half the buffers so
 * the wait always has an end within a healthy device's reach. Returns
 * the free space then, or 0 when none came within the bound - a pass
 * to skip, per the wait_writable() contract - so the threaded
 * pipeline can pace on the device instead of the inline path. */
static size_t al_wait_writable(void *data, size_t len)
{
   al_t *al    = (al_t*)data;
   size_t want = (len + OPENAL_BUFSIZE - 1) / OPENAL_BUFSIZE;
   size_t half = (size_t)al->num_buffers / 2;

   if (want < 1)
      want = 1;
   if (want > half)
      want = half;
   if (!al_wait_free(al, want))
      return 0;
   return al->res_ptr * OPENAL_BUFSIZE;
}

/* Frames the device has played since the source started.
 *
 * OpenAL has no callback per period, so this counts buffers as they
 * come back processed - the same quantity OpenSL gets from its
 * callback, collected on the frontend's thread instead. A buffer is
 * counted once, when it is first seen as processed, so the running
 * total stays right even though the moment of observation is the
 * frontend's rather than the device's: a late look moves when a frame
 * is counted, not how many there are.
 *
 * AL_SAMPLE_OFFSET would give the position inside the current buffer
 * too, but it is per-buffer rather than cumulative and would have to
 * be stitched to this count to be useful. The buffer quantum here is
 * 256 frames of int16 stereo, finer than the 480-frame periods the
 * estimator is already specified to tolerate, so the extra resolution
 * would buy nothing.
 */
/* The device clock against the rate the source plays at - see the
 * note on the fields. Sampled where the frontend reads the position,
 * so the two are taken together. */
static void al_clock_sample(al_t *al, size_t frames)
{
   al_clock_int64_t ns = 0;
   double x, y, d;

   if (!al->clk_get || !al->rate)
      return;

   al->clk_get(al->handle, ALC_DEVICE_CLOCK_SOFT, 1, &ns);
   if (ns <= 0)
      return;

   if (!al->clk_have_anchor)
   {
      al->clk_anchor_ns     = ns;
      al->clk_anchor_frames = frames;
      al->clk_have_anchor   = 1;
      al->clk_sx = al->clk_sy = al->clk_sxx = al->clk_sxy = al->clk_n = 0.0;
      return;
   }
   if (ns <= al->clk_anchor_ns || frames < al->clk_anchor_frames)
   {
      /* The clock went backwards, or the source was rewound. */
      al->clk_anchor_ns     = ns;
      al->clk_anchor_frames = frames;
      al->clk_sx = al->clk_sy = al->clk_sxx = al->clk_sxy = al->clk_n = 0.0;
      return;
   }

   x = (double)(ns - al->clk_anchor_ns) / 1000000000.0;
   y = (double)(frames - al->clk_anchor_frames);

   al->clk_sx  += x;
   al->clk_sy  += y;
   al->clk_sxx += x * x;
   al->clk_sxy += x * y;
   al->clk_n   += 1.0;

   d = al->clk_n * al->clk_sxx - al->clk_sx * al->clk_sx;
   if (x >= 1.0 && d > 0.0)
   {
      double slope = (al->clk_n * al->clk_sxy - al->clk_sx * al->clk_sy) / d;
      double ppm   = (slope / (double)al->rate - 1.0) * 1000000.0;
      if (ppm > -100000.0 && ppm < 100000.0)
      {
         al->clk_ppm   = (int)ppm;
         al->clk_valid = 1;
      }
   }
}

static size_t al_frames_consumed(void *data)
{
   al_t  *al = (al_t*)data;
   size_t n;
   if (!al)
      return 0;
   n = retro_atomic_load_acquire_size(&al->consumed);
   al_clock_sample(al, n);
   return n;
}

/* The device clock, for the statistics overlay. */
static bool al_device_clock_ppm(void *data, double *ppm)
{
   al_t *al = (al_t*)data;
   if (!al || !al->clk_valid)
      return false;
   *ppm = (double)al->clk_ppm;
   return true;
}

static bool al_use_float(void *data)
{
   al_t *al = (al_t*)data;
   return al->frame_size != audio_layout_channels(al->layout) * sizeof(int16_t);
}

static uint32_t al_layout(void *data)
{
   al_t *al = (al_t*)data;
   return al ? al->layout : AUDIO_LAYOUT_STEREO;
}

static void al_device_list_free(void *u, void *slp)
{
   struct audio_device_list *sl = (struct audio_device_list*)slp;

   if (sl)
      audio_device_list_free(sl);
}

static size_t al_underruns(void *data)
{
   al_t *al = (al_t*)data;
   return al ? retro_atomic_load_acquire_size(&al->underruns) : 0;
}

static bool al_lost(void *data)
{
   al_t *al         = (al_t*)data;
   ALCint connected = 1;
   if (al->reports_loss)
      alcGetIntegerv(al->handle, ALC_CONNECTED, 1, &connected);
   return !connected;
}

audio_driver_t audio_openal = {
   al_init,
   al_write,
   al_stop,
   al_start,
   al_alive,
   al_set_nonblock_state,
   al_free,
   al_use_float,
   "openal",
   al_list_new,
   al_device_list_free,
   al_write_avail,
   al_buffer_size,
   NULL, /* write_raw */
   al_wait_writable,
   al_frames_consumed,
   al_underruns,
   al_layout,
   NULL, /* frames_consumed_fallback */
   al_device_clock_ppm,
   NULL, /* thread_grant */
   al_write_begin,
   al_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   al_lost
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#include <limits.h>

#ifndef ALC_CAPTURE_DEVICE_SPECIFIER
#define ALC_CAPTURE_DEVICE_SPECIFIER 0x310
#endif
#ifndef ALC_CAPTURE_SAMPLES
#define ALC_CAPTURE_SAMPLES 0x312
#endif

/* Resolve capture separately from playback: some OpenAL installations
 * expose only output. No playback context is required for capture. */
typedef struct
{
   ALCdevice *(ALC_APIENTRY *open)(const ALCchar*, ALCuint, ALCenum, ALCsizei);
   ALCboolean (ALC_APIENTRY *close)(ALCdevice*);
   void (ALC_APIENTRY *start)(ALCdevice*);
   void (ALC_APIENTRY *stop)(ALCdevice*);
   void (ALC_APIENTRY *samples)(ALCdevice*, ALCvoid*, ALCsizei);
} al_capture_api_t;

typedef struct
{
   al_capture_api_t *api;
   ALCdevice *device;
   retro_atomic_ptr_t readable;
   unsigned rate;
   ALCsizei capacity;
   bool active;
   bool reports_loss; /* ALC_EXT_disconnect */
} al_capture_mic_t;

static void *al_mic_init(void)
{
   al_capture_api_t *api;
   /* An object pointer cast to a function pointer is not legal C. */
   union
   {
      void *p;
      ALCdevice *(ALC_APIENTRY *open)(const ALCchar*, ALCuint, ALCenum, ALCsizei);
      ALCboolean (ALC_APIENTRY *close)(ALCdevice*);
      void (ALC_APIENTRY *start)(ALCdevice*);
      void (ALC_APIENTRY *stop)(ALCdevice*);
      void (ALC_APIENTRY *samples)(ALCdevice*, ALCvoid*, ALCsizei);
   } sym;
   if (!alcIsExtensionPresent(NULL, "ALC_EXT_CAPTURE"))
      return NULL;
   api = (al_capture_api_t*)malloc(sizeof(*api));
   if (!api)
      return NULL;
   sym.p = alcGetProcAddress(NULL, "alcCaptureOpenDevice");
   api->open = sym.open;
   sym.p = alcGetProcAddress(NULL, "alcCaptureCloseDevice");
   api->close = sym.close;
   sym.p = alcGetProcAddress(NULL, "alcCaptureStart");
   api->start = sym.start;
   sym.p = alcGetProcAddress(NULL, "alcCaptureStop");
   api->stop = sym.stop;
   sym.p = alcGetProcAddress(NULL, "alcCaptureSamples");
   api->samples = sym.samples;
   if (api->open && api->close && api->start && api->stop && api->samples)
      return api;
   free(api);
   return NULL;
}

static struct audio_device_list *al_mic_devices(const void *driver_context)
{
   const char *names;
   struct audio_device_list *list;
   if (!alcIsExtensionPresent(NULL, "ALC_EXT_CAPTURE"))
      return NULL;
   list = audio_device_list_new();
   if (!list)
      return NULL;
   names = alcGetString(NULL, ALC_CAPTURE_DEVICE_SPECIFIER);
   while (names && *names)
   {
      if (!audio_device_list_append(list, names, 0))
      {
         audio_device_list_free(list);
         return NULL;
      }
      names += strlen(names) + 1;
   }
   return list;
}

static void al_mic_devices_free(const void *driver_context, struct audio_device_list *list)
{
   audio_device_list_free(list);
}

static void *al_mic_open(void *context, const char *name, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   al_capture_mic_t *mic;
   uint64_t frames = MAX((uint64_t)rate * latency / 1000, (uint64_t)2048);
   size_t name_len = name && *name ? strlen(name) : 0;
   if (name_len >= SIZE_MAX - sizeof(*mic) || !context || !rate || !new_rate || frames > INT_MAX)
      return NULL;
   mic = (al_capture_mic_t*)calloc(1, sizeof(*mic) + name_len + 1);
   if (!mic)
      return NULL;
   if (name_len)
      memcpy(mic + 1, name, name_len);
   retro_atomic_ptr_init(&mic->readable, mic);
   mic->capacity = (ALCsizei)frames;
   mic->api = (al_capture_api_t*)context;
   mic->device = mic->api->open(name && *name ? name : NULL, rate, AL_FORMAT_MONO16, (ALCsizei)frames);
   if (!mic->device)
   {
      free(mic);
      return NULL;
   }
   mic->reports_loss = alcIsExtensionPresent(mic->device, "ALC_EXT_disconnect");
   *new_rate = mic->rate = rate;
   return mic;
}

static void al_mic_close(void *context, void *handle)
{
   al_capture_mic_t *mic = (al_capture_mic_t*)handle;
   if (!mic)
      return;
   if (mic->device)
      mic->api->close(mic->device);
   free(mic);
}

static bool al_mic_alive(const void *context, const void *handle)
{
   al_capture_mic_t *mic = (al_capture_mic_t*)handle;
   ALCint connected      = 1;
   if (!mic || !mic->active)
      return false;
   if (mic->reports_loss)
      alcGetIntegerv(mic->device, ALC_CONNECTED, 1, &connected);
   return connected != 0;
}

static bool al_mic_start(void *context, void *handle)
{
   al_capture_mic_t *mic = (al_capture_mic_t*)handle;
   const char *name;
   if (!mic || mic->active)
      return mic != NULL;
   name = (const char*)(mic + 1);
   if (!mic->device)
      mic->device = mic->api->open(*name ? name : NULL, mic->rate,
            AL_FORMAT_MONO16, mic->capacity);
   if (!mic->device)
      return false;
   mic->api->start(mic->device);
   if (alcGetError(mic->device) != ALC_NO_ERROR)
      return false;
   retro_atomic_store_release_ptr(&mic->readable, mic->device);
   mic->active = true;
   return true;
}

static bool al_mic_stop(void *context, void *handle)
{
   al_capture_mic_t *mic = (al_capture_mic_t*)handle;
   if (!mic || !mic->active)
      return mic != NULL;
   /* Retire this take including its unread queue. The reader closes
    * its own device if it already borrowed it. */
   if (retro_atomic_exchange_ptr(&mic->readable, mic) == mic->device)
   {
      ALCint queued = 0;
      mic->api->stop(mic->device);
      alcGetIntegerv(mic->device, ALC_CAPTURE_SAMPLES, 1, &queued);
      if (alcGetError(mic->device) == ALC_NO_ERROR && !queued)
      {
         mic->active = false;
         return true;
      }
      mic->api->close(mic->device);
   }
   mic->device = NULL;
   mic->active = false;
   return true;
}

static int al_mic_read(void *context, void *handle, void *dst, size_t len)
{
   al_capture_mic_t *mic = (al_capture_mic_t*)handle;
   ALCdevice *device;
   ALCint frames = 0;
   int result = 0;
   if (!mic || !dst)
      return -1;
   device = (ALCdevice*)retro_atomic_load_acquire_ptr(&mic->readable);
   if (!device || (void*)device == mic ||
         !retro_atomic_cas_ptr(&mic->readable, device, NULL))
      return 0;
   alcGetIntegerv(device, ALC_CAPTURE_SAMPLES, 1, &frames);
   if (alcGetError(device) == ALC_NO_ERROR && frames > 0)
   {
      frames = MIN(frames, (int)(MIN(len, (size_t)INT_MAX) / sizeof(int16_t)));
      mic->api->samples(device, dst, frames);
      result = alcGetError(device) == ALC_NO_ERROR ? frames * (int)sizeof(int16_t) : -1;
   }
   if (!retro_atomic_cas_ptr(&mic->readable, NULL, device))
   {
      mic->api->close(device);
      return 0;
   }
   return result;
}

static void al_mic_drop(void *context, void *handle)
{
   int16_t scratch[1024];
   unsigned i;
   for (i = 0; i < 64; i++)
      if (al_mic_read(context, handle, scratch, sizeof(scratch)) <= 0)
         break;
}

microphone_driver_t microphone_openal = {
   al_mic_init, free, al_mic_read, "openal", al_mic_devices, al_mic_devices_free,
   al_mic_open, al_mic_close, al_mic_alive, al_mic_start, al_mic_stop, NULL, NULL, NULL, NULL, true,
   NULL, al_mic_drop
};
#endif
