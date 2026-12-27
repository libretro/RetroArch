/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <formats/rpyrowave_stream.h>
#if (!defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_DISPATCH)) \
      && defined(HAVE_THREADS) && RETRO_ATOMIC_LOCK_FREE && !defined(__WINRT__) && !defined(_XBOX) \
      && (defined(_WIN32) || defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
          || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__))
#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#else
#include <pthread.h>
#include <sys/socket.h>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#endif
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_PCM)
#include "record_pyrowave_pcm.h"
#endif
#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CLOCK)
#include "record_pyrowave_clock.h"
#endif
#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_AUDIO_CLOCK)
#include "record_pyrowave_audio_clock.h"
#endif
#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_SESSION)
#include "record_pyrowave_session.h"
#endif
#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CONNECTION)
#include "record_pyrowave_connection.h"
#endif
#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_DISPATCH)
#include "record_pyrowave_dispatch.h"
#endif

#define RECORD_PYROWAVE_AUDIO_SPANS 32

/* Every piece builds by default. The tests build the pieces they need:
 * define RECORD_PYROWAVE_CORE_ONLY and a RECORD_PYROWAVE_CORE_WITH_<piece>
 * per piece wanted, of PCM, CLOCK, AUDIO_CLOCK, SESSION, CONNECTION,
 * DISPATCH. */

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_PCM)
struct record_pyrowave_pcm
{
   uint64_t last_end;
   record_gpu_queue_t *queue;
   uint8_t *storage;
   size_t slot_bytes;
   unsigned maximum_frames;
   unsigned reserved;
};
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CLOCK)
typedef struct record_pyrowave_clock_span
{
   uint64_t device_first, source_first;
   uint32_t device_frames, source_frames, block_frames, block_offset;
} record_pyrowave_clock_span_t;

struct record_pyrowave_clock
{
   record_pyrowave_clock_span_t *spans;
   uint64_t generation, epoch, cursor, device_end, source_end, last_sample;
   unsigned capacity, head, count;
   bool initialized, polled, failed, committed, last_valid;
};
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_AUDIO_CLOCK)
typedef struct record_pyrowave_audio_span
{
   uint64_t first;
   uint32_t input, output, accepted;
} record_pyrowave_audio_span_t;

struct record_pyrowave_audio_clock
{
   record_pyrowave_clock_t *map;
   record_pyrowave_audio_span_t span[RECORD_PYROWAVE_AUDIO_SPANS];
   uint64_t generation, epoch, written, native_first, accepted_end, played;
   uint64_t source_first, source_end, mapped_end;
   uint32_t source_frames, input_used;
   unsigned head, count;
   bool initialized, begun, failed, accepted, polled;
};
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_SESSION)
struct record_pyrowave_session
{
   rpyrowave_stream_t *stream;
   record_pyrowave_video_t backend;
   record_pyrowave_pcm_t *pcm;
   record_pyrowave_session_status_t status;
   record_gpu_frame_t video;
   record_pyrowave_pcm_view_t audio;
   void *incoming[2];
   bool incoming_active[2];
   unsigned local_reason;
   bool sender, video_held, audio_held, video_offered, audio_offered;
   bool video_end, audio_end, end_sent, failed;
};
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CONNECTION)
struct record_pyrowave_connection
{
   rpyrowave_endpoint_t *endpoint;
   rpyrowave_socket_t *socket;
   record_pyrowave_session_t *session;
   rpyrowave_stream_io_t io;
   bool listen, stopped, failed;
};
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_DISPATCH)
#if defined(HAVE_THREADS) && RETRO_ATOMIC_LOCK_FREE && !defined(__WINRT__) && !defined(_XBOX)  && (defined(_WIN32) || defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__)  || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__))
struct record_pyrowave_dispatch
{
   record_pyrowave_connection_t *connection;
   record_pyrowave_video_t decision_video;
   record_pyrowave_pcm_t *decision_pcm;
   rpyrowave_stream_config_t config;
   uint64_t generation;
   struct sockaddr_storage bound_address;
   size_t bound_bytes;
   unsigned decision_reason;
   retro_atomic_int_t state, reason, cancel, finish, abandon, decision, configured, finished;
   bool sender, listen;
#if defined(_WIN32)
   HANDLE wake, thread;
   WSAEVENT network_event;
   SOCKET registered_socket;
#else
   int wake_read, wake_write;
#endif
};
#endif
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_PCM)

bool record_pyrowave_pcm_compatible(const record_pyrowave_pcm_t *p,
      unsigned channels, unsigned maximum_frames)
{
   return p && channels && channels <= 8 && p->maximum_frames == maximum_frames
      && p->slot_bytes == (size_t)maximum_frames * channels * 2;
}

record_pyrowave_pcm_t *record_pyrowave_pcm_new(unsigned channels,
      unsigned maximum_frames, unsigned slots)
{
   record_pyrowave_pcm_t *p;
   if (!channels || channels > 8 || !maximum_frames || maximum_frames > 4096
         || maximum_frames * channels * 2 > RPYROWAVE_STREAM_MAX_PAYLOAD
         || !slots || slots > RECORD_GPU_QUEUE_SLOTS) return NULL;
   p = (record_pyrowave_pcm_t*)calloc(1, sizeof(*p));
   if (!p) return NULL;
   p->slot_bytes = (size_t)maximum_frames * channels * 2;
   p->maximum_frames = maximum_frames;
   p->reserved = RECORD_GPU_QUEUE_SLOTS;
   p->storage = (uint8_t*)malloc(p->slot_bytes * slots);
   p->queue = record_gpu_queue_new(slots);
   if (!p->storage || !p->queue)
   {
      record_pyrowave_pcm_free(p);
      return NULL;
   }
   return p;
}

int record_pyrowave_pcm_acquire(record_pyrowave_pcm_t *p, void **data, size_t *capacity)
{
   int result;
   if (data) *data = NULL;
   if (capacity) *capacity = 0;
   if (!p || !data || !capacity) return RECORD_GPU_QUEUE_ERROR;
   result = record_gpu_queue_acquire(p->queue, &p->reserved);
   if (result != RECORD_GPU_QUEUE_OK) return result;
   *data = p->storage + p->reserved * p->slot_bytes;
   *capacity = p->slot_bytes;
   return RECORD_GPU_QUEUE_OK;
}

bool record_pyrowave_pcm_submit(record_pyrowave_pcm_t *p,
      uint64_t first_sample, size_t frames)
{
   record_gpu_frame_t descriptor;
   if (!p || p->reserved == RECORD_GPU_QUEUE_SLOTS || !frames || frames > p->maximum_frames
         || first_sample < p->last_end || first_sample > (uint64_t)-1 - frames) return false;
   memset(&descriptor, 0, sizeof(descriptor));
   descriptor.timestamp = first_sample;
   descriptor.duration = frames;
   descriptor.slot = p->reserved;
   if (!record_gpu_queue_submit(p->queue, &descriptor)) return false;
   p->last_end = first_sample + frames;
   p->reserved = RECORD_GPU_QUEUE_SLOTS;
   return true;
}

bool record_pyrowave_pcm_cancel(record_pyrowave_pcm_t *p)
{
   if (!p || !record_gpu_queue_cancel(p->queue)) return false;
   p->reserved = RECORD_GPU_QUEUE_SLOTS;
   return true;
}

bool record_pyrowave_pcm_finish(record_pyrowave_pcm_t *p)
{
   return p && record_gpu_queue_finish(p->queue);
}

int record_pyrowave_pcm_take(record_pyrowave_pcm_t *p, record_pyrowave_pcm_view_t *view)
{
   record_gpu_frame_t descriptor;
   int result;
   if (view) memset(view, 0, sizeof(*view));
   if (!p || !view) return RECORD_GPU_QUEUE_ERROR;
   result = record_gpu_queue_take(p->queue, &descriptor);
   if (result != RECORD_GPU_QUEUE_OK) return result;
   view->first_sample = descriptor.timestamp;
   view->frames = (size_t)descriptor.duration;
   view->slot = descriptor.slot;
   view->data = p->storage + descriptor.slot * p->slot_bytes;
   return RECORD_GPU_QUEUE_OK;
}

bool record_pyrowave_pcm_release(record_pyrowave_pcm_t *p, unsigned slot)
{
   return p && record_gpu_queue_release(p->queue, slot);
}

bool record_pyrowave_pcm_free(record_pyrowave_pcm_t *p)
{
   if (!p) return true;
   if (!record_gpu_queue_free(p->queue)) return false;
   free(p->storage);
   free(p);
   return true;
}
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CLOCK)

record_pyrowave_clock_t *record_pyrowave_clock_new(unsigned capacity)
{
   record_pyrowave_clock_t *c;
   if (!capacity || capacity > 256) return NULL;
   c = (record_pyrowave_clock_t*)calloc(1, sizeof(*c));
   if (!c) return NULL;
   c->spans = (record_pyrowave_clock_span_t*)calloc(capacity, sizeof(*c->spans));
   if (!c->spans)
   {
      free(c);
      return NULL;
   }
   c->capacity = capacity;
   return c;
}

bool record_pyrowave_clock_reset(record_pyrowave_clock_t *c, uint64_t generation, uint64_t epoch)
{
   if (!c || !generation || !epoch || (c->initialized && c->generation == generation && epoch <= c->epoch)) return false;
   c->generation = generation; c->epoch = epoch;
   c->head = c->count = 0; c->cursor = c->device_end = c->source_end = 0;
   c->initialized = true; c->polled = c->failed = c->committed = c->last_valid = false;
   return true;
}

bool record_pyrowave_clock_room(const record_pyrowave_clock_t *c)
{
   return c && c->initialized && !c->failed && c->count < c->capacity;
}

unsigned record_pyrowave_clock_available(const record_pyrowave_clock_t *c)
{
   return c && c->initialized && !c->failed ? c->capacity - c->count : 0;
}

bool record_pyrowave_clock_commit(record_pyrowave_clock_t *c,
      uint64_t device_first, uint32_t device_frames, uint64_t source_first, uint32_t source_frames,
      uint32_t block_frames, uint32_t block_offset)
{
   record_pyrowave_clock_span_t *span;
   uint64_t first_sample, end_sample;
   if (!record_pyrowave_clock_room(c) || !device_frames || !source_frames || !block_frames
         || block_offset > block_frames || device_frames > block_frames - block_offset
         || device_first > (uint64_t)-1 - device_frames || source_first > (uint64_t)-1 - source_frames
         || (c->committed && device_first < c->device_end)) return false;
   first_sample = source_first + (uint64_t)block_offset * source_frames / block_frames;
   end_sample = source_first + ((uint64_t)block_offset + device_frames) * source_frames / block_frames;
   if (c->committed && first_sample < c->source_end) return false;
   span = &c->spans[(c->head + c->count) % c->capacity];
   span->device_first = device_first; span->device_frames = device_frames;
   span->source_first = source_first; span->source_frames = source_frames;
   span->block_frames = block_frames; span->block_offset = block_offset;
   c->device_end = device_first + device_frames; c->source_end = end_sample;
   c->count++; c->committed = true;
   return true;
}

bool record_pyrowave_clock_poll(record_pyrowave_clock_t *c, uint64_t device_frame,
      record_pyrowave_clock_position_t *position)
{
   unsigned i, count;
   if (!position) return false;
   memset(position, 0, sizeof(*position));
   if (!c || !c->initialized) return false;
   position->generation = c->generation; position->epoch = c->epoch;
   if (c->polled && device_frame < c->cursor) c->failed = true;
   if (c->failed) return false;
   if (c->polled && device_frame == c->cursor && c->last_valid)
   {
      position->source_sample = c->last_sample; position->valid = true;
   }
   c->cursor = device_frame; c->polled = true; count = c->count;
   for (i = 0; i < count; i++)
   {
      record_pyrowave_clock_span_t *span = &c->spans[c->head];
      uint64_t end = span->device_first + span->device_frames;
      if (device_frame < span->device_first) break;
      if (device_frame <= end)
      {
         position->source_sample = span->source_first
            + (span->block_offset + device_frame - span->device_first) * span->source_frames / span->block_frames;
         position->valid = true;
      }
      if (device_frame < end) break;
      c->head = (c->head + 1) % c->capacity; c->count--;
      if (device_frame == end && (!c->count || c->spans[c->head].device_first != end)) break;
   }
   c->last_valid = position->valid; c->last_sample = position->source_sample;
   return position->valid;
}

bool record_pyrowave_clock_drained(const record_pyrowave_clock_t *c,
      uint64_t source_end)
{
   return c && c->initialized && c->committed && c->polled && !c->failed
      && c->source_end == source_end && c->cursor >= c->device_end;
}

void record_pyrowave_clock_free(record_pyrowave_clock_t *c)
{
   if (!c) return;
   free(c->spans); free(c);
}
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_AUDIO_CLOCK)

record_pyrowave_audio_clock_t *record_pyrowave_audio_clock_new(uint64_t generation)
{
   record_pyrowave_audio_clock_t *c;
   if (!generation) return NULL;
   c = (record_pyrowave_audio_clock_t*)calloc(1, sizeof(*c));
   if (!c) return NULL;
   c->map = record_pyrowave_clock_new(256);
   if (!c->map) { free(c); return NULL; }
   c->generation = generation;
   return c;
}

bool record_pyrowave_audio_clock_observe(record_pyrowave_audio_clock_t *c,
      const audio_presentation_position_t *device, record_pyrowave_clock_position_t *source)
{
   if (!source) return false;
   memset(source, 0, sizeof(*source));
   if (!c || !device || c->failed) return false;
   source->generation = c->generation;
   source->epoch = device->epoch;
   if (device->failed || !device->epoch || device->played > device->written
         || (c->initialized && (c->epoch != device->epoch || device->written < c->written))
         || (c->accepted && device->written < c->accepted_end))
   { c->failed = true; return false; }
   if (!c->initialized)
   {
      if (!record_pyrowave_clock_reset(c->map, c->generation, device->epoch))
      { c->failed = true; return false; }
      c->epoch = device->epoch; c->initialized = true;
      c->native_first = device->written;
   }
   c->written = device->written;
   if (device->valid || device->drained)
   {
      if (c->polled && device->played < c->played)
      { c->failed = true; return false; }
      c->played = device->played; c->polled = true;
      record_pyrowave_clock_poll(c->map, device->played, source);
      if (!device->valid) source->valid = false;
   }
   return !c->failed;
}

bool record_pyrowave_audio_clock_begin(record_pyrowave_audio_clock_t *c,
      uint64_t first, uint32_t frames)
{
   if (!c || c->failed || !c->initialized || c->count || !frames
         || first > (uint64_t)-1 - frames || (c->begun && first < c->source_end)
         || (c->begun && c->input_used != c->source_frames)
         || record_pyrowave_clock_available(c->map) < RECORD_PYROWAVE_AUDIO_SPANS) return false;
   c->source_first = first; c->source_frames = frames;
   c->input_used = 0; c->source_end = first + frames; c->begun = true;
   return true;
}

bool record_pyrowave_audio_clock_produced(record_pyrowave_audio_clock_t *c,
      uint32_t offset, uint32_t input, uint32_t output)
{
   record_pyrowave_audio_span_t *span;
   if (!c || c->failed || !c->begun || !input || offset != c->input_used
         || input > c->source_frames - c->input_used
         || (output && (c->count == RECORD_PYROWAVE_AUDIO_SPANS
            || record_pyrowave_clock_available(c->map) <= c->count))) return false;
   if (output)
   {
      span = &c->span[(c->head + c->count) % RECORD_PYROWAVE_AUDIO_SPANS];
      span->first = c->source_first + offset; span->input = input;
      span->output = output; span->accepted = 0; c->count++;
   }
   c->input_used += input;
   return true;
}

bool record_pyrowave_audio_clock_writable(const record_pyrowave_audio_clock_t *c)
{
   return c && !c->failed && c->count
      && record_pyrowave_clock_available(c->map) >= c->count;
}

bool record_pyrowave_audio_clock_accepted(record_pyrowave_audio_clock_t *c,
      uint64_t first, uint32_t frames)
{
   uint32_t remaining = frames;
   uint64_t available = 0;
   unsigned i;
   if (!record_pyrowave_audio_clock_writable(c) || !frames
         || first > (uint64_t)-1 - frames || first < c->native_first
         || (c->accepted && first < c->accepted_end)) return false;
   for (i = 0; i < c->count; i++)
   {
      record_pyrowave_audio_span_t *span = &c->span[(c->head + i) % RECORD_PYROWAVE_AUDIO_SPANS];
      available += span->output - span->accepted;
   }
   if (frames > available) return false;
   while (remaining)
   {
      record_pyrowave_audio_span_t *span = &c->span[c->head];
      uint32_t take = span->output - span->accepted;
      if (take > remaining) take = remaining;
      if (!record_pyrowave_clock_commit(c->map, first, take,
               span->first, span->input, span->output, span->accepted))
      { c->failed = true; return false; }
      span->accepted += take; remaining -= take; first += take;
      c->mapped_end = span->first + (uint64_t)span->accepted * span->input / span->output;
      if (span->accepted == span->output)
      { c->head = (c->head + 1) % RECORD_PYROWAVE_AUDIO_SPANS; c->count--; }
   }
   c->accepted_end = first; c->accepted = true;
   return true;
}

bool record_pyrowave_audio_clock_pending(const record_pyrowave_audio_clock_t *c)
{ return c && c->count != 0; }
bool record_pyrowave_audio_clock_has_output(const record_pyrowave_audio_clock_t *c)
{ return c && (c->accepted || c->count); }
uint64_t record_pyrowave_audio_clock_end_sample(const record_pyrowave_audio_clock_t *c)
{ return c ? c->mapped_end : 0; }
bool record_pyrowave_audio_clock_drained(const record_pyrowave_audio_clock_t *c)
{
   return c && !c->failed && c->accepted && !c->count && c->input_used == c->source_frames
      && record_pyrowave_clock_drained(c->map, c->mapped_end);
}
bool record_pyrowave_audio_clock_failed(const record_pyrowave_audio_clock_t *c)
{ return !c || c->failed; }
void record_pyrowave_audio_clock_fail(record_pyrowave_audio_clock_t *c)
{ if (c) c->failed = true; }
void record_pyrowave_audio_clock_free(record_pyrowave_audio_clock_t *c)
{
   if (!c) return;
   record_pyrowave_clock_free(c->map); free(c);
}
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_SESSION)

static void record_pyrowave_session_fail(record_pyrowave_session_t *s, unsigned reason)
{
   if (!s->failed) s->local_reason = reason;
   s->failed = true;
}

static bool record_pyrowave_session_video_valid(const record_pyrowave_video_t *v, bool sender)
{
   return v && v->user && (sender ? v->take && v->packet && v->release
         : v->acquire && v->submit && v->cancel && v->finish);
}

static bool record_pyrowave_session_pcm_valid(const rpyrowave_stream_config_t *cfg, record_pyrowave_pcm_t *pcm)
{
   return cfg->audio_rate ? record_pyrowave_pcm_compatible(pcm, cfg->audio_channels, cfg->maximum_audio_frames) : !pcm;
}

static int record_pyrowave_session_acquire(void *user, const rpyrowave_stream_record_t *r, void **data, size_t *capacity)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   unsigned index = r->kind == RPYROWAVE_STREAM_VIDEO ? 0 : 1;
   int result;
   if (s->incoming_active[index] || s->failed) return -1;
   result = !index ? s->backend.acquire(s->backend.user, data, capacity)
      : record_pyrowave_pcm_acquire(s->pcm, data, capacity);
   if (result == RECORD_GPU_QUEUE_BUSY) return 0;
   if (result != RECORD_GPU_QUEUE_OK) return -1;
   s->incoming[index] = *data; s->incoming_active[index] = true;
   if (!*data || *capacity < r->bytes)
   {
      bool cancelled = !index ? s->backend.cancel(s->backend.user) : record_pyrowave_pcm_cancel(s->pcm);
      if (cancelled)
      {
         s->incoming[index] = NULL; s->incoming_active[index] = false;
      }
      else record_pyrowave_session_fail(s, index ? RECORD_PYROWAVE_PCM_ERROR : RECORD_PYROWAVE_VIDEO_ERROR);
      return -1;
   }
   return 1;
}

static int record_pyrowave_session_commit(void *user, const rpyrowave_stream_record_t *r, void *data)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   unsigned index = r->kind == RPYROWAVE_STREAM_VIDEO ? 0 : 1;
   bool result;
   if (!s->incoming_active[index] || data != s->incoming[index] || !data) return 0;
   result = !index ? s->backend.submit(s->backend.user, r->bytes, r->timestamp, r->duration) == RECORD_GPU_QUEUE_OK
      : record_pyrowave_pcm_submit(s->pcm, r->serial, r->bytes / (s->status.config.audio_channels * 2));
   if (!result) return 0;
   s->incoming[index] = NULL; s->incoming_active[index] = false;
   if (!index) s->status.video_received++;
   else s->status.audio_received++;
   return 1;
}

static void record_pyrowave_session_cancel(void *user, const rpyrowave_stream_record_t *r, void *data)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   unsigned index = r->kind == RPYROWAVE_STREAM_VIDEO ? 0 : 1;
   bool result;
   (void)data;
   if (!s->incoming_active[index]) return;
   result = !index ? s->backend.cancel(s->backend.user) : record_pyrowave_pcm_cancel(s->pcm);
   if (result)
   {
      s->incoming[index] = NULL; s->incoming_active[index] = false;
   }
   else record_pyrowave_session_fail(s, index ? RECORD_PYROWAVE_PCM_ERROR : RECORD_PYROWAVE_VIDEO_ERROR);
}

static void record_pyrowave_session_dropped(void *user, const rpyrowave_stream_record_t *r)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   if (r->kind == RPYROWAVE_STREAM_VIDEO) s->status.video_dropped++;
   else s->status.audio_dropped++;
}

static void record_pyrowave_session_sent(void *user, const rpyrowave_stream_record_t *r,
      const void *data, void *token, int sent)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   bool result;
   (void)data;
   if (r->kind == RPYROWAVE_STREAM_VIDEO && token == &s->video && s->video_offered)
   {
      s->video_offered = false;
      result = s->backend.release(s->backend.user, s->video.slot);
      if (result) s->video_held = false;
      else record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
      if (sent) s->status.video_sent++;
   }
   else if (r->kind == RPYROWAVE_STREAM_AUDIO && token == &s->audio && s->audio_offered)
   {
      s->audio_offered = false;
      result = record_pyrowave_pcm_release(s->pcm, s->audio.slot);
      if (result) s->audio_held = false;
      else record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
      if (sent) s->status.audio_sent++;
   }
   else record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
}

static void record_pyrowave_session_event(void *user, unsigned event,
      const rpyrowave_stream_config_t *cfg, uint64_t generation, unsigned reason)
{
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)user;
   if (event == RPYROWAVE_STREAM_CONFIGURE)
   {
      s->status.config = *cfg; s->status.generation = generation;
      s->status.state = RECORD_PYROWAVE_CONFIGURING;
   }
   else if (event == RPYROWAVE_STREAM_STARTED) s->status.state = RECORD_PYROWAVE_ACTIVE;
   else
   {
      if (event == RPYROWAVE_STREAM_ENDED) s->status.state = RECORD_PYROWAVE_ENDED;
      else if (event == RPYROWAVE_STREAM_CANCELLED) s->status.state = RECORD_PYROWAVE_CANCELLED;
      else if (event == RPYROWAVE_STREAM_REJECTED) s->status.state = RECORD_PYROWAVE_REJECTED;
      else s->status.state = RECORD_PYROWAVE_FAILED;
      s->status.reason = reason;
      if (!s->sender && s->backend.user)
      {
         if (!s->backend.finish(s->backend.user)) record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
         if (s->pcm && !record_pyrowave_pcm_finish(s->pcm)) record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
      }
   }
}

static record_pyrowave_session_t *record_pyrowave_session_new(const rpyrowave_stream_io_t *io,
      const rpyrowave_stream_config_t *cfg, uint64_t generation)
{
   rpyrowave_stream_callbacks_t callbacks;
   record_pyrowave_session_t *s = (record_pyrowave_session_t*)calloc(1, sizeof(*s));
   if (!s) return NULL;
   memset(&callbacks, 0, sizeof(callbacks)); callbacks.user = s;
   callbacks.acquire = record_pyrowave_session_acquire; callbacks.commit = record_pyrowave_session_commit;
   callbacks.cancel = record_pyrowave_session_cancel; callbacks.dropped = record_pyrowave_session_dropped;
   callbacks.sent = record_pyrowave_session_sent; callbacks.event = record_pyrowave_session_event;
   s->sender = cfg != NULL;
   s->stream = cfg ? rpyrowave_stream_sender_new(cfg, generation, io, &callbacks)
      : rpyrowave_stream_receiver_new(io, &callbacks);
   if (!s->stream)
   {
      free(s);
      return NULL;
   }
   if (cfg) s->status.config = *cfg;
   s->status.generation = generation;
   s->audio_end = cfg && !cfg->audio_rate;
   return s;
}

record_pyrowave_session_t *record_pyrowave_session_sender_new(
      const rpyrowave_stream_config_t *cfg, uint64_t generation, const rpyrowave_stream_io_t *io,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   record_pyrowave_session_t *s;
   if (!cfg || rpyrowave_stream_config_valid(cfg) || !record_pyrowave_session_video_valid(video, true)
         || !record_pyrowave_session_pcm_valid(cfg, pcm)) return NULL;
   s = record_pyrowave_session_new(io, cfg, generation);
   if (s)
   {
      s->backend = *video; s->pcm = pcm;
   }
   return s;
}

record_pyrowave_session_t *record_pyrowave_session_receiver_new(const rpyrowave_stream_io_t *io)
{
   return record_pyrowave_session_new(io, NULL, 0);
}

bool record_pyrowave_session_accept(record_pyrowave_session_t *s,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   if (!s || s->sender || s->status.state != RECORD_PYROWAVE_CONFIGURING
         || !record_pyrowave_session_video_valid(video, false) || !record_pyrowave_session_pcm_valid(&s->status.config, pcm)) return false;
   s->backend = *video; s->pcm = pcm;
   if (rpyrowave_stream_accept(s->stream, 0) != RPYROWAVE_STREAM_PROGRESS)
   {
      memset(&s->backend, 0, sizeof(s->backend)); s->pcm = NULL;
      return false;
   }
   s->status.state = RECORD_PYROWAVE_NEGOTIATING;
   return true;
}

bool record_pyrowave_session_reject(record_pyrowave_session_t *s, unsigned reason)
{
   if (!s || s->sender || s->status.state != RECORD_PYROWAVE_CONFIGURING || !reason
         || rpyrowave_stream_accept(s->stream, reason) != RPYROWAVE_STREAM_PROGRESS) return false;
   s->status.state = RECORD_PYROWAVE_NEGOTIATING;
   return true;
}

void record_pyrowave_session_status(const record_pyrowave_session_t *s, record_pyrowave_session_status_t *status)
{
   if (!status) return;
   if (s) *status = s->status;
   else memset(status, 0, sizeof(*status));
}

static void record_pyrowave_session_retire(record_pyrowave_session_t *s)
{
   if (s->video_held && !s->video_offered)
   {
      record_pyrowave_packet_t packet;
      if (s->backend.packet(s->backend.user, s->video.slot, &packet) != RECORD_GPU_QUEUE_BUSY)
      {
         if (s->backend.release(s->backend.user, s->video.slot)) s->video_held = false;
         else record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
      }
   }
   if (s->audio_held && !s->audio_offered)
   {
      if (record_pyrowave_pcm_release(s->pcm, s->audio.slot)) s->audio_held = false;
      else record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
   }
}

static void record_pyrowave_session_audio(record_pyrowave_session_t *s)
{
   rpyrowave_stream_record_t record;
   uint64_t end;
   int result;
   if (s->audio_offered || s->audio_end || s->failed) return;
   if (!s->audio_held)
   {
      result = record_pyrowave_pcm_take(s->pcm, &s->audio);
      if (result == RECORD_GPU_QUEUE_END) s->audio_end = true;
      else if (result == RECORD_GPU_QUEUE_ERROR) record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
      if (result != RECORD_GPU_QUEUE_OK) return;
      s->audio_held = true;
   }
   memset(&record, 0, sizeof(record));
   record.kind = RPYROWAVE_STREAM_AUDIO; record.generation = s->status.generation;
   record.serial = s->audio.first_sample;
   if (s->audio.frames > s->status.config.maximum_audio_frames
         || record.serial > (uint64_t)-1 - s->audio.frames
         || rpyrowave_stream_time(record.serial, s->status.config.audio_rate, 1, &record.timestamp)
         || rpyrowave_stream_time(record.serial + s->audio.frames, s->status.config.audio_rate, 1, &end))
   {
      record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
      return;
   }
   record.duration = end - record.timestamp;
   record.bytes = (uint32_t)(s->audio.frames * s->status.config.audio_channels * 2);
   result = rpyrowave_stream_offer(s->stream, &record, s->audio.data, &s->audio);
   if (result == RPYROWAVE_STREAM_PROGRESS) s->audio_offered = true;
   else if (result != RPYROWAVE_STREAM_BUSY) record_pyrowave_session_fail(s, RECORD_PYROWAVE_PCM_ERROR);
}

static void record_pyrowave_session_video(record_pyrowave_session_t *s)
{
   record_pyrowave_packet_t packet;
   rpyrowave_stream_record_t record;
   int result;
   if (s->video_offered || s->video_end || s->failed) return;
   if (!s->video_held)
   {
      result = s->backend.take(s->backend.user, &s->video);
      if (result == RECORD_GPU_QUEUE_END) s->video_end = true;
      else if (result == RECORD_GPU_QUEUE_ERROR) record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
      if (result != RECORD_GPU_QUEUE_OK) return;
      s->video_held = true;
   }
   result = s->backend.packet(s->backend.user, s->video.slot, &packet);
   if (result == RECORD_GPU_QUEUE_BUSY) return;
   if (result != RECORD_GPU_QUEUE_OK)
   {
      if (s->backend.release(s->backend.user, s->video.slot))
      {
         s->video_held = false; s->status.video_dropped++;
      }
      else record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
      return;
   }
   memset(&record, 0, sizeof(record));
   record.generation = s->status.generation; record.serial = s->video.ready_value;
   record.timestamp = s->video.timestamp; record.duration = s->video.duration;
   record.kind = RPYROWAVE_STREAM_VIDEO;
   if (!packet.data || packet.bytes > s->status.config.maximum_frame_bytes)
   {
      record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
      return;
   }
   record.bytes = (uint32_t)packet.bytes;
   result = rpyrowave_stream_offer(s->stream, &record, packet.data, &s->video);
   if (result == RPYROWAVE_STREAM_PROGRESS) s->video_offered = true;
   else if (result != RPYROWAVE_STREAM_BUSY) record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
}

static void record_pyrowave_session_offer_pending(record_pyrowave_session_t *s)
{
   if (s->sender && (s->status.state == RECORD_PYROWAVE_ACTIVE || s->status.state == RECORD_PYROWAVE_DRAINING))
   {
      record_pyrowave_session_audio(s); record_pyrowave_session_video(s);
      if (s->status.state == RECORD_PYROWAVE_DRAINING && s->video_end && s->audio_end
            && !s->video_held && !s->audio_held && !s->end_sent)
      {
         if (rpyrowave_stream_finish(s->stream) != RPYROWAVE_STREAM_PROGRESS)
            record_pyrowave_session_fail(s, RECORD_PYROWAVE_VIDEO_ERROR);
         else s->end_sent = true;
      }
   }
}

int record_pyrowave_session_pump(record_pyrowave_session_t *s)
{
   int result;
   if (!s) return RPYROWAVE_STREAM_ERROR;
   if (s->status.state >= RECORD_PYROWAVE_ENDED)
   {
      record_pyrowave_session_retire(s);
      if (s->failed)
      {
         s->status.state = RECORD_PYROWAVE_FAILED; s->status.reason = s->local_reason;
      }
      return s->video_held || s->audio_held ? RPYROWAVE_STREAM_BUSY : RPYROWAVE_STREAM_FINISHED;
   }
   record_pyrowave_session_offer_pending(s);
   result = rpyrowave_stream_pump(s->stream);
   record_pyrowave_session_offer_pending(s);
   if (s->failed)
   {
      unsigned reason = s->local_reason;
      rpyrowave_stream_abort(s->stream);
      s->status.state = RECORD_PYROWAVE_FAILED; s->status.reason = reason;
      record_pyrowave_session_retire(s);
      return RPYROWAVE_STREAM_ERROR;
   }
   return result;
}

bool record_pyrowave_session_finish(record_pyrowave_session_t *s)
{
   if (!s || !s->sender || (s->status.state != RECORD_PYROWAVE_ACTIVE && s->status.state != RECORD_PYROWAVE_DRAINING)) return false;
   s->status.state = RECORD_PYROWAVE_DRAINING;
   return true;
}

bool record_pyrowave_session_wants_write(const record_pyrowave_session_t *s)
{
   return s && s->status.state < RECORD_PYROWAVE_ENDED && rpyrowave_stream_wants_write(s->stream);
}

void record_pyrowave_session_abort(record_pyrowave_session_t *s)
{
   if (!s) return;
   rpyrowave_stream_abort(s->stream);
   record_pyrowave_session_retire(s);
   if (s->failed)
   {
      s->status.state = RECORD_PYROWAVE_FAILED; s->status.reason = s->local_reason;
   }
}

bool record_pyrowave_session_abandon_video(record_pyrowave_session_t *s)
{
   if (!s || s->status.state < RECORD_PYROWAVE_ENDED || s->video_offered) return false;
   s->video_held = false;
   s->incoming[0] = NULL;
   s->incoming_active[0] = false;
   memset(&s->backend, 0, sizeof(s->backend));
   return true;
}

bool record_pyrowave_session_free(record_pyrowave_session_t *s)
{
   if (!s) return true;
   record_pyrowave_session_abort(s);
   if (s->video_held || s->audio_held || s->incoming_active[0] || s->incoming_active[1]) return false;
   rpyrowave_stream_free(s->stream);
   free(s);
   return true;
}
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_CONNECTION)

static int record_pyrowave_connection_read(void *user, void *data, size_t bytes)
{
   record_pyrowave_connection_t *c = (record_pyrowave_connection_t*)user;
   return c->socket ? c->io.read(c->io.user, data, bytes) : 0;
}

static int record_pyrowave_connection_write(void *user, const void *data, size_t bytes)
{
   record_pyrowave_connection_t *c = (record_pyrowave_connection_t*)user;
   return c->socket ? c->io.write(c->io.user, data, bytes) : 0;
}

static int record_pyrowave_connection_scatter(void *user, const rpyrowave_stream_span_t *spans, unsigned count)
{
   record_pyrowave_connection_t *c = (record_pyrowave_connection_t*)user;
   return c->socket ? c->io.scatter(c->io.user, spans, count) : 0;
}

static int record_pyrowave_connection_gather(void *user, const rpyrowave_stream_span_t *spans, unsigned count)
{
   record_pyrowave_connection_t *c = (record_pyrowave_connection_t*)user;
   return c->socket ? c->io.gather(c->io.user, spans, count) : 0;
}

record_pyrowave_connection_t *record_pyrowave_connection_new(const void *address, size_t address_bytes,
      bool listen, const rpyrowave_stream_config_t *cfg, uint64_t generation,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   rpyrowave_stream_io_t io;
   record_pyrowave_connection_t *c = (record_pyrowave_connection_t*)calloc(1, sizeof(*c));
   if (!c) return NULL;
   c->listen = listen;
   c->endpoint = rpyrowave_endpoint_new(address, address_bytes, listen ? 1 : 0);
   io.user = c; io.read = record_pyrowave_connection_read; io.write = record_pyrowave_connection_write;
   io.scatter = record_pyrowave_connection_scatter; io.gather = record_pyrowave_connection_gather;
   c->session = cfg ? record_pyrowave_session_sender_new(cfg, generation, &io, video, pcm)
      : record_pyrowave_session_receiver_new(&io);
   if (!c->endpoint || !c->session)
   {
      record_pyrowave_connection_free(c);
      return NULL;
   }
   return c;
}

uintptr_t record_pyrowave_connection_handle(const record_pyrowave_connection_t *c)
{
   if (!c || c->stopped) return (uintptr_t)-1;
   return c->endpoint ? rpyrowave_endpoint_handle(c->endpoint) : rpyrowave_socket_handle(c->socket);
}

unsigned record_pyrowave_connection_interest(const record_pyrowave_connection_t *c)
{
   record_pyrowave_session_status_t status;
   if (!c || c->stopped) return 0;
   if (c->endpoint) return c->listen ? RPYROWAVE_ENDPOINT_READABLE
      : RPYROWAVE_ENDPOINT_WRITABLE | RPYROWAVE_ENDPOINT_EXCEPTION;
   record_pyrowave_session_status(c->session, &status);
   if (status.state >= RECORD_PYROWAVE_ENDED) return 0;
   return RPYROWAVE_ENDPOINT_READABLE | RPYROWAVE_ENDPOINT_EXCEPTION
      | (record_pyrowave_session_wants_write(c->session) ? RPYROWAVE_ENDPOINT_WRITABLE : 0);
}

bool record_pyrowave_connection_listening(const record_pyrowave_connection_t *c)
{
   return c && !c->stopped && c->endpoint && c->listen;
}

int record_pyrowave_connection_step(record_pyrowave_connection_t *c, unsigned readiness)
{
   int result;
   if (!c || readiness & ~7U) return RPYROWAVE_STREAM_ERROR;
   if (!c->stopped && c->endpoint)
   {
      result = rpyrowave_endpoint_step(c->endpoint, readiness, &c->socket);
      if (result == RPYROWAVE_ENDPOINT_PENDING) return RPYROWAVE_STREAM_BUSY;
      if (result == RPYROWAVE_ENDPOINT_ERROR)
      {
         record_pyrowave_connection_abort(c); c->failed = true;
         return RPYROWAVE_STREAM_ERROR;
      }
      rpyrowave_socket_io(c->socket, &c->io);
      rpyrowave_endpoint_free(c->endpoint); c->endpoint = NULL;
   }
   else if (!c->stopped && (readiness & RPYROWAVE_ENDPOINT_EXCEPTION))
   {
      record_pyrowave_connection_abort(c); c->failed = true;
      return RPYROWAVE_STREAM_ERROR;
   }
   result = record_pyrowave_session_pump(c->session);
   return c->failed ? RPYROWAVE_STREAM_ERROR : result;
}

record_pyrowave_session_t *record_pyrowave_connection_session(record_pyrowave_connection_t *c)
{
   return c ? c->session : NULL;
}

void record_pyrowave_connection_abort(record_pyrowave_connection_t *c)
{
   if (!c) return;
   record_pyrowave_session_abort(c->session);
   rpyrowave_endpoint_free(c->endpoint); c->endpoint = NULL;
   rpyrowave_socket_free(c->socket); c->socket = NULL;
   c->stopped = true;
}

bool record_pyrowave_connection_free(record_pyrowave_connection_t *c)
{
   if (!c) return true;
   record_pyrowave_connection_abort(c);
   if (!record_pyrowave_session_free(c->session)) return false;
   free(c);
   return true;
}
#endif

#if !defined(RECORD_PYROWAVE_CORE_ONLY) || defined(RECORD_PYROWAVE_CORE_WITH_DISPATCH)
#if defined(HAVE_THREADS) && RETRO_ATOMIC_LOCK_FREE && !defined(__WINRT__) && !defined(_XBOX) \
   && (defined(_WIN32) || defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) \
       || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__))

void record_pyrowave_dispatch_notify(record_pyrowave_dispatch_t *j)
{
   if (!j) return;
#if defined(_WIN32)
   SetEvent(j->wake);
#else
   {
      const unsigned char byte = 1;
      ssize_t result;
      do
         result = write(j->wake_write, &byte, 1);
      while (result < 0 && errno == EINTR);
      (void)result; /* A full nonblocking pipe already carries a wake. */
   }
#endif
}

#if defined(_WIN32)
static void record_pyrowave_dispatch_disarm(record_pyrowave_dispatch_t *j)
{
   if (j->registered_socket != INVALID_SOCKET)
   {
      WSAEventSelect(j->registered_socket, j->network_event, 0);
      j->registered_socket = INVALID_SOCKET;
   }
   WSAResetEvent(j->network_event);
}
#else
static void record_pyrowave_dispatch_disarm(record_pyrowave_dispatch_t *j)
{
   (void)j;
}
#endif

static int record_pyrowave_dispatch_wait(record_pyrowave_dispatch_t *j, unsigned *readiness)
{
   unsigned interest = record_pyrowave_connection_interest(j->connection);
   uintptr_t handle = record_pyrowave_connection_handle(j->connection);
   *readiness = 0;
#if defined(_WIN32)
   {
      HANDLE handles[2];
      DWORD result, count = 1;
      long mask = 0;
      handles[0] = j->wake;
      if (interest)
      {
         mask = FD_CLOSE;
         if (interest & RPYROWAVE_ENDPOINT_READABLE) mask |= record_pyrowave_connection_listening(j->connection) ? FD_ACCEPT : FD_READ;
         if (interest & RPYROWAVE_ENDPOINT_WRITABLE) mask |= FD_WRITE | (!j->listen ? FD_CONNECT : 0);
         if (interest & RPYROWAVE_ENDPOINT_EXCEPTION) mask |= FD_OOB;
         if (WSAEventSelect((SOCKET)handle, j->network_event, mask)) return 0;
         j->registered_socket = (SOCKET)handle;
         handles[1] = j->network_event; count = 2;
         {
            fd_set reads, writes, errors;
            struct timeval zero;
            int ready;
            FD_ZERO(&reads); FD_ZERO(&writes); FD_ZERO(&errors);
            if (interest & RPYROWAVE_ENDPOINT_READABLE) FD_SET((SOCKET)handle, &reads);
            if (interest & RPYROWAVE_ENDPOINT_WRITABLE) FD_SET((SOCKET)handle, &writes);
            FD_SET((SOCKET)handle, &errors);
            zero.tv_sec = zero.tv_usec = 0;
            /* Recheck level readiness after arming: re-registration can
             * otherwise lose a completed connect's one-shot notification. */
            ready = select(0, &reads, &writes, &errors, &zero);
            if (ready == SOCKET_ERROR) return 0;
            if (ready)
            {
               if (FD_ISSET((SOCKET)handle, &reads)) *readiness |= RPYROWAVE_ENDPOINT_READABLE;
               if (FD_ISSET((SOCKET)handle, &writes)) *readiness |= RPYROWAVE_ENDPOINT_WRITABLE;
               if (FD_ISSET((SOCKET)handle, &errors)) *readiness |= RPYROWAVE_ENDPOINT_EXCEPTION;
               return 1;
            }
         }
      }
      result = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
      if (result == WAIT_OBJECT_0) return 1;
      if (count == 2 && result == WAIT_OBJECT_0 + 1)
      {
         WSANETWORKEVENTS events;
         unsigned i;
         if (WSAEnumNetworkEvents((SOCKET)handle, j->network_event, &events)) return 0;
         if (events.lNetworkEvents & (FD_READ | FD_ACCEPT | FD_CLOSE)) *readiness |= RPYROWAVE_ENDPOINT_READABLE;
         if (events.lNetworkEvents & (FD_WRITE | FD_CONNECT)) *readiness |= RPYROWAVE_ENDPOINT_WRITABLE;
         if (events.lNetworkEvents & FD_OOB) *readiness |= RPYROWAVE_ENDPOINT_EXCEPTION;
         for (i = 0; i < FD_MAX_EVENTS; i++)
            if ((events.lNetworkEvents & (1L << i)) && events.iErrorCode[i]) *readiness |= RPYROWAVE_ENDPOINT_EXCEPTION;
         return 1;
      }
      return 0;
   }
#else
   {
      struct pollfd descriptors[2];
      unsigned char wakes[128];
      int result;
      nfds_t count = 1;
      memset(descriptors, 0, sizeof(descriptors));
      descriptors[0].fd = j->wake_read; descriptors[0].events = POLLIN;
      if (interest)
      {
         if (handle > INT_MAX) return 0;
         descriptors[1].fd = (int)handle;
         if (interest & RPYROWAVE_ENDPOINT_READABLE) descriptors[1].events |= POLLIN;
         if (interest & RPYROWAVE_ENDPOINT_WRITABLE) descriptors[1].events |= POLLOUT;
         if (interest & RPYROWAVE_ENDPOINT_EXCEPTION) descriptors[1].events |= POLLPRI;
         count = 2;
      }
      result = poll(descriptors, count, -1);
      if (result < 0) return errno == EINTR;
      if (descriptors[0].revents & POLLIN)
      {
         ssize_t consumed = read(j->wake_read, wakes, sizeof(wakes));
         (void)consumed;
      }
      if (descriptors[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
      if (count == 2)
      {
         if (descriptors[1].revents & (POLLIN | POLLHUP)) *readiness |= RPYROWAVE_ENDPOINT_READABLE;
         if (descriptors[1].revents & POLLOUT) *readiness |= RPYROWAVE_ENDPOINT_WRITABLE;
         if (descriptors[1].revents & (POLLPRI | POLLERR | POLLNVAL)) *readiness |= RPYROWAVE_ENDPOINT_EXCEPTION;
      }
      return 1;
   }
#endif
}

static void record_pyrowave_dispatch_run(record_pyrowave_dispatch_t *j)
{
   unsigned readiness = 0, terminal = RECORD_PYROWAVE_DISPATCH_DONE;
   bool finishing = false, failed = false;
   for (;;)
   {
      record_pyrowave_session_t *session = record_pyrowave_connection_session(j->connection);
      record_pyrowave_session_status_t status;
      int result;
      unsigned state;
      record_pyrowave_dispatch_disarm(j);
      if (retro_atomic_load_acquire_int(&j->cancel)) record_pyrowave_connection_abort(j->connection);
      if (retro_atomic_load_acquire_int(&j->abandon)) record_pyrowave_session_abandon_video(session);
      if (retro_atomic_load_acquire_int(&j->decision) == 2)
      {
         bool accepted = j->decision_reason ? record_pyrowave_session_reject(session, j->decision_reason)
            : record_pyrowave_session_accept(session, &j->decision_video, j->decision_pcm);
         retro_atomic_store_release_int(&j->decision, 3);
         if (!accepted && !retro_atomic_load_acquire_int(&j->cancel))
         {
            failed = true; record_pyrowave_connection_abort(j->connection);
         }
      }
      result = record_pyrowave_connection_step(j->connection, readiness);
      if (result < 0) failed = true;
      record_pyrowave_session_status(session, &status);
      if (!finishing && j->sender && retro_atomic_load_acquire_int(&j->finish) && status.state == RECORD_PYROWAVE_ACTIVE)
      {
         finishing = record_pyrowave_session_finish(session);
         if (!finishing || record_pyrowave_connection_step(j->connection, 0) < 0) failed = true;
         record_pyrowave_session_status(session, &status);
      }
      retro_atomic_store_release_int(&j->reason, (int)status.reason);
      if (!retro_atomic_load_acquire_int(&j->configured) && status.state == RECORD_PYROWAVE_CONFIGURING)
      {
         j->config = status.config; j->generation = status.generation;
         retro_atomic_store_release_int(&j->configured, 1);
      }
      if (status.state >= RECORD_PYROWAVE_ENDED || failed)
      {
         if (failed || status.state == RECORD_PYROWAVE_FAILED || status.state == RECORD_PYROWAVE_REJECTED)
            terminal = RECORD_PYROWAVE_DISPATCH_FAILED;
         else if (status.state == RECORD_PYROWAVE_CANCELLED) terminal = RECORD_PYROWAVE_DISPATCH_CANCELLED;
         if (record_pyrowave_connection_free(j->connection))
         {
            j->connection = NULL;
            break;
         }
         state = RECORD_PYROWAVE_DISPATCH_DRAINING;
      }
      else if (status.state == RECORD_PYROWAVE_CONFIGURING) state = RECORD_PYROWAVE_DISPATCH_CONFIGURING;
      else if (status.state == RECORD_PYROWAVE_ACTIVE) state = RECORD_PYROWAVE_DISPATCH_READY;
      else if (status.state == RECORD_PYROWAVE_DRAINING) state = RECORD_PYROWAVE_DISPATCH_DRAINING;
      else state = RECORD_PYROWAVE_DISPATCH_STARTING;
      retro_atomic_store_release_int(&j->state, (int)state);
      if (!record_pyrowave_dispatch_wait(j, &readiness))
      {
         failed = true;
         record_pyrowave_connection_abort(j->connection);
         /* The source wake remains the retirement signal after socket failure. */
      }
   }
   record_pyrowave_dispatch_disarm(j);
   retro_atomic_store_release_int(&j->state, (int)terminal);
   /* Last access: a detached POSIX worker may still be returning on its stack. */
   retro_atomic_store_release_int(&j->finished, 1);
}

#if defined(_WIN32)
static DWORD WINAPI record_pyrowave_dispatch_thread(LPVOID user)
{
   record_pyrowave_dispatch_run((record_pyrowave_dispatch_t*)user);
   return 0;
}
#else
static void *record_pyrowave_dispatch_thread(void *user)
{
   record_pyrowave_dispatch_run((record_pyrowave_dispatch_t*)user);
   return NULL;
}
#endif

record_pyrowave_dispatch_t *record_pyrowave_dispatch_new(const void *address, size_t address_bytes,
      bool listen, const rpyrowave_stream_config_t *cfg, uint64_t generation,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   record_pyrowave_dispatch_t *j = (record_pyrowave_dispatch_t*)calloc(1, sizeof(*j));
   if (!j) return NULL;
#if defined(_WIN32)
   j->registered_socket = INVALID_SOCKET;
   j->network_event = WSA_INVALID_EVENT;
#else
   j->wake_read = j->wake_write = -1;
#endif
   retro_atomic_int_init(&j->state, RECORD_PYROWAVE_DISPATCH_STARTING);
   retro_atomic_int_init(&j->reason, 0); retro_atomic_int_init(&j->cancel, 0);
   retro_atomic_int_init(&j->finish, 0); retro_atomic_int_init(&j->abandon, 0);
   retro_atomic_int_init(&j->decision, 0); retro_atomic_int_init(&j->configured, cfg ? 1 : 0);
   retro_atomic_int_init(&j->finished, 0);
   j->sender = cfg != NULL; j->listen = listen;
   if (cfg) j->config = *cfg;
   j->generation = generation;
   j->connection = record_pyrowave_connection_new(address, address_bytes, listen, cfg, generation, video, pcm);
   if (!j->connection) goto error;
   if (listen)
   {
#if defined(_WIN32)
      int bytes = sizeof(j->bound_address);
      if (getsockname((SOCKET)record_pyrowave_connection_handle(j->connection),
               (struct sockaddr*)&j->bound_address, &bytes)) goto error;
#else
      socklen_t bytes = sizeof(j->bound_address);
      if (getsockname((int)record_pyrowave_connection_handle(j->connection),
               (struct sockaddr*)&j->bound_address, &bytes)) goto error;
#endif
      if (!bytes || (size_t)bytes > sizeof(j->bound_address)) goto error;
      j->bound_bytes = (size_t)bytes;
   }
#if defined(_WIN32)
   j->wake = CreateEventA(NULL, FALSE, FALSE, NULL);
   j->network_event = WSACreateEvent();
   if (!j->wake || j->network_event == WSA_INVALID_EVENT) goto error;
   j->thread = CreateThread(NULL, 0, record_pyrowave_dispatch_thread, j, 0, NULL);
   if (!j->thread) goto error;
#else
   {
      int descriptors[2], result;
      pthread_attr_t attributes;
      pthread_t thread;
      if (pipe(descriptors)) goto error;
      j->wake_read = descriptors[0]; j->wake_write = descriptors[1];
      if (fcntl(j->wake_read, F_SETFL, O_NONBLOCK) || fcntl(j->wake_write, F_SETFL, O_NONBLOCK)) goto error;
      if (fcntl(j->wake_read, F_SETFD, FD_CLOEXEC) || fcntl(j->wake_write, F_SETFD, FD_CLOEXEC)) goto error;
      if (pthread_attr_init(&attributes)) goto error;
      result = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
      if (!result) result = pthread_create(&thread, &attributes, record_pyrowave_dispatch_thread, j);
      pthread_attr_destroy(&attributes);
      if (result) goto error;
   }
#endif
   return j;
error:
   retro_atomic_store_release_int(&j->finished, 1);
   record_pyrowave_dispatch_free(j);
   return NULL;
}

unsigned record_pyrowave_dispatch_state(const record_pyrowave_dispatch_t *j, unsigned *details)
{
   if (details) *details = j ? (unsigned)retro_atomic_load_acquire_int(&j->reason) : 0;
   return j ? (unsigned)retro_atomic_load_acquire_int(&j->state) : RECORD_PYROWAVE_DISPATCH_FAILED;
}

bool record_pyrowave_dispatch_bound_address(const record_pyrowave_dispatch_t *j, void *address, size_t *bytes)
{
   size_t capacity;
   if (!j || !bytes) return false;
   capacity = *bytes; *bytes = j->bound_bytes;
   if (!address || !j->bound_bytes || capacity < j->bound_bytes) return false;
   memcpy(address, &j->bound_address, j->bound_bytes);
   return true;
}

bool record_pyrowave_dispatch_config(const record_pyrowave_dispatch_t *j,
      rpyrowave_stream_config_t *cfg, uint64_t *generation)
{
   if (!j || !cfg || !generation || !retro_atomic_load_acquire_int(&j->configured)) return false;
   *cfg = j->config; *generation = j->generation;
   return true;
}

static bool record_pyrowave_dispatch_decide(record_pyrowave_dispatch_t *j,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm, unsigned reason)
{
   if (!j || j->sender || record_pyrowave_dispatch_state(j, NULL) != RECORD_PYROWAVE_DISPATCH_CONFIGURING
         || (!reason && !video) || !retro_atomic_cas_int(&j->decision, 0, 1)) return false;
   if (video) j->decision_video = *video;
   j->decision_pcm = pcm; j->decision_reason = reason;
   retro_atomic_store_release_int(&j->decision, 2);
   record_pyrowave_dispatch_notify(j);
   return true;
}

bool record_pyrowave_dispatch_accept(record_pyrowave_dispatch_t *j,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   return record_pyrowave_dispatch_decide(j, video, pcm, 0);
}

bool record_pyrowave_dispatch_reject(record_pyrowave_dispatch_t *j, unsigned reason)
{
   return reason && record_pyrowave_dispatch_decide(j, NULL, NULL, reason);
}

bool record_pyrowave_dispatch_finish(record_pyrowave_dispatch_t *j)
{
   if (!j || !j->sender || record_pyrowave_dispatch_state(j, NULL) >= RECORD_PYROWAVE_DISPATCH_DONE) return false;
   retro_atomic_store_release_int(&j->finish, 1); record_pyrowave_dispatch_notify(j);
   return true;
}

void record_pyrowave_dispatch_cancel(record_pyrowave_dispatch_t *j)
{
   if (!j) return;
   retro_atomic_store_release_int(&j->cancel, 1); record_pyrowave_dispatch_notify(j);
}

void record_pyrowave_dispatch_abandon_video(record_pyrowave_dispatch_t *j)
{
   if (!j) return;
   retro_atomic_store_release_int(&j->abandon, 1); record_pyrowave_dispatch_cancel(j);
}

bool record_pyrowave_dispatch_quiesced(const record_pyrowave_dispatch_t *j)
{
   return !j || retro_atomic_load_acquire_int(&j->finished) != 0;
}

bool record_pyrowave_dispatch_free(record_pyrowave_dispatch_t *j)
{
   if (!j) return true;
   if (!retro_atomic_load_acquire_int(&j->finished)) return false;
#if defined(_WIN32)
   if (j->thread && WaitForSingleObject(j->thread, 0) != WAIT_OBJECT_0) return false;
   if (j->thread) CloseHandle(j->thread);
   if (j->wake) CloseHandle(j->wake);
   if (j->network_event != WSA_INVALID_EVENT) WSACloseEvent(j->network_event);
#else
   if (j->wake_read >= 0) close(j->wake_read);
   if (j->wake_write >= 0) close(j->wake_write);
#endif
   if (!record_pyrowave_connection_free(j->connection)) return false;
   free(j);
   return true;
}
#else
bool record_pyrowave_dispatch_quiesced(const record_pyrowave_dispatch_t *j)
{
   (void)j; return true;
}
record_pyrowave_dispatch_t *record_pyrowave_dispatch_new(const void *address, size_t address_bytes,
      bool listen, const rpyrowave_stream_config_t *cfg, uint64_t generation,
      const record_pyrowave_video_t *video, record_pyrowave_pcm_t *pcm)
{
   (void)address; (void)address_bytes; (void)listen; (void)cfg;
   (void)generation; (void)video; (void)pcm;
   return NULL;
}
void record_pyrowave_dispatch_notify(record_pyrowave_dispatch_t *j)
{
   (void)j;
}
bool record_pyrowave_dispatch_bound_address(const record_pyrowave_dispatch_t *j, void *address, size_t *bytes)
{
   (void)j; (void)address;
   if (bytes) *bytes = 0;
   return false;
}
unsigned record_pyrowave_dispatch_state(const record_pyrowave_dispatch_t *j, unsigned *details)
{
   (void)j;
   if (details) *details = 0;
   return RECORD_PYROWAVE_DISPATCH_FAILED;
}
bool record_pyrowave_dispatch_config(const record_pyrowave_dispatch_t *j, rpyrowave_stream_config_t *cfg, uint64_t *generation)
{
   (void)j; (void)cfg; (void)generation;
   return false;
}
bool record_pyrowave_dispatch_accept(record_pyrowave_dispatch_t *j, const record_pyrowave_video_t *v, record_pyrowave_pcm_t *p)
{
   (void)j; (void)v; (void)p;
   return false;
}
bool record_pyrowave_dispatch_reject(record_pyrowave_dispatch_t *j, unsigned reason)
{
   (void)j; (void)reason;
   return false;
}
bool record_pyrowave_dispatch_finish(record_pyrowave_dispatch_t *j)
{
   (void)j;
   return false;
}
void record_pyrowave_dispatch_cancel(record_pyrowave_dispatch_t *j)
{
   (void)j;
}
void record_pyrowave_dispatch_abandon_video(record_pyrowave_dispatch_t *j)
{
   (void)j;
}
bool record_pyrowave_dispatch_free(record_pyrowave_dispatch_t *j)
{
   return !j;
}
#endif
#endif
