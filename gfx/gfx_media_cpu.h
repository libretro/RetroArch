#ifndef GFX_MEDIA_CPU_H
#define GFX_MEDIA_CPU_H

#include "gfx_anim_preview.h"
#include "gfx_media_player.h"

typedef struct gfx_media_cpu gfx_media_cpu_t;
/* The polling thread consumes these pixels before returning. It must
 * not retain frame/pixels or publish them to a render thread. */
typedef bool (*gfx_media_cpu_present_t)(void *user,
      const video_player_frame_t *frame);

RETRO_BEGIN_DECLS

/* Takes session ownership on success only; use a software-open session. */
gfx_media_cpu_t *gfx_media_cpu_new(gfx_anim_preview_t *session,
      gfx_media_cpu_present_t present, void *user, unsigned flags);
#if defined(HAVE_MENU) && defined(HAVE_AUDIOMIXER)
/* Visualizer frames of packed size @dims. */
gfx_media_cpu_t *gfx_media_cpu_new_music(const char *path,
      gfx_media_cpu_present_t present, void *user, unsigned dims);
/* Frames from the next poll on are of packed size @dims. */
struct gfx_music_player *gfx_media_cpu_music(gfx_media_cpu_t *player);
void gfx_media_cpu_set_music_dims(gfx_media_cpu_t *player, unsigned dims);
#endif
/* Before the first poll: the caller keeps no more of a frame than fits
 * packed size @dims (it scales them down to that itself).  A larger
 * 8-bit 4:2:0 frame is then decoded as its planes and handed over made
 * into pixels that fit @dims, keeping its shape - not converted whole
 * to be sampled down.  0: frames at their own size. */
void gfx_media_cpu_set_cap(gfx_media_cpu_t *player, unsigned dims);
enum video_player_state gfx_media_cpu_poll(gfx_media_cpu_t *player,
      int64_t wall_us);
bool gfx_media_cpu_set_repeat(gfx_media_cpu_t *player, bool repeat);
bool gfx_media_cpu_completed(gfx_media_cpu_t *player);
bool gfx_media_cpu_take_completed(gfx_media_cpu_t *player);
bool gfx_media_cpu_pause(gfx_media_cpu_t *player, bool paused, int64_t wall_us);
bool gfx_media_cpu_seek(gfx_media_cpu_t *player, int64_t target_us,
      unsigned mix_rate, bool s16, int64_t wall_us);
const gfx_anim_preview_t *gfx_media_cpu_session(const gfx_media_cpu_t *player);
bool gfx_media_cpu_request_audio(gfx_media_cpu_t *player, int index);
bool gfx_media_cpu_select_audio(gfx_media_cpu_t *player, int index,
      unsigned mix_rate, bool s16, int64_t wall_us);
bool gfx_media_cpu_state(gfx_media_cpu_t *player, int64_t wall_us,
      gfx_media_playback_state_t *state);
/* Nonblocking. False retains everything until a later call succeeds.
 * The callback user remains alive until this returns true. */
bool gfx_media_cpu_free(gfx_media_cpu_t *player);

/* Main thread: detach the callback and transfer ownership immediately.
 * Reap from the preview pump, and after the shared worker is stopped. */
void gfx_media_cpu_retire(gfx_media_cpu_t *player);
void gfx_media_cpu_reap(void);

RETRO_END_DECLS

#endif
