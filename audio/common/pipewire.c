/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2024 Viachaslau Khalikin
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

#include <errno.h>

#include "pipewire.h"

#include <spa/utils/result.h>
#include <pipewire/pipewire.h>

#include <retro_assert.h>

#include "../../verbosity.h"


static void core_error_cb(void *data, uint32_t id, int seq, int res, const char *message)
{
   pipewire_core_t *pw = (pipewire_core_t*)data;

   RARCH_ERR("[PipeWire] Error id:%u seq:%d res:%d (%s): %s.\n",
             id, seq, res, spa_strerror(res), message);

   /* This runs on the loop thread, which cannot stop and join itself;
    * a stop issued here left the thread finished but never joined, and
    * the owner's later stop found nothing running and skipped the join.
    * Record the error and wake whoever is waiting on the loop instead;
    * the owner stops it at teardown. */
   pw->error = true;
   if (id == PW_ID_CORE && res == -EPIPE && pw->reinit_request)
      retro_atomic_store_release_int(pw->reinit_request, 1);
   pw_thread_loop_signal(pw->thread_loop, false);
}

static void core_done_cb(void *data, uint32_t id, int seq)
{
   pipewire_core_t *pw = (pipewire_core_t*)data;

   retro_assert(id == PW_ID_CORE);

   pw->last_seq = seq;

   if (pw->pending_seq == seq)
      pw_thread_loop_signal(pw->thread_loop, false);
}

static const struct pw_core_events core_events = {
      PW_VERSION_CORE_EVENTS,
      NULL,          /* info */
      core_done_cb,
      NULL,          /* ping */
      core_error_cb
};

bool pipewire_loop_wait_ms(struct pw_thread_loop *loop, unsigned ms)
{
   struct timespec abstime;
   pw_thread_loop_get_time(loop, &abstime, (int64_t)ms * 1000000);
   /* Zero on a signal; -ETIMEDOUT (or ETIMEDOUT, depending on the
    * library's sign convention) on the deadline. Anything nonzero is
    * "no signal came". */
   return pw_thread_loop_timed_wait_full(loop, &abstime) == 0;
}

struct pipewire_startup_timer
{
   struct pw_thread_loop *loop;
   bool expired;
};

static void startup_timer_cb(void *data, uint64_t expirations)
{
   struct pipewire_startup_timer *timer = (struct pipewire_startup_timer*)data;
   timer->expired = true;
   pw_thread_loop_signal(timer->loop, false);
}

/* Caller holds the thread-loop lock. A NULL stream waits for core sync. */
bool pipewire_wait_ready(pipewire_core_t *pw, struct pw_stream *stream)
{
   struct pipewire_startup_timer timer = { pw->thread_loop, false };
   struct pw_loop *loop = pw_thread_loop_get_loop(timer.loop);
   struct spa_source *source = NULL;
   struct timespec delay = { PIPEWIRE_SYNC_WAIT_MS / 1000,
         (PIPEWIRE_SYNC_WAIT_MS % 1000) * 1000000L };
   bool ready = false;
   while (!pw->error)
   {
      if (stream)
      {
         const char *err = NULL;
         enum pw_stream_state state = pw_stream_get_state(stream, &err);
         if (state == PW_STREAM_STATE_ERROR)
         {
            RARCH_ERR("[PipeWire] Stream failed to connect: %s.\n", err ? err : "?");
            break;
         }
         ready = state == PW_STREAM_STATE_PAUSED || state == PW_STREAM_STATE_STREAMING;
      }
      else
         ready = pw->pending_seq == pw->last_seq;
      if (ready)
         break;
      if (timer.expired)
      {
         RARCH_WARN("[PipeWire] Timed out waiting for %s after %u ms.\n",
               stream ? "stream connection" : "core sync", PIPEWIRE_SYNC_WAIT_MS);
         break;
      }
      if (!source)
      {
         source = pw_loop_add_timer(loop, startup_timer_cb, &timer);
         if (!source || pw_loop_update_timer(loop, source, &delay, NULL, false) < 0)
            break;
      }
      pw_thread_loop_wait(timer.loop);
   }
   if (source)
      pw_loop_destroy_source(loop, source);
   return ready;
}

bool pipewire_core_wait_resync(pipewire_core_t *pw)
{
   retro_assert(pw);
   pw->pending_seq = pw_core_sync(pw->core, PW_ID_CORE, pw->pending_seq);
   return pw->pending_seq >= 0 && pipewire_wait_ready(pw, NULL);
}

/* Upper bound on how long a stream may take to reach the requested
 * state. A graph that is running the stream gets there in
 * milliseconds; one that never will - no session manager, no sink to
 * link to - is what the bound is for. */
#define PIPEWIRE_SET_ACTIVE_WAIT_SEC 2

bool pipewire_stream_set_active(struct pw_thread_loop *loop, struct pw_stream *stream, bool active)
{
   enum pw_stream_state st;
   enum pw_stream_state want = active ? PW_STREAM_STATE_STREAMING
                                      : PW_STREAM_STATE_PAUSED;
   const char       *error   = NULL;
   int               laps;

   retro_assert(loop);
   retro_assert(stream);

   pw_thread_loop_lock(loop);
   pw_stream_set_active(stream, active);

   /* The state callback signals the loop on each transition. Wait only
    * while the stream is still on its way: one already in the target
    * state raises no further event, an error is final, and a stream
    * the graph never runs is given up on at the bound rather than
    * holding the calling thread. */
   for (laps = 0; laps < PIPEWIRE_SET_ACTIVE_WAIT_SEC * 1000
         / PIPEWIRE_LOOP_WAIT_STEP_MS; laps++)
   {
      st = pw_stream_get_state(stream, &error);
      if (st == want || st == PW_STREAM_STATE_ERROR)
         break;
      pipewire_loop_wait_ms(loop, PIPEWIRE_LOOP_WAIT_STEP_MS);
   }
   st = pw_stream_get_state(stream, &error);
   pw_thread_loop_unlock(loop);

   if (st != want)
      RARCH_WARN("[PipeWire] Stream did not reach %s within %d seconds (state: %s%s%s).\n",
            active ? "streaming" : "paused", PIPEWIRE_SET_ACTIVE_WAIT_SEC,
            pw_stream_state_as_string(st),
            error ? ": " : "", error ? error : "");

   return st == want;
}

bool pipewire_core_init(pipewire_core_t **pw, const char *loop_name, const struct pw_registry_events *events)
{
   retro_assert(!*pw);

   *pw = (pipewire_core_t*)calloc(1, sizeof(pipewire_core_t));
   if (!*pw)
      return false;

   (*pw)->devicelist = audio_device_list_new();
   if (!(*pw)->devicelist)
   {
      free(*pw);
      *pw = NULL;
      return false;
   }

   pw_init(NULL, NULL);

   (*pw)->thread_loop = pw_thread_loop_new(loop_name, NULL);
   if (!(*pw)->thread_loop)
      return false;

   (*pw)->ctx = pw_context_new(pw_thread_loop_get_loop((*pw)->thread_loop), NULL, 0);
   if (!(*pw)->ctx)
      return false;

   if (pw_thread_loop_start((*pw)->thread_loop) < 0)
      return false;

   pw_thread_loop_lock((*pw)->thread_loop);

   (*pw)->core = pw_context_connect((*pw)->ctx, NULL, 0);
   if (!(*pw)->core)
      goto unlock;

   if (pw_core_add_listener((*pw)->core,
                            &(*pw)->core_listener,
                            &core_events, *pw) < 0)
      goto unlock;

   if (events)
   {
      (*pw)->registry = pw_core_get_registry((*pw)->core, PW_VERSION_REGISTRY, 0);
      spa_zero((*pw)->registry_listener);
      pw_registry_add_listener((*pw)->registry, &(*pw)->registry_listener, events, *pw);
   }

   return true;

unlock:
   pw_thread_loop_unlock((*pw)->thread_loop);
   return false;
}

void pipewire_core_deinit(pipewire_core_t *pw)
{
   if (!pw)
   {
      pw_deinit();
      return;
   }

   if (pw->thread_loop)
      pw_thread_loop_stop(pw->thread_loop);

   if (pw->registry)
   {
      spa_hook_remove(&pw->registry_listener);
      pw_proxy_destroy((struct pw_proxy*)pw->registry);
   }

   if (pw->core)
   {
      spa_hook_remove(&pw->core_listener);
      pw_core_disconnect(pw->core);
   }

   if (pw->ctx)
      pw_context_destroy(pw->ctx);

   if (pw->thread_loop)
      pw_thread_loop_destroy(pw->thread_loop);

   if (pw->devicelist)
      audio_device_list_free(pw->devicelist);

   free(pw);
   pw_deinit();
}
