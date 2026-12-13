/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>
#include <retro_atomic.h>
#include "gfx_music_gpu.h"
#include "video_thread_wrapper.h"

#define MUSIC_GPU_PAUSED 1
#define MUSIC_GPU_RGBA 2
#define MUSIC_GPU_FIXED 4
#define MUSIC_GPU_CLOSED 8

struct gfx_music_gpu
{
   gfx_music_gpu_t *next, *retired_next;
   gfx_music_visualizer_t *visualizer;
   void *owner;
   void (*release)(void*);
#ifdef HAVE_THREADS
   video_thread_async_load_t node;
   video_thread_async_job_t job;
#endif
   const video_poke_interface_t *poke;
   void *data;
   uintptr_t texture, raster, spectrum;
   gfx_display_mesh_t *grid;
   size_t spectrum_sequence;
   unsigned grid_key;
   retro_time_t deform_frame;
   bool deform_disabled, deformed;
   uint32_t *pixels;
   unsigned raster_dims, references, sent_dims, sent_options;
   retro_atomic_int_t dims, options, lost;
   bool pending, ready;
};

struct gfx_music_gpu_draw
{
   gfx_display_t *display;
   void *data;
   unsigned video_dims;
   gfx_music_gpu_t *scene;
   gfx_display_mesh_draw_t draw;
};

/* Registry: render owner. Retirement queue: main owner. */
static gfx_music_gpu_t *gfx_music_gpu_registry;
static gfx_music_gpu_t *gfx_music_gpu_retired;

static void gfx_music_gpu_dispose(gfx_music_gpu_t *scene)
{
   gfx_music_gpu_t **link = &gfx_music_gpu_registry;
   while (*link && *link != scene) link = &(*link)->next;
   if (*link) *link = scene->next;
   if (scene->poke && scene->poke->unload_texture)
   {
      if (scene->texture) scene->poke->unload_texture(scene->data, false, scene->texture);
      if (scene->raster) scene->poke->unload_texture(scene->data, false, scene->raster);
      if (scene->spectrum) scene->poke->unload_texture(scene->data, false, scene->spectrum);
   }
   scene->texture = scene->raster = scene->spectrum = 0;
   gfx_display_mesh_free(scene->grid);
   scene->grid = NULL;
   scene->spectrum_sequence = 0; scene->deformed = scene->deform_disabled = false;
   scene->poke = NULL;
   scene->data = NULL;
   free(scene->pixels);
   scene->pixels = NULL;
   scene->raster_dims = 0;
}

void gfx_music_gpu_lost(void)
{
   while (gfx_music_gpu_registry)
   {
      gfx_music_gpu_t *scene = gfx_music_gpu_registry;
      gfx_music_gpu_dispose(scene);
      retro_atomic_store_release_int(&scene->lost, 1);
   }
}

static uintptr_t gfx_music_gpu_make(void *data,
      const video_poke_interface_t *poke, void *user)
{
   gfx_music_gpu_t *scene = (gfx_music_gpu_t*)user;
   struct texture_image image;
   uint32_t white = 0xffffffffu;
   if (retro_atomic_load_acquire_int(&scene->options) & MUSIC_GPU_CLOSED) return 0;
   if (!data || !poke || !poke->load_texture || !poke->unload_texture) return 0;
   memset(&image, 0, sizeof(image));
   image.pixels = &white;
   image.width = image.height = 1;
   if (!(scene->texture = poke->load_texture(data, &image, false, TEXTURE_FILTER_NEAREST))) return 0;
   scene->data = data;
   scene->poke = poke;
   scene->next = gfx_music_gpu_registry;
   gfx_music_gpu_registry = scene;
   return 1;
}

static uintptr_t gfx_music_gpu_remove(void *data,
      const video_poke_interface_t *poke, void *user)
{
   gfx_music_gpu_t *scene = (gfx_music_gpu_t*)user;
   (void)data; (void)poke;
   if (!retro_atomic_load_acquire_int(&scene->lost)) gfx_music_gpu_dispose(scene);
   retro_atomic_store_release_int(&scene->lost, 1);
   return 1;
}

static void gfx_music_gpu_done(void *user, uintptr_t result)
{
   gfx_music_gpu_t *scene = (gfx_music_gpu_t*)user;
   scene->pending = false;
   scene->ready = true;
   /* The driver's teardown disposed every registered scene before dropping jobs. */
   if (!result) retro_atomic_store_release_int(&scene->lost, 1);
}

static bool gfx_music_gpu_post(gfx_music_gpu_t *scene, bool remove)
{
   video_driver_state_t *video = video_state_get_ptr();
#ifdef HAVE_THREADS
   if (video->thread_wrapper_active)
   {
      memset(&scene->node, 0, sizeof(scene->node));
      scene->job.run = remove ? gfx_music_gpu_remove : gfx_music_gpu_make;
      scene->job.user = scene;
      scene->node.kind = VIDEO_THREAD_ASYNC_JOB;
      scene->node.img = &scene->job;
      scene->node.user = scene;
      scene->node.done = gfx_music_gpu_done;
      if (!(remove ? video_thread_async_retire(&scene->node)
               : video_thread_async_post(&scene->node))) return false;
      scene->pending = true;
      return true;
   }
#endif
   scene->pending = true;
   gfx_music_gpu_done(scene, remove ? gfx_music_gpu_remove(video->data, video->poke, scene)
         : gfx_music_gpu_make(video->data, video->poke, scene));
   return true;
}

gfx_music_gpu_t *gfx_music_gpu_create(gfx_music_visualizer_t *visualizer,
      void *owner, void (*retain)(void*), void (*release)(void*))
{
   gfx_music_gpu_t *scene;
   gfx_display_ctx_driver_t *driver = disp_get_ptr()->dispctx;
   if (!visualizer || !retain || !release || !driver || !driver->handles_vertex_strip)
      return NULL;
   scene = (gfx_music_gpu_t*)calloc(1, sizeof(*scene));
   if (!scene) return NULL;
   scene->references = 1;
   scene->visualizer = visualizer;
   scene->owner = owner;
   scene->release = release;
   retro_atomic_int_init(&scene->dims, 0);
   retro_atomic_int_init(&scene->options, 0);
   retro_atomic_int_init(&scene->lost, 0);
   retain(owner);
   if (!gfx_music_gpu_post(scene, false))
   {
      release(owner);
      free(scene);
      return NULL;
   }
   return scene;
}

int gfx_music_gpu_tick(gfx_music_gpu_t *scene, unsigned dims, bool paused,
      bool rgba, bool fixed, uintptr_t *texture)
{
   unsigned options = (paused ? MUSIC_GPU_PAUSED : 0) | (rgba ? MUSIC_GPU_RGBA : 0)
      | (fixed ? MUSIC_GPU_FIXED : 0);
   *texture = 0;
   if (scene->sent_dims != dims)
   {
      scene->sent_dims = dims;
      retro_atomic_store_release_int(&scene->dims, (int)dims);
   }
   if (scene->sent_options != options)
   {
      scene->sent_options = options;
      retro_atomic_store_release_int(&scene->options, (int)options);
   }
   if (scene->pending || !scene->ready) return 0;
   if (retro_atomic_load_acquire_int(&scene->lost)) return -1;
   *texture = scene->texture;
   return *texture ? 1 : -1;
}

void gfx_music_gpu_hold(gfx_music_gpu_t *scene)
{
   scene->references++;
}

void gfx_music_gpu_retire(gfx_music_gpu_t *scene)
{
   if (--scene->references)
   {
      scene->sent_options |= MUSIC_GPU_PAUSED;
      retro_atomic_fetch_or_int(&scene->options, MUSIC_GPU_PAUSED);
      return;
   }
   retro_atomic_fetch_or_int(&scene->options, MUSIC_GPU_CLOSED);
   scene->retired_next = gfx_music_gpu_retired;
   gfx_music_gpu_retired = scene;
}

void gfx_music_gpu_reap(void)
{
   gfx_music_gpu_t **link = &gfx_music_gpu_retired;
   while (*link)
   {
      gfx_music_gpu_t *scene = *link;
      if (!scene->pending && !retro_atomic_load_acquire_int(&scene->lost))
      {
         if (scene->texture) gfx_music_gpu_post(scene, true);
         else retro_atomic_store_release_int(&scene->lost, 1);
      }
      if (scene->pending || !retro_atomic_load_acquire_int(&scene->lost))
      {
         link = &scene->retired_next;
         continue;
      }
      *link = scene->retired_next;
      scene->release(scene->owner);
      free(scene);
   }
}

/* Keep the producer's SPSC loan through every synchronous row upload. */
static bool gfx_music_gpu_deform(void *user, const gfx_music_spectrum_t *frame)
{
   struct gfx_music_gpu_draw *draw = (struct gfx_music_gpu_draw*)user;
   gfx_music_gpu_t *scene = draw->scene;
   gfx_display_mesh_t mesh;
   float params[8];
   size_t i, oldest, rows = frame->bytes / GFX_MUSIC_SPECTRUM_STRIDE;
   unsigned h = VIDEO_SCALE_H(frame->dims);
   unsigned key = frame->lod ? 0x10000u | (h < 360 ? h : 360) : 0;
   if (scene->deformed && scene->deform_frame == draw->display->frame_time
         && scene->spectrum_sequence != frame->latest) return false;
   if (!scene->spectrum)
   {
      struct texture_image image;
      uint32_t *zero = (uint32_t*)calloc(GFX_MUSIC_SPECTRUM_WIDTH * GFX_MUSIC_SPECTRUM_ROWS, 4);
      if (!zero) { scene->deform_disabled = true; return false; }
      memset(&image, 0, sizeof(image)); image.pixels = zero;
      image.width = GFX_MUSIC_SPECTRUM_WIDTH; image.height = GFX_MUSIC_SPECTRUM_ROWS;
      scene->spectrum = scene->poke->load_texture(scene->data, &image, false, TEXTURE_FILTER_LINEAR);
      free(zero);
      if (!scene->spectrum) { scene->deform_disabled = true; return false; }
   }
   if (scene->spectrum_sequence > frame->latest) scene->spectrum_sequence = 0;
   if (rows > GFX_MUSIC_SPECTRUM_ROWS) rows = GFX_MUSIC_SPECTRUM_ROWS;
   oldest = rows ? frame->latest - rows + 1 : 0;
   for (i = scene->spectrum_sequence >= oldest ? scene->spectrum_sequence - oldest + 1 : 0; i < rows; i++)
   {
      size_t sequence = oldest + i;
      size_t offset = frame->bytes - (frame->latest - sequence + 1) * GFX_MUSIC_SPECTRUM_STRIDE;
      const uint8_t *row = offset < frame->first_bytes ? frame->first + offset
         : frame->second + offset - frame->first_bytes;
      enum video_texture_update result;
      if (sequence <= scene->spectrum_sequence) continue;
      result = draw->display->dispctx->music_upload_row(draw->data, scene->spectrum,
            (unsigned)(sequence & 255), row);
      if (result != VIDEO_TEXTURE_UPDATE_DONE)
      {
         if (result == VIDEO_TEXTURE_UPDATE_REFUSED) scene->deform_disabled = true;
         return false;
      }
      scene->spectrum_sequence = sequence;
   }
   if (!scene->grid || scene->grid_key != key)
   {
      gfx_display_mesh_desc_t desc;
      gfx_display_mesh_t *grid;
      memset(&desc, 0, sizeof(desc));
      desc.vertex_count = gfx_music_visualizer_grid(frame->dims, frame->lod, NULL);
      desc.topology = GFX_MESH_TRIANGLES;
      grid = gfx_display_mesh_create(&desc);
      if (!grid) return false;
      gfx_music_visualizer_grid(frame->dims, frame->lod, grid->vertices);
      gfx_display_mesh_free(scene->grid); scene->grid = grid; scene->grid_key = key;
   }
   params[0] = (float)(frame->head & 255);
   params[1] = rows && frame->head >= oldest ? (float)(frame->head - oldest + 1) : 0.0f;
   params[2] = frame->fraction; params[3] = 1.0f;
   params[4] = (float)VIDEO_SCALE_H(frame->dims) / VIDEO_SCALE_W(frame->dims);
   params[5] = frame->lod ? 1.0f : 0.0f;
   params[6] = frame->latest > frame->head ? 1.0f : 0.0f;
   params[7] = 0.0f; /* Native storage may select BGRA in its uniform copy. */
   mesh = *scene->grid; mesh.music = params;
   draw->draw.texture = scene->spectrum;
   if (!gfx_display_music_mesh_draw(draw->display, draw->data, draw->video_dims,
            &mesh, &draw->draw)) return false;
   scene->deformed = true; scene->deform_frame = draw->display->frame_time;
   return true;
}

static bool gfx_music_gpu_mesh(void *user, const gfx_display_mesh_stream_t *stream)
{
   struct gfx_music_gpu_draw *draw = (struct gfx_music_gpu_draw*)user;
   gfx_display_mesh_stream_draw(draw->display, draw->data, draw->video_dims, stream, &draw->draw);
   return true;
}

static bool gfx_music_gpu_raster(gfx_music_gpu_t *scene, unsigned dims,
      int64_t now, unsigned options)
{
   struct texture_image image;
   enum video_texture_update result = VIDEO_TEXTURE_UPDATE_REFUSED;
   bool changed;
   uint32_t *pixels;
   size_t pitch = VIDEO_SCALE_W(dims) * sizeof(uint32_t);
   if (scene->raster_dims != dims)
   {
      uint32_t *pixels = (uint32_t*)malloc((size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims) * 4);
      if (!pixels) return false;
      free(scene->pixels);
      scene->pixels = pixels;
      if (scene->raster) scene->poke->unload_texture(scene->data, false, scene->raster);
      scene->raster = 0;
      scene->raster_dims = dims;
      gfx_music_visualizer_invalidate(scene->visualizer);
   }
   pixels = scene->pixels;
   if (scene->raster && scene->poke->update_texture
         && scene->poke->texture_lend && scene->poke->texture_lend_ready)
   {
      unsigned slot;
      for (slot = 0; slot < 2; slot++)
         if (scene->poke->texture_lend_ready(scene->data, scene->raster, slot))
         {
            size_t lent_pitch = pitch;
            void *lent = scene->poke->texture_lend(scene->data, scene->raster, slot, pitch, &lent_pitch);
            if (lent)
            {
               pixels = (uint32_t*)lent;
               pitch = lent_pitch;
               break;
            }
         }
   }
   changed = gfx_music_visualizer_render(scene->visualizer, pixels,
         pitch, dims, (options & MUSIC_GPU_RGBA) != 0,
         now, (options & MUSIC_GPU_PAUSED) != 0);
   if (!changed && scene->raster) return true;
   memset(&image, 0, sizeof(image));
   image.pixels = pixels;
   image.width = VIDEO_SCALE_W(dims); image.height = VIDEO_SCALE_H(dims);
   image.supports_rgba = (options & MUSIC_GPU_RGBA) != 0;
   if (scene->raster && scene->poke->update_texture)
      result = scene->poke->update_texture(scene->data, scene->raster, &image, false);
   if (result == VIDEO_TEXTURE_UPDATE_REFUSED)
   {
      uintptr_t texture;
      /* A replacement has no knowledge of the previous texture's padded loan. */
      if (pitch != VIDEO_SCALE_W(dims) * sizeof(uint32_t))
      {
         gfx_music_visualizer_invalidate(scene->visualizer);
         gfx_music_visualizer_render(scene->visualizer, scene->pixels,
               VIDEO_SCALE_W(dims) * sizeof(uint32_t), dims,
               (options & MUSIC_GPU_RGBA) != 0, now, (options & MUSIC_GPU_PAUSED) != 0);
         image.pixels = scene->pixels;
      }
      texture = scene->poke->load_texture(scene->data, &image, false, TEXTURE_FILTER_LINEAR);
      if (texture)
      {
         if (scene->raster) scene->poke->unload_texture(scene->data, false, scene->raster);
         scene->raster = texture;
         result = VIDEO_TEXTURE_UPDATE_DONE;
      }
   }
   if (result != VIDEO_TEXTURE_UPDATE_DONE) gfx_music_visualizer_invalidate(scene->visualizer);
   return scene->raster != 0;
}

bool gfx_music_gpu_draw(gfx_display_t *display, void *data, unsigned video_dims,
      uintptr_t texture, unsigned pos, unsigned dims, float alpha, bool shader)
{
   gfx_music_gpu_t *scene;
   unsigned options, source;
   bool filter;
   for (scene = gfx_music_gpu_registry; scene
         && (scene->texture != texture || scene->data != data); scene = scene->next) { }
   if (!scene) return false;
   options = (unsigned)retro_atomic_load_acquire_int(&scene->options);
   source = (unsigned)retro_atomic_load_acquire_int(&scene->dims);
   if ((options & MUSIC_GPU_CLOSED) || !VIDEO_SCALE_W(source) || !VIDEO_SCALE_H(source)) return true;
   filter = shader && display->media_shader_active;
   if (filter || (options & MUSIC_GPU_FIXED))
   {
      float color[16];
      unsigned i;
      if (!gfx_music_gpu_raster(scene, source, display->frame_time, options)) return true;
      if (filter && alpha >= 0.9999f && gfx_display_draw_media_shader(display->dispctx,
               data, scene->raster, source, video_dims, pos, dims)) return true;
      for (i = 0; i < 16; i++) color[i] = (i & 3) == 3 ? alpha : 1.0f;
      gfx_display_draw_quad(display, data, video_dims, VIDEO_POS_X(pos),
            (int)VIDEO_SCALE_H(video_dims) - VIDEO_POS_Y(pos) - (int)VIDEO_SCALE_H(dims),
            dims, video_dims, color, &scene->raster);
   }
   else
   {
      struct gfx_music_gpu_draw draw;
      float matrix[16], tint[16];
      unsigned i;
      memset(&draw, 0, sizeof(draw));
      memset(matrix, 0, sizeof(matrix));
      for (i = 0; i < 16; i++) tint[i] = (i & 3) == 3 ? alpha : 1.0f;
      matrix[0] = (float)VIDEO_SCALE_W(dims) / VIDEO_SCALE_W(video_dims);
      matrix[5] = (float)VIDEO_SCALE_H(dims) / VIDEO_SCALE_H(video_dims);
      matrix[12] = (2.0f * VIDEO_POS_X(pos) + VIDEO_SCALE_W(dims)) / VIDEO_SCALE_W(video_dims) - 1.0f;
      matrix[13] = (2.0f * VIDEO_POS_Y(pos) + VIDEO_SCALE_H(dims)) / VIDEO_SCALE_H(video_dims) - 1.0f;
      matrix[15] = 1.0f;
      draw.display = display; draw.data = data; draw.video_dims = video_dims; draw.scene = scene;
      draw.draw.mvp = matrix; draw.draw.color = tint; draw.draw.texture = texture;
      draw.draw.program = GFX_MESH_PROGRAM_TEXTURED;
      if (!scene->deform_disabled && display->dispctx->music_upload_row
            && gfx_music_visualizer_spectrum(scene->visualizer, source, display->frame_time,
               (options & MUSIC_GPU_PAUSED) != 0, gfx_music_gpu_deform, &draw)) return true;
      draw.draw.texture = texture;
      gfx_music_visualizer_mesh(scene->visualizer, source, display->frame_time,
            (options & MUSIC_GPU_PAUSED) != 0, gfx_music_gpu_mesh, &draw);
   }
   return true;
}
