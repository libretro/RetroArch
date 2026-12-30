/* Exhaustive check of the pixconv converters against per-channel
 * reference conversions.  Every 16-bit input value is converted, in
 * rows whose width is not a multiple of any SIMD block so both the
 * vector body and the scalar tail are exercised.  The Makefile
 * also builds it without SSE2 and without any SIMD, so the MMX and
 * whole-row scalar paths are covered too.  Returns 0 when every
 * pixel matches. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <gfx/scaler/pixconv.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>

#define ROW_W 263
#define ROWS  ((0x10000 + ROW_W - 1) / ROW_W)
#define NPIX  (ROW_W * ROWS)

static unsigned failures;

static void test_abgr_scaler(void)
{
   struct scaler_ctx ctx;
   struct scaler_ctx *scaler = &ctx;
   uint32_t input[27], output[30];
   unsigned alpha, x, y;
   memset(&ctx, 0, sizeof(ctx));
   ctx.in_width = ctx.out_width = 7;
   ctx.in_height = ctx.out_height = 3;
   ctx.in_fmt = SCALER_FMT_ABGR8888;
   ctx.out_fmt = SCALER_FMT_ARGB8888;
   ctx.in_stride = 9 * sizeof(uint32_t);
   ctx.out_stride = 10 * sizeof(uint32_t);
   if (!scaler_ctx_gen_filter(&ctx))
   {
      printf("FAIL: ABGR to ARGB scaler unavailable\n");
      failures++;
      return;
   }
   for (alpha = 0; alpha < 256; alpha++)
   {
      memset(input, 0xa5, sizeof(input));
      memset(output, 0x5a, sizeof(output));
      for (y = 0; y < 3; y++)
         for (x = 0; x < 7; x++)
            input[y * 9 + x] = (alpha << 24) | ((x + 17) << 16)
               | ((y + 33) << 8) | (x + y + 49);
      scaler_ctx_scale_direct(scaler, output, input);
      for (y = 0; y < 3; y++)
         for (x = 0; x < 10; x++)
         {
            uint32_t expected = x < 7 ? (alpha << 24)
               | ((x + y + 49) << 16) | ((y + 33) << 8) | (x + 17)
               : 0x5a5a5a5au;
            if (output[y * 10 + x] != expected)
               failures++;
         }
   }
   scaler_ctx_gen_reset(&ctx);
}

/* A same-format conversion at one size copies each row's own pixels:
 * into a rectangle inside a larger image the rest of every row stays
 * as it was, and the last row stops at the rectangle's edge rather than
 * running a stride past it. For each pixel size. */
static void test_copy_into_rect(void)
{
   static const enum scaler_pix_fmt fmts[3] = {
      SCALER_FMT_RGB565, SCALER_FMT_BGR24, SCALER_FMT_ARGB8888
   };
   static const unsigned bpps[3] = { 2, 3, 4 };
   unsigned f;
   for (f = 0; f < 3; f++)
   {
      struct scaler_ctx ctx;
      struct scaler_ctx *scaler = &ctx;
      unsigned bpp = bpps[f];
      /* 5x3 into an image 12x4 at column 2 */
      uint8_t input[3 * 16 * 4];
      uint8_t output[4 * 12 * 4];
      unsigned x, y, b;
      memset(&ctx, 0, sizeof(ctx));
      ctx.in_width   = ctx.out_width  = 5;
      ctx.in_height  = ctx.out_height = 3;
      ctx.in_fmt     = ctx.out_fmt    = fmts[f];
      ctx.in_stride  = (int)(16 * bpp);
      ctx.out_stride = (int)(12 * bpp);
      if (!scaler_ctx_gen_filter(&ctx))
      {
         printf("FAIL: same-format copy unavailable (%u bpp)\n", bpp);
         failures++;
         continue;
      }
      for (b = 0; b < sizeof(input); b++)
         input[b] = (uint8_t)(b * 7 + 1);
      memset(output, 0x5a, sizeof(output));
      scaler_ctx_scale_direct(scaler, output + 2 * bpp, input);
      for (y = 0; y < 4; y++)
         for (x = 0; x < 12; x++)
            for (b = 0; b < bpp; b++)
            {
               uint8_t got  = output[(y * 12 + x) * bpp + b];
               uint8_t want = (y < 3 && x >= 2 && x < 7)
                  ? input[y * 16 * bpp + (x - 2) * bpp + b] : 0x5a;
               if (got != want)
               {
                  printf("FAIL: %u bpp copy at (%u,%u) byte %u: %02x, "
                        "want %02x\n", bpp, x, y, b, got, want);
                  failures++;
                  x = 12;
                  y = 4;
                  break;
               }
            }
      scaler_ctx_gen_reset(&ctx);
   }
}

/* A converter made before its size is known, as the frontend makes its
 * 0RGB1555 one: generated at 0 x 0, then given each frame's size and
 * run. It must come up, own no intermediate frames (an unscaled
 * conversion runs between the caller's buffers), and convert. */
static void test_sizeless_converter(void)
{
   struct scaler_ctx ctx;
   struct scaler_ctx *scaler = &ctx;
   uint16_t input[5 * 3], output[6 * 3], expect;
   unsigned x, y;
   memset(&ctx, 0, sizeof(ctx));
   ctx.scaler_type = SCALER_TYPE_POINT;
   ctx.in_fmt      = SCALER_FMT_0RGB1555;
   ctx.out_fmt     = SCALER_FMT_RGB565;
   if (!scaler_ctx_gen_filter(&ctx))
   {
      printf("FAIL: 0RGB1555 to RGB565 converter refused at 0 x 0\n");
      failures++;
      return;
   }
   if (ctx.frame_arena || ctx.filter_arena)
   {
      printf("FAIL: an unscaled converter owns intermediate frames\n");
      failures++;
   }
   for (y = 0; y < 3; y++)
      for (x = 0; x < 5; x++)
         input[y * 5 + x] = (uint16_t)(0x1234 + y * 977 + x * 131);
   memset(output, 0x5a, sizeof(output));
   ctx.in_width   = ctx.out_width  = 5;
   ctx.in_height  = ctx.out_height = 3;
   ctx.in_stride  = 5 * sizeof(uint16_t);
   ctx.out_stride = 6 * sizeof(uint16_t);
   scaler_ctx_scale_direct(scaler, output, input);
   for (y = 0; y < 3; y++)
      for (x = 0; x < 6; x++)
      {
         if (x < 5)
            conv_0rgb1555_rgb565(&expect, &input[y * 5 + x], 1, 1, 2, 2);
         else
            expect = 0x5a5a;
         if (output[y * 6 + x] != expect)
         {
            printf("FAIL: sizeless converter pixel %u,%u: %04x, not %04x\n",
                  x, y, output[y * 6 + x], expect);
            failures++;
         }
      }
   scaler_ctx_gen_reset(&ctx);
}

static uint32_t x5(uint32_t v) { return (v << 3) | (v >> 2); }
static uint32_t x6(uint32_t v) { return (v << 2) | (v >> 4); }
static uint32_t x4(uint32_t v) { return (v << 4) | v; }

static uint32_t ref_565_rgb(uint32_t c)
{
   return (x5((c >> 11) & 0x1f) << 16) | (x6((c >> 5) & 0x3f) << 8)
         | x5(c & 0x1f);
}

static uint32_t ref_565_bgr(uint32_t c)
{
   return (x5(c & 0x1f) << 16) | (x6((c >> 5) & 0x3f) << 8)
         | x5((c >> 11) & 0x1f);
}

static uint32_t ref_1555_rgb(uint32_t c)
{
   return (x5((c >> 10) & 0x1f) << 16) | (x5((c >> 5) & 0x1f) << 8)
         | x5(c & 0x1f);
}

static uint32_t ref_1555_bgr(uint32_t c)
{
   return (x5(c & 0x1f) << 16) | (x5((c >> 5) & 0x1f) << 8)
         | x5((c >> 10) & 0x1f);
}

static uint32_t ref_rgba4444_argb(uint32_t c)
{
   return (x4(c & 0xf) << 24) | (x4((c >> 12) & 0xf) << 16)
         | (x4((c >> 8) & 0xf) << 8) | x4((c >> 4) & 0xf);
}

static uint32_t ref_argb4444_argb(uint32_t c)
{
   return (x4((c >> 12) & 0xf) << 24) | (x4((c >> 8) & 0xf) << 16)
         | (x4((c >> 4) & 0xf) << 8) | x4(c & 0xf);
}

static uint32_t ref_argb4444_abgr(uint32_t c)
{
   return (x4((c >> 12) & 0xf) << 24) | (x4(c & 0xf) << 16)
         | (x4((c >> 4) & 0xf) << 8) | x4((c >> 8) & 0xf);
}

static void check(const char *what, unsigned idx,
      uint32_t got, uint32_t want)
{
   if (got == want)
      return;
   if (failures < 16)
      printf("FAIL %s: input %u got %08lx want %08lx\n", what, idx,
            (unsigned long)got, (unsigned long)want);
   failures++;
}

static void test_helpers(void)
{
   uint32_t c;
   for (c = 0; c < 0x10000; c++)
   {
      check("pixconv_rgb565_to_xrgb8888", c,
            pixconv_rgb565_to_xrgb8888(c), ref_565_rgb(c));
      check("pixconv_rgb565_to_xbgr8888", c,
            pixconv_rgb565_to_xbgr8888(c), ref_565_bgr(c));
      check("pixconv_0rgb1555_to_xrgb8888", c,
            pixconv_0rgb1555_to_xrgb8888(c), ref_1555_rgb(c));
      check("pixconv_0rgb1555_to_xbgr8888", c,
            pixconv_0rgb1555_to_xbgr8888(c), ref_1555_bgr(c));
      check("pixconv_rgba4444_to_argb8888", c,
            pixconv_rgba4444_to_argb8888(c), ref_rgba4444_argb(c));
      check("pixconv_argb4444_to_argb8888", c,
            pixconv_argb4444_to_argb8888(c), ref_argb4444_argb(c));
      check("pixconv_argb4444_to_abgr8888", c,
            pixconv_argb4444_to_abgr8888(c), ref_argb4444_abgr(c));
   }
}

typedef void (*conv_fn)(void *, const void *, int, int, int, int);

static void test_16_to_32(const char *name, conv_fn fn,
      const uint16_t *in, uint32_t *out,
      uint32_t (*ref)(uint32_t), uint32_t alpha)
{
   unsigned i;
   memset(out, 0x5a, NPIX * sizeof(*out));
   fn(out, in, ROW_W, ROWS, ROW_W * 4, ROW_W * 2);
   for (i = 0; i < NPIX; i++)
      check(name, i, out[i], alpha | ref(in[i]));
}

static void test_16_to_24(const char *name, conv_fn fn,
      const uint16_t *in, uint8_t *out, uint32_t (*ref)(uint32_t))
{
   unsigned i;
   memset(out, 0x5a, NPIX * 3);
   fn(out, in, ROW_W, ROWS, ROW_W * 3, ROW_W * 2);
   for (i = 0; i < NPIX; i++)
   {
      const uint8_t *p = out + i * 3;
      check(name, i, (uint32_t)p[0] | ((uint32_t)p[1] << 8)
            | ((uint32_t)p[2] << 16), ref(in[i]));
   }
}

static void test_16_to_16(const char *name, conv_fn fn,
      const uint16_t *in, uint16_t *out, uint32_t (*ref)(uint32_t))
{
   unsigned i;
   memset(out, 0x5a, NPIX * sizeof(*out));
   fn(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 2);
   for (i = 0; i < NPIX; i++)
      check(name, i, out[i], ref(in[i]));
}

static uint32_t ref_565_1555(uint32_t c)
{
   return ((c >> 1) & 0x7fe0) | (c & 0x1f);
}

static uint32_t ref_1555_565(uint32_t c)
{
   return ((c << 1) & 0xffc0) | (c & 0x1f) | ((c >> 4) & 0x20);
}

/* 8-bit sources: pseudo-random bytes, so every byte lane sees every
 * value many times over. */
static void fill_random(uint8_t *buf, size_t len, uint32_t seed)
{
   size_t i;
   for (i = 0; i < len; i++)
   {
      seed   = seed * 1664525u + 1013904223u;
      buf[i] = (uint8_t)(seed >> 24);
   }
}

static void test_bgr24_sources(uint8_t *in24, uint32_t *out32,
      uint16_t *out16)
{
   unsigned i;
   fill_random(in24, NPIX * 3, 0xc0ffee11u);

   memset(out32, 0x5a, NPIX * sizeof(*out32));
   conv_bgr24_argb8888(out32, in24, ROW_W, ROWS, ROW_W * 4, ROW_W * 3);
   for (i = 0; i < NPIX; i++)
   {
      const uint8_t *p = in24 + i * 3;
      check("conv_bgr24_argb8888", i, out32[i], 0xff000000u
            | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]);
   }

   memset(out16, 0x5a, NPIX * sizeof(*out16));
   conv_bgr24_rgb565(out16, in24, ROW_W, ROWS, ROW_W * 2, ROW_W * 3);
   for (i = 0; i < NPIX; i++)
   {
      const uint8_t *p = in24 + i * 3;
      check("conv_bgr24_rgb565", i, out16[i],
            ((uint32_t)(p[2] & 0xf8) << 8) | ((uint32_t)(p[1] & 0xfc) << 3)
            | (p[0] >> 3));
   }
}

static void test_32_sources(uint32_t *in32, uint8_t *out24,
      uint32_t *out32)
{
   unsigned i;
   fill_random((uint8_t*)in32, NPIX * 4, 0x5eed1234u);

   memset(out24, 0x5a, NPIX * 3);
   conv_argb8888_bgr24(out24, in32, ROW_W, ROWS, ROW_W * 3, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      const uint8_t *p = out24 + i * 3;
      check("conv_argb8888_bgr24", i, (uint32_t)p[0]
            | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16),
            in32[i] & 0x00ffffffu);
   }

   memset(out24, 0x5a, NPIX * 3);
   conv_abgr8888_bgr24(out24, in32, ROW_W, ROWS, ROW_W * 3, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      const uint8_t *p = out24 + i * 3;
      uint32_t c       = in32[i];
      check("conv_abgr8888_bgr24", i, (uint32_t)p[0]
            | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16),
            ((c >> 16) & 0xff) | (c & 0xff00) | ((c & 0xff) << 16));
   }

   /* A negative output stride flips the image: the last row's start
    * as the destination, each row written above the one before. */
   memset(out24, 0x5a, NPIX * 3);
   conv_argb8888_bgr24(out24 + (size_t)(ROWS - 1) * ROW_W * 3, in32,
         ROW_W, ROWS, -(int)(ROW_W * 3), ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      unsigned       row = i / ROW_W;
      unsigned       x   = i % ROW_W;
      const uint8_t *p   = out24 + ((size_t)(ROWS - 1 - row) * ROW_W + x) * 3;
      check("conv_argb8888_bgr24 bottom-up", i, (uint32_t)p[0]
            | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16),
            in32[i] & 0x00ffffffu);
   }

   memset(out24, 0x5a, NPIX * 3);
   conv_abgr8888_bgr24(out24 + (size_t)(ROWS - 1) * ROW_W * 3, in32,
         ROW_W, ROWS, -(int)(ROW_W * 3), ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      unsigned       row = i / ROW_W;
      unsigned       x   = i % ROW_W;
      const uint8_t *p   = out24 + ((size_t)(ROWS - 1 - row) * ROW_W + x) * 3;
      uint32_t       c   = in32[i];
      check("conv_abgr8888_bgr24 bottom-up", i, (uint32_t)p[0]
            | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16),
            ((c >> 16) & 0xff) | (c & 0xff00) | ((c & 0xff) << 16));
   }

   memset(out32, 0x5a, NPIX * sizeof(*out32));
   conv_argb8888_abgr8888(out32, in32, ROW_W, ROWS, ROW_W * 4, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      uint32_t c = in32[i];
      check("conv_argb8888_abgr8888", i, out32[i],
            (c & 0xff00ff00u) | ((c >> 16) & 0xff) | ((c & 0xff) << 16));
   }
}

static int clamp8(int v)
{
   return v < 0 ? 0 : (v > 255 ? 255 : v);
}

/* YUYV pairs need an even width; the stride stays at the odd row
 * width so rows still start at every alignment. */
static void test_yuyv(uint8_t *in, uint32_t *out)
{
   unsigned x, y;
   const unsigned w = ROW_W - 1;
   fill_random(in, NPIX * 2, 0x0badf00du);
   memset(out, 0x5a, NPIX * sizeof(*out));
   conv_yuyv_argb8888(out, in, (int)w, ROWS, ROW_W * 4, ROW_W * 2);
   for (y = 0; y < ROWS; y++)
   {
      for (x = 0; x < w; x++)
      {
         const uint8_t *s = in + y * ROW_W * 2 + (x & ~1u) * 2;
         int yy           = s[(x & 1) ? 2 : 0];
         int u            = s[1] - 128;
         int v            = s[3] - 128;
         int r            = clamp8((64 * yy + 90 * v + 32) >> 6);
         int g            = clamp8((64 * yy - 22 * u - 46 * v + 32) >> 6);
         int b            = clamp8((64 * yy + 113 * u + 32) >> 6);
         check("conv_yuyv_argb8888", y * ROW_W + x, out[y * ROW_W + x],
               0xff000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8)
               | (uint32_t)b);
      }
   }
}

static void test_rgba4444_rgb565(const uint16_t *in, uint16_t *out)
{
   unsigned i;
   conv_rgba4444_rgb565(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 2);
   for (i = 0; i < NPIX; i++)
   {
      uint32_t c = in[i];
      uint32_t want = (((c >> 12) & 0xf) << 12)
            | (((c >> 8) & 0xf) << 7) | (((c >> 4) & 0xf) << 1);
      check("conv_rgba4444_rgb565", i, out[i], want);
   }
}

static void test_32_to_16(uint32_t *in, uint16_t *out)
{
   unsigned i;
   uint32_t seed = 0x12345678u;

   /* Every value of each byte lane, then pseudo-random fill. */
   for (i = 0; i < NPIX; i++)
   {
      if (i < 256 * 4)
         in[i] = (uint32_t)(i & 0xff) << ((i >> 8) * 8);
      else
      {
         seed   = seed * 1664525u + 1013904223u;
         in[i]  = seed;
      }
   }

   conv_argb8888_rgba4444(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      uint32_t c    = in[i];
      uint32_t want = (((c >> 20) & 0xf) << 12) | (((c >> 12) & 0xf) << 8)
            | (((c >> 4) & 0xf) << 4) | ((c >> 28) & 0xf);
      check("conv_argb8888_rgba4444", i, out[i], want);
   }

   conv_argb8888_0rgb1555(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      uint32_t c    = in[i];
      uint32_t want = (((c >> 19) & 0x1f) << 10) | (((c >> 11) & 0x1f) << 5)
            | ((c >> 3) & 0x1f);
      check("conv_argb8888_0rgb1555", i, out[i], want);
   }

   conv_argb8888_rgb565(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      uint32_t c = in[i];
      check("conv_argb8888_rgb565", i, out[i],
            (((c >> 19) & 0x1f) << 11) | (((c >> 10) & 0x3f) << 5)
            | ((c >> 3) & 0x1f));
   }
   for (i = 0; i < NPIX; i++)
      in[i] = ref_565_rgb(i & 0xffff) | ((i & 0xff) << 24);
   conv_argb8888_rgb565(out, in, ROW_W, ROWS, ROW_W * 2, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
      check("conv_argb8888_rgb565 roundtrip", i, out[i], i & 0xffff);
}

static void test_rgb565_inplace(const uint32_t *input)
{
   static uint32_t src[3 * 72], arena[3 * 72], expected[3 * 72];
   uint8_t *buf = (uint8_t*)malloc(NPIX * 4 + 16);
   unsigned i, width, padded, x, y;
   if (!buf)
   {
      failures++;
      return;
   }
   memcpy(buf, input, NPIX * 4);
   memset(buf + NPIX * 4, 0x5a, 16);
   conv_argb8888_rgb565(buf, buf, ROW_W, ROWS, ROW_W * 2, ROW_W * 4);
   for (i = 0; i < NPIX; i++)
   {
      uint16_t got;
      uint32_t c = input[i];
      memcpy(&got, buf + i * 2, 2);
      check("RGB565 in-place pixels", i, got,
            (((c >> 19) & 31) << 11) | (((c >> 10) & 63) << 5) | ((c >> 3) & 31));
   }
   for (i = NPIX * 2; i < NPIX * 4 + 16; i++)
      check("RGB565 in-place write bounds", i, buf[i],
            i < NPIX * 4 ? ((const uint8_t*)input)[i] : 0x5a);
   free(buf);

   for (i = 0; i < 3 * 72; i++)
      src[i] = i * 2654435761u;
   for (width = 0; width <= 65; width++)
      for (padded = 0; padded < 2; padded++)
      {
         unsigned ip = (width + 3) * 4;
         unsigned op = padded ? ip : ip / 2;
         memcpy(arena, src, sizeof(arena));
         memcpy(expected, src, sizeof(expected));
         for (y = 0; y < 3; y++)
            for (x = 0; x < width; x++)
            {
               uint32_t c = src[y * (width + 3) + x];
               uint16_t p = (uint16_t)((((c >> 19) & 31) << 11)
                     | (((c >> 10) & 63) << 5) | ((c >> 3) & 31));
               memcpy((uint8_t*)expected + y * op + x * 2, &p, 2);
            }
         conv_argb8888_rgb565(arena, arena, width, 3, op, ip);
         if (memcmp(arena, expected, sizeof(arena)))
         {
            printf("FAIL RGB565 in-place width=%u padded=%u\n", width, padded);
            failures++;
         }
      }
}

static void test_rgb565_widths(void)
{
   uint32_t in[3 * 40];
   uint16_t out[3 * 40];
   unsigned width, flip, y, x;
   for (x = 0; x < 3 * 40; x++)
      in[x] = x * 2654435761u;
   for (width = 0; width <= 33; width++)
      for (flip = 0; flip < 4; flip++)
      {
         unsigned stride = width + 3;
         memset(out, 0x5a, sizeof(out));
         conv_argb8888_rgb565(out + ((flip & 2) ? 2 * stride : 0),
               in + ((flip & 1) ? 2 * stride : 0), width, 3,
               (flip & 2) ? -(int)stride * 2 : (int)stride * 2,
               (flip & 1) ? -(int)stride * 4 : (int)stride * 4);
         for (y = 0; y < 3; y++)
            for (x = 0; x < stride; x++)
            {
               uint32_t c = in[((flip & 1) ? 2 - y : y) * stride + x];
               uint16_t want = x < width
                  ? (uint16_t)((((c >> 19) & 0x1f) << 11)
                        | (((c >> 10) & 0x3f) << 5) | ((c >> 3) & 0x1f))
                  : 0x5a5a;
               check("conv_argb8888_rgb565 widths/strides", y * stride + x,
                     out[((flip & 2) ? 2 - y : y) * stride + x], want);
            }
      }
}

static void test_rgb565_scaling(enum scaler_pix_fmt fmt,
      enum scaler_type type, unsigned ow, unsigned oh, unsigned flip)
{
   struct scaler_ctx ctx, ref_ctx;
   unsigned bpp = fmt == SCALER_FMT_BGR24 ? 3
      : (fmt == SCALER_FMT_RGB565 ? 2 : 4);
   unsigned ip = 67 * bpp;
   unsigned op = (ow + 5) * 2;
   unsigned rp = (ow + 5) * 4;
   unsigned x, y;
   uint8_t *src = (uint8_t*)malloc((size_t)ip * 48);
   uint32_t *canonical = (uint32_t*)malloc(64 * 48 * 4);
   uint16_t *out = (uint16_t*)malloc((size_t)op * oh);
   uint32_t *ref = (uint32_t*)malloc((size_t)rp * oh);
   if (!src || !canonical || !out || !ref)
   {
      failures++;
      goto free_buffers;
   }
   fill_random(src, (size_t)ip * 48, 0x5eed1234u);
   if (fmt == SCALER_FMT_BGR24)
      conv_bgr24_argb8888(canonical, src, 64, 48, 64 * 4, ip);
   else if (fmt == SCALER_FMT_RGB565)
      conv_rgb565_argb8888(canonical, src, 64, 48, 64 * 4, ip);
   else
      for (y = 0; y < 48; y++)
         memcpy(canonical + y * 64, src + y * ip, 64 * 4);
   memset(out, 0x5a, (size_t)op * oh);
   memset(ref, 0x5a, (size_t)rp * oh);
   memset(&ctx, 0, sizeof(ctx));
   ctx.in_width = 64;
   ctx.in_height = 48;
   ctx.out_width = ow;
   ctx.out_height = oh;
   ctx.in_fmt = fmt;
   ctx.out_fmt = SCALER_FMT_RGB565;
   ctx.scaler_type = type;
   ctx.in_stride = (flip & 1) ? -(int)ip : (int)ip;
   ctx.out_stride = (flip & 2) ? -(int)op : (int)op;
   ref_ctx = ctx;
   ref_ctx.in_fmt = ref_ctx.out_fmt = SCALER_FMT_ARGB8888;
   ref_ctx.in_stride = (flip & 1) ? -64 * 4 : 64 * 4;
   ref_ctx.out_stride = (flip & 2) ? -(int)rp : (int)rp;
   if (!scaler_ctx_gen_filter(&ctx) || !scaler_ctx_gen_filter(&ref_ctx))
   {
      printf("FAIL: RGB565 scaler fmt=%d mode=%d %ux%u\n",
            (int)fmt, (int)type, ow, oh);
      failures++;
   }
   else
   {
      scaler_ctx_scale(&ctx, (uint8_t*)out + ((flip & 2) ? (oh - 1) * op : 0),
            src + ((flip & 1) ? 47 * ip : 0));
      scaler_ctx_scale(&ref_ctx, (uint8_t*)ref + ((flip & 2) ? (oh - 1) * rp : 0),
            canonical + ((flip & 1) ? 47 * 64 : 0));
      for (y = 0; y < oh; y++)
         for (x = 0; x < ow + 5; x++)
         {
            uint32_t c = ref[y * (ow + 5) + x];
            uint16_t want = x < ow
               ? (uint16_t)((((c >> 19) & 0x1f) << 11)
                     | (((c >> 10) & 0x3f) << 5) | ((c >> 3) & 0x1f))
               : 0x5a5a;
            check("RGB565 scaler pixels/padding", y * (ow + 5) + x,
                  out[y * (ow + 5) + x], want);
         }
   }
   scaler_ctx_gen_reset(&ctx);
   scaler_ctx_gen_reset(&ref_ctx);
free_buffers:
   free(src);
   free(canonical);
   free(out);
   free(ref);
}

/* Against widening the whole picture first and converting that */
static void test_pixels_yuv420(void)
{
   enum { MW = 300, MH = 3, MS = 2, OW = MW * MS + 5, OH = MH * MS + 2 };
   static uint8_t in[(MW * 4 + 6) * MH];
   static uint32_t px[MW * MH];
   static uint32_t big[OW * OH];
   static uint8_t got[3][OW * OH], want[3][OW * OH];
   static const int widths[] = {
      1, 5, 31, 63, 64, 65, 127, 128, 129, 191, 192, 193, 255, 256, 257, 300
   };
   int n, x, y;
   fill_random(in, sizeof(in), 99);
   for (n = 0; n < 3 * MS * MH * 2 * 2 * 16; n++)
   {
      uint8_t *g[3], *r[3];
      int strides[3];
      int width        = widths[n & 15];
      int nv12         = (n >> 4) & 1;
      int up           = (n >> 5) & 1;
      int bpp          = 2 + (n >> 6) % 3;
      int height       = 1 + (n >> 6) / 3 % MH;
      int scale        = 1 + (n >> 6) / 3 / MH;
      int stride       = MW * 4 + 6;
      const uint8_t *s = in + (up ? (height - 1) * stride : 0);
      if (up)
         stride        = -stride;
      if (bpp == 2)
         conv_rgb565_argb8888(px, s, width, height, width * 4, stride);
      else if (bpp == 3)
         conv_bgr24_argb8888(px, s, width, height, width * 4, stride);
      else
         conv_copy_32(px, s, width, height, width * 4, stride);
      for (y = 0; y < height * scale; y++)
         for (x = 0; x < width * scale; x++)
            big[y * OW + x] = px[y / scale * width + x / scale];
      memset(got,  0x5a, sizeof(got));
      memset(want, 0x5a, sizeof(want));
      for (x = 0; x < 3; x++)
      {
         g[x]       = got[x];
         r[x]       = want[x];
         strides[x] = OW;
      }
      if (nv12)
         g[2] = r[2] = NULL;
      conv_argb8888_yuv420(r, strides, big, width * scale, height * scale,
            OW * 4, 0);
      conv_pixels_yuv420(g, strides, s, width, height, stride, bpp,
            scale == 2);
      if (memcmp(got, want, sizeof(got)))
      {
         failures++;
         printf("conv_pixels_yuv420 %dx%d bpp %d scale %d: wrong\n",
               width, height, bpp, scale);
         return;
      }
   }
}

/* Against the formula, by every input and both ways up; nothing outside
 * the picture written; and what RGB332 has comes out as it is. */
static void test_pixels_rgb332(void)
{
   enum { MW = 150, MH = 11, STRIDE = MW * 4 + 6, OW = MW * 2 + 5,
      OH = MH * 2 + 1 };
   static uint8_t in[STRIDE * MH];
   static uint32_t px[MW * MH];
   static uint8_t got[OW * OH], want[OW * OH];
   static const int widths[] = { 1, 7, 8, 9, 63, 64, 65, 127, 128, 129, 150 };
   int n, x, y;
   fill_random(in, sizeof(in), 332);
   for (n = 0; n < 11 * 3 * 2 * 2; n++)
   {
      int width        = widths[n % 11];
      int bpp          = 2 + n / 11 % 3;
      int up           = n / 33 % 2;
      int scale        = 1 + n / 66;
      int stride       = up ? -STRIDE : STRIDE;
      const uint8_t *s = in + (up ? (MH - 1) * STRIDE : 0);
      if (bpp == 2)
         conv_rgb565_argb8888(px, s, width, MH, width * 4, stride);
      else if (bpp == 3)
         conv_bgr24_argb8888(px, s, width, MH, width * 4, stride);
      else
         conv_copy_32(px, s, width, MH, width * 4, stride);
      memset(got,  0x5a, sizeof(got));
      memset(want, 0x5a, sizeof(want));
      for (y = 0; y < MH * scale; y++)
         for (x = 0; x < width * scale; x++)
         {
            /* The pattern, from the bits of x ^ y and y in turn */
            uint32_t c   = px[y / scale * width + x / scale];
            unsigned a   = (unsigned)(x ^ y), b = (unsigned)y;
            unsigned d   = 4 * (((a & 1) << 5) | ((b & 1) << 4)
                  | ((a & 2) << 2) | ((b & 2) << 1)
                  | ((a & 4) >> 1) | ((b & 4) >> 2)) + 2;
            unsigned r   = (c >> 16) & 0xff;
            unsigned g   = (c >> 8) & 0xff;
            unsigned bl  = c & 0xff;
            r  = ((r  + (r  > 127)) * 7 + d) / 256;
            g  = ((g  + (g  > 127)) * 7 + d) / 256;
            bl = ((bl + (bl > 127)) * 3 + d) / 256;
            want[y * OW + x] = (uint8_t)(r * 32 + g * 4 + bl);
         }
      conv_pixels_rgb332(got, s, width, MH, OW, stride, bpp, scale == 2);
      if (memcmp(got, want, sizeof(got)))
      {
         failures++;
         printf("conv_pixels_rgb332 %d wide bpp %d scale %d: wrong\n",
               width, bpp, scale);
         return;
      }
   }
   for (n = 0; n < 8; n++)
   {
      uint32_t c = (n & 4 ? 0xff0000 : 0) | (n & 2 ? 0xff00 : 0)
         | (n & 1 ? 0xff : 0);
      for (x = 0; x < 64; x++)
         px[x] = c;
      conv_pixels_rgb332(got, px, 8, 8, 8, 32, 4, 0);
      for (x = 0; x < 64; x++)
         if (got[x] != ((n & 4 ? 0xe0 : 0) | (n & 2 ? 0x1c : 0)
                  | (n & 1 ? 3 : 0)))
         {
            failures++;
            printf("conv_pixels_rgb332 %06x: not kept\n", (unsigned)c);
            return;
         }
   }
}

/* Every width that ends in or past a vector, odd sizes, both layouts and
 * both channel orders, bottom-up as well, against the formula, and that
 * nothing outside the picture is written. */
static void test_yuv420(void)
{
   enum { MW = 100, MH = 5, PAD = 7 };
   static uint32_t in[(MW + PAD) * MH];
   static uint8_t out[3][(MW + PAD) * (MH + 1) * 2];
   int width, height, mode, x, y, p;
   fill_random((uint8_t*)in, sizeof(in), 77);
   /* The extremes and greys among them */
   for (x = 0; x < 64; x++)
      in[x] = (x & 1 ? 0xffu : 0) | (x & 2 ? 0xff00u : 0)
         | (x & 4 ? 0xff0000u : 0) | (x & 8 ? 0xff000000u : 0);
   for (x = 0; x < MW; x++)
      in[MW + PAD + x] = (uint32_t)(x * 2) * 0x010101u;
   for (mode = 0; mode < 8; mode++)
      for (height = 1; height <= MH; height++)
         for (width = 1; width <= MW; width++)
         {
            uint8_t *planes[3];
            int strides[3];
            int nv12     = mode & 1;
            int swap     = (mode >> 1) & 1;
            int up       = (mode >> 2) & 1;
            int stride   = MW + PAD;
            int cw       = (width + 1) / 2;
            int ch       = (height + 1) / 2;
            memset(out, 0xa5, sizeof(out));
            for (p = 0; p < 3; p++)
            {
               planes[p]  = out[p];
               strides[p] = MW + PAD;
            }
            if (nv12)
               planes[2]  = NULL;
            conv_argb8888_yuv420(planes, strides,
                  in + (up ? (height - 1) * stride : 0), width, height,
                  (up ? -4 : 4) * stride, swap);
            for (y = 0; y < MH + 1; y++)
               for (x = 0; x < MW + PAD; x++)
               {
                  double c[3];
                  uint32_t want[3];
                  int i, k;
                  for (p = 0; p < 3; p++)
                     want[p] = 0xa5;
                  if (x < width && y < height)
                  {
                     uint32_t px = in[(up ? height - 1 - y : y) * stride + x];
                     int r = (px >> (swap ? 0 : 16)) & 0xff;
                     int g = (px >> 8) & 0xff;
                     int b = (px >> (swap ? 16 : 0)) & 0xff;
                     want[0] = (8414 * r + 16519 * g + 3208 * b
                           + 540672) >> 15;
                     c[0] = 16.5 + (0.299 * r + 0.587 * g + 0.114 * b)
                        * 219.0 / 255.0;
                     if (want[0] + 0.02 < c[0] - 1.0 || want[0] - 0.02 > c[0])
                        failures++;
                  }
                  if (x < cw && y < ch)
                  {
                     c[0] = c[1] = c[2] = 0.0;
                     for (i = 0; i < 2; i++)
                        for (k = 0; k < 2; k++)
                        {
                           int sy = y * 2 + i < height ? y * 2 + i : y * 2;
                           int sx = x * 2 + k < width  ? x * 2 + k : x * 2;
                           uint32_t px = in[(up ? height - 1 - sy : sy)
                              * stride + sx];
                           c[0] += (px >> (swap ? 0 : 16)) & 0xff;
                           c[1] += (px >> 8) & 0xff;
                           c[2] += (px >> (swap ? 16 : 0)) & 0xff;
                        }
                     want[1] = (uint32_t)((-4857.0 * c[0] - 9535.0 * c[1]
                              + 14392.0 * c[2] + 16842752.0) / 131072.0);
                     want[2] = (uint32_t)((14392.0 * c[0] - 12052.0 * c[1]
                              - 2340.0 * c[2] + 16842752.0) / 131072.0);
                  }
                  if (out[0][y * strides[0] + x] != want[0])
                     failures++;
                  if (!nv12)
                  {
                     if (     out[1][y * strides[1] + x] != want[1]
                           || out[2][y * strides[2] + x] != want[2])
                        failures++;
                  }
                  else if (x < cw && y < ch
                        && (  out[1][y * strides[1] + 2 * x]     != want[1]
                           || out[1][y * strides[1] + 2 * x + 1] != want[2]))
                     failures++;
                  else if (x >= 2 * cw || y >= ch)
                     if (out[1][y * strides[1] + x] != 0xa5)
                        failures++;
               }
            if (failures)
            {
               printf("conv_argb8888_yuv420 %dx%d mode %d: wrong\n",
                     width, height, mode);
               return;
            }
         }
}

#ifdef PIXCONV_TEST_HOOKS
/* pixconv.c's cap on its run-time tier (SSE2 = 0, AVX2 = 1, AVX-512 = 2);
 * this build compiles the wide paths in. */
extern int pixconv_tier_cap;

/* Every row width up to 100 at odd strides, so each length of the wide
 * paths' tails (the AVX-512 one is masked) meets every misalignment;
 * the guard word after each row must survive. */
static void test_16_to_32_widths(const char *name, conv_fn fn,
      uint32_t (*ref)(uint32_t))
{
   static uint16_t in[3 * 112];
   static uint32_t out[3 * 112];
   int width, row, x;
   for (x = 0; x < 3 * 112; x++)
      in[x] = (uint16_t)(x * 2654435761u >> 7);
   for (width = 1; width <= 100; width++)
   {
      int stride = width + 1 + (width & 3);
      for (x = 0; x < 3 * 112; x++)
         out[x] = 0x5a5a5a5au;
      fn(out, in, width, 3, stride * 4, stride * 2);
      for (row = 0; row < 3; row++)
      {
         for (x = 0; x < width; x++)
            check(name, (unsigned)(row * stride + x),
                  out[row * stride + x],
                  0xff000000u | ref(in[row * stride + x]));
         if (out[row * stride + width] != 0x5a5a5a5au)
         {
            printf("FAIL %s width %d: wrote past the row\n", name, width);
            failures++;
         }
      }
   }
}
#endif

int main(void)
{
   unsigned i;
   uint16_t *in16  = (uint16_t*)malloc(NPIX * sizeof(uint16_t));
   uint16_t *out16 = (uint16_t*)malloc(NPIX * sizeof(uint16_t));
   uint32_t *in32  = (uint32_t*)malloc(NPIX * sizeof(uint32_t));
   uint32_t *out32 = (uint32_t*)malloc(NPIX * sizeof(uint32_t));
   uint8_t  *out24 = (uint8_t*)malloc(NPIX * 3);
   uint8_t  *out24_src = (uint8_t*)malloc(NPIX * 3);

   if (!in16 || !out16 || !in32 || !out32 || !out24 || !out24_src)
   {
      printf("FAIL: out of memory\n");
      return 1;
   }

   for (i = 0; i < NPIX; i++)
      in16[i] = (uint16_t)i;

   test_helpers();
   test_sizeless_converter();
   test_abgr_scaler();
   test_copy_into_rect();

#ifdef PIXCONV_TEST_HOOKS
   /* Each tier the CPU allows, widest last; the full runs below then
    * use the widest. */
   {
      int cap;
      for (cap = 0; cap <= 2; cap++)
      {
         pixconv_tier_cap = cap;
         test_yuv420();
         test_pixels_yuv420();
         test_pixels_rgb332();
         test_16_to_32("conv_rgb565_argb8888", conv_rgb565_argb8888,
               in16, out32, ref_565_rgb, 0xff000000u);
         test_16_to_32("conv_rgb565_abgr8888", conv_rgb565_abgr8888,
               in16, out32, ref_565_bgr, 0xff000000u);
         test_16_to_32_widths("conv_rgb565_argb8888", conv_rgb565_argb8888,
               ref_565_rgb);
         test_16_to_32_widths("conv_rgb565_abgr8888", conv_rgb565_abgr8888,
               ref_565_bgr);
         for (i = 0; i < NPIX; i++)
            in16[i] = (uint16_t)(i & 0x7fff);
         test_16_to_32("conv_0rgb1555_argb8888", conv_0rgb1555_argb8888,
               in16, out32, ref_1555_rgb, 0xff000000u);
         for (i = 0; i < NPIX; i++)
            in16[i] = (uint16_t)i;
      }
      pixconv_tier_cap = -1;
   }
#endif

   test_16_to_32("conv_rgb565_argb8888", conv_rgb565_argb8888,
         in16, out32, ref_565_rgb, 0xff000000u);
   test_16_to_32("conv_rgb565_abgr8888", conv_rgb565_abgr8888,
         in16, out32, ref_565_bgr, 0xff000000u);
   test_16_to_32("conv_rgba4444_argb8888", conv_rgba4444_argb8888,
         in16, out32, ref_rgba4444_argb, 0);
   test_16_to_24("conv_rgb565_bgr24", conv_rgb565_bgr24,
         in16, out24, ref_565_rgb);
   test_rgba4444_rgb565(in16, out16);
   test_16_to_16("conv_rgb565_0rgb1555", conv_rgb565_0rgb1555,
         in16, out16, ref_565_1555);

   /* The 0RGB1555 converters take the top bit as padding. */
   for (i = 0; i < NPIX; i++)
      in16[i] = (uint16_t)(i & 0x7fff);
   test_16_to_32("conv_0rgb1555_argb8888", conv_0rgb1555_argb8888,
         in16, out32, ref_1555_rgb, 0xff000000u);
   test_16_to_24("conv_0rgb1555_bgr24", conv_0rgb1555_bgr24,
         in16, out24, ref_1555_rgb);
   test_16_to_16("conv_0rgb1555_rgb565", conv_0rgb1555_rgb565,
         in16, out16, ref_1555_565);

   test_32_to_16(in32, out16);
   test_rgb565_inplace(in32);
   test_rgb565_widths();
   {
      static const enum scaler_pix_fmt fmts[] = {
         SCALER_FMT_ARGB8888, SCALER_FMT_BGR24, SCALER_FMT_RGB565
      };
      static const unsigned sizes[][2] = { {64, 48}, {24, 16}, {80, 64} };
      unsigned f, t, s, flip;
      for (f = 0; f < 3; f++)
         for (t = SCALER_TYPE_POINT; t <= SCALER_TYPE_SINC; t++)
            for (s = 0; s < 3; s++)
               for (flip = 0; flip < 4; flip++)
                  test_rgb565_scaling(fmts[f], (enum scaler_type)t,
                        sizes[s][0], sizes[s][1], flip);
   }
   test_32_sources(in32, out24, out32);
   test_bgr24_sources(out24_src, out32, out16);
   test_yuyv(out24_src, out32);
   test_yuv420();
   test_pixels_yuv420();
   test_pixels_rgb332();

   free(in16);
   free(out16);
   free(in32);
   free(out32);
   free(out24);
   free(out24_src);

   if (failures)
   {
      printf("pixconv_test: %u mismatches\n", failures);
      return 1;
   }
   printf("pixconv_test: all conversions match\n");
   return 0;
}
