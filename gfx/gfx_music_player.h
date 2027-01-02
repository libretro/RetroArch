#ifndef GFX_MUSIC_PLAYER_H
#define GFX_MUSIC_PLAYER_H
#include "gfx_thumbnail.h"

typedef struct gfx_music_player gfx_music_player_t;
/* Main thread. Close retires asynchronously; reap during ticks and teardown. */
gfx_music_player_t *gfx_music_player_new(const char *path);
/* One paused successor per folder queue. The offer is borrowed only
 * until claimed by the matching open or withdrawn by that queue. */
bool gfx_music_player_near_end(gfx_music_player_t *player);
gfx_music_player_t *gfx_music_player_prepare_next(const char *path);
void gfx_music_player_link(gfx_music_player_t *player, gfx_music_player_t *next);
void gfx_music_player_offer(gfx_music_player_t **next);
void gfx_music_player_close(gfx_music_player_t *player);
void gfx_music_player_reap(void);
/* Render at packed size @dims and the carried frame time @now_us. */
void gfx_music_player_poll(gfx_music_player_t *player, gfx_thumbnail_t *thumbnail,
      unsigned dims, int64_t now_us);
bool gfx_music_player_render(gfx_music_player_t *player,
      uint32_t *pixels, size_t pitch, unsigned dims, bool rgba, int64_t now_us);
void gfx_music_player_invalidate(gfx_music_player_t *player);
bool gfx_music_player_take_completed(gfx_music_player_t *player);
bool gfx_music_player_pause(gfx_music_player_t *player, bool paused);
void gfx_music_player_set_level(gfx_music_player_t *player, unsigned percent);
bool gfx_music_player_seek(gfx_music_player_t *player, int64_t target_us);
bool gfx_music_player_state(gfx_music_player_t *player,
      gfx_media_playback_state_t *state);
const char *gfx_music_player_path(const gfx_music_player_t *player);
#endif
