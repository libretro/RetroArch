/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DVD_MEDIA_H
#define DVD_MEDIA_H
#include <libretro.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
bool dvd_media_load(const char *path, retro_environment_t environment);
bool dvd_media_active(void);
void dvd_media_unload(void);
void dvd_media_reset(void);
void dvd_media_av_info(struct retro_system_av_info *info);
void dvd_media_run(retro_environment_t environment, retro_video_refresh_t video,
                   retro_audio_sample_batch_t audio, retro_input_poll_t poll,
                   retro_input_state_t input);
RETRO_END_DECLS
#endif
