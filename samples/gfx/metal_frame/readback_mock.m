#import <Foundation/Foundation.h>
#include <assert.h>
#include <string.h>
#include <defines/cocoa_defines.h>
/* DISPLAY_HEADER */
#define METAL_HDR_AVAILABLE 1
#include "hdr_readback.h"
#undef RARCH_WARN
#define RARCH_WARN(...) ((void)0)
#undef RARCH_ERR
#define RARCH_ERR(...) ((void)0)
enum { MTLPixelFormatBGRA8Unorm = 1, MTLPixelFormatRGB10A2Unorm,
   MTLPixelFormatRGBA16Float };
static NSUInteger format = MTLPixelFormatBGRA8Unorm;
#define TEXEL (format == MTLPixelFormatRGBA16Float ? 8 : 4)
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { MTLOrigin origin; MTLSize size; } MTLRegion;
#define MTLRegionMake2D(x,y,w,h) ((MTLRegion){{x,y,0},{w,h,1}})
enum { MTLResourceStorageModeShared, MTLCommandBufferStatusCommitted = 2,
   MTLCommandBufferStatusCompleted = 4,
   MTLCommandBufferStatusError };
static unsigned calls;

@protocol MTLTexture <NSObject>
- (NSUInteger)width;
- (NSUInteger)height;
- (NSUInteger)pixelFormat;
@end

@interface Texture : NSObject <MTLTexture>
@end
@implementation Texture
- (NSUInteger)width { return 5; }
- (NSUInteger)height { return 3; }
- (NSUInteger)pixelFormat { return format; }
@end

@protocol MTLBuffer <NSObject>
- (NSUInteger)length;
- (void *)contents;
@end
@interface Buffer : NSObject <MTLBuffer> { @public NSUInteger size; uint8_t *mem; }
@end
@implementation Buffer
- (NSUInteger)length { return size; }
- (void *)contents { return mem; }
- (void)dealloc { free(mem); [super dealloc]; }
@end
static unsigned made, none_left;
@protocol MTLDevice <NSObject>
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o;
@end
@interface Device : NSObject <MTLDevice>
@end
@implementation Device
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o
{
   Buffer *b;
   if (none_left && !--none_left)
      return nil;
   b = [Buffer new];
   assert(o == MTLResourceStorageModeShared);
   b->size = n;
   b->mem  = malloc(n);
   made++;
   return b;
}
@end

@protocol MTLBlitCommandEncoder <NSObject>
- (void)copyFromTexture:(id<MTLTexture>)t sourceSlice:(NSUInteger)slice
      sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)o
      sourceSize:(MTLSize)size toBuffer:(id<MTLBuffer>)b
      destinationOffset:(NSUInteger)at destinationBytesPerRow:(NSUInteger)stride
      destinationBytesPerImage:(NSUInteger)image;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer <NSObject>
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (void)commit;
- (void)waitUntilCompleted;
- (NSUInteger)status;
@end
@protocol MTLCommandQueue <NSObject>
- (id<MTLCommandBuffer>)commandBuffer;
@end

static bool fails;

/* The copy lands when it is waited for, not before */
static unsigned waits;
@interface Frame : NSObject <MTLCommandBuffer, MTLBlitCommandEncoder>
{ id<MTLBuffer> buffer; MTLOrigin from; MTLSize extent; NSUInteger pitch, state; bool ended; @public unsigned number; }
- (void)land;
- (void)finish;
@end
@implementation Frame
- (void)dealloc { [buffer release]; [super dealloc]; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return self; }
- (void)copyFromTexture:(id<MTLTexture>)t sourceSlice:(NSUInteger)slice
      sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)o
      sourceSize:(MTLSize)size toBuffer:(id<MTLBuffer>)b
      destinationOffset:(NSUInteger)at destinationBytesPerRow:(NSUInteger)stride
      destinationBytesPerImage:(NSUInteger)image
{
   assert(!slice && !level && !at && size.width && size.height && size.depth == 1
         && o.x + size.width <= [t width] && o.y + size.height <= [t height]
         && stride >= size.width * TEXEL && image == stride * size.height
         && [b length] >= image);
   memset([b contents], 77, [b length]);
   [b retain]; [buffer release];
   buffer = b; from = o; extent = size; pitch = stride;
   calls++;
}
- (void)endEncoding { ended = true; }
- (void)commit { assert(ended && !state); state = MTLCommandBufferStatusCommitted; }
- (void)waitUntilCompleted { waits++; [self land]; }
- (void)land
{
   assert(state == MTLCommandBufferStatusCommitted);
   state = fails ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
   for (NSUInteger y = 0; y < extent.height; y++)
      for (NSUInteger x = 0; x < extent.width; x++)
      {
         uint8_t *pixel = (uint8_t *)[buffer contents] + pitch * y + x * TEXEL;
         if (TEXEL == 8)
         {
            /* halves: 1 to 5 across, 1 to 3 down, 0.5 */
            static const uint16_t half[] = { 0x3C00, 0x4000, 0x4200, 0x4400, 0x4500 };
            uint16_t rgba[4] = { half[from.x + x], half[from.y + y], 0x3800, 0x3C00 };
            memcpy(pixel, rgba, 8);
            continue;
         }
         pixel[0] = from.x + x + 1;
         pixel[1] = from.y + y + 1;
         pixel[2] = 85 + number;
         pixel[3] = 255;
      }
}
- (void)finish { state = MTLCommandBufferStatusCompleted; }
- (NSUInteger)status { return state; }
@end

@interface Queue : NSObject <MTLCommandQueue>
@end
@implementation Queue
- (id<MTLCommandBuffer>)commandBuffer { return [[Frame new] autorelease]; }
@end
#include <stdlib.h>
#include <retro_atomic.h>
#include "record_ring.h"
#include "record/record_driver.h"

typedef struct
{
   id<MTLTexture> back_buffer;
   id<MTLBuffer> read_buffer;
   struct { id<MTLBuffer> pixels; struct metal_record_loan *loan;
      id<MTLCommandBuffer> copy; MTLRegion rect;
      unsigned at, dims; } record_slot[RECORD_RING_SLOTS];
   record_ring_t record_ring;
   bool record_kept;
   id<MTLDevice> device;
   id<MTLCommandQueue> command_queue;
   bool capture_enabled, hdr_enabled;
   struct { unsigned pos, dims; } viewport;
} metal_context_t;
static unsigned tonemaps;
static id<MTLTexture> metal_context_tonemap(metal_context_t *context,
      id<MTLTexture> texture, id<MTLCommandBuffer> cb)
{
   (void)context; (void)cb;
   tonemaps++;
   format = MTLPixelFormatBGRA8Unorm;
   return texture;
}
/* SHIPPING_READBACK */

/* What pixel @x,@y of a @w wide viewport at @ox,@oy is, of the 5x3 screen */
static void pixel(uint8_t *out, int sx, int sy, unsigned number)
{
   memset(out, 0, 4);
   if (sx >= 0 && sx < 5 && sy >= 0 && sy < 3)
   {
      out[0] = sx + 1;
      out[1] = sy + 1;
      out[2] = 85 + number;
      out[3] = 255;
   }
}

/* A screenshot: waited for, bottom up, its buffer let go */
static void check(metal_context_t *ctx, int ox, int oy, int w, int h)
{
   uint8_t out[9 * 6 * 3 + 2];
   bool visible = ox < 5 && oy < 3 && ox + w > 0 && oy + h > 0;
   ctx->viewport.pos = VIDEO_POS_PACK(ox, oy);
   ctx->viewport.dims = VIDEO_SCALE_PACK(w, h);
   memset(out, 123, sizeof(out));
   calls = 0;
   assert(metal_context_read_back_buffer(ctx, out + 1));
   for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
      {
         uint8_t expected[4];
         pixel(expected, ox + x, oy + y, 0);
         assert(!memcmp(out + 1 + ((h - 1 - y) * w + x) * 3, expected, 3));
      }
   assert(calls == visible && out[0] == 123 && out[1 + w * h * 3] == 123);
   assert(!ctx->read_buffer);
}

/* A screenshot that is not waited for where it is asked for: what of the
 * viewport is on the screen, from the top, there after everything it was
 * read with is gone */
static void check_begin(metal_context_t *ctx, int ox, int oy, int w, int h)
{
   int left = ox > 0 ? ox : 0, top = oy > 0 ? oy : 0;
   int right = ox + w < 5 ? ox + w : 5, bottom = oy + h < 3 ? oy + h : 3;
   video_readback_t rb = {0}, second = {0};
   const uint8_t *px;
   ptrdiff_t pitch = 0;
   ctx->viewport.pos  = VIDEO_POS_PACK(ox, oy);
   ctx->viewport.dims = VIDEO_SCALE_PACK(w, h);
   waits = calls = 0;
   @autoreleasepool
   {
      if (right <= left || bottom <= top)
      {
         assert(!metal_context_read_begin(ctx, &rb, true) && !rb.handle && !calls);
         return;
      }
      assert(metal_context_read_begin(ctx, &rb, true));
      assert(metal_context_read_begin(ctx, &second, true));
   }
   assert(calls == 2 && !waits && !ctx->read_buffer);
   second.release(second.handle); /* never waited for */
   assert(!waits && rb.dims == VIDEO_SCALE_PACK(right - left, bottom - top));
   px = rb.wait(rb.handle, &pitch);
   assert(px && waits == 1 && pitch >= (ptrdiff_t)(right - left) * 4);
   for (int y = top; y < bottom; y++)
      for (int x = left; x < right; x++)
      {
         uint8_t expected[4];
         pixel(expected, x, y, 0);
         assert(!memcmp(px + (y - top) * pitch + (x - left) * 4, expected, 4));
      }
   rb.release(rb.handle);
   @autoreleasepool
   {
      none_left = 1;
      assert(!metal_context_read_begin(ctx, &rb, true));
      none_left = 0;
      ctx->capture_enabled = false;
      assert(!metal_context_read_begin(ctx, &rb, true));
      ctx->capture_enabled = true;
      fails = true;
      assert(metal_context_read_begin(ctx, &rb, true));
      assert(!rb.wait(rb.handle, &pitch));
      rb.release(rb.handle);
      fails = false;
   }
}

/* An HDR frame as it is, or tonemapped for who has no use for that */
static void check_begin_hdr(metal_context_t *ctx, bool scrgb)
{
   video_readback_t rb = {0};
   struct rpng_hdr_metadata meta;
   uint16_t out[3 * 2 * 3 + 2];
   ptrdiff_t pitch;
   format = scrgb ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGB10A2Unorm;
   ctx->hdr_enabled   = true;
   ctx->viewport.pos  = VIDEO_POS_PACK(1, 1);
   ctx->viewport.dims = VIDEO_SCALE_PACK(3, 2);
   tonemaps = waits = 0;
   memset(out, 123, sizeof(out));
   assert(metal_context_read_begin(ctx, &rb, true));
   assert(!waits && !tonemaps && !rb.wait && rb.wait_hdr
         && rb.dims == VIDEO_SCALE_PACK(3, 2));
   assert(rb.wait_hdr(rb.handle, out + 1, &meta));
   assert(waits == 1 && meta.colour_primaries == (scrgb ? 1 : 9)
         && meta.transfer_function == 16 && meta.max_cll > 0.0f);
   for (unsigned y = 0; y < 2; y++)
      for (unsigned x = 0; x < 3; x++)
      {
         hdr_readback_light_t light = {0};
         uint16_t expected[3];
         if (scrgb)
         {
            float rgba[4] = { x + 2, y + 2, 0.5f, 1 };
            hdr_readback_row_float(expected, rgba, 1, &light);
         }
         else
         {
            uint8_t px[4];
            uint32_t word;
            pixel(px, x + 1, y + 1, 0);
            memcpy(&word, px, 4);
            hdr_readback_row_pq10(expected, &word, 1, false, &light);
         }
         assert(!memcmp(out + 1 + (y * 3 + x) * 3, expected, 6));
      }
   assert(out[0] == 0x7b7b && out[1 + 18] == 0x7b7b);
   rb.release(rb.handle);

   fails = true;
   assert(metal_context_read_begin(ctx, &rb, true));
   assert(!rb.wait_hdr(rb.handle, out + 1, &meta));
   rb.release(rb.handle);
   fails = false;

   assert(metal_context_read_begin(ctx, &rb, false));
   assert(tonemaps == 1 && rb.wait && !rb.wait_hdr && rb.wait(rb.handle, &pitch));
   rb.release(rb.handle);
   ctx->hdr_enabled = false;
   format = MTLPixelFormatBGRA8Unorm;
}

static Frame *drawn(metal_context_t *ctx, unsigned number)
{
   Frame *f = [[Frame new] autorelease];
   f->number = number;
   metal_context_record_capture(ctx, ctx->back_buffer, f);
   return f;
}

static bool threaded;
static bool recorded(metal_context_t *ctx, unsigned number)
{
   uint8_t out[9 * 6 * 4 + 2];
   int ox = VIDEO_POS_X(ctx->viewport.pos), oy = VIDEO_POS_Y(ctx->viewport.pos);
   int w  = VIDEO_SCALE_W(ctx->viewport.dims), h = VIDEO_SCALE_H(ctx->viewport.dims);
   memset(out, 123, sizeof(out));
   if (!(threaded ? metal_context_record_newest(ctx, out + 1)
            : metal_context_record_next(ctx, out + 1)))
   {
      for (unsigned i = 0; i < sizeof(out); i++)
         assert(out[i] == 123);
      return false;
   }
   for (int y = 0; y < h; y++)
      for (int x = 0; x < w; x++)
      {
         uint8_t expected[4];
         pixel(expected, ox + x, oy + y, number);
         assert(!memcmp(out + 1 + (y * w + x) * 4, expected, 4));
      }
   assert(out[0] == 123 && out[1 + w * h * 4] == 123);
   return true;
}

/* A recording: each frame once and in order, however late the GPU, and
 * nothing waited for unless it is six behind */
static void check_recording(metal_context_t *ctx, int ox, int oy, int w, int h)
{
   Frame *f[40];
   unsigned i;
   bool visible = ox < 5 && oy < 3 && ox + w > 0 && oy + h > 0;
   ctx->viewport.pos = VIDEO_POS_PACK(ox, oy);
   ctx->viewport.dims = VIDEO_SCALE_PACK(w, h);
   made = waits = calls = 0;
   assert(!recorded(ctx, 0));
   for (i = 0; i < 40; i++)
   {
      f[i] = drawn(ctx, i);
      if (visible)
         [f[i] commit];
      if (i >= 3)
      {
         if (visible)
            [f[i - 3] land];
         else /* no copy in it: only its end is looked at */
            [f[i - 3] finish];
      }
      assert(recorded(ctx, i - 3) == (i >= 3));
   }
   assert(!waits && calls == (visible ? 40 : 0) && made <= RECORD_RING_SLOTS);
   metal_context_record_free(ctx);
   if (visible)
   {
      /* one the GPU never gets to in time is waited for, none is lost */
      for (i = 0; i < 40; i++)
      {
         f[i] = drawn(ctx, i);
         [f[i] commit];
         assert(recorded(ctx, i - RECORD_RING_FULL + 1)
               == (i + 1 >= RECORD_RING_FULL));
      }
      assert(waits == 41 - RECORD_RING_FULL);
      metal_context_record_free(ctx);
      waits = 0;
      /* no frame shown since: the last one again */
      f[0] = drawn(ctx, 1);
      [f[0] commit];
      [f[0] land];
      assert(recorded(ctx, 1) && recorded(ctx, 1));
      /* one that failed is not one to show, and does not stop the next */
      f[1] = drawn(ctx, 2);
      [f[1] commit];
      fails = true;
      [f[1] land];
      fails = false;
      assert(!recorded(ctx, 0));
      f[2] = drawn(ctx, 3);
      [f[2] commit];
      [f[2] land];
      assert(recorded(ctx, 3));
      /* one never committed is given up on, and not waited for */
      drawn(ctx, 4);
      for (i = 0; i < RECORD_RING_FULL; i++)
         assert(!recorded(ctx, 0));
      assert(!waits);
      metal_context_record_free(ctx);
      /* the threaded wrapper: the newest that is there */
      threaded = true;
      for (i = 0; i < 3; i++)
      {
         f[i] = drawn(ctx, 10 + i);
         [f[i] commit];
         assert(!recorded(ctx, 0));
      }
      [f[0] land];
      [f[1] land];
      assert(recorded(ctx, 11) && !recorded(ctx, 0));
      [f[2] land];
      assert(recorded(ctx, 12) && !recorded(ctx, 0) && !waits);
      threaded = false;
      /* nor is one of another size */
      f[0] = drawn(ctx, 13);
      [f[0] commit];
      [f[0] land];
      ctx->viewport.dims = VIDEO_SCALE_PACK(1, 1);
      assert(!recorded(ctx, 0));
      ctx->viewport.dims = VIDEO_SCALE_PACK(w, h);
      metal_context_record_free(ctx);
   }
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      assert(!ctx->record_slot[i].pixels && !ctx->record_slot[i].copy);
   assert(!recorded(ctx, 0));
   /* no memory: nothing is recorded, and what is held stays */
   none_left = 1;
   drawn(ctx, 0);
   assert(!none_left && !ctx->record_kept && !recorded(ctx, 0));
   if (visible)
   {
      f[0] = drawn(ctx, 5);
      [f[0] commit];
      assert(!recorded(ctx, 0));
      none_left = 1;
      drawn(ctx, 6);
      assert(!none_left);
      [f[0] land];
      assert(recorded(ctx, 5));
      metal_context_record_free(ctx);
   }
}

/* Frames lent: read where they lie, never written while they are, there
 * when everything else is gone, and two at the most in turn */
static bool lent(metal_context_t *ctx, bool in_turn, unsigned number,
      struct record_video_data *vid, struct record_video_lease *lease)
{
   unsigned w = VIDEO_SCALE_W(ctx->viewport.dims);
   uint8_t expected[4];
   if (     !metal_context_record_acquire(ctx, ctx->viewport.dims, in_turn,
            vid, lease)
         || !vid->data)
      return false;
   assert(vid->pitch == (int)w * 4 && !vid->rgba);
   pixel(expected, 1, 1, number);
   assert(!memcmp((const uint8_t*)vid->data + vid->pitch + 4, expected, 4));
   return true;
}

static void check_lending(metal_context_t *ctx)
{
   struct record_video_data vid[5];
   struct record_video_lease lease[5];
   Frame *f[40];
   unsigned i;
   uint8_t expected[4];
   ctx->viewport.pos  = VIDEO_POS_PACK(0, 0);
   ctx->viewport.dims = VIDEO_SCALE_PACK(5, 3);
   waits = made = 0;
   assert(!metal_context_record_acquire(ctx, ctx->viewport.dims, true, vid, lease));
   assert(metal_context_record_acquire(ctx, ctx->viewport.dims, false, vid, lease)
         && !vid[0].data);
   /* In turn, the GPU three frames late, each held until the next */
   for (i = 0; i < 40; i++)
   {
      f[i] = drawn(ctx, i);
      [f[i] commit];
      if (i >= 3)
         [f[i - 3] land];
      assert(lent(ctx, true, i - 3, &vid[i & 1], &lease[i & 1]) == (i >= 3));
      if (i >= 4)
         lease[(i - 1) & 1].done(lease[(i - 1) & 1].owner, 0);
   }
   lease[1].done(lease[1].owner, 0);
   assert(!waits && made <= RECORD_RING_SLOTS);
   metal_context_record_free(ctx);
   /* A GPU that never catches up, two frames never handed back: the rest
    * is copied, and none is lost */
   for (i = 0; i < 40; i++)
   {
      bool there = i + 1 >= RECORD_RING_FULL;
      unsigned n = i + 1 - RECORD_RING_FULL;
      f[i] = drawn(ctx, i);
      [f[i] commit];
      if (there && n < RECORD_RING_LENT)
         assert(lent(ctx, true, n, &vid[n], &lease[n]));
      else if (n >= RECORD_RING_LENT && there)
      {
         assert(!metal_context_record_acquire(ctx, ctx->viewport.dims, true,
                  &vid[4], &lease[4]));
         assert(recorded(ctx, n));
      }
      else
         assert(metal_context_record_acquire(ctx, ctx->viewport.dims, true,
                  &vid[4], &lease[4]) && !vid[4].data);
   }
   /* Still there with the driver's side gone */
   metal_context_record_free(ctx);
   for (i = 0; i < RECORD_RING_LENT; i++)
   {
      pixel(expected, 1, 1, i);
      assert(!memcmp((const uint8_t*)vid[i].data + vid[i].pitch + 4,
               expected, 4));
      lease[i].done(lease[i].owner, lease[i].slot);
   }
   /* The threaded wrapper's: the newest there is */
   for (i = 0; i < 3; i++)
   {
      f[i] = drawn(ctx, 10 + i);
      [f[i] commit];
      assert(!lent(ctx, false, 0, &vid[0], &lease[0]));
   }
   [f[0] land];
   [f[1] land];
   assert(lent(ctx, false, 11, &vid[0], &lease[0]));
   assert(!lent(ctx, false, 0, &vid[1], &lease[1]));
   lease[0].done(lease[0].owner, 0);
   metal_context_record_free(ctx);
   /* A viewport that reaches out of the screen is copied */
   ctx->viewport.pos  = VIDEO_POS_PACK(-1, 0);
   f[0] = drawn(ctx, 1);
   [f[0] commit];
   [f[0] land];
   assert(!metal_context_record_acquire(ctx, ctx->viewport.dims, true, vid, lease));
   assert(recorded(ctx, 1));
   metal_context_record_free(ctx);
}

int main(void)
{
   @autoreleasepool
   {
      static const int views[][4] = { { 0, 0, 5, 3 }, { 1, 1, 3, 2 }, { -2, -1, 9, 6 }, { 6, 0, 2, 2 }, { 0, -4, 3, 3 } };
      metal_context_t context = {0}, *ctx = &context;
      ctx->back_buffer = [Texture new];
      ctx->capture_enabled = true;
      ctx->device = [Device new];
      ctx->command_queue = [Queue new];
      for (unsigned i = 0; i < sizeof(views) / sizeof(views[0]); i++)
      {
         check(ctx, views[i][0], views[i][1], views[i][2], views[i][3]);
         check_begin(ctx, views[i][0], views[i][1], views[i][2], views[i][3]);
         check_recording(ctx, views[i][0], views[i][1], views[i][2], views[i][3]);
      }
      check_lending(ctx);
      check_begin_hdr(ctx, false);
      check_begin_hdr(ctx, true);
      {
         uint8_t out[45];
         ctx->viewport.pos  = 0;
         ctx->viewport.dims = VIDEO_SCALE_PACK(5, 3);
         fails = true;
         assert(!metal_context_read_back_buffer(ctx, out));
      }
      [ctx->read_buffer release];
      [(id)ctx->device release];
      [(id)ctx->command_queue release];
      [ctx->back_buffer release];
   }
   return 0;
}
