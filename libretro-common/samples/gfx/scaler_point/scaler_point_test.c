/* Point sampling pixels, conversion workspaces and failure handling. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <gfx/scaler/scaler.h>
#include <gfx/scaler/pixconv.h>

static void *frame_allocation;
static size_t frame_bytes_allocated;
static unsigned frame_calls;
static int fail_frame;

static void *frame_malloc(size_t size)
{
   frame_calls++;
   if (fail_frame)
      return NULL;
   assert(!frame_allocation);
   frame_allocation = malloc(size);
   assert(frame_allocation);
   frame_bytes_allocated = size;
   return frame_allocation;
}

static void frame_free(void *p)
{
   if (p == frame_allocation)
      frame_allocation = NULL;
   free(p);
}

#define malloc frame_malloc
#define free frame_free
#include SCALER_SOURCE
#undef malloc
#undef free

static void init(struct scaler_ctx *ctx, enum scaler_type type,
      enum scaler_pix_fmt in_fmt, enum scaler_pix_fmt out_fmt,
      int iw, int ih, int ow, int oh, int ip, int op)
{
   memset(ctx, 0, sizeof(*ctx));
   ctx->scaler_type = type;
   ctx->in_fmt = in_fmt;
   ctx->out_fmt = out_fmt;
   ctx->in_width = iw;
   ctx->in_height = ih;
   ctx->out_width = ow;
   ctx->out_height = oh;
   ctx->in_stride = ip;
   ctx->out_stride = op;
}

static void pixels(int iw, int ih, int ow, int oh, unsigned flip,
      enum scaler_pix_fmt in_fmt, enum scaler_pix_fmt out_fmt, int benchmark)
{
   struct scaler_ctx ctx;
   unsigned bpp_in = in_fmt == SCALER_FMT_BGR24 ? 3
      : (in_fmt == SCALER_FMT_RGB565 ? 2 : 4);
   unsigned bpp_out = out_fmt == SCALER_FMT_BGR24 ? 3
      : (out_fmt == SCALER_FMT_RGB565 ? 2 : 4);
   int ip = (iw * bpp_in + 15) & ~15;
   int op = (ow * bpp_out + 15) & ~15;
   size_t in_size = (size_t)ip * ih;
   size_t out_size = (size_t)op * oh;
   uint8_t *input = (uint8_t*)malloc(in_size);
   uint8_t *output = (uint8_t*)malloc(out_size);
   uint8_t *expected = (uint8_t*)malloc(out_size);
   const uint8_t *src;
   uint8_t *dst, *ref;
   int x, y, repeat, iterations = benchmark ? 30 : 1;
   size_t i, allocated = 0;
   clock_t start;
   double elapsed, scale_elapsed = 0.0;
   assert(input && output && expected);
   for (i = 0; i < in_size; i++) input[i] = (uint8_t)(i * 37 + i / 13);
   memset(output, 0xa5, out_size);
   memset(expected, 0xa5, out_size);
   src = (flip & 1) ? input + (size_t)ip * (ih - 1) : input;
   dst = (flip & 2) ? output + (size_t)op * (oh - 1) : output;
   ref = (flip & 2) ? expected + (size_t)op * (oh - 1) : expected;
   if (flip & 1) ip = -ip;
   if (flip & 2) op = -op;
   for (y = 0; y < oh; y++)
   {
      /* the input sample nearest the output pixel's centre */
      int64_t yp = ((int64_t)ih << 15) / oh;
      int64_t ys = ((int64_t)ih << 16) / oh;
      for (x = 0; x < ow; x++)
      {
         int64_t xp = ((int64_t)iw << 15) / ow;
         int64_t xs = ((int64_t)iw << 16) / ow;
         const void *p;
         void *q = ref + (ptrdiff_t)y * op + (size_t)x * bpp_out;
         uint32_t pixel;
         p = src + (ptrdiff_t)((yp + y * ys) >> 16) * ip
            + (size_t)((xp + x * xs) >> 16) * bpp_in;
         if (in_fmt == SCALER_FMT_RGB565)
            conv_rgb565_argb8888(&pixel, p, 1, 1, 4, 2);
         else if (in_fmt == SCALER_FMT_BGR24)
         {
            const uint8_t *bgr = (const uint8_t*)p;
            pixel = 0xff000000u | ((uint32_t)bgr[2] << 16)
               | ((uint32_t)bgr[1] << 8) | bgr[0];
         }
         else
            memcpy(&pixel, p, 4);
         if (out_fmt == SCALER_FMT_BGR24)
            conv_argb8888_bgr24(q, &pixel, 1, 1, 3, 4);
         else if (out_fmt == SCALER_FMT_ABGR8888)
            conv_argb8888_abgr8888(q, &pixel, 1, 1, 4, 4);
         else if (out_fmt == SCALER_FMT_RGB565)
         {
            uint16_t rgb = (uint16_t)((((pixel >> 19) & 0x1f) << 11)
                  | (((pixel >> 10) & 0x3f) << 5) | ((pixel >> 3) & 0x1f));
            memcpy(q, &rgb, 2);
         }
         else
            memcpy(q, &pixel, 4);
      }
   }
   start = clock();
   for (repeat = 0; repeat < iterations; repeat++)
   {
      init(&ctx, SCALER_TYPE_POINT, in_fmt, out_fmt, iw, ih, ow, oh, ip, op);
      frame_calls = 0;
      frame_bytes_allocated = 0;
      assert(scaler_ctx_gen_filter(&ctx));
      allocated = frame_bytes_allocated;
      if (!benchmark)
      {
         assert(!ctx.scaled.frame && !ctx.scaled.stride);
         if (((in_fmt == SCALER_FMT_ARGB8888 || in_fmt == SCALER_FMT_XRGB2101010)
                  && (out_fmt == SCALER_FMT_ARGB8888 || out_fmt == SCALER_FMT_XRGB2101010))
               || (ow <= iw && oh <= ih
                  && (uint64_t)ow * oh <= (uint64_t)iw * ih / 4))
            assert(!frame_calls && !ctx.frame_arena);
         else
            assert(frame_calls == 1 && ctx.frame_arena);
      }
      scaler_ctx_scale(&ctx, dst, src);
      scaler_ctx_gen_reset(&ctx);
      assert(!frame_allocation);
   }
   elapsed = 1000.0 * (clock() - start) / CLOCKS_PER_SEC / iterations;
   assert(!memcmp(output, expected, out_size));
   if (benchmark)
   {
      init(&ctx, SCALER_TYPE_POINT, in_fmt, out_fmt, iw, ih, ow, oh, ip, op);
      assert(scaler_ctx_gen_filter(&ctx));
      start = clock();
      for (repeat = 0; repeat < iterations; repeat++)
         scaler_ctx_scale(&ctx, dst, src);
      scale_elapsed = 1000.0 * (clock() - start) / CLOCKS_PER_SEC / iterations;
      scaler_ctx_gen_reset(&ctx);
      assert(!memcmp(output, expected, out_size));
      printf("%dx%d -> %dx%d in=%d out=%d: frame arena %lu bytes, setup+scale+reset %.3f ms, reused scale %.3f ms\n",
            iw, ih, ow, oh, (int)in_fmt, (int)out_fmt, (unsigned long)allocated, elapsed, scale_elapsed);
   }
   free(input);
   free(output);
   free(expected);
}

static void modes_and_failures(void)
{
   struct scaler_ctx ctx;
   unsigned type;
   uint32_t input[16 * 16], output[8 * 8];
   for (type = SCALER_TYPE_POINT; type <= SCALER_TYPE_SINC; type++)
   {
      init(&ctx, (enum scaler_type)type, SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888,
            16, 16, 8, 8, 64, 32);
      assert(scaler_ctx_gen_filter(&ctx));
      assert((ctx.scaled.frame != NULL) == (type != SCALER_TYPE_POINT));
      ctx.scaler_type = SCALER_TYPE_POINT;
      assert(scaler_ctx_gen_filter(&ctx));
      assert(!ctx.frame_arena && !ctx.scaled.frame);
      ctx.scaler_type = SCALER_TYPE_BILINEAR;
      assert(scaler_ctx_gen_filter(&ctx));
      assert(ctx.frame_arena && ctx.scaled.frame);
      scaler_ctx_gen_reset(&ctx);
      assert(!frame_allocation);
   }
   init(&ctx, SCALER_TYPE_POINT, SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888,
         16, 16, 8, 8, 64, 32);
   fail_frame = 1;
   frame_calls = 0;
   assert(scaler_ctx_gen_filter(&ctx) && !frame_calls);
   scaler_ctx_gen_reset(&ctx);
   ctx.in_fmt = SCALER_FMT_RGB565;
   assert(scaler_ctx_gen_filter(&ctx) && !frame_calls);
   scaler_ctx_gen_reset(&ctx);
   ctx.scaler_type = SCALER_TYPE_BILINEAR;
   assert(!scaler_ctx_gen_filter(&ctx));
   assert(!ctx.frame_arena && !ctx.filter_arena && !ctx.scaler_special);
   memset(input, 0, sizeof(input));
   memset(output, 0xa5, sizeof(output));
   scaler_ctx_scale(&ctx, output, input);
   assert(output[0] == 0xa5a5a5a5u);
   fail_frame = 0;
   assert(scaler_ctx_gen_filter(&ctx));
   scaler_ctx_gen_reset(&ctx);
   init(&ctx, SCALER_TYPE_POINT, SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888,
         16, 8192, 262144, 2, 64, 1048576);
   assert(!scaler_ctx_gen_filter(&ctx));
   assert(!ctx.frame_arena && !ctx.filter_arena);
}

static void all_rgb565_values(enum scaler_pix_fmt out_fmt)
{
   struct scaler_ctx ctx;
   unsigned x, y;
   size_t out_size = (size_t)256 * 256
      * (out_fmt == SCALER_FMT_BGR24 ? 3 : 4);
   uint16_t *input = (uint16_t*)malloc((size_t)256 * 1024 * 2);
   uint32_t *argb = (uint32_t*)malloc((size_t)256 * 256 * 4);
   uint8_t *output = (uint8_t*)malloc(out_size);
   uint8_t *expected = (uint8_t*)malloc(out_size);
   assert(input && argb && output && expected);
   for (y = 0; y < 1024; y++)
      for (x = 0; x < 256; x++)
         input[y * 256 + x] = (uint16_t)((y / 4) * 256 + x);
   conv_rgb565_argb8888(argb, input, 256, 256, 256 * 4, 256 * 8);
   if (out_fmt == SCALER_FMT_BGR24)
      conv_argb8888_bgr24(expected, argb, 256, 256, 256 * 3, 256 * 4);
   else if (out_fmt == SCALER_FMT_ABGR8888)
      conv_argb8888_abgr8888(expected, argb, 256, 256, 256 * 4, 256 * 4);
   else
      memcpy(expected, argb, out_size);
   init(&ctx, SCALER_TYPE_POINT, SCALER_FMT_RGB565, out_fmt,
         256, 1024, 256, 256, 256 * 2,
         out_fmt == SCALER_FMT_BGR24 ? 256 * 3 : 256 * 4);
   assert(scaler_ctx_gen_filter(&ctx));
   assert(!ctx.frame_arena);
   scaler_ctx_scale(&ctx, output, input);
   assert(!memcmp(output, expected, out_size));
   scaler_ctx_gen_reset(&ctx);
   free(input);
   free(argb);
   free(output);
   free(expected);
}

/* Each output pixel takes the input sample nearest its centre:
 * floor((x + 1/2) * in / out). An odd input size never puts a centre on
 * a boundary between samples, so the pick is never a tie. Both paths:
 * ARGB8888 to itself, and RGB565 to ARGB8888 through the filter. */
static void centres(void)
{
   static const int sizes[][2] = {
      {63, 40}, {63, 100}, {7, 3}, {3, 8}, {5, 2}, {9, 4}, {1, 5}, {65, 64}
   };
   unsigned k;
   for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++)
   {
      int iw = sizes[k][0], ow = sizes[k][1], x, y, path;
      for (path = 0; path < 2; path++)
      {
         struct scaler_ctx ctx;
         uint32_t in32[65 * 65], out[100 * 100];
         uint16_t in16[65 * 65];
         for (y = 0; y < iw; y++)
            for (x = 0; x < iw; x++)
            {
               /* the sample's own column and row in its channels */
               in32[y * iw + x] = 0xff000000u | ((uint32_t)(x * 2) << 16) | ((uint32_t)(y * 2) << 8);
               in16[y * iw + x] = (uint16_t)((x << 11) | (y << 5));
            }
         init(&ctx, SCALER_TYPE_POINT, path ? SCALER_FMT_RGB565 : SCALER_FMT_ARGB8888,
               SCALER_FMT_ARGB8888, iw, iw, ow, ow, iw * (path ? 2 : 4), ow * 4);
         assert(scaler_ctx_gen_filter(&ctx));
         scaler_ctx_scale(&ctx, out, path ? (const void*)in16 : (const void*)in32);
         for (y = 0; y < ow; y++)
            for (x = 0; x < ow; x++)
            {
               int sx = (2 * x + 1) * iw / (2 * ow), sy = (2 * y + 1) * iw / (2 * ow);
               uint32_t want = path
                  ? 0xff000000u | pixconv_rgb565_to_xrgb8888((uint16_t)((sx << 11) | (sy << 5)))
                  : in32[sy * iw + sx];
               assert(out[y * ow + x] == want);
            }
         scaler_ctx_gen_reset(&ctx);
      }
   }
}

/* One row at a time in the same memory, in order and once each */
struct rows
{
   const uint8_t *in;
   uint8_t *row;
   size_t pitch;
   int last, stop;
};

static const void *next_row(void *user, unsigned y)
{
   struct rows *r = (struct rows*)user;
   assert((int)y > r->last);
   if ((int)y >= r->stop)
      return NULL;
   r->last = (int)y;
   memcpy(r->row, r->in + y * r->pitch, r->pitch);
   return r->row;
}

/* A part is the whole's pixels, written nowhere else, reading only the
 * input rows it needs and allocating nothing */
static void parts(enum scaler_type type, enum scaler_pix_fmt fmt,
      int iw, int ih, int ow, int oh, int want)
{
   static const int cuts[][4] = {
      {0, 0, 0, 0}, {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0},
      {0, 0, 0, 1}, {3, 2, 1, 4}, {2, 3, 5, 1}
   };
   struct scaler_ctx ctx;
   enum scaler_pix_fmt to = fmt == SCALER_FMT_XRGB2101010 ? fmt
      : SCALER_FMT_ARGB8888;
   int bpp         = fmt == SCALER_FMT_RGB565 ? 2
      : fmt == SCALER_FMT_BGR24 ? 3 : 4;
   int ip          = iw * bpp + 4;
   size_t os       = (size_t)(ow + 3) * oh;
   uint8_t *in     = (uint8_t*)malloc((size_t)ip * ih + 4);
   uint32_t *whole = (uint32_t*)malloc(os * 4);
   uint32_t *out   = (uint32_t*)malloc(os * 4);
   unsigned c, calls;
   int i, x, y;
   struct rows rows;
   assert(in && whole && out);
   if (bpp == 2)
      ip &= ~1;
   else if (bpp == 4)
      ip &= ~3;
   for (i = 0; i < ip * ih; i++)
      in[i] = (uint8_t)((unsigned)i * 2654435761u >> 21);
   init(&ctx, type, fmt, to, iw, ih, ow, oh, ip, (ow + 3) * 4);
   assert(scaler_ctx_gen_filter(&ctx));
   scaler_ctx_scale(&ctx, whole, in);
   calls      = frame_calls;
   rows.in    = in;
   rows.pitch = (size_t)ip;
   rows.row   = (uint8_t*)malloc((size_t)ip);
   assert(rows.row);
   for (c = 0; c < 6 * sizeof(cuts) / sizeof(cuts[0]); c++)
   {
      const int *cut = cuts[c / 6];
      int step       = (int)(c / 2 % 3) + 1;
      int l = cut[0], t = cut[1];
      int w = ow - l - cut[2], h = oh - t - cut[3];
      int ok;
      if (w <= 0 || h <= 0)
         continue;
      /* The rows @step apart, written one after the other */
      h = (h + step - 1) / step;
      memset(out, 0x5a, os * 4);
      if (!ctx.unscaled && ctx.frame_arena && ctx.scaled.frame)
         memset(ctx.scaled.frame, 0xa5, (size_t)ctx.scaled.stride * ih);
      rows.last = -1;
      rows.stop = ih;
      if (c & 1)
         ok = scaler_ctx_scale_part_from(&ctx, out + t * (ow + 3) + l,
               next_row, &rows, l, t, w, h, step);
      else
         ok = scaler_ctx_scale_part(&ctx, out + t * (ow + 3) + l, in,
               l, t, w, h, step);
      assert(ok == want);
      for (y = 0; y < oh; y++)
         for (x = 0; x < ow + 3; x++)
         {
            int shown = ok && x >= l && x < l + w && y >= t && y < t + h;
            assert(out[y * (ow + 3) + x] == (shown
                     ? whole[(t + (y - t) * step) * (ow + 3) + x]
                     : 0x5a5a5a5au));
         }
   }
   assert(frame_calls == calls);
   rows.last = -1;
   rows.stop = ih / 2;
   assert(!scaler_ctx_scale_part_from(&ctx, out, next_row, &rows,
            0, 0, ow, oh, 1));
   free(rows.row);
   assert(!scaler_ctx_scale_part(&ctx, out, in, 0, 0, ow + 1, oh, 1));
   assert(!scaler_ctx_scale_part(&ctx, out, in, 1, 0, ow, oh, 1));
   assert(!scaler_ctx_scale_part(&ctx, out, in, 0, -1, ow, oh, 1));
   assert(!scaler_ctx_scale_part(&ctx, out, in, 0, 0, 0, oh, 1));
   assert(!scaler_ctx_scale_part(&ctx, out, in, 0, 0, ow, oh, 0));
   assert(oh < 2 || !scaler_ctx_scale_part(&ctx, out, in, 0, 0, ow, oh, 2));
   scaler_ctx_gen_reset(&ctx);
   free(in);
   free(whole);
   free(out);
}

static void parts_all(void)
{
   static const enum scaler_pix_fmt fmts[] = {
      SCALER_FMT_ARGB8888, SCALER_FMT_RGB565, SCALER_FMT_BGR24,
      SCALER_FMT_0RGB1555, SCALER_FMT_XRGB2101010
   };
   static const int sizes[][4] = {
      {64, 48, 97, 131}, {64, 48, 256, 192}, {64, 48, 31, 17},
      {64, 48, 64, 47}, {101, 77, 102, 20}, {64, 48, 64, 48}
   };
   unsigned f, n;
   int type;
   for (type = SCALER_TYPE_POINT; type <= SCALER_TYPE_SINC; type++)
      for (f = 0; f < sizeof(fmts) / sizeof(fmts[0]); f++)
         for (n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++)
            parts((enum scaler_type)type, fmts[f],
                  sizes[n][0], sizes[n][1], sizes[n][2], sizes[n][3],
                  sizes[n][0] != sizes[n][2] || sizes[n][1] != sizes[n][3]);
}

int main(int argc, char **argv)
{
   static const enum scaler_pix_fmt fmts[][2] = {
      {SCALER_FMT_ARGB8888, SCALER_FMT_ABGR8888},
      {SCALER_FMT_RGB565, SCALER_FMT_ABGR8888},
      {SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888},
      {SCALER_FMT_RGB565, SCALER_FMT_BGR24},
      {SCALER_FMT_XRGB2101010, SCALER_FMT_XRGB2101010},
      {SCALER_FMT_RGB565, SCALER_FMT_ARGB8888},
      {SCALER_FMT_ARGB8888, SCALER_FMT_BGR24},
      {SCALER_FMT_BGR24, SCALER_FMT_ARGB8888},
      {SCALER_FMT_BGR24, SCALER_FMT_RGB565}
   };
   static const int sizes[][4] = {
      {32, 24, 8, 6}, {7, 5, 13, 9}, {17, 9, 3, 2},
      {8, 8, 8, 4}, {8, 8, 4, 8}, {2, 2, 1, 1},
      {9, 9, 4, 4}, {9, 9, 5, 5}, {16, 8, 8, 4},
      {16, 9, 16, 8}, {33, 1, 8, 1}
   };
   unsigned size, flip, fmt;
   (void)argv;
   if (argc > 1)
   {
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888, 1);
      pixels(1920, 1080, 3840, 2160, 0, SCALER_FMT_ARGB8888, SCALER_FMT_ARGB8888, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_RGB565, SCALER_FMT_BGR24, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_RGB565, SCALER_FMT_ARGB8888, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_ARGB8888, SCALER_FMT_BGR24, 1);
      pixels(1920, 1080, 1920, 1079, 0, SCALER_FMT_RGB565, SCALER_FMT_ARGB8888, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_BGR24, SCALER_FMT_ARGB8888, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_BGR24, SCALER_FMT_RGB565, 1);
      pixels(1920, 1080, 1920, 1079, 0, SCALER_FMT_BGR24, SCALER_FMT_RGB565, 1);
      /* The Switch software driver's frames: a core's output scaled up
       * to its ABGR8888 framebuffer */
      pixels(256, 224, 1280, 720, 0, SCALER_FMT_RGB565, SCALER_FMT_ABGR8888, 1);
      pixels(256, 224, 1280, 720, 0, SCALER_FMT_ARGB8888, SCALER_FMT_ABGR8888, 1);
      pixels(320, 240, 960, 720, 0, SCALER_FMT_RGB565, SCALER_FMT_ABGR8888, 1);
      pixels(640, 480, 960, 720, 0, SCALER_FMT_ARGB8888, SCALER_FMT_ABGR8888, 1);
      pixels(1280, 720, 1280, 720, 0, SCALER_FMT_RGB565, SCALER_FMT_ABGR8888, 1);
      pixels(3840, 2160, 640, 480, 0, SCALER_FMT_ARGB8888, SCALER_FMT_ABGR8888, 1);
      return 0;
   }
   for (size = 0; size < sizeof(sizes) / sizeof(sizes[0]); size++)
      for (flip = 0; flip < 4; flip++)
         for (fmt = 0; fmt < sizeof(fmts) / sizeof(fmts[0]); fmt++)
            pixels(sizes[size][0], sizes[size][1], sizes[size][2], sizes[size][3], flip,
                  fmts[fmt][0], fmts[fmt][1], 0);
   centres();
   modes_and_failures();
   all_rgb565_values(SCALER_FMT_ARGB8888);
   all_rgb565_values(SCALER_FMT_BGR24);
   all_rgb565_values(SCALER_FMT_ABGR8888);
   puts("PASS: point pixels at the nearest centres, pixels/strides, native and converted formats incl. one-pass ABGR8888, mode changes, allocation failure and bounds");
   parts_all();
   return 0;
}
