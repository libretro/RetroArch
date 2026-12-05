#include <retro_posix_source.h>
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static unsigned attempts, live, fail_at;
static void *test_malloc(size_t size)
{
   void *p;
   if (++attempts == fail_at) return NULL;
   p = malloc(size);
   if (p) live++;
   return p;
}
static void *test_calloc(size_t count, size_t size)
{
   void *p = test_malloc(count * size);
   if (p) memset(p, 0, count * size);
   return p;
}
static void test_free(void *p)
{
   if (p) { assert(live); live--; }
   free(p);
}
#define malloc test_malloc
#define calloc test_calloc
#define free test_free
#include "../../../libretro-common/audio/dsp_filters/fft/fft.c"
#include "../../../libretro-common/queues/retro_spsc.c"
#include "../../../gfx/gfx_music_visualizer.c"
#undef malloc
#undef calloc
#undef free

static int64_t test_time;
static bool test_render(gfx_music_visualizer_t *v, uint32_t *pixels,
      size_t pitch, unsigned dims, bool rgba)
{
   test_time += 16667;
   return gfx_music_visualizer_render(v, pixels, pitch, dims, rgba, test_time, false);
}
#define gfx_music_visualizer_render(v,p,pitch,dims,rgba) test_render(v,p,pitch,dims,rgba)

#define WIDTH GFX_MUSIC_VISUALIZER_WIDTH
#define HEIGHT GFX_MUSIC_VISUALIZER_HEIGHT
#define DIMS VIDEO_SCALE_PACK(WIDTH, HEIGHT)
#define STRIDE (WIDTH + 4)
#define BIG_WIDTH 1280
#define BIG_HEIGHT 720
#define BACKGROUND 0xff192619u
static uint32_t loan[HEIGHT * STRIDE + 2];
static uint32_t other[WIDTH * HEIGHT];
static uint32_t big[BIG_WIDTH * BIG_HEIGHT];
static int16_t pcm[MUSIC_FFT_SIZE * 6];
static float floating_pcm[MUSIC_FFT_SIZE * 6];

static const struct gfx_music_row *last_row(gfx_music_visualizer_t *v)
{
   const void *first, *second;
   size_t first_bytes;
   size_t bytes = retro_spsc_read_begin_pair(&v->rows, &first, &first_bytes,
         &second, MUSIC_QUEUE_BYTES);
   size_t offset;
   const struct gfx_music_row *row;
   assert(bytes >= MUSIC_ROW_BYTES);
   offset = bytes - MUSIC_ROW_BYTES;
   row = (const struct gfx_music_row*)(offset < first_bytes
         ? (const uint8_t*)first + offset
         : (const uint8_t*)second + offset - first_bytes);
   /* Test is single-threaded; no producer runs while this row is inspected. */
   retro_spsc_read_end(&v->rows, 0);
   return row;
}

/* A bin-32 tone in the left channel, the right one @right_sign times it. */
static void tone(int right_sign)
{
   unsigned i;
   for (i = 0; i < MUSIC_FFT_SIZE * 3; i++)
   {
      pcm[i * 2] = (int16_t)(24000 * sin(2.0 * MUSIC_PI * 32 * i / MUSIC_FFT_SIZE));
      pcm[i * 2 + 1] = (int16_t)(right_sign * pcm[i * 2]);
      floating_pcm[i * 2] = pcm[i * 2] / 32768.0f;
      floating_pcm[i * 2 + 1] = pcm[i * 2 + 1] / 32768.0f;
   }
}

static void sizes(void)
{
   unsigned fixed = VIDEO_SCALE_PACK(640, 360);
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_640X360,
            VIDEO_SCALE_PACK(2576, 1448)) == fixed);
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO,
            VIDEO_SCALE_PACK(2576, 1448)) == VIDEO_SCALE_PACK(2576, 1448));
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO,
            VIDEO_SCALE_PACK(320, 240)) == VIDEO_SCALE_PACK(320, 240));
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO,
            VIDEO_SCALE_PACK(7680, 4320)) == VIDEO_SCALE_PACK(3840, 2160));
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO,
            VIDEO_SCALE_PACK(8192, 1024)) == VIDEO_SCALE_PACK(4096, 512));
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO, 0) == fixed);
   assert(gfx_music_visualizer_pick_dims(GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO,
            VIDEO_SCALE_PACK(8, 8)) == fixed);
}

static void spectrum(gfx_music_visualizer_t *v)
{
   unsigned i, channel;
   const struct gfx_music_row *row;
   static fft_complex_t input[MUSIC_FFT_SIZE], reference[MUSIC_FFT_SIZE];
   tone(0);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE * 3, false, 48000);
   assert(v->sequence >= 3);
   row = last_row(v);
   /* Left loud at its bin, right silent, mid between, far bins quiet. */
   assert(row->height[32][0] > 180);
   assert(row->height[32][2] == 0);
   assert(row->height[32][1] > 150);
   assert(row->height[32][0] > row->height[160][0] + 90);
   /* The 3x3 causal gaussian over the last three raw rows. */
   for (i = 0; i < MUSIC_BINS; i++)
   {
      const float (*a)[4] = (const float(*)[4])v->raw[v->raw_index];
      const float (*b)[4] = (const float(*)[4])v->raw[v->raw_index == 2 ? 0 : v->raw_index + 1];
      const float (*c)[4] = (const float(*)[4])v->raw[v->raw_index ? v->raw_index - 1 : 2];
      unsigned left = i ? i - 1 : 1, right = i < MUSIC_BINS - 1 ? i + 1 : i;
      for (channel = 0; channel < 4; channel++)
      {
         double expect = 0.0, total = 0.0;
         int dy, dx;
         for (dy = 0; dy < 3; dy++)
            for (dx = -1; dx <= 1; dx++)
            {
               const float (*src)[4] = dy == 0 ? a : dy == 1 ? b : c;
               unsigned bin = dx < 0 ? left : dx > 0 ? right : i;
               double w = exp(-0.35 * (dx * dx + dy * dy));
               expect += w * src[bin][channel];
               total += w;
            }
         assert(fabs(expect / total * 255.0 - row->height[i][channel]) <= 1.0);
      }
   }
   /* Each coarser level halves the one before it. */
   for (i = 0; i < 128; i++)
      for (channel = 0; channel < 4; channel++)
         assert(abs((int)row->height[257 + i][channel]
               - ((int)row->height[i * 2][channel] + row->height[i * 2 + 1][channel]) / 2) <= 1);
   for (i = 0; i < MUSIC_FFT_SIZE; i++)
   {
      unsigned source = (v->position + i) & (MUSIC_FFT_SIZE - 1);
      input[i].real = v->pcm[source * 2] * v->window[i];
      input[i].imag = v->pcm[source * 2 + 1] * v->window[i];
   }
   fft_process_forward_complex(v->fft, reference, input, 1);
   fft_process_forward_stereo_window(v->fft, v->output, v->pcm, v->window, v->position);
   assert(!memcmp(reference, v->output, sizeof(reference)));
   gfx_music_visualizer_reset(v);
   tone(-1);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE * 3, false, 48000);
   row = last_row(v);
   assert(row->height[32][1] == 0);
   assert(row->height[32][3] > 180);
}

/* The left channel is drawn on the left, the bins rising from the floor. */
static void layout(gfx_music_visualizer_t *v)
{
   unsigned x, y, left = 0, right = 0;
   gfx_music_visualizer_reset(v);
   tone(0);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE * 3, false, 48000);
   while (gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, false)) { }
   for (y = HEIGHT / 2; y < HEIGHT; y++)
      for (x = 0; x < WIDTH / 2; x++)
      {
         unsigned l = (other[y * WIDTH + x] >> 16) & 0xff;
         unsigned r = (other[y * WIDTH + WIDTH - 1 - x] >> 16) & 0xff;
         if (l > left) left = l;
         if (r > right) right = r;
      }
   assert(left > 150 && right < 80);
}

/* Silence is a smooth tube: everything between the nearest drawn row
 * and the fog is covered, without a background pixel showing through. */
static void coverage(gfx_music_visualizer_t *v, uint32_t *pixels,
      unsigned width, unsigned height)
{
   unsigned x, y;
   float focal = height * 0.5f;
   float inner = 120.0f * focal / (60.0f + 2.0f * 150.0f) + 2.0f;
   float outer = 120.0f * focal / (60.0f + 2.0f * 1.0f) - 2.0f;
   gfx_music_visualizer_reset(v);
   memset(pcm, 0, sizeof(pcm));
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE * 3, false, 48000);
   assert(gfx_music_visualizer_render(v, pixels, width * 4,
            VIDEO_SCALE_PACK(width, height), false));
   for (y = 0; y < height; y++)
      for (x = 0; x < width; x++)
      {
         float dx = x + 0.5f - width * 0.5f, dy = y + 0.5f - height * 0.5f;
         float distance = (float)sqrt(dx * dx + dy * dy);
         if (distance > inner && distance < outer)
            assert(pixels[y * width + x] != BACKGROUND);
         assert((pixels[y * width + x] >> 24) == 255);
      }
}

/* A stalled consumer resumes within the history cushion of the audio frontier. */
static void pacing(gfx_music_visualizer_t *v)
{
   unsigned shown = 0;
   gfx_music_visualizer_reset(v);
   tone(0);
   while (v->sequence < 20)
      gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   while (gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, false))
   {
      shown++;
      assert(v->head >= 20 - MUSIC_DELAY && v->head <= 20);
   }
   assert(shown == MUSIC_DELAY + 1 && v->head == v->sequence);
   gfx_music_visualizer_invalidate(v);
   assert(gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, false));
   assert(!gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, false));
}

/* The same audio second must cover the same distance at every refresh. */
static void cadence(gfx_music_visualizer_t *v)
{
   static const unsigned rates[] = {30, 60, 120, 144, 240};
   unsigned rate_index;
   size_t saved_head = 0;
   unsigned saved_phase = 0;
   const unsigned dims = VIDEO_SCALE_PACK(320, 180);
   const size_t bytes = 320 * 180 * sizeof(uint32_t);
   tone(1);
   for (rate_index = 0; rate_index < sizeof(rates) / sizeof(*rates); rate_index++)
   {
      unsigned hz = rates[rate_index], frame, fed = 0, changed = 0;
      int64_t now = 1000000;
      gfx_music_visualizer_reset(v);
      gfx_music_visualizer_feed(v, pcm, 3200, false, 48000);
      gfx_music_visualizer_feed(v, pcm, 3200, false, 48000);
      assert((gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now, false));
      for (frame = 1; frame <= hz; frame++)
      {
         unsigned target = frame * 48000 / hz;
         memcpy(loan, other, bytes);
         gfx_music_visualizer_feed(v, pcm + (fed % 64) * 2, target - fed, false, 48000);
         fed = target;
         now = 1000000 + (int64_t)frame * 1000000 / hz;
         assert((gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now, false));
         if (memcmp(loan, other, bytes)) changed++;
         assert(!(gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now, false));
      }
      assert(v->sequence == 68); /* FFT work stays at 60 Hz. */
      if (!rate_index)
      {
         saved_head = v->head;
         saved_phase = v->scroll_phase;
         memcpy(big, other, bytes);
      }
      else
      {
         assert(v->head == saved_head && v->scroll_phase == saved_phase);
         assert(!memcmp(big, other, bytes));
      }
      if (hz >= 120) assert(changed > 60);
      assert(!(gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now + 100000, true));
      assert(v->head == saved_head && v->scroll_phase == saved_phase);
      assert(!(gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now, false));
      assert((gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now + 8333, false));
      gfx_music_visualizer_invalidate(v);
      assert((gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now + 8333, true));
      /* A stalled producer must not rewind the fractional display position. */
      assert(!(gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now + 2000000, false));
      assert(v->head == v->sequence - MUSIC_DELAY && v->scroll_phase == 499980);
      gfx_music_visualizer_feed(v, pcm, 3200, false, 48000);
      gfx_music_visualizer_feed(v, pcm, 3200, false, 48000);
      assert((gfx_music_visualizer_render)(v, other, 320 * 4, dims, false, now + 4000000, false));
      assert(v->head == v->sequence - MUSIC_DELAY && !v->scroll_phase);
      printf("PASS: %u Hz menu: %u distinct frames, equal audio-time motion, pause and stalls\n", hz, changed);
   }
}

/* Audio callbacks publish batches, not one row per display frame. */
static void batched_cadence(gfx_music_visualizer_t *v)
{
   static const unsigned intervals[] = {12, 9, 15, 10, 14};
   unsigned frame, fed = 0, next = 12, interval = 0;
   uint64_t origin;
   tone(1);
   gfx_music_visualizer_reset(v);
   for (frame = 0; frame < 12; frame++)
      gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   assert((gfx_music_visualizer_render)(v, other, 320 * 4,
            VIDEO_SCALE_PACK(320, 180), false, 1000000, false));
   origin = (uint64_t)v->head * 1000000 + v->scroll_phase;
   for (frame = 1; frame <= 240; frame++)
   {
      int64_t elapsed = (int64_t)frame * 1000000 / 120;
      if (frame == next)
      {
         unsigned target = frame * 400;
         gfx_music_visualizer_feed(v, pcm + (fed % 64) * 2,
               target - fed, false, 48000);
         fed = target;
         next += intervals[++interval % 5];
      }
      assert((gfx_music_visualizer_render)(v, other, 320 * 4,
               VIDEO_SCALE_PACK(320, 180), false, 1000000 + elapsed, false));
      assert((uint64_t)v->head * 1000000 + v->scroll_phase
            == origin + (uint64_t)elapsed * 60);
   }
   puts("PASS: irregular 75-125 ms audio batches preserve every 120 Hz motion step");
}

/* SIMD spans must match the scalar gradient, including unaligned tails. */
static void spans(void)
{
   uint32_t expected[136], actual[136], seed = 1;
   unsigned count, offset, rgba, trial, i, channel;
   for (count = 0; count <= 129; count++)
      for (offset = 0; offset < 4; offset++)
         for (rgba = 0; rgba < 2; rgba++)
            for (trial = 0; trial < 8; trial++)
            {
               int32_t colour[3], step[3];
               for (channel = 0; channel < 3; channel++)
               {
                  int32_t finish;
                  seed = seed * 1664525u + 1013904223u;
                  colour[channel] = (int32_t)(seed & 255) * 65536 + 32768;
                  seed = seed * 1664525u + 1013904223u;
                  finish = (int32_t)(seed & 255) * 65536 + 32768;
                  step[channel] = count ? (finish - colour[channel]) / (int32_t)count : 0;
               }
               for (i = 0; i < 136; i++) expected[i] = actual[i] = 0x12345678u;
               gfx_music_span(actual + offset, actual + offset + count,
                     colour[0], colour[1], colour[2], step[0], step[1], step[2], rgba != 0);
               for (i = 0; i < count; i++)
               {
                  uint32_t a = (uint32_t)colour[rgba ? 2 : 0];
                  uint32_t b = (uint32_t)colour[rgba ? 0 : 2];
                  expected[offset + i] = 0xff000000u | (a & 0xff0000u)
                     | (((uint32_t)colour[1] >> 8) & 0xff00u) | (b >> 16);
                  for (channel = 0; channel < 3; channel++) colour[channel] += step[channel];
               }
               assert(!memcmp(expected, actual, sizeof(actual)));
            }
   for (i = 0; i <= MUSIC_ROWS; i++)
      assert(gfx_music_step(1080.0f, i) == gfx_music_step(180.0f, i));
   puts("PASS: exact packed gradients, unaligned spans and DPI-bounded geometry");
}

static void lod_toggle(gfx_music_visualizer_t *v)
{
   unsigned i;
   size_t head;
   unsigned phase;
   gfx_music_visualizer_reset(v);
   tone(1);
   for (i = 0; i < 80; i++) gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   assert((gfx_music_visualizer_render)(v, other, WIDTH * 4, DIMS, false, 1000000, true));
   assert(v->lod);
   memcpy(loan, other, sizeof(other));
   head = v->head; phase = v->scroll_phase;
   gfx_music_visualizer_set_lod(v, false);
   assert((gfx_music_visualizer_render)(v, other, WIDTH * 4, DIMS, false, 1000000, true));
   assert(!v->lod && v->head == head && v->scroll_phase == phase);
   assert(memcmp(loan, other, sizeof(other)));
   gfx_music_visualizer_set_lod(v, false);
   assert(!(gfx_music_visualizer_render)(v, other, WIDTH * 4, DIMS, false, 1000000, true));
   gfx_music_visualizer_set_lod(v, true);
   assert((gfx_music_visualizer_render)(v, other, WIDTH * 4, DIMS, false, 1000000, true));
   assert(v->lod && !memcmp(loan, other, sizeof(other)));
   puts("PASS: live LOD toggle redraws while paused without moving the audio timeline");
}

static bool mesh_sink(void *user, const gfx_display_mesh_stream_t *stream)
{
   unsigned *count = (unsigned*)user, i;
   gfx_display_mesh_vertex_t *vertices = (gfx_display_mesh_vertex_t*)malloc(
         ((size_t)stream->vertex_count + 1) * sizeof(*vertices));
   assert(vertices && stream->vertex_count >= 6 && !(stream->vertex_count % 3));
   memset(&vertices[stream->vertex_count], 0x5a, sizeof(*vertices));
   assert(stream->write(stream->user, vertices) == stream->vertex_count);
   for (i = 0; i < stream->vertex_count; i++)
   {
      assert(vertices[i].x >= -1.00001f && vertices[i].x <= 1.00001f);
      assert(vertices[i].y >= -1.00001f && vertices[i].y <= 1.00001f);
      assert(!vertices[i].z && !vertices[i].u && !vertices[i].v && vertices[i].rgba[3] == 255);
   }
   for (i = 0; i < sizeof(*vertices); i++)
      assert(((const unsigned char*)&vertices[stream->vertex_count])[i] == 0x5a);
   assert(vertices[0].x == -1.0f && vertices[0].y == 1.0f);
   assert(vertices[0].rgba[0] == 25 && vertices[0].rgba[1] == 38 && vertices[0].rgba[2] == 25);
   *count = stream->vertex_count;
   free(vertices);
   return true;
}

static bool mesh_decline(void *user, const gfx_display_mesh_stream_t *stream)
{
   (void)user; (void)stream;
   return false;
}

static void meshes(gfx_music_visualizer_t *v)
{
   unsigned i, on = 0, off = 0, retry = 0;
   gfx_music_visualizer_reset(v);
   tone(-1);
   for (i = 0; i < 80; i++) gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   assert(gfx_music_visualizer_mesh(v, DIMS, 1000000, true, mesh_sink, &on));
   gfx_music_visualizer_set_lod(v, false);
   assert(gfx_music_visualizer_mesh(v, DIMS, 1000000, true, mesh_sink, &off));
   assert(off > on);
   assert(!gfx_music_visualizer_mesh(v, DIMS, 1000000, true, mesh_decline, NULL));
   assert(gfx_music_visualizer_mesh(v, DIMS, 1000000, true, mesh_sink, &retry));
   assert(retry == off);
   gfx_music_visualizer_set_lod(v, true);
   assert(gfx_music_visualizer_mesh(v, VIDEO_SCALE_PACK(3534, 2034), 1000000,
            true, mesh_sink, &retry));
   assert(retry > 0);
   printf("PASS: clipped GPU triangle loans, exact counts, decline/retry and LOD (%u/%u vertices)\n", on, off);
}

static bool spectrum_borrow(void *user, const gfx_music_spectrum_t *frame)
{
   gfx_music_visualizer_t *v = (gfx_music_visualizer_t*)user;
   size_t offset;
   assert(frame->dims == DIMS && frame->lod == v->lod);
   assert(frame->latest == v->sequence && frame->head <= frame->latest);
   assert(frame->bytes && frame->bytes % GFX_MUSIC_SPECTRUM_STRIDE == 0);
   assert(GFX_MUSIC_SPECTRUM_STRIDE == MUSIC_ROW_BYTES);
   for (offset = 0; offset < frame->bytes; offset += GFX_MUSIC_SPECTRUM_STRIDE)
   {
      const uint8_t *p = offset < frame->first_bytes ? frame->first + offset
         : frame->second + offset - frame->first_bytes;
      const struct gfx_music_row *row = (const struct gfx_music_row*)p;
      assert(row->sequence == frame->latest - (frame->bytes - offset) / MUSIC_ROW_BYTES + 1);
   }
   return true;
}
static void spectrum_grid(gfx_music_visualizer_t *v)
{
   unsigned count, i;
   gfx_display_mesh_vertex_t *grid;
   gfx_music_visualizer_reset(v); tone(0);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE, false, 48000);
   assert(gfx_music_visualizer_spectrum(v, DIMS, 1000000, false, spectrum_borrow, v));
   count = gfx_music_visualizer_grid(DIMS, false, NULL);
   assert(count == 6 + MUSIC_ROWS * 512u * 6u);
   grid = (gfx_display_mesh_vertex_t*)malloc((count + 1) * sizeof(*grid));
   assert(grid); memset(&grid[count], 0x7a, sizeof(*grid));
   assert(gfx_music_visualizer_grid(DIMS, false, grid) == count);
   for (i = 0; i < sizeof(*grid); i++) assert(((uint8_t*)&grid[count])[i] == 0x7a);
   for (i = 6; i < count; i++)
      assert(grid[i].x >= 0 && grid[i].x < 512 && grid[i].y >= 0 && grid[i].y < MUSIC_ROWS
            && grid[i].z >= 0 && grid[i].z < 6 && !grid[i].u && !grid[i].v);
   free(grid);
   assert(gfx_music_visualizer_grid(DIMS, true, NULL) < count);
   assert(gfx_music_visualizer_grid(VIDEO_SCALE_PACK(1280,720), true, NULL)
         == gfx_music_visualizer_grid(VIDEO_SCALE_PACK(3840,2160), true, NULL));
}

int main(void)
{
   gfx_music_visualizer_t *v;
   unsigned i, row, col, allocated;
   sizes();
   spans();
   v = gfx_music_visualizer_new();
   assert(v);
   allocated = attempts;
   gfx_music_visualizer_free(v);
   assert(!live);
   for (i = 1; i <= allocated; i++)
   {
      attempts = 0;
      fail_at = i;
      v = gfx_music_visualizer_new();
      assert(!v && !live);
   }
   fail_at = 0;
   attempts = 0;
   v = gfx_music_visualizer_new();
   assert(v && attempts == allocated);
   spectrum_grid(v);
   spectrum(v);
   layout(v);
   coverage(v, other, WIDTH, HEIGHT);
   coverage(v, big, BIG_WIDTH, BIG_HEIGHT);
   pacing(v);
   cadence(v);
   batched_cadence(v);
   lod_toggle(v);
   meshes(v);
   gfx_music_visualizer_reset(v);
   tone(0);
   for (i = 0; i < sizeof(loan) / sizeof(*loan); i++) loan[i] = 0xabcdef01u;
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE, false, 48000);
   assert(gfx_music_visualizer_render(v, loan + 1, STRIDE * sizeof(uint32_t), DIMS, false));
   assert(loan[0] == 0xabcdef01u && loan[HEIGHT * STRIDE + 1] == 0xabcdef01u);
   for (row = 0; row < HEIGHT; row++)
   {
      for (col = 0; col < WIDTH; col++)
         assert((loan[1 + row * STRIDE + col] >> 24) == 255);
      for (col = WIDTH; col < STRIDE; col++)
         assert(loan[1 + row * STRIDE + col] == 0xabcdef01u);
   }
   /* Finish the buffered rows, then leave the lent destination untouched. */
   while (gfx_music_visualizer_render(v, loan + 1, STRIDE * sizeof(uint32_t), DIMS, false)) { }
   assert(!gfx_music_visualizer_render(v, loan + 1, STRIDE * sizeof(uint32_t), DIMS, false));
   gfx_music_visualizer_invalidate(v);
   assert(!gfx_music_visualizer_render(v, loan + 1, 1, DIMS, false));
   assert(!gfx_music_visualizer_render(v, loan + 1, (size_t)-1, DIMS, false));
   assert(!gfx_music_visualizer_render(v, (uint32_t*)((uint8_t*)loan + 1), WIDTH * 4, DIMS, false));
   assert(!gfx_music_visualizer_render(v, loan, WIDTH * 4, 0, false));
   assert(!gfx_music_visualizer_render(v, loan, WIDTH * 4, VIDEO_SCALE_PACK(WIDTH, 0), false));
   assert(!gfx_music_visualizer_render(v, loan, 8192 * 4, VIDEO_SCALE_PACK(4097, 2), false));
   gfx_music_visualizer_reset(v);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE, false, 48000);
   assert(gfx_music_visualizer_render(v, loan, WIDTH * 4, DIMS, false));
   gfx_music_visualizer_reset(v);
   gfx_music_visualizer_feed(v, floating_pcm, MUSIC_FFT_SIZE, true, 48000);
   assert(gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, false));
   assert(!memcmp(loan, other, sizeof(other)));
   gfx_music_visualizer_reset(v);
   gfx_music_visualizer_feed(v, pcm, MUSIC_FFT_SIZE, false, 48000);
   assert(gfx_music_visualizer_render(v, other, WIDTH * 4, DIMS, true));
   for (i = 0; i < WIDTH * HEIGHT; i++)
      assert(other[i] == ((loan[i] & 0xff00ff00u)
            | ((loan[i] & 0xffu) << 16) | ((loan[i] >> 16) & 0xffu)));
   gfx_music_visualizer_reset(v);
   gfx_music_visualizer_feed(v, pcm, 713, false, 48000);
   gfx_music_visualizer_feed(v, pcm + 1426, MUSIC_FFT_SIZE - 713, false, 48000);
   assert(!v->position && v->pcm[1424] == pcm[1424] / 32768.0f);
   assert(v->pcm[1426] == pcm[1426] / 32768.0f);
   /* A stalled display exhausts a bounded loan pool; audio keeps running. */
   for (i = 0; i < 600; i++) gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   assert(v->sequence == MUSIC_HISTORY * 2);
   assert(gfx_music_visualizer_render(v, loan, WIDTH * 4, DIMS, false));
   gfx_music_visualizer_feed(v, pcm, 800, false, 48000);
   assert(v->sequence == MUSIC_HISTORY * 2 + 1);
   assert(gfx_music_visualizer_render(v, loan, WIDTH * 4, DIMS, false));
   assert(attempts == allocated);
   gfx_music_visualizer_free(v);
   assert(!live);
   puts("PASS: sizes, stereo spectrum, causal blur and bin pyramid, fused FFT, channel layout, crack-free coverage, frame-time interpolation, lent rows/pitched output, float PCM, bounded stalls and allocation failures");
   return 0;
}
