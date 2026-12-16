/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <audio/audio_mixer.h>
#include <audio/sinc_resampler_int16.h>
#include <media/dvd_media.h>
#if defined(_WIN32) && !defined(__WINRT__)
#include <windows.h>
#endif
#include "gfx_dvd_player.h"
#include "gfx_media_controls.h"
#include "../audio/audio_driver.h"
#include "../verbosity.h"
#include "../runloop.h"

#define DVD_MENU_PCM_FRAMES 32768
#define DVD_MENU_RESAMPLE_FRAMES 8192
typedef struct gfx_dvd_player
{
   int64_t next_tick;
   struct gfx_dvd_player *next;
   gfx_thumbnail_t *thumbnail;
   char *path;
   void *resampler;
   audio_mixer_voice_t *voice;
   size_t serial;
   retro_atomic_size_t read, write;
   retro_atomic_size_t discard_before;
   retro_atomic_int_t discard_sequence;
   unsigned input_rate, output_rate, tick_fraction;
   unsigned discarded_sequence;
   int slot;
   retro_atomic_int_t refs;
   int16_t pcm[DVD_MENU_PCM_FRAMES * 2];
   int16_t converted[DVD_MENU_RESAMPLE_FRAMES * 2];
} gfx_dvd_player_t;
static gfx_dvd_player_t *gfx_dvd_viewer, *gfx_dvd_retired;

bool gfx_dvd_player_candidate(const char *path)
{
   const char *ext;
   if (!path) return false;
   if (strstr(path, "cdrom://") == path) return true;
   ext = path_get_extension(path);
   return string_is_equal_noncase(ext, "iso")
      || string_is_equal_noncase(ext, "ifo");
}

static void gfx_dvd_pcm_release(void *user)
{
   retro_atomic_fetch_add_int(&((gfx_dvd_player_t*)user)->refs, -1);
}

/* Mixer thread: only consumes committed PCM, never touches the DVD worker. */
static size_t gfx_dvd_pcm_begin(void *user, const int16_t **pcm, size_t frames, unsigned rate)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)user;
   size_t r = retro_atomic_load_relaxed_size(&p->read);
   size_t w = retro_atomic_load_acquire_size(&p->write);
   size_t discard;
   size_t span;
   unsigned sequence = (unsigned)retro_atomic_load_acquire_int(&p->discard_sequence);
   if (sequence != p->discarded_sequence)
   {
      discard = retro_atomic_load_acquire_size(&p->discard_before);
      w = retro_atomic_load_acquire_size(&p->write);
      if (discard - r <= w - r)
      {
         r = discard;
         retro_atomic_store_release_size(&p->read, r);
      }
      p->discarded_sequence = sequence;
   }
   span = DVD_MENU_PCM_FRAMES - r % DVD_MENU_PCM_FRAMES;
   if (rate != p->output_rate) return 0;
   if (frames > w - r) frames = w - r;
   if (frames > span) frames = span;
   *pcm = p->pcm + 2 * (r % DVD_MENU_PCM_FRAMES);
   return frames;
}
static void gfx_dvd_pcm_end(void *user, size_t frames)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)user;
   size_t r = retro_atomic_load_relaxed_size(&p->read);
   retro_atomic_store_release_size(&p->read, r + frames);
}

static void gfx_dvd_video(const void *pixels, unsigned width, unsigned height, size_t pitch)
{
   if (gfx_dvd_viewer && pixels)
      gfx_thumbnail_live_pixels(gfx_dvd_viewer->thumbnail,
            (const uint32_t*)pixels, VIDEO_SCALE_PACK(width, height), pitch);
}

static bool gfx_dvd_environment(unsigned command, void *data)
{
   gfx_dvd_player_t *p = gfx_dvd_viewer;
   if (!p) return false;
   if (command == RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO)
   {
      const struct retro_system_av_info *info = (const struct retro_system_av_info*)data;
      unsigned rate = (unsigned)info->timing.sample_rate;
      retro_atomic_store_release_int(&p->thumbnail->display_aspect,
            (int)(info->geometry.aspect_ratio * 65536.0f));
      if (rate != 48000 && rate != 96000) return false;
      if (rate != p->input_rate)
      {
         void *re = sinc_resampler_int16_init((double)p->output_rate / rate,
               SINC_INT16_QUALITY_NORMAL);
         if (!re) return false;
         sinc_resampler_int16_free(p->resampler);
         p->resampler = re;
         p->input_rate = rate;
      }
      return true;
   }
   if (command == RETRO_ENVIRONMENT_SET_MESSAGE)
   {
      const struct retro_message *message = (const struct retro_message*)data;
      RARCH_WARN("[DVD viewer] %s\n", message->msg);
      runloop_msg_queue_push(message->msg, strlen(message->msg), 1,
            message->frames, true, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
            MESSAGE_QUEUE_CATEGORY_ERROR);
      return true;
   }
   if (command == RETRO_ENVIRONMENT_SET_GEOMETRY)
   {
      const struct retro_game_geometry *geometry = (const struct retro_game_geometry*)data;
      retro_atomic_store_release_int(&p->thumbnail->display_aspect,
            (int)(geometry->aspect_ratio * 65536.0f));
      return true;
   }
   return command == RETRO_ENVIRONMENT_SET_PIXEL_FORMAT
      || command == RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS;
}

static size_t gfx_dvd_audio(const int16_t *pcm, size_t frames)
{
   gfx_dvd_player_t *p = gfx_dvd_viewer;
   size_t r, w, maximum, count, at, span;
   const int16_t *source = pcm;
   struct resampler_data_int16 info;
   if (!p || !p->input_rate || !p->resampler) return 0;
   r = retro_atomic_load_acquire_size(&p->read);
   w = retro_atomic_load_relaxed_size(&p->write);
   maximum = frames * p->output_rate / p->input_rate + 256;
   if (maximum > DVD_MENU_RESAMPLE_FRAMES || maximum > DVD_MENU_PCM_FRAMES - (w-r))
      return 0;
   memset(&info, 0, sizeof(info));
   info.data_in = pcm;
   at = w % DVD_MENU_PCM_FRAMES;
   span = DVD_MENU_PCM_FRAMES - at;
   info.data_out = span >= maximum ? p->pcm + 2 * at : p->converted;
   info.input_frames = frames;
   info.ratio = (double)p->output_rate / p->input_rate;
   sinc_resampler_int16_process(p->resampler, &info);
   source = info.data_out;
   count = info.output_frames;
   if (count > maximum) return 0;
   if (source == p->converted)
   {
      size_t first = count < span ? count : span;
      memcpy(p->pcm + 2 * at, source, first * 2 * sizeof(int16_t));
      memcpy(p->pcm, source + 2 * first, (count-first) * 2 * sizeof(int16_t));
   }
   retro_atomic_store_release_size(&p->write, w + count);
   return frames;
}
static void gfx_dvd_poll(void) {}
static int16_t gfx_dvd_input(unsigned port, unsigned device, unsigned index, unsigned id)
{ (void)port; (void)device; (void)index; (void)id; return 0; }

void gfx_dvd_player_reap(void)
{
   gfx_dvd_player_t **link = &gfx_dvd_retired;
   while (*link)
   {
      gfx_dvd_player_t *p = *link;
      if (retro_atomic_load_acquire_int(&p->refs) != 1)
      { link = &p->next; continue; }
      *link = p->next;
      sinc_resampler_int16_free(p->resampler);
      free(p->path);
      free(p);
   }
}

void gfx_dvd_player_close(void *player)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)player;
   if (!p) return;
   if (p == gfx_dvd_viewer)
   {
      dvd_media_unload();
      gfx_dvd_viewer = NULL;
   }
   if (p->voice)
      audio_driver_mixer_remove_stream_clocked((unsigned)p->slot, p->voice, p->serial);
   p->thumbnail->dvd_player = NULL;
   p->next = gfx_dvd_retired;
   gfx_dvd_retired = p;
   gfx_dvd_player_reap();
}

bool gfx_dvd_player_open(gfx_thumbnail_t *thumbnail, const char *path)
{
   gfx_dvd_player_t *p;
   audio_mixer_sound_t *sound;
   audio_mixer_stream_params_t params;
   unsigned rate;
   bool s16;
   const char *requested = path;
#if defined(_WIN32) && !defined(__WINRT__)
   char physical[32];
   if (path && path[0] && path[1] == ':'
         && string_is_equal_noncase(path_get_extension(path), "ifo"))
   {
      char root[4];
      root[0] = path[0]; root[1] = ':'; root[2] = '\\'; root[3] = '\0';
      if (GetDriveTypeA(root) == DRIVE_CDROM)
      {
         strcpy(physical, "cdrom://G:/drive.iso");
         physical[8] = path[0];
         path = physical;
      }
   }
#endif
   if (!thumbnail || !path || gfx_dvd_viewer || dvd_media_active()
         || !audio_driver_mixer_prepare_format(&rate, &s16)
         || rate < 8000 || rate > 192000)
      return false;
   p = (gfx_dvd_player_t*)calloc(1, sizeof(*p));
   if (!p) return false;
   p->path = strdup(requested);
   if (!p->path) { free(p); return false; }
   p->thumbnail = thumbnail;
   p->output_rate = rate;
   p->slot = -1;
   retro_atomic_store_relaxed_int(&p->refs, 1);
   gfx_thumbnail_live_begin(thumbnail, gfx_dvd_player_close, p);
   thumbnail->dvd_player = p;
   gfx_dvd_viewer = p;
   if (!dvd_media_load(path, gfx_dvd_environment)) goto fail;
   retro_atomic_fetch_add_int(&p->refs, 1);
   sound = audio_mixer_load_pcm_source(p, gfx_dvd_pcm_begin, gfx_dvd_pcm_end, gfx_dvd_pcm_release);
   if (!sound) { gfx_dvd_pcm_release(p); goto fail; }
   memset(&params, 0, sizeof(params));
   params.basename = p->path;
   params.volume = 1.0f;
   params.type = AUDIO_MIXER_TYPE_PCM_SOURCE;
   params.state = AUDIO_STREAM_STATE_PLAYING;
   params.stream_type = AUDIO_STREAM_TYPE_USER;
   params.slot_selection_type = AUDIO_MIXER_SLOT_SELECTION_AUTOMATIC;
   params.out_slot = &p->slot;
   if (!audio_driver_mixer_add_prepared_stream(&params, sound, &p->voice, &p->serial))
      goto fail;
   RARCH_LOG("[DVD viewer] Opened %s through the menu media player.\n", path);
   return true;
fail:
   gfx_thumbnail_reset(thumbnail);
   return false;
}

void gfx_dvd_player_poll(gfx_thumbnail_t *thumbnail, int64_t now)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)thumbnail->dvd_player;
   unsigned steps = 0;
   gfx_dvd_player_reap();
   if (!p || p != gfx_dvd_viewer) return;
   if (!p->next_tick || now - p->next_tick > 100000)
   {
      p->next_tick = now;
      p->tick_fraction = 0;
   }
   while (now >= p->next_tick && steps++ < 6)
   {
      dvd_media_run(gfx_dvd_environment, gfx_dvd_video, gfx_dvd_audio, gfx_dvd_poll, gfx_dvd_input);
      p->tick_fraction += 40;
      p->next_tick += 1000000 / 60 + p->tick_fraction / 60;
      p->tick_fraction %= 60;
   }
}

static bool gfx_dvd_state(void *user, int64_t now, gfx_media_playback_state_t *out)
{
   dvd_media_state_t state;
   (void)now;
   if (user != gfx_dvd_viewer || !dvd_media_state(&state)) return false;
   memset(out, 0, sizeof(*out));
   out->position_us = state.position_ticks * 100 / 9;
   out->duration_us = state.duration_ticks * 100 / 9;
   out->seek_target_us = state.seek_target_ticks * 100 / 9;
   out->seekable = state.seekable;
   out->seeking = state.seeking;
   out->seek_failed = state.seek_failed;
   out->cadence_num = state.rate_num;
   out->cadence_den = state.rate_den;
   out->dims = VIDEO_SCALE_PACK(state.width, state.height);
   out->paused = state.paused;
   return true;
}
static bool gfx_dvd_seek(void *user, int64_t target, int64_t now)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)user;
   (void)now;
   if (p != gfx_dvd_viewer || target < 0 ||
       !dvd_media_seek((uint64_t)target * 9 / 100)) return false;
   retro_atomic_store_release_size(&p->discard_before,
         retro_atomic_load_acquire_size(&p->write));
   retro_atomic_fetch_add_int(&p->discard_sequence, 1);
   return true;
}

static bool gfx_dvd_pause(void *user, bool paused, int64_t now)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)user;
   size_t serial;
   (void)now;
   if (p != gfx_dvd_viewer
         || !audio_mixer_voice_clock(p->voice, NULL, NULL, &serial)
         || serial != p->serial || !dvd_media_pause(paused)) return false;
   audio_mixer_voice_set_paused(p->voice, paused);
   return true;
}
static bool gfx_dvd_command(void *user, unsigned buttons)
{ return user == gfx_dvd_viewer && dvd_media_command(buttons); }
static bool gfx_dvd_step(void *user, int direction)
{ return gfx_dvd_command(user, 1u << (direction < 0 ? RETRO_DEVICE_ID_JOYPAD_L : RETRO_DEVICE_ID_JOYPAD_R)); }
const char *gfx_dvd_player_path(const void *player)
{
   return player ? ((const gfx_dvd_player_t*)player)->path : NULL;
}
void gfx_dvd_player_target(gfx_thumbnail_t *thumbnail, gfx_media_target_t *target)
{
   gfx_dvd_player_t *p = (gfx_dvd_player_t*)thumbnail->dvd_player;
   target->user = p;
   target->identity = p;
   target->source_path = p->path;
   target->state = gfx_dvd_state;
   target->pause = gfx_dvd_pause;
   target->seek = gfx_dvd_seek;
   target->step = gfx_dvd_step;
   target->navigation_user = p;
   target->dvd_command = gfx_dvd_command;
   target->directions = 3;
}
