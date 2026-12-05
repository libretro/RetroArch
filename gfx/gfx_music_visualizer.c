/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <math.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <retro_spsc.h>
#include <retro_atomic.h>
#if !defined(MUSIC_SPAN_SCALAR) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#include <emmintrin.h>
#define MUSIC_SPAN_SSE2
#elif !defined(MUSIC_SPAN_SCALAR) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
#include <arm_neon.h>
#define MUSIC_SPAN_NEON
#endif
#include "../libretro-common/audio/dsp_filters/fft/fft.h"
#include "video_defines.h"
#include "gfx_music_visualizer.h"

#define MUSIC_FFT_LOG2 11
#define MUSIC_FFT_SIZE (1u << MUSIC_FFT_LOG2)
/* Bins 0..256 of the transform: one per mesh column on each side. */
#define MUSIC_BINS 257
/* Bin pyramid: 257, 129, 65 and 33 entries. */
#define MUSIC_LEVELS 4
#define MUSIC_LEVEL_ENTRIES (257 + 129 + 65 + 33)
#define MUSIC_HISTORY 256
/* Mesh rows: row r lies at depth 2r, fully fogged from row 200 on. */
#define MUSIC_ROWS 200
/* Existing history absorbs device callback batches without stopping motion. */
#define MUSIC_DELAY 8
#define MUSIC_LAG 32
#define MUSIC_COLUMNS 513
#define MUSIC_ROW_BYTES 2048
#define MUSIC_QUEUE_BYTES (MUSIC_ROW_BYTES * MUSIC_HISTORY * 2)
#define MUSIC_PALETTE 320
/* Narrowest mesh column at the reference size, in logical pixels. */
#define MUSIC_MIN_COLUMN_PIXELS 3.0f
#define MUSIC_PI 3.14159265358979323846
#define MUSIC_BG_R 25.0f
#define MUSIC_BG_G 38.0f
#define MUSIC_BG_B 25.0f

struct gfx_music_vertex
{
   float x, y, r, g, b;
};

/* Heights in [-40, 40] as 0..255; channels left, mid, right, side. */
struct gfx_music_row
{
   uint8_t height[MUSIC_LEVEL_ENTRIES][4];
   size_t sequence;
};

struct gfx_music_target
{
   uint32_t *pixels;
   size_t pitch;
   int width, height;
   bool rgba;
};

struct gfx_music_history
{
   const uint8_t *first, *second;
   size_t first_bytes, bytes, skip;
   float fraction;
};

struct gfx_music_visualizer
{
   retro_spsc_t rows;
   fft_t *fft;
   float pcm[MUSIC_FFT_SIZE * 2];
   float window[MUSIC_FFT_SIZE];
   fft_complex_t output[MUSIC_FFT_SIZE];
   /* The last three unblurred rows, 0..1, for the causal blur. */
   float raw[3][MUSIC_BINS][4];
   float level[MUSIC_LEVEL_ENTRIES][4];
   float blur[3][2];
   float sine[MUSIC_COLUMNS], cosine[MUSIC_COLUMNS];
   float palette[MUSIC_PALETTE + 1];
   struct gfx_music_vertex vertices[2][MUSIC_COLUMNS];
   struct gfx_music_row silence;
   size_t sequence, head, shown_sequence;
   int64_t display_time;
   unsigned scroll_phase, shown_phase, prefill;
   unsigned position, phase, raw_index;
   retro_atomic_int_t lod_requested;
   bool shown, timed, lod;
};

struct gfx_music_mesh_frame
{
   gfx_music_visualizer_t *visualizer;
   const struct gfx_music_history *history;
   gfx_display_mesh_vertex_t *out;
   unsigned count;
   float width, height, sx, sy;
};

static const unsigned gfx_music_level_offset[MUSIC_LEVELS] = { 0, 257, 386, 451 };
static const unsigned gfx_music_level_count[MUSIC_LEVELS]  = { 257, 129, 65, 33 };

unsigned gfx_music_visualizer_pick_dims(unsigned resolution, unsigned menu_dims)
{
   double w = VIDEO_SCALE_W(menu_dims), h = VIDEO_SCALE_H(menu_dims), scale = 1.0;
   if (resolution != GFX_MUSIC_VISUALIZER_RESOLUTION_AUTO || w < 16 || h < 16)
      return VIDEO_SCALE_PACK(GFX_MUSIC_VISUALIZER_WIDTH, GFX_MUSIC_VISUALIZER_HEIGHT);
   if (w * scale > GFX_MUSIC_VISUALIZER_MAX_DIM) scale = GFX_MUSIC_VISUALIZER_MAX_DIM / w;
   if (h * scale > GFX_MUSIC_VISUALIZER_MAX_DIM) scale = GFX_MUSIC_VISUALIZER_MAX_DIM / h;
   if (w * h * scale * scale > GFX_MUSIC_VISUALIZER_MAX_PIXELS)
      scale = sqrt(GFX_MUSIC_VISUALIZER_MAX_PIXELS / (w * h));
   if (scale < 1.0)
   {
      w = floor(w * scale);
      h = floor(h * scale);
   }
   return VIDEO_SCALE_PACK((unsigned)w, (unsigned)h);
}

static double gfx_music_bessel(double value)
{
   double sum = 1.0, term = 1.0;
   unsigned i;
   for (i = 1; i < 32; i++)
   {
      term *= value * value / (4.0 * i * i);
      sum += term;
   }
   return sum;
}

void gfx_music_visualizer_reset(gfx_music_visualizer_t *v)
{
   if (!v) return;
   retro_spsc_clear(&v->rows);
   memset(v->pcm, 0, sizeof(v->pcm));
   memset(v->raw, 0, sizeof(v->raw));
   v->sequence = v->head = v->shown_sequence = 0;
   v->position = v->phase = v->raw_index = 0;
   v->scroll_phase = v->shown_phase = v->prefill = 0;
   v->display_time = 0;
   v->timed = v->shown = false;
}

void gfx_music_visualizer_free(gfx_music_visualizer_t *v)
{
   if (!v) return;
   fft_free(v->fft);
   retro_spsc_free(&v->rows);
   free(v);
}

void gfx_music_visualizer_set_lod(gfx_music_visualizer_t *v, bool enabled)
{
   int requested = enabled ? 1 : 0;
   if (v && retro_atomic_load_relaxed_int(&v->lod_requested) != requested)
      retro_atomic_store_release_int(&v->lod_requested, requested);
}

void gfx_music_visualizer_invalidate(gfx_music_visualizer_t *v)
{
   if (v) v->shown = false;
}

gfx_music_visualizer_t *gfx_music_visualizer_new(void)
{
   gfx_music_visualizer_t *v = (gfx_music_visualizer_t*)calloc(1, sizeof(*v));
   unsigned i;
   double normal = gfx_music_bessel(12.0), total = 0.0;
   if (!v) return NULL;
   v->fft = fft_new(MUSIC_FFT_LOG2);
   if (!v->fft || !retro_spsc_init(&v->rows, MUSIC_QUEUE_BYTES))
   {
      gfx_music_visualizer_free(v);
      return NULL;
   }
   for (i = 0; i < MUSIC_FFT_SIZE; i++)
   {
      double phase = ((double)i - MUSIC_FFT_SIZE / 2) / (MUSIC_FFT_SIZE / 2);
      v->window[i] = (float)(gfx_music_bessel(12.0 * sqrt(1.0 - phase * phase)) / normal);
   }
   /* 3x3 gaussian over a bin's neighbours and the two rows before it. */
   for (i = 0; i < 6; i++)
   {
      unsigned age = i >> 1, side = i & 1;
      double weight = exp(-0.35 * (double)(age * age + side));
      v->blur[age][side] = (float)weight;
      total += side ? 2.0 * weight : weight;
   }
   for (i = 0; i < 6; i++)
      v->blur[i >> 1][i & 1] = (float)(v->blur[i >> 1][i & 1] / total);
   for (i = 0; i < MUSIC_COLUMNS; i++)
   {
      double angle = ((double)i - 256.0) * MUSIC_PI / 256.0;
      v->sine[i] = (float)sin(angle);
      v->cosine[i] = (float)cos(angle);
   }
   for (i = 0; i <= MUSIC_PALETTE; i++)
      v->palette[i] = (float)(255.0 / (1.0 + exp(-0.08 * (i * 0.25 - 40.0))));
   retro_atomic_int_init(&v->lod_requested, 1);
   v->lod = true;
   gfx_music_visualizer_reset(v);
   return v;
}

static float gfx_music_height(float real, float imag)
{
   float height = (float)(9.0 * log(real * real + imag * imag + 0.0001) - 22.0);
   return height < -40.0f ? 0.0f : height > 40.0f ? 1.0f : (height + 40.0f) * (1.0f / 80.0f);
}

static void gfx_music_analyse(gfx_music_visualizer_t *v)
{
   unsigned i, channel, level;
   void *memory = NULL;
   struct gfx_music_row *row;
   float (*raw)[4];
   const float (*older)[4], (*oldest)[4];
   if (retro_spsc_write_begin(&v->rows, &memory) < MUSIC_ROW_BYTES) return;
   row = (struct gfx_music_row*)memory;
   /* One complex transform carries both real stereo channels. */
   fft_process_forward_stereo_window(v->fft, v->output,
         v->pcm, v->window, v->position);
   v->raw_index = v->raw_index ? v->raw_index - 1 : 2;
   raw = v->raw[v->raw_index];
   older = (const float(*)[4])v->raw[v->raw_index == 2 ? 0 : v->raw_index + 1];
   oldest = (const float(*)[4])v->raw[v->raw_index ? v->raw_index - 1 : 2];
   for (i = 0; i < MUSIC_BINS; i++)
   {
      fft_complex_t a = v->output[i];
      fft_complex_t b = v->output[(MUSIC_FFT_SIZE - i) & (MUSIC_FFT_SIZE - 1)];
      float lr = (a.real + b.real) * 0.5f, li = (a.imag - b.imag) * 0.5f;
      float rr = (a.imag + b.imag) * 0.5f, ri = (b.real - a.real) * 0.5f;
      raw[i][0] = gfx_music_height(lr, li);
      raw[i][1] = gfx_music_height((lr + rr) * 0.5f, (li + ri) * 0.5f);
      raw[i][2] = gfx_music_height(rr, ri);
      raw[i][3] = gfx_music_height((lr - rr) * 0.5f, (li - ri) * 0.5f);
   }
   /* A real channel's spectrum mirrors at bin 0, so bin -1 is bin 1. */
   for (i = 0; i < MUSIC_BINS; i++)
   {
      unsigned left = i ? i - 1 : 1, right = i < MUSIC_BINS - 1 ? i + 1 : i;
      for (channel = 0; channel < 4; channel++)
         v->level[i][channel] =
              v->blur[0][0] * raw[i][channel]
            + v->blur[0][1] * (raw[left][channel] + raw[right][channel])
            + v->blur[1][0] * older[i][channel]
            + v->blur[1][1] * (older[left][channel] + older[right][channel])
            + v->blur[2][0] * oldest[i][channel]
            + v->blur[2][1] * (oldest[left][channel] + oldest[right][channel]);
   }
   for (level = 1; level < MUSIC_LEVELS; level++)
   {
      const float (*fine)[4] = (const float(*)[4])(v->level + gfx_music_level_offset[level - 1]);
      float (*coarse)[4] = v->level + gfx_music_level_offset[level];
      unsigned last = gfx_music_level_count[level - 1] - 1;
      for (i = 0; i < gfx_music_level_count[level]; i++)
      {
         unsigned odd = i * 2 + 1 > last ? last : i * 2 + 1;
         for (channel = 0; channel < 4; channel++)
            coarse[i][channel] = (fine[i * 2][channel] + fine[odd][channel]) * 0.5f;
      }
   }
   for (i = 0; i < MUSIC_LEVEL_ENTRIES; i++)
      for (channel = 0; channel < 4; channel++)
         row->height[i][channel] = (uint8_t)(v->level[i][channel] * 255.0f + 0.5f);
   row->sequence = ++v->sequence;
   retro_spsc_write_end(&v->rows, MUSIC_ROW_BYTES);
}

/* Row @age of the history, 1 being the newest one shown. */
static const struct gfx_music_row *gfx_music_row_at(
      const gfx_music_visualizer_t *v, const struct gfx_music_history *history,
      unsigned age)
{
   size_t back = (history->skip + age) * MUSIC_ROW_BYTES, offset;
   if (back > history->bytes) return &v->silence;
   offset = history->bytes - back;
   return (const struct gfx_music_row*)(offset < history->first_bytes
         ? history->first + offset
         : history->second + offset - history->first_bytes);
}

/* Four channels at bin @bin, linear between entries of @level. */
static void gfx_music_sample(const struct gfx_music_row *row, unsigned level,
      unsigned bin, float *out)
{
   const uint8_t *entry;
   float pos = (bin + 0.5f) / (float)(1u << level) - 0.5f, t;
   unsigned i, next;
   if (pos < 0.0f) pos = 0.0f;
   i = (unsigned)pos;
   t = pos - (float)i;
   next = i + 1 < gfx_music_level_count[level] ? i + 1 : i;
   entry = row->height[gfx_music_level_offset[level] + i];
   if (t > 0.0f)
   {
      const uint8_t *after = row->height[gfx_music_level_offset[level] + next];
      out[0] = entry[0] + (after[0] - entry[0]) * t;
      out[1] = entry[1] + (after[1] - entry[1]) * t;
      out[2] = entry[2] + (after[2] - entry[2]) * t;
      out[3] = entry[3] + (after[3] - entry[3]) * t;
   }
   else
   {
      out[0] = entry[0];
      out[1] = entry[1];
      out[2] = entry[2];
      out[3] = entry[3];
   }
}

/* Interpolate borrowed spectra without materialising another history row. */
static void gfx_music_sample_between(const struct gfx_music_row *a,
      const struct gfx_music_row *b, unsigned level, unsigned bin,
      float fraction, float *out)
{
   gfx_music_sample(a, level, bin, out);
   if (fraction > 0.0f)
   {
      float next[4];
      unsigned channel;
      gfx_music_sample(b, level, bin, next);
      for (channel = 0; channel < 4; channel++)
         out[channel] += (next[channel] - out[channel]) * fraction;
   }
}

static float gfx_music_colour(const gfx_music_visualizer_t *v, float height)
{
   int index = (int)((height + 40.0f) * 4.0f + 0.5f);
   return v->palette[index < 0 ? 0 : index > MUSIC_PALETTE ? MUSIC_PALETTE : index];
}

/* The focal length is half the height: a 90 degree vertical field. */
static float gfx_music_scale(float focal, unsigned row)
{
   return focal / (60.0f + 2.0f * row);
}

/* The column step, 1 << k, keeping columns of @row at least
 * MUSIC_MIN_COLUMN_PIXELS wide; it never shrinks with distance. */
static unsigned gfx_music_step(float focal, unsigned row)
{
   float width = (float)(2.0 * MUSIC_PI * 80.0 / 512.0) * gfx_music_scale(focal, row);
   /* Increasing output DPI must not multiply the mesh geometry work. */
   float reference = GFX_MUSIC_VISUALIZER_HEIGHT * 0.5f;
   float minimum = MUSIC_MIN_COLUMN_PIXELS * (focal > reference ? focal / reference : 1.0f);
   unsigned k = 0;
   while (k < MUSIC_LEVELS - 1 && width * (float)(1u << k) < minimum) k++;
   return k;
}

static void gfx_music_vertices(const gfx_music_visualizer_t *v,
      const struct gfx_music_history *history, struct gfx_music_vertex *out,
      unsigned row, unsigned k, float focal, float cx, float cy)
{
   unsigned age = row ? row : 1;
   const struct gfx_music_row *source = gfx_music_row_at(v, history, age);
   const struct gfx_music_row *after = history->fraction > 0.0f
      ? gfx_music_row_at(v, history, age - 1) : source;
   float z = 2.0f * row, scale = gfx_music_scale(focal, row);
   float fog = row ? (z >= 400.0f ? 1.0f : z * (1.0f / 400.0f)) : 1.0f;
   float lod = v->lod ? (float)(log(z + 1.0) / log(2.0)) - 6.0f : 0.0f;
   unsigned step = 1u << k, column, level;
   float t;
   if (lod < (float)k) lod = (float)k;
   if (lod > MUSIC_LEVELS - 1) lod = MUSIC_LEVELS - 1;
   level = (unsigned)lod;
   t = lod - (float)level;
   for (column = 0; column < MUSIC_COLUMNS; column += step, out++)
   {
      unsigned bin = column > 256 ? column - 256 : 256 - column;
      float h[4], height, radius;
      gfx_music_sample_between(source, after, level, bin, history->fraction, h);
      if (t > 0.0f)
      {
         float next[4];
         gfx_music_sample_between(source, after, level + 1, bin, history->fraction, next);
         h[0] += (next[0] - h[0]) * t;
         h[1] += (next[1] - h[1]) * t;
         h[2] += (next[2] - h[2]) * t;
         h[3] += (next[3] - h[3]) * t;
      }
      /* 0..255 to -40..40; left above 256, right below, mid at the top. */
      height = h[column > 256 ? 0 : column < 256 ? 2 : 1];
      height += (h[1] - height) * (bin * (1.0f / 256.0f));
      height = height * (80.0f / 255.0f) - 40.0f;
      radius = (80.0f - height) * scale;
      out->x = cx - radius * v->sine[column];
      out->y = cy + radius * v->cosine[column];
      out->r = gfx_music_colour(v, height) * (1.0f - fog) + MUSIC_BG_R * fog;
      out->g = 0.7f * gfx_music_colour(v, h[1] * (80.0f / 255.0f) - 40.0f) * (1.0f - fog)
         + MUSIC_BG_G * fog;
      out->b = 0.7f * gfx_music_colour(v, h[3] * (80.0f / 255.0f) - 40.0f) * (1.0f - fog)
         + MUSIC_BG_B * fog;
   }
}

/* ceil() for the screen's range, without a libm call per span. */
static int gfx_music_ceil(float value)
{
   int i = (int)value;
   return i + (value > (float)i);
}

/* A colour channel as 16.16, clamped to 0..255. */
static int32_t gfx_music_fixed(float value)
{
   value = value < 0.0f ? 0.0f : value > 255.0f ? 255.0f : value;
   return (int32_t)(value * 65536.0f);
}

/* An edge's position and colours at the current scanline's centre. */
struct gfx_music_edge
{
   float x, r, g, b, slope, dr, dg, db;
   int end;
};

/* @upper to @lower, from scanline @y; both polygons sharing an edge
 * start it from its upper end, so they place it alike. */
static void gfx_music_edge_start(struct gfx_music_edge *e,
      const struct gfx_music_vertex *upper, const struct gfx_music_vertex *lower, int y)
{
   float span = lower->y - upper->y, step = span > 0.0f ? 1.0f / span : 0.0f;
   float offset = (float)y + 0.5f - upper->y;
   e->slope = (lower->x - upper->x) * step;
   e->dr = (lower->r - upper->r) * step;
   e->dg = (lower->g - upper->g) * step;
   e->db = (lower->b - upper->b) * step;
   e->x = upper->x + offset * e->slope;
   e->r = upper->r + offset * e->dr;
   e->g = upper->g + offset * e->dg;
   e->b = upper->b + offset * e->db;
   e->end = gfx_music_ceil(lower->y - 0.5f);
}

/* Four adjacent pixels share the same fixed-point colour gradients.
 * Stores go straight to the lend, including write-combined driver slots. */
static void gfx_music_span(uint32_t *out, uint32_t *end,
      int32_t r, int32_t g, int32_t bl,
      int32_t step_r, int32_t step_g, int32_t step_b, bool rgba)
{
   if (rgba)
   {
      int32_t swap = r;
      r = bl; bl = swap;
      swap = step_r; step_r = step_b; step_b = swap;
   }
#ifdef MUSIC_SPAN_SSE2
   if (end - out >= 4)
   {
      __m128i rv = _mm_set_epi32(r + 3 * step_r, r + 2 * step_r, r + step_r, r);
      __m128i gv = _mm_set_epi32(g + 3 * step_g, g + 2 * step_g, g + step_g, g);
      __m128i bv = _mm_set_epi32(bl + 3 * step_b, bl + 2 * step_b, bl + step_b, bl);
      __m128i dr = _mm_set1_epi32(step_r * 4), dg = _mm_set1_epi32(step_g * 4);
      __m128i db = _mm_set1_epi32(step_b * 4);
      __m128i red = _mm_set1_epi32(0xff0000), green = _mm_set1_epi32(0xff00);
      __m128i alpha = _mm_set1_epi32((int)0xff000000u);
      do
      {
         __m128i packed = _mm_or_si128(alpha, _mm_and_si128(rv, red));
         packed = _mm_or_si128(packed, _mm_and_si128(_mm_srli_epi32(gv, 8), green));
         packed = _mm_or_si128(packed, _mm_srli_epi32(bv, 16));
         _mm_storeu_si128((__m128i*)out, packed);
         rv = _mm_add_epi32(rv, dr); gv = _mm_add_epi32(gv, dg); bv = _mm_add_epi32(bv, db);
         out += 4;
         r += step_r * 4; g += step_g * 4; bl += step_b * 4;
      } while (end - out >= 4);
   }
#elif defined(MUSIC_SPAN_NEON)
   if (end - out >= 4)
   {
      static const int32_t indices[4] = {0, 1, 2, 3};
      int32x4_t index = vld1q_s32(indices);
      int32x4_t rv = vmlaq_n_s32(vdupq_n_s32(r), index, step_r);
      int32x4_t gv = vmlaq_n_s32(vdupq_n_s32(g), index, step_g);
      int32x4_t bv = vmlaq_n_s32(vdupq_n_s32(bl), index, step_b);
      int32x4_t dr = vdupq_n_s32(step_r * 4), dg = vdupq_n_s32(step_g * 4);
      int32x4_t db = vdupq_n_s32(step_b * 4);
      do
      {
         uint32x4_t packed = vorrq_u32(vdupq_n_u32(0xff000000u),
               vandq_u32(vreinterpretq_u32_s32(rv), vdupq_n_u32(0xff0000u)));
         packed = vorrq_u32(packed, vandq_u32(vshrq_n_u32(vreinterpretq_u32_s32(gv), 8),
                  vdupq_n_u32(0xff00u)));
         packed = vorrq_u32(packed, vshrq_n_u32(vreinterpretq_u32_s32(bv), 16));
         vst1q_u32(out, packed);
         rv = vaddq_s32(rv, dr); gv = vaddq_s32(gv, dg); bv = vaddq_s32(bv, db);
         out += 4;
         r += step_r * 4; g += step_g * 4; bl += step_b * 4;
      } while (end - out >= 4);
   }
#endif
   for (; out < end; out++, r += step_r, g += step_g, bl += step_b)
      *out = 0xff000000u | ((uint32_t)r & 0xff0000u)
         | (((uint32_t)g >> 8) & 0xff00u) | ((uint32_t)bl >> 16);
}

/* A convex polygon wound like the front faces, painted over what is
 * behind it. Pixel centres on its left and top edges are inside. */
static void gfx_music_polygon(const struct gfx_music_target *t,
      const struct gfx_music_vertex *const *p, unsigned n)
{
   struct gfx_music_edge left, right;
   unsigned i, top = 0, left_index, right_index;
   float bottom_y = p[0]->y;
   int y, y1;
   for (i = 1; i < n; i++)
   {
      if (p[i]->y < p[top]->y) top = i;
      if (p[i]->y > bottom_y) bottom_y = p[i]->y;
   }
   y = gfx_music_ceil(p[top]->y - 0.5f);
   y1 = gfx_music_ceil(bottom_y - 0.5f);
   if (y < 0) y = 0;
   if (y1 > t->height) y1 = t->height;
   if (y >= y1) return;
   /* Front faces turn clockwise on screen: the next vertex is right. */
   left_index = top ? top - 1 : n - 1;
   right_index = top + 1 < n ? top + 1 : 0;
   gfx_music_edge_start(&left, p[top], p[left_index], y);
   gfx_music_edge_start(&right, p[top], p[right_index], y);
   for (; y < y1; y++)
   {
      int x0, x1, count;
      unsigned turns;
      for (turns = 0; y >= left.end && turns < n; turns++)
      {
         unsigned next = left_index ? left_index - 1 : n - 1;
         gfx_music_edge_start(&left, p[left_index], p[next], y);
         left_index = next;
      }
      for (turns = 0; y >= right.end && turns < n; turns++)
      {
         unsigned next = right_index + 1 < n ? right_index + 1 : 0;
         gfx_music_edge_start(&right, p[right_index], p[next], y);
         right_index = next;
      }
      x0 = gfx_music_ceil(left.x - 0.5f);
      x1 = gfx_music_ceil(right.x - 0.5f);
      if (x0 < 0) x0 = 0;
      if (x1 > t->width) x1 = t->width;
      count = x1 - x0;
      if (count > 0)
      {
         uint32_t *out = (uint32_t*)((uint8_t*)t->pixels + (size_t)y * t->pitch) + x0;
         uint32_t *end = out + count;
         float offset = (float)x0 + 0.5f - left.x;
         int32_t r, g, bl, step_r = 0, step_g = 0, step_b = 0;
         /* Pixel centres lie between the edges, so their colours stay
          * between the edges' ones; the half unit absorbs stepping error. */
         if (count > 1)
         {
            float inverse = 65536.0f / (right.x - left.x);
            step_r = (int32_t)((right.r - left.r) * inverse);
            step_g = (int32_t)((right.g - left.g) * inverse);
            step_b = (int32_t)((right.b - left.b) * inverse);
         }
         r = gfx_music_fixed(left.r) + (int32_t)((float)step_r * offset) + 32768;
         g = gfx_music_fixed(left.g) + (int32_t)((float)step_g * offset) + 32768;
         bl = gfx_music_fixed(left.b) + (int32_t)((float)step_b * offset) + 32768;
         gfx_music_span(out, end, r, g, bl, step_r, step_g, step_b, t->rgba);
      }
      left.x += left.slope;
      left.r += left.dr;
      left.g += left.dg;
      left.b += left.db;
      right.x += right.slope;
      right.r += right.dr;
      right.g += right.dg;
      right.b += right.db;
   }
}

/* Positive for a front face: clockwise on screen, y pointing down. */
static float gfx_music_turn(const struct gfx_music_vertex *a,
      const struct gfx_music_vertex *b, const struct gfx_music_vertex *c)
{
   return (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
}

static void gfx_music_triangle(const struct gfx_music_target *t,
      const struct gfx_music_vertex *a, const struct gfx_music_vertex *b,
      const struct gfx_music_vertex *c)
{
   const struct gfx_music_vertex *p[3];
   if (!(gfx_music_turn(a, b, c) > 0.0f)) return;
   p[0] = a;
   p[1] = b;
   p[2] = c;
   gfx_music_polygon(t, p, 3);
}

/* The band between mesh rows @row (near) and @row + 1 (far); the far
 * row's step is the same or twice the near one's. A cell that is a
 * convex front face is one polygon; a folded one goes triangle by
 * triangle, back faces culled. */
static void gfx_music_band(const struct gfx_music_target *t,
      const struct gfx_music_vertex *near_row, unsigned near_k,
      const struct gfx_music_vertex *far_row, unsigned far_k)
{
   unsigned i, j, count = 512u >> far_k, corners = far_k == near_k ? 4 : 5;
   for (i = 0; i < count; i++)
   {
      const struct gfx_music_vertex *p[5];
      bool convex = true;
      if (corners == 4)
      {
         p[0] = &near_row[i];
         p[1] = &near_row[i + 1];
      }
      else
      {
         p[0] = &near_row[i * 2];
         p[1] = &near_row[i * 2 + 1];
         p[2] = &near_row[i * 2 + 2];
      }
      p[corners - 2] = &far_row[i + 1];
      p[corners - 1] = &far_row[i];
      for (j = 0; j < corners && convex; j++)
         convex = gfx_music_turn(p[j], p[j + 1 < corners ? j + 1 : 0],
               p[j + 2 < corners ? j + 2 : j + 2 - corners]) > 0.0f;
      if (convex)
         gfx_music_polygon(t, p, corners);
      else if (corners == 4)
      {
         gfx_music_triangle(t, p[0], p[1], p[3]);
         gfx_music_triangle(t, p[1], p[2], p[3]);
      }
      else
      {
         gfx_music_triangle(t, p[0], p[1], p[4]);
         gfx_music_triangle(t, p[1], p[3], p[4]);
         gfx_music_triangle(t, p[1], p[2], p[3]);
      }
   }
}

static void gfx_music_render(gfx_music_visualizer_t *v, uint32_t *pixels,
      size_t pitch, unsigned width, unsigned height, bool rgba,
      const struct gfx_music_history *history)
{
   float focal = height * 0.5f, cx = width * 0.5f, cy = height * 0.5f;
   struct gfx_music_target target;
   uint32_t background = 0xff000000u | ((uint32_t)MUSIC_BG_R << 16)
      | ((uint32_t)MUSIC_BG_G << 8) | (uint32_t)MUSIC_BG_B;
   /* not "far": windef.h defines it away */
   unsigned row, column, far_k, back = 0;
   for (row = 0; row < height; row++)
   {
      uint32_t *out = (uint32_t*)((uint8_t*)pixels + (size_t)row * pitch);
      for (column = 0; column < width; column++) out[column] = background;
   }
   target.pixels = pixels;
   target.pitch = pitch;
   target.width = (int)width;
   target.height = (int)height;
   target.rgba = rgba;
   far_k = v->lod ? gfx_music_step(focal, MUSIC_ROWS) : 0;
   gfx_music_vertices(v, history, v->vertices[back], MUSIC_ROWS, far_k, focal, cx, cy);
   for (row = MUSIC_ROWS; row-- > 0;)
   {
      unsigned near_k = v->lod ? gfx_music_step(focal, row) : 0;
      gfx_music_vertices(v, history, v->vertices[back ^ 1], row, near_k, focal, cx, cy);
      gfx_music_band(&target, v->vertices[back ^ 1], near_k, v->vertices[back], far_k);
      back ^= 1;
      far_k = near_k;
   }
}

void gfx_music_visualizer_feed(gfx_music_visualizer_t *v,
      const void *samples, size_t frames, bool floating, unsigned rate)
{
   size_t frame;
   unsigned channel;
   if (!v || !samples || rate < 60) return;
   for (frame = 0; frame < frames; frame++)
   {
      for (channel = 0; channel < 2; channel++)
      {
         float value = floating ? ((const float*)samples)[frame * 2 + channel]
            : ((const int16_t*)samples)[frame * 2 + channel] * (1.0f / 32768.0f);
         if (!(value >= -1.0f && value <= 1.0f))
            value = value > 1.0f ? 1.0f : value < -1.0f ? -1.0f : 0.0f;
         v->pcm[v->position * 2 + channel] = value;
      }
      v->position = (v->position + 1) & (MUSIC_FFT_SIZE - 1);
      v->phase += 60;
      if (v->phase >= rate)
      {
         v->phase -= rate;
         gfx_music_analyse(v);
      }
   }
}

static bool gfx_music_frame_begin(gfx_music_visualizer_t *v,
      struct gfx_music_history *history, int64_t now_us, bool paused, bool force)
{
   const void *first, *second;
   size_t latest = 0;
   bool requested_lod;
   requested_lod = retro_atomic_load_acquire_int(&v->lod_requested) != 0;
   if (requested_lod != v->lod)
   {
      v->lod = requested_lod;
      v->shown = false;
   }
   history->bytes = retro_spsc_read_begin_pair(&v->rows, &first,
         &history->first_bytes, &second, MUSIC_QUEUE_BYTES);
   history->first = (const uint8_t*)first;
   history->second = (const uint8_t*)second;
   history->skip = 0;
   if (history->bytes)
   {
      history->skip = 1;
      latest = gfx_music_row_at(v, history, 0)->sequence;
   }
   /* Keep a device-sized history cushion: callbacks arrive in batches.
    * Advancing to the newest row would stop between those batches. */
   if (!v->timed || v->head > latest)
   {
      v->head = latest > MUSIC_DELAY ? latest - MUSIC_DELAY : 0;
      v->prefill = latest < MUSIC_DELAY ? (unsigned)(MUSIC_DELAY - latest) * 1000000 : 0;
      v->scroll_phase = 0;
      v->timed = latest != 0;
   }
   else if (!paused && now_us > v->display_time)
   {
      uint64_t delta = (uint64_t)now_us - (uint64_t)v->display_time;
      if (delta > 1000000 || latest - v->head > MUSIC_LAG)
      {
         size_t target = latest > MUSIC_DELAY ? latest - MUSIC_DELAY : 0;
         if (target > v->head)
         {
            v->head = target;
            v->scroll_phase = 0;
         }
         v->prefill = 0;
      }
      else
      {
         unsigned advance = (unsigned)delta * 60;
         unsigned priming = advance < v->prefill ? advance : v->prefill;
         advance -= priming;
         v->prefill -= priming;
         advance += v->scroll_phase;
         v->head += advance / 1000000;
         v->scroll_phase = advance % 1000000;
      }
   }
   v->display_time = now_us;
   if (v->head >= latest)
   {
      v->head = latest;
      v->scroll_phase = 0;
   }
   if (!force && v->shown && v->shown_sequence == v->head
         && v->shown_phase == v->scroll_phase)
   {
      if (history->bytes) retro_spsc_read_end(&v->rows, 0);
      return false;
   }
   history->skip = latest - v->head;
   history->fraction = v->scroll_phase * (1.0f / 1000000.0f);
   return true;
}

static void gfx_music_frame_end(gfx_music_visualizer_t *v,
      const struct gfx_music_history *history)
{
   if (history->bytes)
      retro_spsc_read_end(&v->rows, history->bytes > MUSIC_HISTORY * MUSIC_ROW_BYTES
            ? history->bytes - MUSIC_HISTORY * MUSIC_ROW_BYTES : 0);
   v->shown_sequence = v->head;
   v->shown_phase = v->scroll_phase;
   v->shown = true;
}

bool gfx_music_visualizer_render(gfx_music_visualizer_t *v,
      uint32_t *pixels, size_t pitch, unsigned dims, bool rgba,
      int64_t now_us, bool paused)
{
   struct gfx_music_history history;
   unsigned width = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   if (!v || !pixels || !width || !height
         || width > GFX_MUSIC_VISUALIZER_MAX_DIM || height > GFX_MUSIC_VISUALIZER_MAX_DIM
         || pitch < width * sizeof(*pixels)
         || pitch > INT_MAX || pitch > ((size_t)-1) / height
         || (pitch & 3) || ((uintptr_t)pixels & 3)) return false;
   if (!gfx_music_frame_begin(v, &history, now_us, paused, false)) return false;
   gfx_music_render(v, pixels, pitch, width, height, rgba, &history);
   gfx_music_frame_end(v, &history);
   return true;
}

static void gfx_music_mesh_append(struct gfx_music_mesh_frame *f,
      const struct gfx_music_vertex *v)
{
   if (f->out)
   {
      gfx_display_mesh_vertex_t *p = f->out + f->count;
      p->x = v->x * f->sx - 1.0f;
      p->y = 1.0f - v->y * f->sy;
      p->z = 0.0f;
      p->u = p->v = 0;
      p->rgba[0] = (uint8_t)((gfx_music_fixed(v->r) + 32768) >> 16);
      p->rgba[1] = (uint8_t)((gfx_music_fixed(v->g) + 32768) >> 16);
      p->rgba[2] = (uint8_t)((gfx_music_fixed(v->b) + 32768) >> 16);
      p->rgba[3] = 255;
   }
   f->count++;
}

static float gfx_music_mesh_axis(const struct gfx_music_vertex *p, unsigned plane)
{
   return plane < 2 ? p->x : p->y;
}

static void gfx_music_mesh_cut(struct gfx_music_vertex *p,
      const struct gfx_music_vertex *a, const struct gfx_music_vertex *b,
      unsigned plane, float bound)
{
   float av, bv, t;
   /* Adjacent triangles intersect their shared edge in the same order. */
   if (gfx_music_mesh_axis(a, plane) > gfx_music_mesh_axis(b, plane))
   {
      const struct gfx_music_vertex *swap = a;
      a = b; b = swap;
   }
   av = gfx_music_mesh_axis(a, plane); bv = gfx_music_mesh_axis(b, plane);
   t = (bound - av) / (bv - av);
   p->x = a->x + (b->x - a->x) * t;
   p->y = a->y + (b->y - a->y) * t;
   p->r = a->r + (b->r - a->r) * t;
   p->g = a->g + (b->g - a->g) * t;
   p->b = a->b + (b->b - a->b) * t;
   if (plane < 2) p->x = bound; else p->y = bound;
}

static void gfx_music_mesh_triangle(struct gfx_music_mesh_frame *f,
      const struct gfx_music_vertex *a, const struct gfx_music_vertex *b,
      const struct gfx_music_vertex *c)
{
   struct gfx_music_vertex polygon[2][8];
   unsigned count = 3, side = 0, plane, i;
   if (!(gfx_music_turn(a, b, c) > 0.0f)) return;
   if (a->x >= 0.0f && a->x <= f->width && a->y >= 0.0f && a->y <= f->height
         && b->x >= 0.0f && b->x <= f->width && b->y >= 0.0f && b->y <= f->height
         && c->x >= 0.0f && c->x <= f->width && c->y >= 0.0f && c->y <= f->height)
   {
      gfx_music_mesh_append(f, a); gfx_music_mesh_append(f, b); gfx_music_mesh_append(f, c);
      return;
   }
   if ((a->x < 0.0f && b->x < 0.0f && c->x < 0.0f)
         || (a->x > f->width && b->x > f->width && c->x > f->width)
         || (a->y < 0.0f && b->y < 0.0f && c->y < 0.0f)
         || (a->y > f->height && b->y > f->height && c->y > f->height)) return;
   polygon[0][0] = *a; polygon[0][1] = *b; polygon[0][2] = *c;
   for (plane = 0; plane < 4 && count; plane++, side ^= 1)
   {
      float bound = plane == 1 ? f->width : plane == 3 ? f->height : 0.0f;
      unsigned written = 0;
      const struct gfx_music_vertex *previous = &polygon[side][count - 1];
      float coordinate = gfx_music_mesh_axis(previous, plane);
      bool inside = (plane & 1) ? coordinate <= bound : coordinate >= bound;
      for (i = 0; i < count; i++)
      {
         const struct gfx_music_vertex *current = &polygon[side][i];
         float axis = gfx_music_mesh_axis(current, plane);
         bool next_inside = (plane & 1) ? axis <= bound : axis >= bound;
         if (inside != next_inside)
            gfx_music_mesh_cut(&polygon[side ^ 1][written++], previous, current, plane, bound);
         if (next_inside) polygon[side ^ 1][written++] = *current;
         previous = current; inside = next_inside;
      }
      count = written;
   }
   for (i = 1; i + 1 < count; i++)
      if (gfx_music_turn(&polygon[side][0], &polygon[side][i], &polygon[side][i + 1]) > 0.0f)
      {
         gfx_music_mesh_append(f, &polygon[side][0]);
         gfx_music_mesh_append(f, &polygon[side][i]);
         gfx_music_mesh_append(f, &polygon[side][i + 1]);
      }
}

static void gfx_music_mesh_band(struct gfx_music_mesh_frame *f,
      const struct gfx_music_vertex *near_row, unsigned near_k,
      const struct gfx_music_vertex *far_row, unsigned far_k)
{
   unsigned i, j, count = 512u >> far_k, corners = far_k == near_k ? 4 : 5;
   for (i = 0; i < count; i++)
   {
      const struct gfx_music_vertex *p[5];
      bool convex = true;
      if (corners == 4) { p[0] = &near_row[i]; p[1] = &near_row[i + 1]; }
      else
      {
         p[0] = &near_row[i * 2]; p[1] = &near_row[i * 2 + 1];
         p[2] = &near_row[i * 2 + 2];
      }
      p[corners - 2] = &far_row[i + 1]; p[corners - 1] = &far_row[i];
      for (j = 0; j < corners && convex; j++)
         convex = gfx_music_turn(p[j], p[(j + 1) % corners], p[(j + 2) % corners]) > 0.0f;
      if (convex)
         for (j = 1; j + 1 < corners; j++) gfx_music_mesh_triangle(f, p[0], p[j], p[j + 1]);
      else if (corners == 4)
      {
         gfx_music_mesh_triangle(f, p[0], p[1], p[3]);
         gfx_music_mesh_triangle(f, p[1], p[2], p[3]);
      }
      else
      {
         gfx_music_mesh_triangle(f, p[0], p[1], p[4]);
         gfx_music_mesh_triangle(f, p[1], p[3], p[4]);
         gfx_music_mesh_triangle(f, p[1], p[2], p[3]);
      }
   }
}

static unsigned gfx_music_mesh_write(void *user, gfx_display_mesh_vertex_t *out)
{
   struct gfx_music_mesh_frame *f = (struct gfx_music_mesh_frame*)user;
   gfx_music_visualizer_t *v = f->visualizer;
   float focal = f->height * 0.5f;
   unsigned row, back = 0, far_k = v->lod ? gfx_music_step(focal, MUSIC_ROWS) : 0;
   struct gfx_music_vertex background[4];
   f->count = 0; f->out = out;
   for (row = 0; row < 4; row++)
   {
      background[row].x = row & 1 ? f->width : 0.0f;
      background[row].y = row & 2 ? f->height : 0.0f;
      background[row].r = MUSIC_BG_R; background[row].g = MUSIC_BG_G; background[row].b = MUSIC_BG_B;
   }
   gfx_music_mesh_triangle(f, &background[0], &background[1], &background[2]);
   gfx_music_mesh_triangle(f, &background[1], &background[3], &background[2]);
   gfx_music_vertices(v, f->history, v->vertices[back], MUSIC_ROWS, far_k,
         focal, f->width * 0.5f, f->height * 0.5f);
   for (row = MUSIC_ROWS; row-- > 0;)
   {
      unsigned near_k = v->lod ? gfx_music_step(focal, row) : 0;
      gfx_music_vertices(v, f->history, v->vertices[back ^ 1], row, near_k,
            focal, f->width * 0.5f, f->height * 0.5f);
      gfx_music_mesh_band(f, v->vertices[back ^ 1], near_k, v->vertices[back], far_k);
      back ^= 1; far_k = near_k;
   }
   return f->count;
}

bool gfx_music_visualizer_mesh(gfx_music_visualizer_t *v,
      unsigned dims, int64_t now_us, bool paused,
      gfx_display_mesh_sink_t sink, void *user)
{
   struct gfx_music_history history;
   struct gfx_music_mesh_frame frame;
   gfx_display_mesh_stream_t stream;
   unsigned width = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   bool drawn;
   if (!v || !sink || !width || !height || width > GFX_MUSIC_VISUALIZER_MAX_DIM
         || height > GFX_MUSIC_VISUALIZER_MAX_DIM) return false;
   if (!gfx_music_frame_begin(v, &history, now_us, paused, true)) return false;
   frame.visualizer = v; frame.history = &history;
   frame.width = (float)width; frame.height = (float)height;
   frame.sx = 2.0f / width; frame.sy = 2.0f / height;
   stream.write = gfx_music_mesh_write; stream.user = &frame;
   stream.vertex_count = gfx_music_mesh_write(&frame, NULL);
   drawn = sink(user, &stream);
   if (drawn) gfx_music_frame_end(v, &history);
   else
   {
      retro_spsc_read_end(&v->rows, 0);
      v->shown = false;
   }
   return drawn;
}

bool gfx_music_visualizer_spectrum(gfx_music_visualizer_t *v,
      unsigned dims, int64_t now_us, bool paused,
      gfx_music_spectrum_sink_t sink, void *user)
{
   struct gfx_music_history history;
   gfx_music_spectrum_t frame;
   bool drawn;
   if (!v || !sink || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims)
         || VIDEO_SCALE_W(dims) > GFX_MUSIC_VISUALIZER_MAX_DIM
         || VIDEO_SCALE_H(dims) > GFX_MUSIC_VISUALIZER_MAX_DIM) return false;
   if (!gfx_music_frame_begin(v, &history, now_us, paused, true)) return false;
   frame.first = history.first; frame.second = history.second;
   frame.first_bytes = history.first_bytes; frame.bytes = history.bytes;
   frame.latest = 0;
   /* The newest row is independent of the displayed head's delay. */
   if (history.bytes)
   {
      size_t offset = history.bytes - MUSIC_ROW_BYTES;
      const uint8_t *row = offset < history.first_bytes ? history.first + offset
         : history.second + offset - history.first_bytes;
      frame.latest = ((const struct gfx_music_row*)row)->sequence;
   }
   frame.head = v->head; frame.fraction = history.fraction;
   frame.dims = dims; frame.lod = v->lod;
   drawn = sink(user, &frame);
   if (drawn) gfx_music_frame_end(v, &history);
   else { retro_spsc_read_end(&v->rows, 0); v->shown = false; }
   return drawn;
}

unsigned gfx_music_visualizer_grid(unsigned dims, bool lod,
      gfx_display_mesh_vertex_t *vertices)
{
   unsigned row, column, j, count = 6;
   float focal = VIDEO_SCALE_H(dims) * 0.5f;
   if (vertices)
   {
      static const signed char quad[6][2] = { {-1,-1}, {1,-1}, {-1,1}, {1,-1}, {1,1}, {-1,1} };
      for (j = 0; j < 6; j++)
      {
         memset(&vertices[j], 0, sizeof(vertices[j]));
         vertices[j].x = quad[j][0]; vertices[j].y = -1; vertices[j].z = quad[j][1];
      }
   }
   for (row = MUSIC_ROWS; row-- > 0;)
   {
      unsigned near_k = lod ? gfx_music_step(focal, row) : 0;
      unsigned far_k = lod ? gfx_music_step(focal, row + 1) : 0;
      unsigned n = near_k == far_k ? 6 : 9;
      for (column = 0; column < 512; column += 1u << far_k)
         for (j = 0; j < n; j++, count++)
            if (vertices)
            {
               gfx_display_mesh_vertex_t *v = &vertices[count];
               memset(v, 0, sizeof(*v));
               v->x = (float)column; v->y = (float)row; v->z = (float)j;
               v->u = (uint16_t)near_k; v->v = (uint16_t)far_k;
            }
   }
   return count;
}
