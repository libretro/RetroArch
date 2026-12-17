/* Compare the handheld filters' native kernels on tight and padded RGB565 rows. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "softfilter.h"

extern const struct softfilter_implementation *picoscale_256x_320x240_get_implementation(softfilter_simd_mask_t);
extern const struct softfilter_implementation *upscale_256x_320x240_get_implementation(softfilter_simd_mask_t);
extern const struct softfilter_implementation *upscale_240x160_320x240_get_implementation(softfilter_simd_mask_t);
extern const struct softfilter_implementation *upscale_mix_240x160_320x240_get_implementation(softfilter_simd_mask_t);

struct options
{
   const char *filter_type;
   int keep_aspect;
};

static int get_string(void *data, const char *key, char **value, const char *fallback)
{
   const struct options *opts = (const struct options*)data;
   *value = strdup(strcmp(key, "filter_type") ? fallback : opts->filter_type);
   return *value != NULL;
}

static int get_int(void *data, const char *key, int *value, int fallback)
{
   const struct options *opts = (const struct options*)data;
   *value = strcmp(key, "keep_aspect") ? fallback : opts->keep_aspect;
   return 1;
}

static void render(const struct softfilter_implementation *impl, void *state,
      uint16_t *out, size_t out_stride, const uint16_t *in, size_t in_stride,
      unsigned width, unsigned height)
{
   struct softfilter_work_packet packets[2];
   unsigned i;
   impl->get_work_packets(state, packets, out, out_stride * sizeof(*out),
         in, width, height, in_stride * sizeof(*in));
   for (i = 0; i < impl->query_num_threads(state); i++)
      packets[i].work(state, packets[i].thread_data);
}

static int check(const struct softfilter_implementation *impl, unsigned width,
      unsigned height, const char *filter_type, int keep_aspect)
{
   struct softfilter_config config = {0};
   struct options opts = {filter_type, keep_aspect};
   unsigned x, y, ow, oh;
   /* The 17x9 case uses the pass-through path with equal padded pitches. */
   size_t in_stride = 65536 + width + 6, out_stride;
   uint16_t *input, *padded_input, *output, *reference;
   void *state;
   int ok = 0;
   config.get_int = get_int;
   config.get_string = get_string;
   state = impl->create(&config, SOFTFILTER_FMT_RGB565, SOFTFILTER_FMT_RGB565,
         width, height, 2, 0, &opts);
   if (!state)
      return 0;
   impl->query_output_size(state, &ow, &oh, width, height);
   out_stride = width == 17 ? in_stride : 65536 + ow + 10;
   input = (uint16_t*)calloc(width * height, sizeof(*input));
   padded_input = (uint16_t*)calloc(in_stride * height, sizeof(*input));
   reference = (uint16_t*)malloc(ow * oh * sizeof(*reference));
   output = (uint16_t*)malloc(out_stride * oh * sizeof(*output));
   if (!input || !padded_input || !reference || !output)
      goto done;
   for (y = 0; y < height; y++)
      for (x = 0; x < width; x++)
         padded_input[y * in_stride + x] = input[y * width + x] =
               (uint16_t)((x * 313 + y * 1319) ^ 0x5034);
   memset(reference, 0xa5, ow * oh * sizeof(*reference));
   memset(output, 0xa5, out_stride * oh * sizeof(*output));
   render(impl, state, reference, ow, input, width, width, height);
   render(impl, state, output, out_stride, padded_input, in_stride, width, height);
   for (y = 0; y < oh; y++)
   {
      if (memcmp(output + y * out_stride, reference + y * ow, ow * sizeof(*output)))
         goto done;
      for (x = ow; x < out_stride; x++)
         if (output[y * out_stride + x] != 0xa5a5)
            goto done;
   }
   ok = 1;
done:
   if (!ok)
      fprintf(stderr, "%s %ux%u %s aspect=%d failed\n",
            impl->short_ident, width, height, filter_type, keep_aspect);
   free(output);
   free(reference);
   free(padded_input);
   free(input);
   impl->destroy(state);
   return ok;
}

int main(void)
{
   const struct softfilter_implementation *pico = picoscale_256x_320x240_get_implementation(0);
   const struct softfilter_implementation *scale = upscale_256x_320x240_get_implementation(0);
   const struct softfilter_implementation *gba[] = {
      upscale_240x160_320x240_get_implementation(0),
      upscale_mix_240x160_320x240_get_implementation(0)
   };
   static const unsigned heights[] = {192, 224, 239, 240};
   static const char *modes[] = {"snn", "bl2", "bl4"};
   unsigned i, j;
   int ok = 1;
   for (i = 0; i < sizeof(heights) / sizeof(*heights); i++)
   {
      for (j = 0; j < sizeof(modes) / sizeof(*modes); j++)
         ok &= check(pico, 256, heights[i], modes[j], 1);
      if (heights[i] != 192)
         ok &= check(scale, 256, heights[i], "snn", 1);
   }
   ok &= check(pico, 17, 9, "snn", 1);
   ok &= check(scale, 17, 9, "snn", 1);
   for (i = 0; i < sizeof(gba) / sizeof(*gba); i++)
   {
      ok &= check(gba[i], 240, 160, "snn", 0);
      ok &= check(gba[i], 240, 160, "snn", 1);
      ok &= check(gba[i], 17, 9, "snn", 1);
   }
   if (ok)
      puts("Handheld scaler pixels and row padding match in all 23 cases.");
   return ok ? 0 : 1;
}
