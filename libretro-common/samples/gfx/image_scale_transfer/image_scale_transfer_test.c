/* Image scaling preserves pixels, ownership and allocation bounds. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>
#include <retro_endianness.h>
#include <formats/image.h>
#include <gfx/scaler/scaler.h>

static struct { void *ptr; size_t bytes; } buffers[8];
static unsigned calls, source_frees;
static size_t live, peak;
static int budget = -1;
static void *source_pixels;
static unsigned filter_calls;

static bool observed_filter(struct scaler_ctx *ctx);

static void *image_malloc(size_t bytes)
{
   unsigned i;
   void *p;
   calls++;
   if (budget >= 0 && calls > (unsigned)budget)
      return NULL;
   p = malloc(bytes);
   assert(p);
   for (i = 0; i < 8; i++)
      if (!buffers[i].ptr)
      {
         buffers[i].ptr = p;
         buffers[i].bytes = bytes;
         live += bytes;
         if (live > peak) peak = live;
         return p;
      }
   abort();
}

static void image_free(void *p)
{
   unsigned i;
   if (p && p == source_pixels)
   {
      source_frees++;
      source_pixels = NULL;
   }
   for (i = 0; p && i < 8; i++)
      if (p == buffers[i].ptr)
      {
         live -= buffers[i].bytes;
         buffers[i].ptr = NULL;
         break;
      }
   free(p);
}

#define malloc image_malloc
#define free image_free
#define scaler_ctx_gen_filter observed_filter
#include SCALING_SOURCE
#undef malloc
#undef free
#undef scaler_ctx_gen_filter

static bool observed_filter(struct scaler_ctx *ctx)
{
   filter_calls++;
   return scaler_ctx_gen_filter(ctx);
}

static void init(struct texture_image *img, unsigned w, unsigned h, int pix10)
{
   size_t i;
   memset(img, 0, sizeof(*img));
   img->width = w;
   img->height = h;
   img->pix10 = pix10 != 0;
   img->supports_rgba = true;
   img->pixels = (uint32_t*)malloc((size_t)w * h * 4);
   assert(img->pixels);
   source_pixels = img->pixels;
   source_frees = calls = 0;
   filter_calls = 0;
   assert(!live);
   peak = 0;
   for (i = 0; i < (size_t)w * h; i++)
      img->pixels[i] = (uint32_t)(i * 1234567u + 0x8193abcd);
}

static void exact(unsigned w, unsigned h, unsigned cap, int pix10)
{
   struct texture_image img;
   uint32_t expected[128];
   unsigned f = w / cap;
   unsigned dw = w / f, dh = h / f;
   unsigned x, y, i, j, c, n = f * f;
   assert(dw * dh <= 128);
   init(&img, w, h, pix10);
   for (y = 0; y < dh; y++)
      for (x = 0; x < dw; x++)
      {
         unsigned sums[4] = {0, 0, 0, 0};
         for (j = 0; j < f; j++)
            for (i = 0; i < f; i++)
            {
               uint32_t p = img.pixels[(size_t)(y * f + j) * w + x * f + i];
               if (pix10)
                  for (c = 0; c < 3; c++) sums[c] += (p >> (c * 10)) & 1023;
               else
                  for (c = 0; c < 4; c++) sums[c] += (p >> (c * 8)) & 255;
            }
         expected[y * dw + x] = pix10 ? 0xc0000000u : 0;
         for (c = 0; c < (pix10 ? 3u : 4u); c++)
            expected[y * dw + x] |= (sums[c] / n) << (c * (pix10 ? 10 : 8));
      }
   /* An exact box reduction is made in the image's own buffer: no
    * allocation at all, so none is allowed. */
   budget = 0;
   assert(image_texture_scale(&img, 0, cap));
   assert(calls == 0 && source_frees == 0 && !live);
   assert(img.width == dw && img.height == dh);
   assert(img.supports_rgba && img.pix10 == (pix10 != 0));
   assert(!memcmp(img.pixels, expected, (size_t)dw * dh * 4));
   image_free(img.pixels);
   assert(!live);
   budget = -1;
}

static void failures(void)
{
   struct texture_image img;
   /* A reduction that needs the sinc stage: its buffer comes first, and
    * the box stage, which works in place, only runs once that and the
    * filter are in hand - so a failure leaves the image untouched. */
   init(&img, 39, 29, 0);
   budget = 0;
   assert(!image_texture_scale(&img, 0, 16));
   assert(!source_frees && img.pixels == source_pixels);
   assert(img.width == 39 && img.height == 29 && !live);
   budget = -1;
   calls = 0;
   assert(image_texture_scale(&img, 0, 16));
   assert(img.width == 16 && img.height == 11 && calls == 1);
   assert(source_frees == 1);
   image_free(img.pixels);
   assert(!live);
   init(&img, 19, 13, 0);
   assert(!image_texture_scale(&img, 0, 8));
   assert(img.width == 19 && img.height == 13 && calls == 1);
   assert(!source_frees && !live);
   image_free(img.pixels);
}

static void benchmark(int pix10)
{
   struct texture_image img;
   double elapsed = 0.0;
   unsigned repeat;
   size_t maximum = 0;
   for (repeat = 0; repeat < 12; repeat++)
   {
      clock_t start;
      init(&img, 3840, 2160, pix10);
      start = clock();
      assert(image_texture_scale(&img, 0, 1920));
      elapsed += 1000.0 * (clock() - start) / CLOCKS_PER_SEC;
      if (peak > maximum) maximum = peak;
      image_free(img.pixels);
      assert(!live);
   }
   printf("4K -> 1920x1080 pix10=%d: additional image storage %lu bytes, downscale %.3f ms\n",
         pix10, (unsigned long)maximum, elapsed / 12);
}

static void upscale(unsigned factor, int pix10)
{
   struct texture_image img;
   uint32_t *expected;
   unsigned x, y, dw = 7 * factor, dh = 3 * factor;
   init(&img, 7, 3, pix10);
   expected = (uint32_t*)malloc((size_t)dw * dh * 4);
   assert(expected);
   /* every pixel repeated factor times each way */
   for (y = 0; y < dh; y++)
      for (x = 0; x < dw; x++)
         expected[(size_t)y * dw + x] = img.pixels[(size_t)(y / factor) * 7 + x / factor];
   assert(image_texture_scale(&img, 3 * factor, 0));
   assert(img.width == dw && img.height == dh);
   assert(img.pix10 == (pix10 != 0) && img.supports_rgba);
   assert(calls == 1 && source_frees == 1);
   assert(filter_calls == ((factor & (factor - 1)) != 0));
   assert(!memcmp(img.pixels, expected, (size_t)dw * dh * 4));
   image_free(img.pixels);
   free(expected);
   assert(!live);
}

static void upscale_failures(void)
{
   struct texture_image img, dst;
   uint32_t pixel = 0;
   init(&img, 7, 3, 0);
   budget = 0;
   assert(!image_texture_scale(&img, 6, 0));
   assert(img.width == 7 && img.height == 3 && !source_frees);
   assert(!filter_calls && !live);
   budget = 1;
   calls = 0;
   assert(image_texture_scale(&img, 6, 0));
   assert(source_frees == 1 && !filter_calls);
   image_free(img.pixels);
   assert(!live);
   budget = -1;
   memset(&img, 0, sizeof(img));
   memset(&dst, 0, sizeof(dst));
   img.pixels = &pixel;
   img.width = UINT_MAX / 2 + 2;
   img.height = 1;
   calls = filter_calls = 0;
   assert(!upscale_image(2, &img, &dst));
   assert(!calls && !filter_calls && !dst.pixels);
   img.width = img.height = 65537;
   assert(!upscale_image(2, &img, &dst));
   assert(!calls && !dst.pixels);
}

static void benchmark_upscale(unsigned factor, int pix10)
{
   struct texture_image img;
   unsigned repeat, generated = 0;
   double elapsed = 0.0;
   for (repeat = 0; repeat < 40; repeat++)
   {
      clock_t start;
      init(&img, 320, 240, pix10);
      start = clock();
      assert(image_texture_scale(&img, 240 * factor, 0));
      elapsed += 1000.0 * (clock() - start) / CLOCKS_PER_SEC;
      generated += filter_calls;
      image_free(img.pixels);
      assert(!live);
   }
   printf("320x240 upscale %ux pix10=%d: %.3f ms, %u filter setups / 40 calls\n",
         factor, pix10, elapsed / 40, generated);
}

static void large_box(unsigned factor, int pix10, uint32_t pixel)
{
   struct texture_image img;
   size_t i, count = (size_t)factor * factor;
   uint32_t expected = pix10 ? 0xc0000000u | (pixel & 0x3fffffffu) : pixel;
   init(&img, factor, factor, pix10);
   for (i = 0; i < count; i++) img.pixels[i] = pixel;
   assert(image_texture_scale(&img, 0, 1));
   assert(img.width == 1 && img.height == 1);
   assert(img.pixels[0] == expected);
   assert(source_frees == 0 && calls == 0);
   image_free(img.pixels);
   assert(!live);
}

/* A row as the decoders hand it over: bytes, not words */
static const uint8_t *row_bytes(const uint32_t *px, unsigned w)
{
#ifdef MSB_FIRST
   static uint8_t row[4100 * 4];
   unsigned i;
   assert(w <= 4100);
   for (i = 0; i < w * 4; i++)
      row[i] = (uint8_t)(px[i / 4] >> (8 * (i % 4)));
   return row;
#else
   return (const uint8_t*)px;
#endif
}

/* The longest side lands on the cap, the other in proportion */
static void capped_sizes(void)
{
   static const unsigned caps[] = { 1, 32, 64, 128, 192, 256, 512, 720, 1080 };
   unsigned c, w, dw, dh, f, bw, bh;
   for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
      for (w = caps[c] + 1; w <= 4096; w++)
      {
         assert(downscale_plan(w, w, caps[c], &dw, &dh, &f, &bw, &bh));
         assert(dw == caps[c] && dh == caps[c]);
      }
   assert(downscale_plan(513, 385, 128, &dw, &dh, &f, &bw, &bh));
   assert(dw == 128 && dh == 96);
   assert(downscale_plan(385, 513, 128, &dw, &dh, &f, &bw, &bh));
   assert(dw == 96 && dh == 128);
}

/* image_texture_downscale_sink fed a row at a time, in either order,
 * gives what image_texture_scale gives the whole surface, bit for bit;
 * it declines what the scale would not box; a row short and it fails. */
static void rows_one(unsigned w, unsigned h, unsigned cap, int bottom_up)
{
   struct texture_image img, ref;
   void     *b;
   uint32_t *out = NULL;
   unsigned  ow = 0, oh = 0, y;
   bool      ok;

   init(&img, w, h, 0);
   ref        = img;
   ref.pixels = (uint32_t*)image_malloc((size_t)w * h * 4);
   memcpy(ref.pixels, img.pixels, (size_t)w * h * 4);
   source_pixels = NULL;
   image_texture_scale(&ref, 0, cap);

   b = image_texture_downscale_sink.begin(w, h, cap);
   if (b)
   {
      for (y = 0; y < h; y++)
      {
         unsigned row = bottom_up ? h - 1 - y : y;
         image_texture_downscale_sink.put(b, row,
               row_bytes(img.pixels + (size_t)row * w, w));
      }
      ok = image_texture_downscale_sink.finish(b, &out, &ow, &oh);
      image_texture_downscale_sink.release(b);
      if (!ok)
      {
         /* The sinc stage refused: the scale left the image whole,
          * and so does the loader, by decoding it whole */
         assert(ref.width == w && ref.height == h);
         goto done;
      }
      assert(ow == ref.width && oh == ref.height);
      assert(!memcmp(out, ref.pixels, (size_t)ow * oh * 4));
      image_free(out);

      /* One row missing: no image */
      b = image_texture_downscale_sink.begin(w, h, cap);
      assert(b);
      for (y = 1; y < h; y++)
         image_texture_downscale_sink.put(b, y,
               row_bytes(img.pixels + (size_t)y * w, w));
      out = NULL;
      assert(!image_texture_downscale_sink.finish(b, &out, &ow, &oh));
      assert(!out);
      image_texture_downscale_sink.release(b);
   }
   else
      /* Declined: the scale left it whole or did not box it */
      assert(ref.width * 2 > w || ref.width == w);
done:
   image_free(ref.pixels);
   image_free(img.pixels);
   /* The box-only path hands its tail back with realloc, which these
    * hooks do not see, so the bookkeeping is reset rather than
    * checked; leaks are the sanitizer's to find. */
   memset(buffers, 0, sizeof(buffers));
   live = 0;
}

static void row_storage(unsigned factor, unsigned cap)
{
   size_t before = live;
   unsigned start = calls;
   image_box_rows_t *b = image_box_rows_new(40 * factor, 32 * factor, cap);
   size_t bytes = factor <= 16 ? sizeof(uint64_t) : 4 * sizeof(uint32_t);
   assert(b && b->f == factor && b->bw == 40);
   assert(b->mode == (cap == 40 ? BOX_ROWS_EXACT : BOX_ROWS_UNDECIDED));
   assert(calls == start + 2);
   assert(live - before == 40 * bytes + (size_t)b->dw * b->dh * sizeof(uint32_t));
   image_box_rows_free(b);
   assert(live == before);
}

static void row_alignment(void)
{
   uint32_t src[41], *ref = NULL;
   unsigned pass, y, x, rw = 0, rh = 0;
   size_t before = live;
   for (pass = 0; pass < 4; pass++)
   {
      uint32_t *out = NULL;
      unsigned ow = 0, oh = 0;
      image_box_rows_t *b = image_box_rows_new(40, 32, 33);
      assert(b && b->f == 1 && !b->work);
      for (y = 0; y < 32; y++)
      {
         unsigned row = pass == 1 ? 31 - y : pass == 2 ? (y ^ 1) : y;
         uint8_t *px = (uint8_t*)src + (pass ? y % 4 : 0);
         for (x = 0; x < 160; x++)
            px[x] = (uint8_t)(row * 17 + x);
         if (pass == 3)
            budget = (int)calls;
         image_box_rows_put(b, row, px);
         budget = -1;
      }
      if (pass == 3)
      {
         assert(b->failed && !image_box_rows_finish(b, &out, &ow, &oh));
         assert(!out);
      }
      else
      {
         assert(image_box_rows_finish(b, &out, &ow, &oh));
         if (!pass)
         {
#ifndef MSB_FIRST
            assert(!b->work);
#endif
            ref = out;
            rw = ow;
            rh = oh;
         }
         else
         {
            assert(ow == rw && oh == rh);
            assert(!memcmp(ref, out, (size_t)ow * oh * sizeof(*out)));
            assert((pass == 1) == (b->work != NULL));
            image_free(out);
         }
      }
      image_box_rows_free(b);
   }
   image_free(ref);
   assert(live == before);
}

static void rows(void)
{
   static const unsigned sizes[][2] = {
      { 64, 64 }, { 1000, 700 }, { 1023, 1025 }, { 2049, 517 },
      { 333, 2900 }, { 4100, 31 }, { 640, 480 }, { 2000, 2000 } };
   static const unsigned caps[] = { 7, 32, 100, 256, 333, 600, 1000 };
   unsigned s, c;
   for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
      for (c = 0; c < sizeof(caps) / sizeof(caps[0]); c++)
      {
         rows_one(sizes[s][0], sizes[s][1], caps[c], 0);
         rows_one(sizes[s][0], sizes[s][1], caps[c], 1);
      }
}

int main(int argc, char **argv)
{
   int pix10;
   if (argc > 1)
   {
      if (!strcmp(argv[1], "--bench-upscale"))
      {
         for (pix10 = 0; pix10 < 2; pix10++)
         {
            benchmark_upscale(2, pix10);
            benchmark_upscale(4, pix10);
            benchmark_upscale(8, pix10);
         }
         return 0;
      }
      benchmark(0);
      benchmark(1);
      return 0;
   }
   for (pix10 = 0; pix10 < 2; pix10++)
   {
      exact(16, 8, 8, pix10);
      exact(32, 16, 8, pix10);
      upscale(2, pix10);
      upscale(3, pix10);
      upscale(4, pix10);
      upscale(5, pix10);
      upscale(8, pix10);
      upscale(16, pix10);
   }
   failures();
   upscale_failures();
   large_box(2048, 1, 0xffffffffu);
   large_box(4096, 1, 0xc0000000u | (1000u << 20) | (511u << 10) | 777u);
   large_box(4096, 0, 0xffffffffu);
   large_box(8192, 0, 0xf1e2d3c4u);
   capped_sizes();
   row_alignment();
   row_storage(2, 40);
   row_storage(16, 33);
   row_storage(32, 33);
   rows();
   puts("PASS: 8/10-bit box and upscale pixels, ownership, bounds, failure/retry, large-factor sums, row-fed downscale");
   return 0;
}
