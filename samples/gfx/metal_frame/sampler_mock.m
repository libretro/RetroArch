/* Preset sampler creation and reuse without a Metal device. */
#import <Foundation/Foundation.h>
#include <assert.h>
#include <stdbool.h>
#include <defines/cocoa_defines.h>

enum { RARCH_FILTER_UNSPEC, RARCH_FILTER_LINEAR, RARCH_FILTER_NEAREST, RARCH_FILTER_MAX };
enum { RARCH_WRAP_BORDER, RARCH_WRAP_EDGE, RARCH_WRAP_REPEAT,
   RARCH_WRAP_MIRRORED_REPEAT, RARCH_WRAP_MAX };
enum { TEXTURE_FILTER_LINEAR, TEXTURE_FILTER_NEAREST,
   TEXTURE_FILTER_MIPMAP_LINEAR, TEXTURE_FILTER_MIPMAP_NEAREST };
enum { MTLSamplerAddressModeClampToZero, MTLSamplerAddressModeClampToBorderColor,
   MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeRepeat, MTLSamplerAddressModeMirrorRepeat };
enum { MTLSamplerMinMagFilterNearest, MTLSamplerMinMagFilterLinear };
enum { MTLSamplerMipFilterNotMipmapped, MTLSamplerMipFilterLinear, MTLSamplerMipFilterNearest };
#define CFRelease(p) [(id)(p) release]
#define apple_runtime_available(a,b,c) true

@protocol MTLSamplerState <NSObject>
@end
@interface MTLSamplerDescriptor : NSObject <MTLSamplerState>
{
   int sAddressMode, tAddressMode, rAddressMode, minFilter, magFilter, mipFilter;
}
@property int sAddressMode, tAddressMode, rAddressMode, minFilter, magFilter, mipFilter;
@property(assign) NSString *label;
@end
@implementation MTLSamplerDescriptor
@dynamic label;
- (void)setLabel:(NSString *)label {}
@synthesize sAddressMode, tAddressMode, rAddressMode, minFilter, magFilter, mipFilter;
@end

static unsigned attempts;
@interface Device : NSObject
@end
@implementation Device
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)sd
{
   return ++attempts == 1 ? nil : [sd retain];
}
@end
typedef struct {
   Device *device;
   id<MTLSamplerState> samplers[2];
   void *mip_samplers[2];
} metal_context_t;
typedef struct {
   metal_context_t *context;
   unsigned default_filter;
   id<MTLSamplerState> samplers[RARCH_FILTER_MAX][RARCH_WRAP_MAX][2];
} metal_main_view_t;
/* SAMPLERS */

int main(void)
{
   @autoreleasepool {
      metal_context_t ctx = {0};
      metal_main_view_t view = {0};
      unsigned f, w, m;
      int address[] = { MTLSamplerAddressModeClampToBorderColor,
         MTLSamplerAddressModeClampToEdge, MTLSamplerAddressModeRepeat,
         MTLSamplerAddressModeMirrorRepeat };
      ctx.device = [Device new];
      view.context = &ctx;
      for (m = 0; m < 2; m++)
         ctx.samplers[m] = [MTLSamplerDescriptor new];
      metal_main_view_set_filtering(&view, 0, true);
      assert(!attempts);
      assert(!metal_main_view_sampler(&view, RARCH_FILTER_UNSPEC, RARCH_WRAP_BORDER, false));
      for (f = RARCH_FILTER_LINEAR; f < RARCH_FILTER_MAX; f++)
      {
         bool linear = f == RARCH_FILTER_LINEAR;
         metal_main_view_set_filtering(&view, 0, linear);
         for (w = 0; w < RARCH_WRAP_MAX; w++)
            for (m = 0; m < 2; m++)
            {
               MTLSamplerDescriptor *sd = (id)metal_main_view_sampler(&view, f, w, m);
               assert(sd && sd == metal_main_view_sampler(&view, RARCH_FILTER_UNSPEC, w, m));
               if (w == RARCH_WRAP_EDGE)
               {
                  assert(sd == (m ? (id)ctx.mip_samplers[linear] : (id)ctx.samplers[!linear]));
                  if (m)
                     assert(sd.mipFilter == (int)f && sd.minFilter == (int)linear
                           && sd.magFilter == (int)linear);
                  assert(!view.samplers[f][w][m]);
                  continue;
               }
               assert(sd.sAddressMode == address[w] && sd.tAddressMode == address[w]
                     && sd.rAddressMode == address[w]);
               assert(sd.minFilter == sd.magFilter && sd.minFilter == (int)linear);
               assert(sd.mipFilter == (m ? (int)f : MTLSamplerMipFilterNotMipmapped));
            }
      }
      assert(attempts == 15);
      for (f = RARCH_FILTER_LINEAR; f < RARCH_FILTER_MAX; f++)
         for (w = 0; w < RARCH_WRAP_MAX; w++)
            for (m = 0; m < 2; m++)
               [view.samplers[f][w][m] release];
      for (m = 0; m < 2; m++)
      {
         [ctx.samplers[m] release];
         CFRelease(ctx.mip_samplers[m]);
      }
      [ctx.device release];
      puts("Metal preset samplers: 12 cached, 2 borrowed, 2 lazy shared, allocation retry passed");
   }
   return 0;
}
