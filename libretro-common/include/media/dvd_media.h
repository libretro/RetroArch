/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVD_MEDIA_H
#define DVD_MEDIA_H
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
void dvd_media_unload(void);
void dvd_media_reset(void);
void dvd_media_av_info(struct retro_system_av_info *info);
void dvd_media_run(retro_environment_t environment, retro_video_refresh_t video,
                   retro_audio_sample_batch_t audio, retro_input_poll_t poll,
                   retro_input_state_t input);
RETRO_END_DECLS
#endif
