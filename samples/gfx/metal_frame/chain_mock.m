/* Exercise the upload ring with delayed GPU readers. */
#import <Foundation/Foundation.h>
#include <assert.h>
#include <stdbool.h>
#include <defines/cocoa_defines.h>
#define CHAIN_LENGTH 4
#define CHAIN_IDLE_FRAMES 240
#define PLATFORM_METAL_RESOURCE_STORAGE_MODE 0
#define MTL_ALIGN_BUFFER(n) (((n) + 255) & ~(NSUInteger)255)
#define TARGET_OS_OSX 1

static unsigned allocations, flushes;
static bool fail;
@protocol MTLBuffer <NSObject>
@property(readonly) NSUInteger length;
@property(readonly) void *contents;
- (void)didModifyRange:(NSRange)range;
@end
@interface Upload : NSObject <MTLBuffer>
{
   NSMutableData *bytes;
}
@end
@implementation Upload
- (id)initWithLength:(NSUInteger)n
{
   if ((self = [super init]))
      bytes = [[NSMutableData alloc] initWithLength:n];
   return self;
}
- (void)dealloc { [bytes release]; [super dealloc]; }
- (NSUInteger)length { return bytes.length; }
- (void *)contents { return bytes.mutableBytes; }
- (void)didModifyRange:(NSRange)range
{
   assert(!range.location && range.length && range.length <= self.length);
   flushes++;
}
@end
@protocol MTLDevice <NSObject>
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(unsigned)options;
@end
@interface Device : NSObject <MTLDevice>
@end
@implementation Device
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(unsigned)options
{
   allocations++;
   return fail ? nil : [[Upload alloc] initWithLength:n];
}
@end
enum { MTLCommandBufferStatusCompleted = 4 };
@protocol MTLCommandBuffer <NSObject>
@property(readonly) int status;
@end
@interface Reader : NSObject <MTLCommandBuffer> { @public int status; }
@end
@implementation Reader
- (int)status { return status; }
@end
typedef struct { void *data; NSUInteger offset; id<MTLBuffer> buffer; } BufferRange;
@protocol CAMetalDrawable <NSObject>
@end
@interface Layer : NSObject <CAMetalDrawable>
{
@public
   unsigned calls;
   bool unavailable;
}
- (id<CAMetalDrawable>)nextDrawable;
@end
@implementation Layer
- (id<CAMetalDrawable>)nextDrawable
{
   calls++;
   return unavailable ? nil : self;
}
@end
#define RARCH_WARN(...) ((void)0)
/* TYPES */
typedef struct {
   Layer *layer;
   id<CAMetalDrawable> drawable;
   bool drawable_missed, presented_once;
   NSUInteger current_chain;
   buffer_chain_t chain[CHAIN_LENGTH];
   id<MTLCommandBuffer> chain_reader[CHAIN_LENGTH];
} metal_context_t;
/* CHAIN */
/* NEXT */
/* ALLOC */
/* DRAWABLE */
/* SWAP */

static void check_drawables(void)
{
   metal_context_t ctx = {0};
   Layer *layer = [Layer new];
   ctx.layer = layer;
   layer->unavailable = true;
   for (unsigned i = 0; i < 100; i++)
      assert(!metal_context_next_drawable(&ctx));
   metal_context_swap_buffers(&ctx, false);
   assert(layer->calls == 1 && !ctx.presented_once);
   layer->unavailable = false;
   assert(metal_context_next_drawable(&ctx) == layer);
   metal_context_swap_buffers(&ctx, false);
   assert(layer->calls == 2 && !ctx.drawable);
   assert(metal_context_next_drawable(&ctx) == layer);
   metal_context_swap_buffers(&ctx, false);
   assert(layer->calls == 4 && ctx.drawable == layer);
   assert(metal_context_next_drawable(&ctx) == layer);
   metal_context_swap_buffers(&ctx, true);
   assert(layer->calls == 4 && !ctx.drawable);
   layer->unavailable = true;
   assert(!metal_context_next_drawable(&ctx));
   metal_context_swap_buffers(&ctx, false);
   assert(layer->calls == 5 && !ctx.drawable);
   [layer release];
   puts("Metal drawable startup, timeout, retry and pacing passed");
}

static void cycle(metal_context_t *ctx, Reader *reader)
{
   unsigned i;
   for (i = 0; i < CHAIN_LENGTH; i++)
      metal_context_next_chain(ctx, reader);
}

int main(void)
{
   @autoreleasepool {
      check_drawables();
      Device *device = [Device new];
      Reader *reader = [Reader new];
      metal_context_t ctx = {0};
      BufferRange r;
      id<MTLBuffer> held, reused;
      unsigned i;
      for (i = 0; i < CHAIN_LENGTH; i++)
         buffer_chain_init(&ctx.chain[i], device, 65536);
      assert(!allocations);
      assert(metal_context_alloc_range(&ctx, &r, 131072));
      assert(allocations == 1 && r.buffer.length == 131072 && !r.offset);
      held = [r.buffer retain];
      memset(r.data, 42, 131072);
      buffer_chain_commit_ranges(&ctx.chain[0]);
      assert(flushes == 1);
      cycle(&ctx, reader);
      fail = true;
      assert(!metal_context_alloc_range(&ctx, &r, 1));
      fail = false;
      assert(metal_context_alloc_range(&ctx, &r, 1));
      assert(r.buffer != held && !r.offset && allocations == 3);
      memset(r.data, 0, 1);
      assert(*(uint8_t *)held.contents == 42);
      [held release];
      reused = r.buffer;
      assert(metal_context_alloc_range(&ctx, &r, 128));
      assert(r.offset == 256 && r.buffer == reused);
      assert(metal_context_alloc_range(&ctx, &r, 65536));
      assert(allocations == 4 && r.buffer != reused);
      reader->status = MTLCommandBufferStatusCompleted;
      cycle(&ctx, reader);
      assert(metal_context_alloc_range(&ctx, &r, 16));
      assert(!r.offset && r.buffer == reused && allocations == 4);
      for (i = 0; i <= CHAIN_IDLE_FRAMES / CHAIN_LENGTH; i++)
         cycle(&ctx, reader);
      assert(!ctx.chain[0].head && !ctx.chain_reader[0]);
      for (i = 0; i < CHAIN_LENGTH; i++)
         buffer_chain_destroy(&ctx.chain[i]);
      [reader release];
      [device release];
      puts("Metal upload ring: lazy allocation, delayed reader and reuse passed");
   }
   return 0;
}
