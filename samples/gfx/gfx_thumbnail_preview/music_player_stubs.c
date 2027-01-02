#include <stdlib.h>
#include "../../../gfx/gfx_music_player.h"
#include "../../../gfx/gfx_music_gpu.h"

/* Preview requests must never create a fullscreen music session. */
gfx_music_player_t *gfx_music_player_new(const char *path)
{ (void)path; abort(); return NULL; }
void gfx_music_player_reap(void) { }
void gfx_music_player_close(gfx_music_player_t *p) { if (p) abort(); }
void gfx_music_player_poll(gfx_music_player_t *p, gfx_thumbnail_t *thumbnail,
      unsigned dims, int64_t now_us)
{ (void)thumbnail; (void)dims; (void)now_us; if (p) abort(); }
bool gfx_music_player_take_completed(gfx_music_player_t *p) { if (p) abort(); return false; }
void gfx_music_player_set_level(gfx_music_player_t *p, unsigned percent)
{ (void)percent; if (p) abort(); }
bool gfx_music_player_pause(gfx_music_player_t *p, bool paused)
{ (void)paused; if (p) abort(); return false; }
bool gfx_music_player_seek(gfx_music_player_t *p, int64_t target)
{ (void)target; if (p) abort(); return false; }
bool gfx_music_player_state(gfx_music_player_t *p, gfx_media_playback_state_t *state)
{ (void)state; if (p) abort(); return false; }
const char *gfx_music_player_path(const gfx_music_player_t *p)
{ if (p) abort(); return NULL; }
bool gfx_music_player_render(gfx_music_player_t *p, uint32_t *pixels, size_t pitch,
      unsigned dims, bool rgba, int64_t now_us)
{ (void)pixels; (void)pitch; (void)dims; (void)rgba; (void)now_us; if (p) abort(); return false; }
unsigned gfx_music_visualizer_pick_dims(unsigned resolution, unsigned menu_dims)
{ (void)resolution; (void)menu_dims; abort(); return 0; }
void gfx_music_player_invalidate(gfx_music_player_t *p) { if (p) abort(); }

void gfx_music_gpu_retire(gfx_music_gpu_t *scene) { if (scene) abort(); }
bool gfx_music_gpu_draw(gfx_display_t *display, void *data, unsigned output,
      uintptr_t texture, unsigned pos, unsigned dims, float alpha, bool shader)
{
   (void)display; (void)data; (void)output; (void)texture; (void)pos;
   (void)dims; (void)alpha; (void)shader; return false;
}
