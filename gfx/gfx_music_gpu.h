#ifndef GFX_MUSIC_GPU_H
#define GFX_MUSIC_GPU_H
#include "gfx_display.h"
#include "gfx_music_visualizer.h"
RETRO_BEGIN_DECLS
typedef struct gfx_music_gpu gfx_music_gpu_t;
/* Main owner. A scene retains its producer through render-owner retirement. */
gfx_music_gpu_t *gfx_music_gpu_create(gfx_music_visualizer_t *visualizer,
      void *owner, void (*retain)(void*), void (*release)(void*));
/* -1: failed/lost, 0: creation pending, 1: ready. */
int gfx_music_gpu_tick(gfx_music_gpu_t *scene, unsigned dims, bool paused,
      bool rgba, bool fixed, uintptr_t *texture);
/* Main owner: the displayed thumbnail retains the previous scene through replacement. */
void gfx_music_gpu_hold(gfx_music_gpu_t *scene);
void gfx_music_gpu_retire(gfx_music_gpu_t *scene);
void gfx_music_gpu_reap(void);
/* Render owner only. True also handles a scene whose upload was dropped. */
bool gfx_music_gpu_draw(gfx_display_t *display, void *data, unsigned video_dims,
      uintptr_t texture, unsigned pos, unsigned dims, float alpha, bool shader);
void gfx_music_gpu_lost(void);
RETRO_END_DECLS
#endif
