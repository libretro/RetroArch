#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <retro_atomic.h>
#include "../../../gfx/gfx_music_visualizer.h"
#include "../../../gfx/video_defines.h"

#define DIMS VIDEO_SCALE_PACK(GFX_MUSIC_VISUALIZER_WIDTH, GFX_MUSIC_VISUALIZER_HEIGHT)
static gfx_music_visualizer_t *visualizer;
static retro_atomic_int_t finished;
static uint32_t pixels[GFX_MUSIC_VISUALIZER_WIDTH * GFX_MUSIC_VISUALIZER_HEIGHT];
static int16_t samples[1600];

static bool mesh_loan(void *user, const gfx_display_mesh_stream_t *stream)
{
   (void)user;
   assert(stream->vertex_count >= 6
         && stream->vertex_count <= GFX_DISPLAY_MESH_STREAM_MAX_VERTICES);
   assert(stream->write(stream->user, NULL) == stream->vertex_count);
   return false;
}

static bool spectrum_loan(void *user, const gfx_music_spectrum_t *frame)
{
   size_t offset, last = 0;
   unsigned checksum = 0;
   assert(frame->bytes <= 512 * GFX_MUSIC_SPECTRUM_STRIDE);
   for (offset = 0; offset < frame->bytes; offset += GFX_MUSIC_SPECTRUM_STRIDE)
   {
      const uint8_t *row = offset < frame->first_bytes ? frame->first + offset
         : frame->second + offset - frame->first_bytes;
      size_t sequence;
      unsigned i, before = 0, after = 0;
      memcpy(&sequence, row + GFX_MUSIC_SPECTRUM_WIDTH * 4, sizeof(sequence));
      assert(!last || sequence == last + 1); last = sequence;
      for (i = 0; i < GFX_MUSIC_SPECTRUM_WIDTH * 4; i++) before = before * 33u + row[i];
      for (i = 0; i < GFX_MUSIC_SPECTRUM_WIDTH * 4; i++) after = after * 33u + row[i];
      assert(before == after); checksum ^= before;
   }
   assert(!frame->bytes || last == frame->latest);
   *(unsigned*)user ^= checksum;
   return false;
}

static void *produce(void *unused)
{
   unsigned i, frame;
   (void)unused;
   for (i = 0; i < 800; i++)
   {
      samples[i * 2] = (int16_t)((i % 64) * 800 - 25000);
      samples[i * 2 + 1] = (int16_t)((i % 43) * 1100 - 23000);
   }
   for (frame = 0; frame < 2000; frame++)
      gfx_music_visualizer_feed(visualizer, samples, 800, false, 48000);
   retro_atomic_store_release_int(&finished, 1);
   return NULL;
}

int main(void)
{
   pthread_t producer;
   unsigned i, checksum = 0;
   visualizer = gfx_music_visualizer_new();
   assert(visualizer);
   retro_atomic_int_init(&finished, 0);
   assert(!pthread_create(&producer, NULL, produce, NULL));
   for (i = 0; i < 2000; i++)
   {
      gfx_music_visualizer_set_lod(visualizer, (i & 1) == 0);
      if ((i & 3) == 0)
         assert(!gfx_music_visualizer_mesh(visualizer, DIMS, (int64_t)i * 8333,
                  false, mesh_loan, NULL));
      else if ((i & 3) == 1)
         assert(!gfx_music_visualizer_spectrum(visualizer, DIMS, (int64_t)i * 8333,
                  false, spectrum_loan, &checksum));
      else
         gfx_music_visualizer_render(visualizer, pixels,
               GFX_MUSIC_VISUALIZER_WIDTH * sizeof(uint32_t), DIMS, false, (int64_t)i * 8333, false);
      if (retro_atomic_load_acquire_int(&finished)) break;
   }
   assert(!pthread_join(producer, NULL));
   gfx_music_visualizer_render(visualizer, pixels,
         GFX_MUSIC_VISUALIZER_WIDTH * sizeof(uint32_t), DIMS, false, (int64_t)i * 8333, false);
   for (i = 0; i < sizeof(pixels) / sizeof(*pixels); i++) assert((pixels[i] >> 24) == 255);
   gfx_music_visualizer_free(visualizer);
   puts("PASS: audio producer and CPU/GPU draws share bounded spectrum loans without races");
   return 0;
}
