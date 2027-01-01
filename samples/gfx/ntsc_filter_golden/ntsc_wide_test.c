/* The NTSC filter does a line eight samples at a time where it can, in 16
 * bits. Against the same line one sample at a time: the same to the bit,
 * for every system, line, frame and width, for settings up to where the
 * 16 bits end, with nothing written past a line and nothing read outside
 * the frame (SANITIZER=address,undefined for the last). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../../../gfx/video_filters/ntsc.c"

static float set_values[7];

static int get_float(void *userdata, const char *key, float *val, float def)
{
   static const char *const keys[] = { "hue", "saturation", "sharpness",
      "artifacts", "pal_mode", "atari_mode", "c64_mode" };
   unsigned i;
   (void)userdata;
   *val = def;
   for (i = 0; i < 7; i++)
      if (!strcmp(key, keys[i]))
         *val = set_values[i];
   return 1;
}

static float between(float lo, float hi)
{
   return lo + (hi - lo) * (float)(rand() % 1001) / 1000.0f;
}

/* Frames of @w by @h through both; the number of lines that differ */
static unsigned run(int is32, unsigned w, unsigned h, unsigned threads,
      int kind, int *wide)
{
   struct softfilter_config cfg;
   struct softfilter_work_packet pk[4];
   const struct softfilter_implementation *impl =
      softfilter_get_implementation(0);
   unsigned fmt      = is32 ? SOFTFILTER_FMT_XRGB8888 : SOFTFILTER_FMT_RGB565;
   size_t bpp        = is32 ? 4 : 2;
   size_t in_stride  = (w + 3) * bpp;
   size_t out_stride = (w * 2 + 5) * bpp;
   /* No slack after the last row */
   size_t in_n       = in_stride * (h - 1) + w * bpp;
   size_t out_n      = out_stride * h;
   uint8_t *in       = (uint8_t*)malloc(in_n);
   uint8_t *out[2];
   void *filt[2];
   unsigned i, k, y, frame, bad = 0;
   size_t n;

   memset(&cfg, 0, sizeof(cfg));
   cfg.get_float = get_float;
   for (k = 0; k < 2; k++)
   {
      out[k]  = (uint8_t*)malloc(out_n);
      filt[k] = impl->create(&cfg, fmt, fmt, w, h, threads, 0, NULL);
   }
#ifdef NTSC_SIMD
   {
      struct filter_data *one = (struct filter_data*)filt[1];
      *wide = one->carrier != NULL;
      free(one->carrier);
      one->carrier = NULL;
   }
#else
   *wide = 0;
#endif
   for (frame = 0; frame < 2; frame++)
   {
      for (n = 0; n < in_n; n++)
         in[n] = kind == 0 ? (uint8_t)rand()
            /* the ends of the range, side by side */
            : kind == 1 ? (uint8_t)((rand() & 1) ? 0xff : 0)
            : (uint8_t)(n / bpp / 9 * 85);
      for (k = 0; k < 2; k++)
      {
         memset(out[k], 0xa5, out_n);
         impl->get_work_packets(filt[k], pk, out[k], out_stride, in, w, h,
               in_stride);
         for (i = 0; i < threads; i++)
            pk[i].work(filt[k], pk[i].thread_data);
      }
      for (y = 0; y < h; y++)
         if (memcmp(out[0] + y * out_stride, out[1] + y * out_stride,
                  out_stride))
            bad++;
   }
   for (k = 0; k < 2; k++)
   {
      impl->destroy(filt[k]);
      free(out[k]);
   }
   free(in);
   return bad;
}

int main(void)
{
   unsigned i, failed = 0, took = 0;
   srand(12);
   for (i = 0; i < 3000; i++)
   {
      unsigned w  = i < 80 ? i + 1 : 1 + rand() % 330;
      unsigned h  = 1 + rand() % 20;
      int wide    = 0, k;
      int extreme = i % 5 == 4;
      unsigned bad;
      for (k = 0; k < 7; k++)
         set_values[k] = 0.0f;
      set_values[1] = 1.0f;
      set_values[3] = 0.5f;
      if (i % 3)
      {
         set_values[0] = between(-180.0f, 180.0f);
         set_values[1] = extreme ? 6.0f : between(0.0f, 3.0f);
         set_values[2] = extreme ? 2.0f : between(0.0f, 1.0f);
         set_values[3] = extreme ? (i & 8 ? 5.0f : -4.0f)
               : between(0.0f, 1.0f);
      }
      /* now and then past where 16 bits do, for the other way */
      if (i % 97 == 0)
         set_values[1 + rand() % 3] = 40.0f;
      set_values[4] = (float)(rand() & 1);
      set_values[5] = (float)(i % 4 == 1);
      set_values[6] = (float)(i % 4 == 2);
      if ((bad = run(i & 1, w, h, 1 + rand() % 3, i / 2 % 3, &wide)))
      {
         printf("FAIL %u: %ux%u %s: %u lines differ (hue %g sat %g sharp %g "
               "art %g pal %g atari %g c64 %g)\n", i, w, h,
               i & 1 ? "XRGB8888" : "RGB565", bad, set_values[0],
               set_values[1], set_values[2], set_values[3], set_values[4],
               set_values[5], set_values[6]);
         if (++failed > 5)
            break;
      }
      took += wide;
   }
#ifdef NTSC_SIMD
   if (took < 2000 || took == 3000)
   {
      printf("FAIL: %u of 3000 went eight at a time\n", took);
      failed++;
   }
#endif
   printf(failed ? "[fail] ntsc\n"
         : "[pass] ntsc: eight samples at a time as one at a time, %u runs\n",
         took);
   return failed != 0;
}
