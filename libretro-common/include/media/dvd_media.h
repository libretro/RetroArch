/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVD_MEDIA_H
#define DVD_MEDIA_H
#include <stddef.h>
#include <libretro.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
/* Blocking metadata-only classification for content setup, never retro_run.
 * Does not authenticate CSS, decode video, or alter the active player. */
bool dvd_media_probe(const char *path);
bool dvd_media_load(const char *path, retro_environment_t environment);
/* External core modules must use joinable navigation playback and call
 * shutdown before unloading their code. Setup/shutdown may block; never
 * call them from retro_run. Reset by shutting down and loading again.
 * Linear-worker replacement shortcuts are disabled in this mode. */
bool dvd_media_load_joinable(const char *path, retro_environment_t environment);
void dvd_media_shutdown(void);
bool dvd_media_active(void);
/* Frontend-thread controls for non-core consumers of the shared player.
 * Button bits use RETRO_DEVICE_ID_JOYPAD_*; commands are bounded and may
 * be refused while a route is changing. Never call from an audio thread. */
bool dvd_media_command(unsigned buttons);
/* Zero-based choices from the presented title. Subtitle zero means Off.
 * An unavailable selection is reported as (unsigned)-1. */
enum dvd_media_choice { DVD_MEDIA_AUDIO, DVD_MEDIA_SUBTITLE, DVD_MEDIA_CHAPTER };
unsigned dvd_media_choice_revision(void);
unsigned dvd_media_choices(enum dvd_media_choice kind, unsigned *selected);
bool dvd_media_choice_label(enum dvd_media_choice kind, unsigned index,
      char *label, size_t size);
bool dvd_media_select(enum dvd_media_choice kind, unsigned index);
bool dvd_media_pause(bool paused);
bool dvd_media_seek(uint64_t ticks);
typedef struct dvd_media_state
{
   uint64_t position_ticks, duration_ticks;
   uint64_t seek_target_ticks;
   unsigned width, height, sample_rate;
   unsigned rate_num, rate_den;
   unsigned title, chapter, domain;
   int result;
   bool paused;
   bool seekable, seeking, seek_failed;
} dvd_media_state_t;
bool dvd_media_state(dvd_media_state_t *state);
void dvd_media_unload(void);
void dvd_media_reset(void);
void dvd_media_av_info(struct retro_system_av_info *info);
void dvd_media_run(retro_environment_t environment, retro_video_refresh_t video,
                   retro_audio_sample_batch_t audio, retro_input_poll_t poll,
                   retro_input_state_t input);
RETRO_END_DECLS
#endif
