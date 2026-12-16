/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_DVD_PLAYER_H
#define GFX_DVD_PLAYER_H
#include "gfx_thumbnail.h"
struct gfx_media_target;
RETRO_BEGIN_DECLS
bool gfx_dvd_player_candidate(const char *path);
bool gfx_dvd_player_open(gfx_thumbnail_t *thumbnail, const char *path);
void gfx_dvd_player_poll(gfx_thumbnail_t *thumbnail, int64_t now);
void gfx_dvd_player_target(gfx_thumbnail_t *thumbnail, struct gfx_media_target *target);
void gfx_dvd_player_close(void *player);
/* Borrowed until close. */
const char *gfx_dvd_player_path(const void *player);
void gfx_dvd_player_reap(void);
RETRO_END_DECLS
#endif
