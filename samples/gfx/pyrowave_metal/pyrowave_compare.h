/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PYROWAVE_METAL_COMPARE_H
#define PYROWAVE_METAL_COMPARE_H
/* What the codec's pictures are, by the CPU's own decoder: of the test on a
 * Mac's GPU and of the one that runs the kernels' binaries without a Mac
 * (../metal_air_kernels). */
#include <math.h>
#include <stdio.h>
#include <formats/rpyrowave.h>

static double metal_native_clip(double value)
{
   return value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
}

static double metal_native_sample(const rpyrowave_image_t *image, int x, int y, unsigned component)
{
   unsigned shift = component ? 1 : 0;
   if (x < 0) x = 0;
   if (y < 0) y = 0;
   if ((unsigned)x >= image->sequence.width >> shift) x = (int)(image->sequence.width >> shift) - 1;
   if ((unsigned)y >= image->sequence.height >> shift) y = (int)(image->sequence.height >> shift) - 1;
   return image->planes[component][y * image->stride + x];
}

static double metal_native_chroma(const rpyrowave_image_t *image, unsigned x, unsigned y, unsigned component)
{
   double cx = x * 0.5 - 0.25;
   double cy = y * 0.5 - 0.25;
   int ix = (int)floor(cx);
   int iy = (int)floor(cy);
   double wx = cx - ix;
   double wy = cy - iy;
   return (1.0 - wy) * ((1.0 - wx) * metal_native_sample(image, ix, iy, component)
         + wx * metal_native_sample(image, ix + 1, iy, component))
      + wy * ((1.0 - wx) * metal_native_sample(image, ix, iy + 1, component)
         + wx * metal_native_sample(image, ix + 1, iy + 1, component));
}

/* The colour a decoded picture's pixel is to have */
static void metal_native_expected(const rpyrowave_image_t *image, unsigned x, unsigned y, double *expected)
{
   double luma = metal_native_sample(image, (int)x, (int)y, 0);
   double cb = metal_native_chroma(image, x, y, 1) - 128.0 / 255.0;
   double cr = metal_native_chroma(image, x, y, 2) - 128.0 / 255.0;
   expected[0] = luma + 1.5748 * cr;
   expected[2] = luma + 1.8556 * cb;
   expected[1] = (luma - 0.2126 * expected[0] - 0.0722 * expected[2]) / 0.7152;
   expected[3] = 1.0;
}

static int metal_native_encoder_compare(const rpyrowave_image_t *image, const float *rgb,
      unsigned stride, double *maximum)
{
   unsigned component;
   for (component = 0; component < 3; component++)
   {
      unsigned shift = component ? 1 : 0;
      unsigned x;
      unsigned y;
      for (y = 0; y < image->sequence.height >> shift; y++)
         for (x = 0; x < image->sequence.width >> shift; x++)
         {
            double channels[3] = { 0.0, 0.0, 0.0 };
            double luma;
            double expected;
            double difference;
            unsigned dx;
            unsigned dy;
            unsigned channel;
            for (dy = 0; dy <= shift; dy++)
               for (dx = 0; dx <= shift; dx++)
                  for (channel = 0; channel < 3; channel++)
                     channels[channel] += rgb[((3 + (y << shift) + dy) * stride
                           + 2 + (x << shift) + dx) * 4 + channel] / (shift ? 4.0 : 1.0);
            luma = 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2];
            expected = component == 0 ? luma : component == 1
               ? 128.0 / 255.0 + (channels[2] - luma) / 1.8556
               : 128.0 / 255.0 + (channels[0] - luma) / 1.5748;
            difference = fabs(image->planes[component][y * image->stride + x] - metal_native_clip(expected));
            if (!(difference < 0.003))
            {
               fprintf(stderr, "Metal encoded source differs at %u,%u,%u: %.9f\n", x, y, component, difference);
               return 0;
            }
            if (difference > *maximum) *maximum = difference;
         }
   }
   return 1;
}

#endif
