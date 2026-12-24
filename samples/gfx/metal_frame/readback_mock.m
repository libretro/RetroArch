#import <Foundation/Foundation.h>
#include <assert.h>
#include <defines/cocoa_defines.h>
/* DISPLAY_HEADER */
#define METAL_HDR_AVAILABLE 0
#undef RARCH_WARN
#define RARCH_WARN(...) ((void)0)
enum { MTLPixelFormatBGRA8Unorm = 1 };
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { MTLOrigin origin; MTLSize size; } MTLRegion;
#define MTLRegionMake2D(x,y,w,h) ((MTLRegion){{x,y,0},{w,h,1}})
enum { MTLResourceStorageModeShared, MTLCommandBufferStatusCompleted = 4,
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
- (NSUInteger)pixelFormat { return MTLPixelFormatBGRA8Unorm; }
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
static unsigned made;
@protocol MTLDevice <NSObject>
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o;
@end
@interface Device : NSObject <MTLDevice>
@end
@implementation Device
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(NSUInteger)o
{
   Buffer *b = [Buffer new];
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
@interface Queue : NSObject <MTLCommandQueue, MTLCommandBuffer, MTLBlitCommandEncoder>
{ id<MTLBuffer> buffer; MTLOrigin from; MTLSize extent; NSUInteger pitch, state; bool ended; }
@end
@implementation Queue
- (id<MTLCommandBuffer>)commandBuffer { state = 0; ended = false; return self; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return self; }
- (void)copyFromTexture:(id<MTLTexture>)t sourceSlice:(NSUInteger)slice
      sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)o
      sourceSize:(MTLSize)size toBuffer:(id<MTLBuffer>)b
      destinationOffset:(NSUInteger)at destinationBytesPerRow:(NSUInteger)stride
      destinationBytesPerImage:(NSUInteger)image
{
   assert(!slice && !level && !at && size.width && size.height && size.depth == 1
         && o.x + size.width <= [t width] && o.y + size.height <= [t height]
         && stride >= size.width * 4 && image == stride * size.height
         && [b length] >= image);
   memset([b contents], 77, [b length]);
   buffer = b; from = o; extent = size; pitch = stride;
   calls++;
}
- (void)endEncoding { ended = true; }
- (void)commit { assert(ended && !state); state = 1; }
- (void)waitUntilCompleted
{
   assert(state == 1);
   state = fails ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
   for (NSUInteger y = 0; y < extent.height; y++)
      for (NSUInteger x = 0; x < extent.width; x++)
      {
         uint8_t *pixel = (uint8_t *)[buffer contents] + pitch * y + x * 4;
         pixel[0] = from.x + x + 1;
         pixel[1] = from.y + y + 1;
         pixel[2] = 85;
         pixel[3] = 255;
      }
}
- (NSUInteger)status { return state; }
@end

@interface Context : NSObject
{
@public
   id<MTLTexture> _backBuffer;
   id<MTLBuffer> _readBuffer;
   unsigned _readIdle;
   id<MTLDevice> _device;
   id<MTLCommandQueue> _commandQueue;
   bool _captureEnabled;
   struct { unsigned pos, dims; } _viewport;
}
@end
@implementation Context
/* SHIPPING_READBACK */
@end

static void check(Context *ctx, int ox, int oy, int w, int h)
{
   ctx->_viewport.pos = VIDEO_POS_PACK(ox, oy);
   ctx->_viewport.dims = VIDEO_SCALE_PACK(w, h);
   for (int n = 3; n <= 4; n++)
   {
      uint8_t out[9 * 6 * 4 + 2];
      unsigned visible = 0;
      memset(out, 123, sizeof(out));
      calls = made = 0;
      assert([ctx readBackBuffer:out + 1 bgrx:(n == 4)]);
      for (int y = 0; y < h; y++)
         for (int x = 0; x < w; x++)
         {
            int sx = ox + x, sy = oy + y;
            int row = n == 4 ? y : h - 1 - y;
            uint8_t expected[4] = {0};
            if (sx >= 0 && sx < 5 && sy >= 0 && sy < 3)
            {
               visible = 1;
               expected[0] = sx + 1;
               expected[1] = sy + 1;
               expected[2] = 85;
               expected[3] = 255;
            }
            assert(!memcmp(out + 1 + (row * w + x) * n, expected, n));
         }
      assert(calls == visible && out[0] == 123 && out[1 + w * h * n] == 123);
      if (n == 4) /* a recording keeps its buffer */
      {
         calls = made = 0;
         assert([ctx readBackBuffer:out + 1 bgrx:true] && !made && calls == visible);
      }
      else        /* a screenshot does not */
         assert(!visible || !ctx->_readBuffer);
   }
}

int main(void)
{
   @autoreleasepool
   {
      Context *ctx = [Context new];
      ctx->_backBuffer = [Texture new];
      ctx->_captureEnabled = true;
      ctx->_device = [Device new];
      ctx->_commandQueue = [Queue new];
      check(ctx, 0, 0, 5, 3);
      check(ctx, 1, 1, 3, 2);
      check(ctx, -2, -1, 9, 6);
      check(ctx, 6, 0, 2, 2);
      check(ctx, 0, -4, 3, 3);
      {
         uint8_t out[60];
         ctx->_viewport.pos  = 0;
         ctx->_viewport.dims = VIDEO_SCALE_PACK(5, 3);
         fails = true;
         assert(![ctx readBackBuffer:out bgrx:true]);
      }
      [ctx->_readBuffer release];
      [(id)ctx->_device release];
      [(id)ctx->_commandQueue release];
      [ctx->_backBuffer release];
      [ctx release];
   }
   return 0;
}
