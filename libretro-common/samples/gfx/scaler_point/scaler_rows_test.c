#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gfx/scaler/scaler.h>

static unsigned allocations;
static size_t largest_allocation;
static bool fail_frame;
static unsigned successful_checks;
static void *rows_malloc(size_t size)
{
   allocations++;
   if (size > largest_allocation) largest_allocation = size;
   if (fail_frame) { fail_frame = false; return NULL; }
   return malloc(size);
}
#define malloc rows_malloc
#include SCALER_SOURCE
#undef malloc

static uint32_t input[128 * 128], expected[128 * 128], scratch[130];
struct row_check
{
   const uint8_t *reference;
   const uint8_t *input;
   int stride, input_stride;
   unsigned width, count;
   bool borrowed;
};

static void check_row(void *user, const uint32_t *pixels, unsigned width, unsigned y)
{
   struct row_check *check = (struct row_check*)user;
   assert(y == check->count++ && width == check->width);
   assert(pixels == (check->borrowed
            ? (const uint32_t*)(check->input + (ptrdiff_t)y * check->input_stride)
            : scratch + 1));
   assert(!memcmp(pixels, check->reference + (ptrdiff_t)y * check->stride,
            width * sizeof(*pixels)));
}

struct source_check
{
   const uint8_t *input;
   int stride;
   unsigned width, count, fail;
   struct row_check *output;
   bool interleaved;
};
static const uint32_t *source_row(void *user, unsigned y)
{
   struct source_check *source = (struct source_check*)user;
   assert(y == source->count++ && (source->interleaved || !source->output->count));
   if (y == source->fail)
      return NULL;
   memcpy(scratch + 1, source->input + (ptrdiff_t)y * source->stride,
         source->width * sizeof(uint32_t));
   return scratch + 1;
}

static void one_case(const unsigned *size, enum scaler_type type, unsigned flip)
{
   struct scaler_ctx ctx, before;
   struct row_check check;
   struct source_check source;
   uint32_t *src = input, *dst = expected;
   unsigned i, calls;
   memset(&ctx, 0, sizeof(ctx));
   ctx.in_width = size[0]; ctx.in_height = size[1];
   ctx.out_width = size[2]; ctx.out_height = size[3];
   ctx.in_stride = (ctx.in_width + 3) * 4;
   ctx.out_stride = (ctx.out_width + 5) * 4;
   ctx.in_fmt = ctx.out_fmt = SCALER_FMT_ARGB8888;
   ctx.scaler_type = type;
   for (i = 0; i < sizeof(input) / sizeof(*input); i++) input[i] = i * 2654435761u;
   memset(expected, 0xa5, sizeof(expected));
   for (i = 0; i < sizeof(scratch) / sizeof(*scratch); i++) scratch[i] = 0x12345678u;
   if (flip & 1)
   {
      src += (ctx.in_height - 1) * (ctx.in_stride / 4);
      ctx.in_stride = -ctx.in_stride;
   }
   if (flip & 2)
   {
      dst += (ctx.out_height - 1) * (ctx.out_stride / 4);
      ctx.out_stride = -ctx.out_stride;
   }
   if (!scaler_ctx_gen_filter(&ctx))
   {
      assert(size[0] == 1 || size[1] == 1);
      memset(&check, 0, sizeof(check));
      assert(!scaler_ctx_scale_rows(&ctx, scratch + 1, sizeof(scratch) - 4, src, check_row, &check));
      assert(!check.count);
      return;
   }
   successful_checks++;
   scaler_ctx_scale(&ctx, dst, src);
   check.reference = (const uint8_t*)dst;
   check.input = (const uint8_t*)src;
   check.stride = ctx.out_stride; check.input_stride = ctx.in_stride;
   check.width = ctx.out_width; check.count = 0; check.borrowed = ctx.unscaled;
   memset(&before, 0, sizeof(before));
   before = ctx;
   calls = allocations;
   assert(scaler_ctx_scale_rows(&ctx, scratch + 1, ctx.out_width * 4, src, check_row, &check));
   assert(check.count == (unsigned)ctx.out_height && allocations == calls);
   assert(!memcmp(&ctx, &before, sizeof(ctx)));
   assert(scratch[0] == 0x12345678u && scratch[ctx.out_width + 1] == 0x12345678u);
   check.count = 0;
   if (ctx.unscaled)
   {
      assert(scaler_ctx_scale_rows(&ctx, NULL, 0, src, check_row, &check));
      assert(check.count == (unsigned)ctx.out_height);
   }
   else
   {
      assert(!scaler_ctx_scale_rows(&ctx, scratch + 1, ctx.out_width * 4 - 1, src, check_row, &check));
      assert(!scaler_ctx_scale_rows(&ctx, NULL, 0, src, check_row, &check));
      assert(!scaler_ctx_scale_rows(&ctx, (uint32_t*)((uint8_t*)scratch + 1), sizeof(scratch) - 1, src, check_row, &check));
      assert(!check.count);
   }
   memset(&source, 0, sizeof(source));
   source.input = (const uint8_t*)src;
   source.stride = ctx.in_stride;
   source.width = ctx.in_width;
   source.fail = (unsigned)-1;
   source.output = &check;
   check.count = 0;
   if (ctx.unscaled)
   {
      assert(!scaler_ctx_scale_rows_from(&ctx, scratch + 1, sizeof(scratch) - 4,
               source_row, &source, check_row, &check));
      assert(!source.count && !check.count);
   }
   else
   {
      calls = allocations;
      assert(scaler_ctx_scale_rows_from(&ctx, scratch + 1, sizeof(scratch) - 4,
               source_row, &source, check_row, &check));
      assert(source.count == (unsigned)ctx.in_height);
      assert(check.count == (unsigned)ctx.out_height && calls == allocations);
      assert(scratch[0] == 0x12345678u);
      assert(scratch[(ctx.in_width > ctx.out_width ? ctx.in_width : ctx.out_width) + 1]
            == 0x12345678u);
      assert(!memcmp(&ctx, &before, sizeof(ctx)));
      source.count = check.count = 0;
      assert(!scaler_ctx_scale_rows_from(&ctx, scratch + 1, ctx.out_width * 4 - 1,
               source_row, &source, check_row, &check));
      assert(!source.count && !check.count);
      source.fail = ctx.in_height / 2;
      assert(!scaler_ctx_scale_rows_from(&ctx, scratch + 1, sizeof(scratch) - 4,
               source_row, &source, check_row, &check));
      assert(source.count == source.fail + 1 && !check.count);
      assert(!memcmp(&ctx, &before, sizeof(ctx)) && calls == allocations);
   }
   {
      struct scaler_ctx stream;
      memset(&stream, 0, sizeof(stream));
      stream.in_width = ctx.in_width; stream.in_height = ctx.in_height;
      stream.out_width = ctx.out_width; stream.out_height = ctx.out_height;
      stream.in_stride = ctx.in_stride; stream.out_stride = ctx.out_stride;
      stream.in_fmt = stream.out_fmt = SCALER_FMT_ARGB8888;
      stream.scaler_type = ctx.scaler_type;
      largest_allocation = 0;
      if (ctx.unscaled)
         assert(!scaler_ctx_gen_filter_stream(&stream));
      else
      {
         assert(scaler_ctx_gen_filter_stream(&stream));
         assert(stream.streaming && stream.scaled.height == stream.vert.filter_len);
         assert(largest_allocation == (size_t)stream.scaled.stride * stream.vert.filter_len
               + SCALER_ARENA_SLACK);
         before = stream;
         scaler_ctx_scale(&stream, scratch + 1, src); /* Inert for streaming contexts. */
         source.count = check.count = 0;
         source.fail = (unsigned)-1;
         source.interleaved = true;
         check.borrowed = false;
         calls = allocations;
         assert(scaler_ctx_scale_stream_rows(&stream, scratch + 1, sizeof(scratch) - 4,
                  source_row, &source, check_row, &check));
         assert(check.count == (unsigned)stream.out_height && calls == allocations);
         assert(source.count <= (unsigned)stream.in_height && source.count > 0);
         assert(!memcmp(&stream, &before, sizeof(stream)));
         source.count = check.count = 0;
         assert(!scaler_ctx_scale_rows(&stream, scratch + 1, sizeof(scratch) - 4,
                  src, check_row, &check));
         assert(!scaler_ctx_scale_rows_from(&stream, scratch + 1, sizeof(scratch) - 4,
                  source_row, &source, check_row, &check));
         assert(!scaler_ctx_scale_stream_rows(&stream, scratch + 1, stream.out_width * 4 - 1,
                  source_row, &source, check_row, &check));
         assert(!source.count && !check.count);
         source.fail = stream.in_height / 2;
         assert(!scaler_ctx_scale_stream_rows(&stream, scratch + 1, sizeof(scratch) - 4,
                  source_row, &source, check_row, &check));
         assert(source.count == source.fail + 1 && calls == allocations);
         assert(!memcmp(&stream, &before, sizeof(stream)));
         {
            /* Pushed: every row as it comes, the output written in
             * place, the whole-frame result row for row, nothing
             * allocated; pushes past the last output change nothing */
            static uint32_t pushed[128 * 128];
            struct scaler_stream st;
            int y;
            memset(pushed, 0xa5, sizeof(pushed));
            scaler_stream_init(&st);
            calls = allocations;
            for (y = 0; y < stream.in_height; y++)
               assert(scaler_ctx_stream_push(&stream, &st,
                     (const uint32_t*)((const uint8_t*)src
                        + (ptrdiff_t)y * stream.in_stride),
                     pushed, (size_t)stream.out_width, NULL, NULL));
            assert(st.y == stream.out_height && st.next == stream.in_height);
            assert(calls == allocations);
            for (y = 0; y < stream.out_height; y++)
               assert(!memcmp(pushed + (size_t)y * stream.out_width,
                     check.reference + (ptrdiff_t)y * check.stride,
                     (size_t)stream.out_width * 4));
            assert(!scaler_ctx_stream_push(&stream, &st, NULL, pushed,
                     (size_t)stream.out_width, NULL, NULL));
            assert(!memcmp(&stream, &before, sizeof(stream)));

            /* Bottom up: the same rows, last first */
            memset(pushed, 0xa5, sizeof(pushed));
            scaler_stream_init_reverse(&st, &stream);
            for (y = stream.in_height - 1; y >= 0; y--)
               assert(scaler_ctx_stream_push(&stream, &st,
                     (const uint32_t*)((const uint8_t*)src
                        + (ptrdiff_t)y * stream.in_stride),
                     pushed, (size_t)stream.out_width, NULL, NULL));
            assert(scaler_stream_done(&st, &stream) && st.next == -1);
            assert(calls == allocations);
            for (y = 0; y < stream.out_height; y++)
               assert(!memcmp(pushed + (size_t)y * stream.out_width,
                     check.reference + (ptrdiff_t)y * check.stride,
                     (size_t)stream.out_width * 4));
            assert(!memcmp(&stream, &before, sizeof(stream)));
         }
         scaler_ctx_gen_reset(&stream);
         fail_frame = true;
         assert(!scaler_ctx_gen_filter_stream(&stream));
         assert(!stream.streaming && !stream.frame_arena && !stream.filter_arena
               && !stream.scaler_horiz && !stream.scaler_vert);
      }
      scaler_ctx_gen_reset(&stream);
   }
   ctx.out_fmt = SCALER_FMT_RGB565;
   check.count = 0;
   assert(!scaler_ctx_scale_rows(&ctx, scratch + 1, sizeof(scratch) - 4, src, check_row, &check));
   assert(!check.count);
   scaler_ctx_gen_reset(&ctx);
}

/* A flat field comes out as it went in, whatever the filter and sizes:
 * the passes' sums are exact and rounded once.  Truncated mulhi
 * products made every reduction darker - 255 as 254, an opaque alpha
 * included, and lower the more taps the filter had. */
static void flat_case_fmt(unsigned iw, unsigned ih, unsigned ow,
      unsigned oh, enum scaler_type type, uint32_t colour,
      enum scaler_pix_fmt fmt)
{
   static uint32_t in[256 * 256], out[256 * 256];
   struct scaler_ctx ctx;
   unsigned i;
   for (i = 0; i < iw * ih; i++)
      in[i] = colour;
   memset(&ctx, 0, sizeof(ctx));
   ctx.in_width    = iw;
   ctx.in_height   = ih;
   ctx.in_stride   = iw * 4;
   ctx.out_width   = ow;
   ctx.out_height  = oh;
   ctx.out_stride  = ow * 4;
   ctx.in_fmt      = fmt;
   ctx.out_fmt     = fmt;
   ctx.scaler_type = type;
   assert(scaler_ctx_gen_filter(&ctx));
   scaler_ctx_scale(&ctx, out, in);
   for (i = 0; i < ow * oh; i++)
      assert(out[i] == colour);
   scaler_ctx_gen_reset(&ctx);
}

static void flat_case(unsigned iw, unsigned ih, unsigned ow, unsigned oh,
      enum scaler_type type, uint32_t colour)
{
   flat_case_fmt(iw, ih, ow, oh, type, colour, SCALER_FMT_ARGB8888);
   /* XRGB2101010, its two top bits set as the pass writes them */
   flat_case_fmt(iw, ih, ow, oh, type, 0xc0000000u
         | (((colour >> 16) & 0xff) * 4 + 3) << 20
         | (((colour >>  8) & 0xff) * 4 + 1) << 10
         |  ((colour        & 0xff) * 4),
         SCALER_FMT_XRGB2101010);
}

int main(void)
{
   static const unsigned sizes[][4] = {
      {37, 39, 31, 29}, {65, 49, 47, 67}, {1, 5, 8, 3}, {5, 1, 3, 9},
      {9, 7, 9, 7}, {64, 48, 32, 24}, {33, 37, 33, 29}, {29, 35, 35, 35}
   };
   unsigned size, flip;
   enum scaler_type type;
   struct scaler_ctx point;
   struct row_check check;
   for (size = 0; size < sizeof(sizes) / sizeof(sizes[0]); size++)
      for (flip = 0; flip < 4; flip++)
         for (type = SCALER_TYPE_BILINEAR; type <= SCALER_TYPE_SINC; type++)
            one_case(sizes[size], type, flip);
   assert(successful_checks >= 32);
   {
      static const unsigned flat[][4] = {
         {20, 80, 15, 60}, {64, 64, 48, 48}, {256, 192, 85, 64},
         {90, 60, 250, 200}, {100, 100, 37, 61}, {40, 30, 17, 13}
      };
      static const uint32_t colours[] = {
         0xffffffffu, 0xff00ff00u, 0xff808080u, 0x80402010u, 0x00000000u
      };
      unsigned f, c;
      for (f = 0; f < sizeof(flat) / sizeof(flat[0]); f++)
         for (c = 0; c < sizeof(colours) / sizeof(colours[0]); c++)
            for (type = SCALER_TYPE_BILINEAR; type <= SCALER_TYPE_SINC; type++)
               flat_case(flat[f][0], flat[f][1], flat[f][2], flat[f][3],
                     type, colours[c]);
   }
   memset(&point, 0, sizeof(point)); memset(&check, 0, sizeof(check));
   point.in_width = point.in_height = 32;
   point.out_width = point.out_height = 16;
   point.in_stride = 128; point.out_stride = 64;
   point.scaler_type = SCALER_TYPE_POINT;
   assert(scaler_ctx_gen_filter(&point));
   assert(!scaler_ctx_scale_rows(&point, scratch + 1, sizeof(scratch) - 4, input, check_row, &check));
   assert(!check.count);
   scaler_ctx_gen_reset(&point);
   point.in_width = point.in_height = 256;
   point.out_width = point.out_height = 8;
   point.scaler_type = SCALER_TYPE_SINC;
   assert(!scaler_ctx_gen_filter_stream(&point));
   assert(!point.streaming && !point.frame_arena && !point.filter_arena);
   scaler_ctx_gen_reset(&point);
   puts("PASS: flat fields scale exactly (8 and 10 bit), bounded streaming and source/output row loans match whole-frame scaling, preserve context, borrow unscaled rows, reject invalid lends and allocate nothing");
   return 0;
}
