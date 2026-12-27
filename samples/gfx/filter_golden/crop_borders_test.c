/* The Crop Borders video filter: each pixel against the position worked
 * out here, for whole and fractional crops and both formats; a negative
 * crop, which must not read outside the frame; and one that leaves
 * nothing, which must give black, not what the buffer held before. Run
 * with SANITIZER=address,undefined for the first of those. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../../../gfx/video_filters/crop_borders.c"

static float set_x, set_y;

static int get_float(void *userdata, const char *key, float *val, float def)
{
   (void)userdata;
   (void)def;
   *val = strcmp(key, "crop_x") ? set_y : set_x;
   return 1;
}

static uint32_t pixel(const void *p, size_t i, int is32)
{
   return is32 ? ((const uint32_t*)p)[i] : ((const uint16_t*)p)[i];
}

/* The number of pixels that are wrong */
static unsigned run(int is32, unsigned w, unsigned h, float cx, float cy)
{
   struct softfilter_config cfg;
   struct softfilter_work_packet pk;
   const struct softfilter_implementation *impl =
      softfilter_get_implementation(0);
   unsigned x, y, bad = 0;
   size_t bpp         = is32 ? 4 : 2;
   size_t in_px       = w + 3;
   size_t out_px      = w + 5;
   /* No slack after the last row, so that a read past it is caught */
   size_t in_n        = in_px * (h - 1) + w;
   size_t out_n       = out_px * h;
   unsigned char *in  = (unsigned char*)malloc(in_n * bpp);
   unsigned char *out = (unsigned char*)malloc(out_n * bpp);
   void *filt;

   memset(&cfg, 0, sizeof(cfg));
   cfg.get_float = get_float;
   set_x         = cx;
   set_y         = cy;
   for (x = 0; x < in_n * bpp; x++)
      in[x] = (unsigned char)(x * 73 + (x >> 8) * 31 + 1);
   memset(out, 0xa5, out_n * bpp);

   filt = impl->create(&cfg,
         is32 ? SOFTFILTER_FMT_XRGB8888 : SOFTFILTER_FMT_RGB565,
         is32 ? SOFTFILTER_FMT_XRGB8888 : SOFTFILTER_FMT_RGB565,
         w, h, 1, 0, NULL);
   memset(&pk, 0, sizeof(pk));
   impl->get_work_packets(filt, &pk, out, out_px * bpp, in, w, h, in_px * bpp);
   pk.work(filt, pk.thread_data);
   impl->destroy(filt);

   if (cx < 0.0f)
      cx = 0.0f;
   if (cy < 0.0f)
      cy = 0.0f;
   for (y = 0; y < h; y++)
      for (x = 0; x < out_px; x++)
      {
         uint32_t want = is32 ? 0xa5a5a5a5u : 0xa5a5u;
         float vw      = (float)w - cx * 2.0f;
         float vh      = (float)h - cy * 2.0f;
         if (x < w)
         {
            want = 0;
            if (vw > 0.0f && vh > 0.0f)
            {
               volatile float sx = vw / (float)w;
               volatile float sy = vh / (float)h;
               unsigned ix = (unsigned)(cx + x * sx);
               unsigned iy = (unsigned)(cy + y * sy);
               want        = pixel(in, iy * in_px + ix, is32);
            }
         }
         if (pixel(out, y * out_px + x, is32) != want)
            bad++;
      }
   free(in);
   free(out);
   return bad;
}

int main(void)
{
   static const unsigned dims[][2]  = {
      { 1, 1 }, { 17, 9 }, { 256, 224 }, { 320, 240 } };
   static const float crops[][2]    = {
      { 0.0f, 0.0f }, { 8.0f, 8.0f }, { 0.5f, 3.25f }, { 0.0f, 4.0f },
      { -8.0f, -8.0f }, { -0.5f, 2.0f }, { 4.0f, -300.0f },
      { 160.0f, 0.0f }, { 0.0f, 500.0f } };
   unsigned d, c, f, fails = 0;

   for (d = 0; d < sizeof(dims) / sizeof(dims[0]); d++)
      for (c = 0; c < sizeof(crops) / sizeof(crops[0]); c++)
         for (f = 0; f < 2; f++)
         {
            unsigned bad = run((int)f, dims[d][0], dims[d][1],
                  crops[c][0], crops[c][1]);
            if (!bad)
               continue;
            printf("[FAILED] %ux%u crop %.2f,%.2f %s: %u pixels\n",
                  dims[d][0], dims[d][1], crops[c][0], crops[c][1],
                  f ? "XRGB8888" : "RGB565", bad);
            fails++;
         }
   printf("crop_borders_test: %s\n", fails ? "FAILED" : "PASS");
   return fails ? 1 : 0;
}
