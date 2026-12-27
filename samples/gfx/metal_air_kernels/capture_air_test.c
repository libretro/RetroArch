/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* The capture kernel's binary, run: the codes of both planes against what
 * they are to be, worked out in doubles; with a crop, and with planes that
 * reach past the picture as an encoder's may. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "air_cpu.h"

#define WIDTH  162
#define HEIGHT 130
#define CROP   2
#define BEYOND 6   /* what the planes have to the right and below */

typedef struct capture_params { uint32_t origin[2], size[2], mode, depth, reserved[2]; } capture_params_t;
typedef struct capture_run
{
   capture_params_t params;
   air_cpu_texture_t source, luma, chroma;
} capture_run_t;

extern void kernel_capture(const void *params, const air_cpu_texture_t *image, air_cpu_texture_t *luma,
      air_cpu_texture_t *chroma, air_uint3 thread);

static void thread(void *user, const air_cpu_at_t *at)
{
   capture_run_t *run = (capture_run_t*)user;
   kernel_capture(&run->params, &run->source, &run->luma, &run->chroma, at->thread);
}

static int texture(air_cpu_texture_t *t, unsigned width, unsigned height)
{
   t->width   = width;
   t->height  = height;
   t->outside = 0;
   t->texels  = (float*)malloc((size_t)width * height * 4 * sizeof(float));
   if (t->texels)
      memset(t->texels, 0xff, (size_t)width * height * 4 * sizeof(float)); /* no number */
   return t->texels != NULL;
}

static double clamp01(double v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static double pq(double light)
{
   const double p = pow(clamp01(light), 2610.0 / 16384.0);
   return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * p) / (1 + 2392.0 / 128.0 * p), 2523.0 / 32.0);
}

static void expected(const capture_run_t *run, unsigned x, unsigned y, double *out)
{
   const unsigned mode = run->params.mode;
   const float *at = run->source.texels + ((size_t)(y + CROP) * run->source.width + x + CROP) * 4;
   double r = at[0], g = at[1], b = at[2];
   if (mode == 2)
   {
      const double nits = 80.0 / 10000.0;
      const double r2 = pq((.627404 * r + .329283 * g + .043313 * b) * nits);
      const double g2 = pq((.069097 * r + .919540 * g + .011362 * b) * nits);
      b = pq((.016391 * r + .088013 * g + .895595 * b) * nits);
      r = r2;
      g = g2;
   }
   r = clamp01(r);
   g = clamp01(g);
   b = clamp01(b);
   out[0] = mode ? .2627 * r + .6780 * g + .0593 * b : .2126 * r + .7152 * g + .0722 * b;
   out[1] = (b - out[0]) / (mode ? 1.8814 : 1.8556);
   out[2] = (r - out[0]) / (mode ? 1.4746 : 1.5748);
}

/* what a texture of the plane's format keeps of @v, as the code it is */
static int code(float v, unsigned depth)
{
   const long bits = v >= 0.f && v <= 1.f ? lroundf(v * (depth == 10 ? 65535.f : 255.f)) : -1;
   return bits < 0 ? -1000 : depth == 10 ? (bits & 63 ? -1000 : (int)(bits >> 6)) : (int)bits;
}

static int off(int is, double to_be)
{
   return abs(is - (int)floor(to_be + .5));
}

static int test(unsigned depth, unsigned mode)
{
   static const float linear[8] = { 0.f, .25f, .5f, 1.f, 2.f, 4.f, 8.f, -.25f };
   capture_run_t run;
   const int ten = depth == 10;
   unsigned x, y, c, i, wrong = 0;
   int worst = 0, ok;
   memset(&run, 0, sizeof(run));
   run.params.origin[0] = run.params.origin[1] = CROP;
   run.params.size[0] = WIDTH;
   run.params.size[1] = HEIGHT;
   run.params.mode    = mode;
   run.params.depth   = depth;
   if (!texture(&run.source, WIDTH + 2 * CROP, HEIGHT + 2 * CROP) || !texture(&run.luma, WIDTH + BEYOND, HEIGHT + BEYOND)
         || !texture(&run.chroma, (WIDTH + BEYOND) / 2, (HEIGHT + BEYOND) / 2))
      return 0;
   for (y = 0; y < run.source.height; y++)
      for (x = 0; x < run.source.width; x++)
         for (c = 0; c < 4; c++)
            run.source.texels[((size_t)y * run.source.width + x) * 4 + c] = c == 3 ? 1.f : mode == 2 ? linear[(x + 3 * y + c * 2) % 8]
               : (float)((x * 17 + y * 13 + c * (mode ? 127 : 67)) % (mode ? 1024 : 256)) / (mode ? 1023.f : 255.f);
   ok = air_cpu_dispatch(thread, &run, 0, (run.chroma.width + 7) / 8, (run.chroma.height + 7) / 8, 1, 8, 8);
   for (y = 0; y < run.luma.height; y++)
      for (x = 0; x < run.luma.width; x++)
      {
         double v[3];
         const float *is = run.luma.texels + ((size_t)y * run.luma.width + x) * 4;
         expected(&run, x < WIDTH ? x : WIDTH - 1, y < HEIGHT ? y : HEIGHT - 1, v);
         i = (unsigned)off(code(is[0], depth), (ten ? 64 : 16) + (ten ? 876 : 219) * v[0]);
         worst = (int)i > worst ? (int)i : worst;
         wrong += i != 0;
      }
   for (y = 0; y < run.chroma.height; y++)
      for (x = 0; x < run.chroma.width; x++)
      {
         static const int weigh[3] = { 1, 2, 1 };
         const unsigned px = x * 2 < WIDTH - 2 ? x * 2 : WIDTH - 2, py = y * 2 < HEIGHT - 2 ? y * 2 : HEIGHT - 2;
         const float *is = run.chroma.texels + ((size_t)y * run.chroma.width + x) * 4;
         double sum[3] = { 0, 0, 0 }, v[3];
         for (i = 0; i < 6; i++)
         {
            const unsigned at = px + i % 3;
            expected(&run, at ? at - 1 : 0, py + i / 3, v);
            for (c = 1; c < 3; c++)
               sum[c] += v[c] * weigh[i % 3] / 8;
         }
         for (c = 1; c < 3; c++)
         {
            i = (unsigned)off(code(is[c - 1], depth), (ten ? 512 : 128) + (ten ? 896 : 224) * sum[c]);
            worst = (int)i > worst ? (int)i : worst;
            wrong += i != 0;
         }
      }
   /* (a code that is all but between two may be the other: a few are) */
   ok = ok && worst <= 1 && wrong <= run.luma.width * run.luma.height / 1000 && !run.luma.outside && !run.chroma.outside;
   printf("%s: %u bits, mode %u: %u codes are off, by %d at most\n", ok ? "PASS" : "FAIL", depth, mode, wrong,
         worst);
   free(run.source.texels);
   free(run.luma.texels);
   free(run.chroma.texels);
   return ok;
}

int main(void)
{
   int ok = test(8, 0);
   ok &= test(10, 0);
   ok &= test(10, 1);
   ok &= test(10, 2);
   return !ok;
}
