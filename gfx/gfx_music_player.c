/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include "gfx_music_player.h"
#include "gfx_music_visualizer.h"
#include "gfx_surface.h"
#include "gfx_music_gpu.h"
#include "../audio/audio_driver.h"
#include "../configuration.h"
#include "../tasks/task_audio_mixer.h"

struct gfx_music_gpu;

struct gfx_music_player
{
   struct gfx_music_gpu *gpu;
   gfx_music_player_t *current, *pending;
   uint64_t clock_frames;
   int64_t duration_us; /* Published by the release store to bound. */
   gfx_music_player_t *retired_next;
   gfx_music_visualizer_t *visualizer;
   audio_mixer_voice_t *voice;
   char *path;
   size_t serial;
   size_t mixed_frames;
   size_t last_published;
   retro_atomic_size_t published_frames, next_serial;
   bool queued;
   retro_atomic_int_t references, active, bound, finished;
   unsigned slot, rate, dims;
   bool paused, rgba, seekable, seek_failed, gpu_disabled;
};

static void gfx_music_gpu_close(gfx_music_player_t *p);
static bool gfx_music_gpu_poll(gfx_music_player_t *p, gfx_thumbnail_t *thumbnail,
      unsigned dims);

/* Main-thread retirement keeps the final free off the audio thread. */
static gfx_music_player_t *gfx_music_retired;
/* Main-thread only. The driver may recreate the viewer on its next tick. */
static gfx_music_player_t **gfx_music_offer;

void gfx_music_player_offer(gfx_music_player_t **next)
{
   gfx_music_offer = next;
}

void gfx_music_player_link(gfx_music_player_t *p, gfx_music_player_t *next)
{
   size_t serial = 0;
   if (!p) return;
   if (next && !p->pending && retro_atomic_load_acquire_int(&next->bound))
      serial = next->serial;
   if (p->current) p = p->current;
   retro_atomic_store_release_size(&p->next_serial, serial);
}

static void gfx_music_player_retain(void *user)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   retro_atomic_fetch_add_int(&p->references, 1);
}

static void gfx_music_player_release(void *user)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   retro_atomic_fetch_add_int(&p->references, -1);
}

static bool gfx_music_player_active(void *user)
{
   return retro_atomic_load_acquire_int(&((gfx_music_player_t*)user)->active) != 0;
}

static void gfx_music_player_samples(void *user, const void *pcm,
      size_t frames, bool floating)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   if (gfx_music_player_active(p))
   {
      gfx_music_visualizer_feed(p->visualizer, pcm, frames, floating, p->rate);
      p->mixed_frames += frames;
      retro_atomic_store_release_size(&p->published_frames, p->mixed_frames);
   }
}

static void gfx_music_player_format(void *user, unsigned rate, uint64_t frames)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   uint64_t maximum = (~(uint64_t)0) >> 1;
   uint64_t seconds, duration;
   if (!rate) return;
   seconds = frames / rate;
   duration = seconds > maximum / 1000000 ? maximum
      : seconds * 1000000 + (frames % rate) * 1000000 / rate;
   p->duration_us = (int64_t)(duration > maximum ? maximum : duration);
}

static size_t gfx_music_player_finished(void *user)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   size_t serial = retro_atomic_load_acquire_size(&p->next_serial);
   retro_atomic_store_release_int(&p->finished, 1);
   return gfx_music_player_active(p) ? serial : 0;
}

/* Consume once on the main thread. A replacement seek owns the next end. */
bool gfx_music_player_take_completed(gfx_music_player_t *p)
{
   gfx_music_player_t *active;
   if (!p || p->pending) return false;
   active = p->current ? p->current : p;
   if (retro_atomic_load_acquire_int(&active->finished) != 1) return false;
   retro_atomic_store_release_int(&active->finished, 2);
   p->paused = active->paused = true;
   return true;
}

static void gfx_music_player_started(void *user, unsigned slot,
      audio_mixer_voice_t *voice, size_t serial)
{
   gfx_music_player_t *p = (gfx_music_player_t*)user;
   p->voice = voice;
   p->serial = serial;
   p->slot = slot;
   retro_atomic_store_release_int(&p->bound, 1);
   if (!gfx_music_player_active(p))
      audio_driver_mixer_remove_stream_clocked(slot, voice, serial);
   else if (p->queued && !p->paused)
      audio_mixer_voice_set_paused(voice, false);
}

void gfx_music_player_reap(void)
{
   gfx_music_player_t **next = &gfx_music_retired;
   gfx_music_gpu_reap();
   while (*next)
   {
      gfx_music_player_t *p = *next;
      if (p->gpu) gfx_music_gpu_close(p);
      if (retro_atomic_load_acquire_int(&p->references) != 1)
      {
         next = &p->retired_next;
         continue;
      }
      *next = p->retired_next;
      gfx_music_visualizer_free(p->visualizer);
      free(p->path);
      free(p);
   }
}

void gfx_music_player_close(gfx_music_player_t *p)
{
   if (!p) return;
   if (gfx_music_offer && *gfx_music_offer == p) gfx_music_offer = NULL;
   if (p->pending) gfx_music_player_close(p->pending);
   if (p->current) gfx_music_player_close(p->current);
   p->pending = p->current = NULL;
   retro_atomic_store_release_int(&p->active, 0);
   gfx_music_gpu_close(p);
   if (retro_atomic_load_acquire_int(&p->bound))
      audio_driver_mixer_remove_stream_clocked(p->slot, p->voice, p->serial);
   p->retired_next = gfx_music_retired;
   gfx_music_retired = p;
   gfx_music_player_reap();
}

static gfx_music_player_t *gfx_music_player_open(const char *path, int64_t seek_us,
      bool prepare, bool queued)
{
   task_audio_mixer_viewer_t viewer;
   gfx_music_player_t *p;
   unsigned rate;
   bool s16;
   if (!path || !*path || !audio_driver_mixer_prepare_format(&rate, &s16)) return NULL;
   p = (gfx_music_player_t*)calloc(1, sizeof(*p));
   if (!p) return NULL;
   retro_atomic_int_init(&p->references, 1);
   retro_atomic_int_init(&p->active, 1);
   retro_atomic_int_init(&p->bound, 0);
   retro_atomic_int_init(&p->finished, 0);
   retro_atomic_size_init(&p->published_frames, 0);
   retro_atomic_size_init(&p->next_serial, 0);
   p->rate = rate;
   p->dims = VIDEO_SCALE_PACK(GFX_MUSIC_VISUALIZER_WIDTH, GFX_MUSIC_VISUALIZER_HEIGHT);
   p->paused = prepare || queued;
   p->queued = queued;
   p->clock_frames = (uint64_t)(seek_us / 1000000) * rate
      + (uint64_t)(seek_us % 1000000) * rate / 1000000;
#ifdef HAVE_RFLAC
   p->seekable = string_is_equal_noncase(path_get_extension(path), "flac");
#endif
#if defined(HAVE_RAAC) && defined(HAVE_RMP4)
   if (string_is_equal_noncase(path_get_extension(path), "mov")
         || string_is_equal_noncase(path_get_extension(path), "mp4"))
      p->seekable = true;
#endif
   p->path = (char*)malloc(strlen(path) + 1);
   p->visualizer = gfx_music_visualizer_new();
   if (!p->path || !p->visualizer)
   {
      gfx_music_player_close(p);
      return NULL;
   }
   memcpy(p->path, path, strlen(path) + 1);
   memset(&viewer, 0, sizeof(viewer));
   viewer.observer.user = p;
   viewer.observer.start_paused = queued;
   viewer.observer.finished = gfx_music_player_finished;
   viewer.observer.samples = gfx_music_player_samples;
   viewer.observer.format = gfx_music_player_format;
   viewer.observer.retain = gfx_music_player_retain;
   viewer.observer.release = gfx_music_player_release;
   viewer.seek = prepare;
   viewer.seek_us = seek_us;
   viewer.seek_rate = rate;
   viewer.seek_s16 = s16;
   viewer.active = gfx_music_player_active;
   viewer.started = gfx_music_player_started;
   if (!task_push_audio_mixer_viewer(path, &viewer))
   {
      gfx_music_player_close(p);
      return NULL;
   }
   return p;
}

bool gfx_music_player_near_end(gfx_music_player_t *p)
{
   if (!p || p->pending || p->paused) return false;
   if (p->current) p = p->current;
   if (!retro_atomic_load_acquire_int(&p->bound) ||
         retro_atomic_load_acquire_int(&p->finished)) return false;
   /* No extra decoder for the bulk of a long track. Unknown lengths
    * must prepare as soon as the first voice is ready. */
   return p->duration_us <= 5000000 ||
         p->clock_frames >= (uint64_t)((p->duration_us - 5000000) / 1000) * p->rate / 1000;
}

gfx_music_player_t *gfx_music_player_prepare_next(const char *path)
{
   return gfx_music_player_open(path, 0, false, true);
}

gfx_music_player_t *gfx_music_player_new(const char *path)
{
   gfx_music_player_t *p = gfx_music_offer ? *gfx_music_offer : NULL;
   if (p && path && !strcmp(path, p->path))
   {
      *gfx_music_offer = NULL;
      gfx_music_offer = NULL;
      if (retro_atomic_load_acquire_int(&p->bound))
      {
         /* The mixer normally started this voice already. A late or
          * contended preparation still uses the normal start path. */
         if (gfx_music_player_pause(p, false) ||
               retro_atomic_load_acquire_int(&p->finished))
            return p;
      }
      else if (retro_atomic_load_acquire_int(&p->references) > 1)
      {
         p->paused = false;
         return p;
      }
      gfx_music_player_close(p);
   }
   return gfx_music_player_open(path, 0, false, false);
}

/* A root owns at most one current and one pending transport. Observer
 * owners stay at stable addresses until their asynchronous retirement. */
static void gfx_music_player_adopt(gfx_music_player_t *p)
{
   gfx_music_player_t *next = p->pending;
   if (!next) return;
   if (!retro_atomic_load_acquire_int(&next->bound))
   {
      if (retro_atomic_load_acquire_int(&next->references) == 1)
      {
         p->pending = NULL;
         gfx_music_player_close(next);
         p->seek_failed = true;
         if (retro_atomic_load_acquire_int(&(p->current ? p->current : p)->finished))
            p->paused = true;
         else
            gfx_music_player_pause(p, p->paused);
      }
      return;
   }
   p->pending = NULL;
   if (p->current) gfx_music_player_close(p->current);
   else
   {
      retro_atomic_store_release_int(&p->active, 0);
      gfx_music_gpu_close(p);
      audio_driver_mixer_remove_stream_clocked(p->slot, p->voice, p->serial);
   }
   p->current = next;
   gfx_music_player_pause(next, p->paused);
}

bool gfx_music_player_seek(gfx_music_player_t *p, int64_t target_us)
{
   gfx_music_player_t *next;
   gfx_media_playback_state_t state;
   bool paused;
   if (!p || !gfx_music_player_state(p, &state) || !state.seekable) return false;
   if (target_us < 0) target_us = 0;
   if (target_us >= state.duration_us) target_us = state.duration_us - 1;
   next = gfx_music_player_open(p->path, target_us, true, false);
   if (!next) return false;
   paused = p->paused;
   if (p->pending) gfx_music_player_close(p->pending);
   p->pending = NULL;
   gfx_music_player_pause(p, true);
   p->paused = paused;
   p->pending = next;
   p->seek_failed = false;
   return true;
}

const char *gfx_music_player_path(const gfx_music_player_t *p)
{
   return p ? p->path : NULL;
}

void gfx_music_player_set_level(gfx_music_player_t *p, unsigned percent)
{
   if (p->current)
      p = p->current;
   if (retro_atomic_load_acquire_int(&p->bound))
      audio_mixer_voice_set_level(p->voice, p->serial, percent);
}

bool gfx_music_player_pause(gfx_music_player_t *p, bool paused)
{
   size_t serial;
   if (p && p->pending) { p->paused = paused; return true; }
   if (p && !paused && retro_atomic_load_acquire_int(
            &(p->current ? p->current : p)->finished) == 2)
   {
      p->pending = gfx_music_player_open(p->path, 0, false, false);
      if (!p->pending) return false;
      p->paused = false;
      return true;
   }
   if (p && p->current)
   {
      bool result = gfx_music_player_pause(p->current, paused);
      if (result) p->paused = paused;
      return result;
   }
   if (!p || !retro_atomic_load_acquire_int(&p->bound)
         || !audio_mixer_voice_clock(p->voice, NULL, NULL, &serial)
         || serial != p->serial) return false;
   audio_mixer_voice_set_paused(p->voice, paused);
   p->paused = paused;
   return true;
}

bool gfx_music_player_state(gfx_music_player_t *p, gfx_media_playback_state_t *state)
{
   size_t frames;
   if (!p || !state) return false;
   gfx_music_player_adopt(p);
   if (p->current)
   {
      bool result = gfx_music_player_state(p->current, state);
      state->seeking = p->pending != NULL;
      state->paused = p->paused;
      state->seek_failed = p->seek_failed;
      return result;
   }
   memset(state, 0, sizeof(*state));
   state->seeking = p->pending != NULL;
   state->seek_failed = p->seek_failed;
   state->dims = p->dims;
   state->paused = p->paused;
   if (retro_atomic_load_acquire_int(&p->bound))
      state->duration_us = p->duration_us;
   state->seekable = p->seekable && state->duration_us > 0;
   frames = retro_atomic_load_acquire_size(&p->published_frames);
   p->clock_frames += frames - p->last_published;
   p->last_published = frames;
   if (p->rate)
   {
      uint64_t maximum = (~(uint64_t)0) >> 1;
      uint64_t seconds = p->clock_frames / p->rate;
      uint64_t position = seconds > maximum / 1000000 ? maximum
         : seconds * 1000000 + (p->clock_frames % p->rate) * 1000000 / p->rate;
      state->position_us = (int64_t)(position > maximum ? maximum : position);
   }
   return true;
}

static void gfx_music_player_shown(void *user, gfx_surface_t *surface, unsigned slot)
{
   gfx_thumbnail_t *thumbnail = (gfx_thumbnail_t*)user;
   (void)slot;
   if (surface->dropped)
   {
      gfx_music_player_invalidate((gfx_music_player_t*)thumbnail->music_player);
      return;
   }
   if (thumbnail->anim_surface != surface || !surface->handle) return;
   thumbnail->texture = surface->handle;
   if (thumbnail->music_gpu)
   {
      gfx_music_gpu_retire((gfx_music_gpu_t*)thumbnail->music_gpu);
      thumbnail->music_gpu = NULL;
   }
   thumbnail->dims = surface->dims;
   thumbnail->alpha = 1.0f;
   retro_atomic_store_release_int(&thumbnail->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
}

bool gfx_music_player_render(gfx_music_player_t *p,
      uint32_t *pixels, size_t pitch, unsigned dims, bool rgba, int64_t now_us)
{
   if (p && p->current) return gfx_music_player_render(p->current, pixels, pitch, dims, rgba, now_us);
   if (!p) return false;
   if (p->dims != dims)
   {
      p->dims = dims;
      gfx_music_visualizer_invalidate(p->visualizer);
   }
   gfx_music_visualizer_set_lod(p->visualizer, config_get_ptr()->bools.media_player_visualizer_lod);
   return gfx_music_visualizer_render(p->visualizer, pixels, pitch, dims, rgba, now_us, p->paused);
}

void gfx_music_player_invalidate(gfx_music_player_t *p)
{
   if (p && p->current) gfx_music_player_invalidate(p->current);
   else if (p) gfx_music_visualizer_invalidate(p->visualizer);
}

void gfx_music_player_poll(gfx_music_player_t *p, gfx_thumbnail_t *thumbnail,
      unsigned dims, int64_t now_us)
{
   gfx_surface_t *surface;
   uint32_t *pixels;
   bool changed;
   enum gfx_surface_submit_result result;
   if (!p || !thumbnail) return;
   gfx_music_player_adopt(p);
   if (p->current) { gfx_music_player_poll(p->current, thumbnail, dims, now_us); return; }
   gfx_music_visualizer_set_lod(p->visualizer, config_get_ptr()->bools.media_player_visualizer_lod);
   if (gfx_music_gpu_poll(p, thumbnail, dims)) return;
   surface = (gfx_surface_t*)thumbnail->anim_surface;
   if (surface && surface->dims != dims)
   {
      /* The texture shown goes with its surface; the next frame replaces it. */
      thumbnail->texture = 0;
      retro_atomic_store_release_int(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
      gfx_surface_free(surface);
      thumbnail->anim_surface = surface = NULL;
   }
   if (!surface)
   {
      p->rgba = gfx_surface_wants_rgba();
      surface = gfx_surface_new(dims, 1, IMAGE_PIXFMT_8888,
            TEXTURE_FILTER_LINEAR, gfx_music_player_shown, thumbnail);
      if (!surface) return;
      surface->padded = 1;
      thumbnail->anim_surface = surface;
   }
   if (!gfx_surface_slot_writable(surface, 0)) return;
   pixels = gfx_surface_slot_begin(surface, 0);
   if (!pixels) return;
   if (p->dims != dims)
   {
      p->dims = dims;
      gfx_music_visualizer_invalidate(p->visualizer);
   }
   gfx_music_visualizer_set_lod(p->visualizer, config_get_ptr()->bools.media_player_visualizer_lod);
   changed = gfx_music_visualizer_render(p->visualizer, pixels,
         surface->pitch[0], dims, p->rgba, now_us, p->paused);
   gfx_surface_slot_end(surface, 0);
   if (!changed) return;
   result = gfx_surface_submit(surface, 0, p->rgba);
   if (result == GFX_SURFACE_SUBMIT_DONE)
      gfx_music_player_shown(thumbnail, surface, 0);
   else if (result != GFX_SURFACE_SUBMIT_QUEUED)
      gfx_music_visualizer_invalidate(p->visualizer);
}

static void gfx_music_gpu_close(gfx_music_player_t *p)
{
   if (p->gpu) gfx_music_gpu_retire(p->gpu);
   p->gpu = NULL;
}

static bool gfx_music_gpu_poll(gfx_music_player_t *p, gfx_thumbnail_t *thumbnail,
      unsigned dims)
{
   uintptr_t texture = 0;
   int status;
   if (p->gpu_disabled) return false;
   if (!p->gpu)
   {
      if (thumbnail->anim_surface) return false;
      p->gpu = gfx_music_gpu_create(p->visualizer, p,
            gfx_music_player_retain, gfx_music_player_release);
      if (!p->gpu) { p->gpu_disabled = true; return false; }
   }
   status = gfx_music_gpu_tick(p->gpu, dims, p->paused,
         gfx_surface_wants_rgba(), config_get_ptr()->uints.media_player_visualizer_resolution != 0,
         &texture);
   if (status < 0)
   {
      gfx_music_gpu_close(p);
      p->gpu_disabled = true;
      thumbnail->texture = 0;
      retro_atomic_store_release_int(&thumbnail->status, GFX_THUMBNAIL_STATUS_PENDING);
      gfx_music_visualizer_invalidate(p->visualizer);
      return false;
   }
   if (texture)
   {
      gfx_music_gpu_t *previous = (gfx_music_gpu_t*)thumbnail->music_gpu;
      p->dims = dims;
      thumbnail->texture = texture;
      if (previous != p->gpu)
      {
         gfx_music_gpu_hold(p->gpu);
         thumbnail->music_gpu = p->gpu;
         if (previous) gfx_music_gpu_retire(previous);
      }
      thumbnail->dims = dims;
      thumbnail->alpha = 1.0f;
      retro_atomic_store_release_int(&thumbnail->status, GFX_THUMBNAIL_STATUS_AVAILABLE);
   }
   return true;
}
