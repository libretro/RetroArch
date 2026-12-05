/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../../gfx/gfx_music_gpu.c"

static gfx_display_t display;
static gfx_display_ctx_driver_t driver;
static video_driver_state_t video;
static video_poke_interface_t poke;
#ifdef HAVE_THREADS
static video_thread_async_load_t *posted;
static bool allow_post = true;
#endif
static unsigned holds, textures, meshes, rasters, updates, frees;
static bool fail_load;
static int marker;
static bool lend_enabled, lend_busy;
static enum video_texture_update update_result = VIDEO_TEXTURE_UPDATE_DONE;
static uint32_t lent_pixels[640 * 368];
static uint32_t *render_pixels;
static size_t render_pitch;
static void *lend(void *data, uintptr_t texture, unsigned slot, size_t pitch, size_t *out_pitch)
{
   assert(data == &marker && texture && slot < 2 && pitch == 640 * 4 && out_pitch);
   if (!lend_enabled || lend_busy) return NULL;
   *out_pitch = pitch + 32;
   return lent_pixels;
}
static bool lend_ready(void *data, uintptr_t texture, unsigned slot)
{
   assert(data == &marker && texture && slot < 2);
   return !lend_busy;
}

gfx_display_t *disp_get_ptr(void) { return &display; }
video_driver_state_t *video_state_get_ptr(void) { return &video; }
#ifdef HAVE_THREADS
bool video_thread_async_post(video_thread_async_load_t *node)
{
   if (!allow_post) return false;
   assert(!posted); posted = node; return true;
}
#endif
#ifdef HAVE_THREADS
bool video_thread_async_retire(video_thread_async_load_t *node)
{ return video_thread_async_post(node); }
#endif
static void retain(void *owner) { assert(owner == &marker); holds++; }
static void release(void *owner) { assert(owner == &marker && holds); holds--; }
static uintptr_t load(void *data, void *image, bool threaded, enum texture_filter_type filter)
{
   const struct texture_image *ti = (const struct texture_image*)image;
   (void)filter;
   assert(data == &marker && !threaded && ti->pixels && ti->width && ti->height);
   if (fail_load) return 0;
   textures++; return textures;
}
static void unload(void *data, bool threaded, uintptr_t texture)
{
   assert(data == &marker && !threaded && texture && texture <= textures);
   frees++;
}
static enum video_texture_update update(void *data, uintptr_t texture,
      const struct texture_image *image, bool threaded)
{
   assert(data == &marker && texture && image->pixels && !threaded);
   updates++; return update_result;
}
#ifdef HAVE_THREADS
static void finish(bool run)
{
   video_thread_async_load_t *node = posted;
   const video_thread_async_job_t *job;
   uintptr_t result = 0;
   assert(node); posted = NULL;
   job = (const video_thread_async_job_t*)node->img;
   if (run) result = job->run(video.data, video.poke, job->user);
   node->done(node->user, result);
}
#endif
bool gfx_music_visualizer_render(gfx_music_visualizer_t *v, uint32_t *pixels,
      size_t pitch, unsigned dims, bool rgba, int64_t now, bool paused)
{
   (void)rgba; (void)now; (void)paused;
   assert(v == (gfx_music_visualizer_t*)&marker && pixels && pitch && dims);
   render_pixels = pixels; render_pitch = pitch;
   rasters++; return true;
}
void gfx_music_visualizer_invalidate(gfx_music_visualizer_t *v)
{ assert(v == (gfx_music_visualizer_t*)&marker); }
bool gfx_music_visualizer_mesh(gfx_music_visualizer_t *v, unsigned dims, int64_t now,
      bool paused, gfx_display_mesh_sink_t sink, void *user)
{
   gfx_display_mesh_stream_t stream;
   (void)now; (void)paused;
   assert(v == (gfx_music_visualizer_t*)&marker && dims);
   memset(&stream, 0, sizeof(stream));
   meshes++; return sink(user, &stream);
}
void gfx_display_mesh_stream_draw(gfx_display_t *d, void *data, unsigned dims,
      const gfx_display_mesh_stream_t *stream, const gfx_display_mesh_draw_t *draw)
{
   assert(d == &display && data == &marker && dims && stream && draw);
   assert(draw->texture && draw->mvp[15] == 1.0f);
}
bool gfx_display_draw_media_shader(gfx_display_ctx_driver_t *ctx, void *data,
      uintptr_t texture, unsigned source, unsigned output, unsigned pos, unsigned dims)
{
   (void)pos;
   assert(ctx == &driver && data == &marker && texture && source && output && dims);
   return true;
}
void gfx_display_draw_quad(gfx_display_t *d, void *data, unsigned output,
      int x, int y, unsigned dims, unsigned ref, float *color, uintptr_t *texture)
{
   (void)x; (void)y;
   assert(d == &display && data == &marker && output && dims && ref && color && *texture);
}
/* The legacy fixture keeps the new sink disabled unless explicitly exercised. */
static bool spectrum_enabled;
static gfx_music_spectrum_t spectrum_frame;
static unsigned row_uploads, grid_writes, deform_draws;
static enum video_texture_update row_result = VIDEO_TEXTURE_UPDATE_DONE;
static uint8_t spectrum_rows[4 * GFX_MUSIC_SPECTRUM_STRIDE];
bool gfx_music_visualizer_spectrum(gfx_music_visualizer_t *v, unsigned dims,
      int64_t now, bool paused, gfx_music_spectrum_sink_t sink, void *user)
{
   (void)v; (void)now; (void)paused;
   if (!spectrum_enabled) return false;
   spectrum_frame.dims = dims;
   return sink(user, &spectrum_frame);
}
unsigned gfx_music_visualizer_grid(unsigned dims, bool lod, gfx_display_mesh_vertex_t *vertices)
{
   (void)dims; (void)lod;
   if (vertices) { memset(vertices, 0, 3 * sizeof(*vertices)); grid_writes++; }
   return 3;
}
gfx_display_mesh_t *gfx_display_mesh_create(const gfx_display_mesh_desc_t *desc)
{
   gfx_display_mesh_t *mesh = (gfx_display_mesh_t*)calloc(1, sizeof(*mesh) + desc->vertex_count * sizeof(*mesh->vertices));
   assert(mesh); mesh->vertices = (gfx_display_mesh_vertex_t*)(mesh + 1);
   mesh->vertex_count = desc->vertex_count; mesh->id = grid_writes + 1;
   return mesh;
}
void gfx_display_mesh_free(gfx_display_mesh_t *mesh) { free(mesh); }
bool gfx_display_music_mesh_draw(gfx_display_t *d, void *data, unsigned dims,
      const gfx_display_mesh_t *mesh, const gfx_display_mesh_draw_t *draw)
{
   assert(d == &display && data == &marker && dims && mesh->music && draw->texture);
   assert(mesh->music[3] == 1.0f); deform_draws++; return true;
}
static enum video_texture_update upload_row(void *data, uintptr_t texture,
      unsigned row, const void *pixels)
{
   const uint8_t *p = (const uint8_t*)pixels;
   assert(data == &marker && texture && row < 256);
   assert(p >= spectrum_rows && p < spectrum_rows + sizeof(spectrum_rows));
   if (row_result == VIDEO_TEXTURE_UPDATE_DONE) row_uploads++;
   return row_result;
}
static void deformation(void)
{
   gfx_music_gpu_t *scene = gfx_music_gpu_create((gfx_music_visualizer_t*)&marker, &marker, retain, release);
   uintptr_t texture;
   unsigned dims = VIDEO_SCALE_PACK(640, 360), old_meshes = meshes;
   assert(scene);
   assert(gfx_music_gpu_tick(scene, dims, false, false, false, &texture) == 1);
   spectrum_enabled = true; driver.music_upload_row = upload_row;
   memset(&spectrum_frame, 0, sizeof(spectrum_frame));
   spectrum_frame.first = spectrum_rows; spectrum_frame.second = spectrum_rows + 2 * GFX_MUSIC_SPECTRUM_STRIDE;
   spectrum_frame.first_bytes = 2 * GFX_MUSIC_SPECTRUM_STRIDE;
   spectrum_frame.bytes = sizeof(spectrum_rows); spectrum_frame.latest = 4; spectrum_frame.head = 3;
   spectrum_frame.lod = true;
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 4 && grid_writes == 1 && deform_draws == 1 && meshes == old_meshes);
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 4 && grid_writes == 1 && deform_draws == 2);
   spectrum_frame.latest++; spectrum_frame.head++;
   /* Upload batches execute before the render pass: a second draw carrying
    * the same frame timestamp must not overwrite the first draw's history. */
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 4 && meshes == old_meshes + 1);
   row_result = VIDEO_TEXTURE_UPDATE_DROPPED;
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 4 && meshes == old_meshes + 2 && !scene->deform_disabled);
   row_result = VIDEO_TEXTURE_UPDATE_DONE; spectrum_frame.lod = false;
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 5 && grid_writes == 2 && deform_draws == 3);
   gfx_music_gpu_lost();
   assert(!scene->spectrum_sequence && !scene->deformed && !scene->deform_disabled && !scene->grid);
   assert(gfx_music_gpu_tick(scene, dims, false, false, false, &texture) == -1);
   gfx_music_gpu_retire(scene); gfx_music_gpu_reap(); assert(!holds);
   scene = gfx_music_gpu_create((gfx_music_visualizer_t*)&marker, &marker, retain, release);
   assert(scene && gfx_music_gpu_tick(scene, dims, false, false, false, &texture) == 1);
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(row_uploads == 9 && grid_writes == 3);
   spectrum_frame.latest++; row_result = VIDEO_TEXTURE_UPDATE_REFUSED;
   display.frame_time++;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1, false));
   assert(scene->deform_disabled && row_uploads == 9);
   gfx_music_gpu_retire(scene); gfx_music_gpu_reap(); assert(!holds);
   spectrum_enabled = false; driver.music_upload_row = NULL;
}
static gfx_music_gpu_t *create(void)
{
   return gfx_music_gpu_create((gfx_music_visualizer_t*)&marker, &marker, retain, release);
}
static uintptr_t ready(gfx_music_gpu_t *scene)
{
   uintptr_t texture;
   assert(gfx_music_gpu_tick(scene, VIDEO_SCALE_PACK(640, 360), false, false, false, &texture) == 1);
   assert(texture); return texture;
}
int main(void)
{
   gfx_music_gpu_t *scene;
   uintptr_t texture = 0;
   unsigned dims = VIDEO_SCALE_PACK(640, 360), i;
   memset(&display, 0, sizeof(display));
   driver.handles_vertex_strip = true;
   display.dispctx = &driver;
   video.data = &marker; video.poke = &poke;
   poke.load_texture = load; poke.unload_texture = unload; poke.update_texture = update;
   poke.texture_lend = lend; poke.texture_lend_ready = lend_ready;
   deformation();
   textures = frees = meshes = rasters = updates = 0;
   scene = create(); assert(scene && holds == 1);
   texture = ready(scene);
   assert(!gfx_music_gpu_draw(&display, &textures, dims, texture, 0, dims, 1.0f, true));
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   assert(meshes == 1 && !rasters);
   display.media_shader_active = true;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   assert(rasters == 1);
   lend_enabled = true;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   assert(updates == 1 && render_pixels == lent_pixels && render_pitch == 640 * 4 + 32);
   lend_busy = true;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   assert(render_pixels != lent_pixels && render_pitch == 640 * 4);
   lend_busy = false;
   update_result = VIDEO_TEXTURE_UPDATE_REFUSED;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   assert(render_pixels != lent_pixels && render_pitch == 640 * 4);
   update_result = VIDEO_TEXTURE_UPDATE_DROPPED;
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, true));
   update_result = VIDEO_TEXTURE_UPDATE_DONE;
   lend_enabled = false;
   display.media_shader_active = false;
   gfx_music_gpu_hold(scene);
   gfx_music_gpu_retire(scene);
   gfx_music_gpu_reap();
   assert(holds == 1 && gfx_music_gpu_registry == scene);
   assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, false));
   assert(retro_atomic_load_acquire_int(&scene->options) & MUSIC_GPU_PAUSED);
   gfx_music_gpu_retire(scene); gfx_music_gpu_reap(); assert(!holds && !gfx_music_gpu_registry);
#ifdef HAVE_THREADS
   video.thread_wrapper_active = true;
   for (i = 0; i < 16; i++)
   {
      scene = create(); assert(scene && posted && holds == 1);
      assert(!gfx_music_gpu_tick(scene, dims, false, false, false, &texture) && !texture);
      if (i & 1) gfx_music_gpu_retire(scene);
      finish(true);
      if (!(i & 1))
      {
         texture = ready(scene);
         assert(gfx_music_gpu_draw(&display, &marker, dims, texture, 0, dims, 1.0f, false));
         gfx_music_gpu_retire(scene);
      }
      gfx_music_gpu_reap();
      if (i & 1) assert(!posted && !holds && !gfx_music_gpu_registry);
      else
      {
         assert(posted && holds == 1);
         finish(true); gfx_music_gpu_reap(); assert(!holds && !gfx_music_gpu_registry);
      }
   }
   scene = create(); gfx_music_gpu_retire(scene); finish(false); gfx_music_gpu_reap(); assert(!holds);
   scene = create(); finish(true); ready(scene);
   gfx_music_gpu_lost();
   assert(gfx_music_gpu_tick(scene, dims, false, false, false, &texture) < 0 && !texture);
   gfx_music_gpu_retire(scene); gfx_music_gpu_reap(); assert(!holds);
   scene = create(); finish(true); gfx_music_gpu_retire(scene);
   gfx_music_gpu_reap(); assert(posted);
   gfx_music_gpu_lost(); finish(false); gfx_music_gpu_reap(); assert(!holds);
   allow_post = false; assert(!create() && !holds); allow_post = true;
   video.thread_wrapper_active = false;
#else
   (void)i;
#endif
   fail_load = true; scene = create(); assert(scene);
   assert(gfx_music_gpu_tick(scene, dims, false, false, false, &texture) < 0);
   gfx_music_gpu_retire(scene); gfx_music_gpu_reap(); assert(!holds);
   assert(frees == textures && !gfx_music_gpu_retired && !gfx_music_gpu_registry);
   puts("PASS: GPU scene lends, shader fallback, async close/reset/drop and main-owner retirement");
   return 0;
}
