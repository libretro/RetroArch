/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2024 The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Found- ation, either version 3 of the License, or (at your option) any later
 * version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
 * A PARTICULAR PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with
 * RetroArch. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef _RETROARCH_PIPEWIRE
#define _RETROARCH_PIPEWIRE

#include <stdint.h>

#include <spa/param/audio/format-utils.h>
#include <spa/utils/ringbuffer.h>
#include <pipewire/pipewire.h>

#include <retro_atomic.h>

#include "../device_list.h"


#define PW_RARCH_APPNAME                   "RetroArch"

/* String literals are part of the PipeWire specification */
#define PW_RARCH_MEDIA_TYPE_AUDIO          "Audio"
#define PW_RARCH_MEDIA_TYPE_VIDEO          "Video"
#define PW_RARCH_MEDIA_TYPE_MIDI           "Midi"
#define PW_RARCH_MEDIA_CATEGORY_PLAYBACK   "Playback"
#define PW_RARCH_MEDIA_CATEGORY_RECORD     "Capture"
#define PW_RARCH_MEDIA_ROLE                "Game"

typedef struct pipewire_core
{
   struct pw_thread_loop *thread_loop;
   struct pw_context *ctx;

   struct pw_core *core;
   struct spa_hook core_listener;
   int last_seq, pending_seq;

   struct pw_registry *registry;
   struct spa_hook registry_listener;

   struct audio_device_list *devicelist;
   bool nonblock;
   /* Set from the core error callback, on the loop thread. The loop
    * is stopped by its owner at teardown, never from that thread -
    * stopping from inside it cannot join it and leaves it a zombie -
    * so this is how the error reaches the waits and the owner. */
   bool error;
   /* Raised when the daemon goes away; NULL where nobody reopens. */
   retro_atomic_int_t *reinit_request;
} pipewire_core_t;

bool pipewire_core_init(pipewire_core_t **pw, const char *loop_name, const struct pw_registry_events *events);

void pipewire_core_deinit(pipewire_core_t *pw);

/* Granularity of every bounded wait on the thread loop, and the
 * bounds themselves. A loop that is running answers in milliseconds;
 * the bounds are for one that is not. */
#define PIPEWIRE_LOOP_WAIT_STEP_MS 100
#define PIPEWIRE_SYNC_WAIT_MS      3000
#define PIPEWIRE_STREAM_WAIT_MS    1000

/* Sleep on the loop until it is signalled or ms have passed. Caller
 * holds the loop lock. Returns false on the deadline. */
bool pipewire_loop_wait_ms(struct pw_thread_loop *loop, unsigned ms);

/* Round-trips a sync to the daemon. Returns false when it did not
 * answer within PIPEWIRE_SYNC_WAIT_MS. */
bool pipewire_core_wait_resync(pipewire_core_t *pw);

bool pipewire_wait_ready(pipewire_core_t *pw, struct pw_stream *stream);

bool pipewire_stream_set_active(struct pw_thread_loop *loop, struct pw_stream *stream, bool active);

#endif  /* _RETROARCH_PIPEWIRE */
