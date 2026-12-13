/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_MUSIC_VISUALIZER_H
#define GFX_MUSIC_VISUALIZER_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
#include "gfx_mesh_types.h"

/* The fixed internal resolution choice. */
#define GFX_MUSIC_VISUALIZER_WIDTH 640
#define GFX_MUSIC_VISUALIZER_HEIGHT 360
/* Largest size Auto picks, per axis and in pixels. */
#define GFX_MUSIC_VISUALIZER_MAX_DIM 4096
#define GFX_MUSIC_VISUALIZER_MAX_PIXELS (3840u * 2160u)

/* media_player_visualizer_resolution */
enum gfx_music_visualizer_resolution
{
   GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO = 0,
   GFX_MUSIC_VISUALIZER_RESOLUTION_640X360,
   GFX_MUSIC_VISUALIZER_RESOLUTION_LAST
};

typedef struct gfx_music_visualizer gfx_music_visualizer_t;

#define GFX_MUSIC_SPECTRUM_WIDTH 484u
#define GFX_MUSIC_SPECTRUM_ROWS 256u
#define GFX_MUSIC_SPECTRUM_STRIDE 2048u
/* Display-owner loan, valid only during the synchronous sink call. */
typedef struct gfx_music_spectrum
{
   const uint8_t *first, *second;
   size_t first_bytes, bytes, head, latest;
   float fraction;
   unsigned dims;
   bool lod;
} gfx_music_spectrum_t;
typedef bool (*gfx_music_spectrum_sink_t)(void *user,
      const gfx_music_spectrum_t *spectrum);


RETRO_BEGIN_DECLS

/* The packed size (VIDEO_SCALE_PACK) to render at for @resolution when
 * the menu draws at @menu_dims: Auto takes the menu's size, scaled down
 * with its aspect kept when it is past the limits above. */
unsigned gfx_music_visualizer_pick_dims(unsigned resolution, unsigned menu_dims);

/* Create/free/reset only while producer and consumer are quiescent. */
gfx_music_visualizer_t *gfx_music_visualizer_new(void);
void gfx_music_visualizer_free(gfx_music_visualizer_t *visualizer);
void gfx_music_visualizer_reset(gfx_music_visualizer_t *visualizer);
/* Display consumer only: retry a dropped upload into the next writable slot. */
void gfx_music_visualizer_invalidate(gfx_music_visualizer_t *visualizer);
/* Publish options without modifying a renderer that may be on another thread. */
void gfx_music_visualizer_set_lod(gfx_music_visualizer_t *visualizer, bool enabled);
/* One audio producer: borrow stereo PCM for this call, before mixing. */
void gfx_music_visualizer_feed(gfx_music_visualizer_t *visualizer,
      const void *samples, size_t frames, bool floating, unsigned rate);
/* One display consumer: write a lent surface slot of packed size @dims,
 * honouring its pitch. Interpolate the 60 Hz audio spectra at the carried
 * frame time; pause freezes motion. No clock reads or history copies.
 * False means unchanged output or invalid destination; pixels stay untouched. */
bool gfx_music_visualizer_render(gfx_music_visualizer_t *visualizer,
      uint32_t *pixels, size_t pitch, unsigned dims, bool rgba,
      int64_t now_us, bool paused);

/* One display consumer, as render(): retain the spectrum loan until the
 * sink has consumed its measured triangle stream. Geometry is clipped to
 * the packed-size viewport and expressed in clip space. */
bool gfx_music_visualizer_mesh(gfx_music_visualizer_t *visualizer,
      unsigned dims, int64_t now_us, bool paused,
      gfx_display_mesh_sink_t sink, void *user);

bool gfx_music_visualizer_spectrum(gfx_music_visualizer_t *visualizer,
      unsigned dims, int64_t now_us, bool paused,
      gfx_music_spectrum_sink_t sink, void *user);
/* Immutable cell parameters: NULL measures, otherwise writes that count. */
unsigned gfx_music_visualizer_grid(unsigned dims, bool lod,
      gfx_display_mesh_vertex_t *vertices);

RETRO_END_DECLS
#endif
