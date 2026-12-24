#import <Foundation/Foundation.h>
#include <assert.h>
/* DISPLAY_HEADER */
#define METAL_HDR_AVAILABLE 0
#undef RARCH_WARN
#define RARCH_WARN(...) ((void)0)
enum { MTLPixelFormatBGRA8Unorm = 1 };
typedef struct { NSUInteger x, y, w, h; } MTLRegion;
#define MTLRegionMake2D(x,y,w,h) ((MTLRegion){x,y,w,h})
static unsigned calls;

@protocol MTLTexture <NSObject>
- (NSUInteger)width;
- (NSUInteger)height;
- (NSUInteger)pixelFormat;
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)stride
      fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level;
@end

@interface Texture : NSObject <MTLTexture>
@end
@implementation Texture
- (NSUInteger)width { return 5; }
- (NSUInteger)height { return 3; }
- (NSUInteger)pixelFormat { return MTLPixelFormatBGRA8Unorm; }
- (void)getBytes:(void *)p bytesPerRow:(NSUInteger)stride
      fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level
{
   assert(!level && r.x + r.w <= 5 && r.y + r.h <= 3 && stride >= r.w * 4);
   calls++;
   for (NSUInteger y = 0; y < r.h; y++)
      for (NSUInteger x = 0; x < r.w; x++)
      {
         uint8_t *pixel = (uint8_t *)p + stride * y + x * 4;
         pixel[0] = r.x + x + 1;
         pixel[1] = r.y + y + 1;
         pixel[2] = 85;
         pixel[3] = 255;
      }
}
@end

@interface Context : NSObject
{
@public
   id<MTLTexture> _backBuffer;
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
      calls = 0;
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
   }
}

int main(void)
{
   @autoreleasepool
   {
      Context *ctx = [Context new];
      ctx->_backBuffer = [Texture new];
      ctx->_captureEnabled = true;
      check(ctx, 0, 0, 5, 3);
      check(ctx, 1, 1, 3, 2);
      check(ctx, -2, -1, 9, 6);
      check(ctx, 6, 0, 2, 2);
      check(ctx, 0, -4, 3, 3);
      [ctx->_backBuffer release];
      [ctx release];
   }
   return 0;
}
