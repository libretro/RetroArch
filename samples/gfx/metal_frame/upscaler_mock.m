/* The Metal driver's temporal upscaler on a MetalFX that notes what it is
 * told: the sizes asked for, what is copied and what is lent, when a
 * scaler is made again and its history dropped, what a frame drawn again
 * shows, and that nothing is left retained. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include <Foundation/Foundation.h>
#include <defines/cocoa_defines.h>
#include <libretro.h>
#include "gfx/video_upscaler.h"

typedef NSUInteger MTLPixelFormat;
typedef NSUInteger MTLTextureUsage;
enum { MTLPixelFormatInvalid = 0, MTLPixelFormatR8Unorm = 10, MTLPixelFormatRG16Float = 65,
   MTLPixelFormatBGRA8Unorm = 80, MTLPixelFormatRGBA16Float = 115,
   MTLPixelFormatDepth32Float = 252 };
enum { MTLTextureUsageShaderRead = 1, MTLTextureUsageShaderWrite = 2,
   MTLTextureUsageRenderTarget = 4 };
typedef enum { MTLTextureType2D = 2, MTLTextureType2DArray = 3 } MTLTextureType;
typedef enum { MTLStorageModePrivate = 2 } MTLStorageMode;
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger width, height, depth; } MTLSize;
static MTLOrigin MTLOriginMake(NSUInteger x, NSUInteger y, NSUInteger z)
{ MTLOrigin o; o.x = x; o.y = y; o.z = z; return o; }
static MTLSize MTLSizeMake(NSUInteger w, NSUInteger h, NSUInteger d)
{ MTLSize s; s.width = w; s.height = h; s.depth = d; return s; }

@interface MTLTextureDescriptor : NSObject
{
   @public
   NSUInteger format, width, height, usage, storage;
}
@property (nonatomic) MTLStorageMode storageMode;
@property (nonatomic) MTLTextureUsage usage;
+ (MTLTextureDescriptor *)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)f
      width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m;
@end
@implementation MTLTextureDescriptor
- (void)setStorageMode:(MTLStorageMode)mode { storage = mode; }
- (MTLStorageMode)storageMode { return (MTLStorageMode)storage; }
- (void)setUsage:(MTLTextureUsage)u { usage = u; }
- (MTLTextureUsage)usage { return usage; }
+ (MTLTextureDescriptor *)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)f
      width:(NSUInteger)w height:(NSUInteger)h mipmapped:(BOOL)m
{
   MTLTextureDescriptor *d = RARCH_AUTORELEASE_R([MTLTextureDescriptor new]);
   (void)m;
   d->format = f;
   d->width  = w;
   d->height = h;
   return d;
}
@end

@protocol MTLTexture <NSObject>
@property (nonatomic, readonly) NSUInteger width;
@property (nonatomic, readonly) NSUInteger height;
@property (nonatomic, readonly) MTLTextureUsage usage;
@property (nonatomic, readonly) MTLPixelFormat pixelFormat;
@property (nonatomic, readonly) MTLTextureType textureType;
@end
@protocol MTLDevice <NSObject>
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc;
@end
@protocol MTLBlitCommandEncoder <NSObject>
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)a
      sourceLevel:(NSUInteger)b sourceOrigin:(MTLOrigin)c sourceSize:(MTLSize)size
      toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)e
      destinationLevel:(NSUInteger)f destinationOrigin:(MTLOrigin)g;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer <NSObject>
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
@end

static int live;
static unsigned failures;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, s); failures++; } } while (0)

@interface MockTexture : NSObject <MTLTexture>
{
   @public
   NSUInteger w, h, use, format, type;
}
@end
@implementation MockTexture
- (id)init { if ((self = [super init])) live++; return self; }
- (void)dealloc { live--; RARCH_SUPER_DEALLOC(); }
- (NSUInteger)width { return w; }
- (NSUInteger)height { return h; }
- (MTLTextureUsage)usage { return use; }
- (MTLPixelFormat)pixelFormat { return format; }
- (MTLTextureType)textureType { return (MTLTextureType)type; }
@end

static MockTexture *texture(NSUInteger format, NSUInteger w, NSUInteger h, NSUInteger use)
{
   MockTexture *t = [MockTexture new];
   t->format = format;
   t->w      = w;
   t->h      = h;
   t->use    = use;
   t->type   = MTLTextureType2D;
   return t;
}

@interface MockDevice : NSObject <MTLDevice>
@end
@implementation MockDevice
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d
{
   CHECK(d->storage == MTLStorageModePrivate, "a private texture");
   return texture(d->format, d->width, d->height, d->usage);
}
@end

/* What was encoded last, and how much */
static struct
{
   unsigned copies, encodes, scalers;
   NSUInteger copy_w, copy_h;
   const void *color, *depth, *motion, *mask, *output;
   NSUInteger content_w, content_h;
   float jitter_x, jitter_y, scale_x, scale_y;
   BOOL reset, reversed, auto_exposure;
} did;

@interface MockEncoder : NSObject <MTLBlitCommandEncoder, MTLCommandBuffer>
{
   @public
   bool open;
}
@end
@implementation MockEncoder
- (id<MTLBlitCommandEncoder>)blitCommandEncoder
{ CHECK(!open, "one encoder at a time"); open = true; return self; }
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)a
      sourceLevel:(NSUInteger)b sourceOrigin:(MTLOrigin)c sourceSize:(MTLSize)size
      toTexture:(id<MTLTexture>)dst destinationSlice:(NSUInteger)e
      destinationLevel:(NSUInteger)f destinationOrigin:(MTLOrigin)g
{
   (void)a; (void)b; (void)c; (void)e; (void)f; (void)g;
   CHECK(open, "in an encoder");
   CHECK(src.pixelFormat == dst.pixelFormat, "a copy keeps the format");
   CHECK(size.width <= src.width && size.height <= src.height, "from inside the source");
   CHECK(size.width == dst.width && size.height == dst.height, "all of the copy");
   did.copies++;
   did.copy_w = size.width;
   did.copy_h = size.height;
}
- (void)endEncoding { open = false; }
@end

static unsigned no_scaler_for;   /* a colour format there is none for */

@interface MTLFXTemporalScalerDescriptor : NSObject
{
   @public
   NSUInteger color, depth, motion, output, iw, ih, ow, oh, mask;
   BOOL automatic;
}
@end

@interface MockScaler : NSObject
{
   @public
   MTLFXTemporalScalerDescriptor *d;
   __unsafe_unretained id<MTLTexture> c, z, m, k, o;
}
@end
@implementation MockScaler
- (id)init { if ((self = [super init])) live++; return self; }
- (void)dealloc { live--; RARCH_RELEASE(d); RARCH_SUPER_DEALLOC(); }
- (MTLTextureUsage)colorTextureUsage { return MTLTextureUsageShaderRead; }
- (MTLTextureUsage)depthTextureUsage { return MTLTextureUsageShaderRead; }
- (MTLTextureUsage)motionTextureUsage { return MTLTextureUsageShaderRead; }
- (MTLTextureUsage)reactiveTextureUsage { return MTLTextureUsageShaderRead; }
- (MTLTextureUsage)outputTextureUsage
{ return MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget; }
- (void)setColorTexture:(id<MTLTexture>)t { c = t; }
- (void)setDepthTexture:(id<MTLTexture>)t { z = t; }
- (void)setMotionTexture:(id<MTLTexture>)t { m = t; }
- (void)setReactiveMaskTexture:(id<MTLTexture>)t { k = t; }
- (void)setExposureTexture:(id<MTLTexture>)t { (void)t; }
- (void)setOutputTexture:(id<MTLTexture>)t { o = t; }
- (void)setInputContentWidth:(NSUInteger)w { did.content_w = w; }
- (void)setInputContentHeight:(NSUInteger)h { did.content_h = h; }
- (void)setJitterOffsetX:(float)v { did.jitter_x = v; }
- (void)setJitterOffsetY:(float)v { did.jitter_y = v; }
- (void)setMotionVectorScaleX:(float)v { did.scale_x = v; }
- (void)setMotionVectorScaleY:(float)v { did.scale_y = v; }
- (void)setReset:(BOOL)v { did.reset = v; }
- (void)setDepthReversed:(BOOL)v { did.reversed = v; }
- (void)encodeToCommandBuffer:(id<MTLCommandBuffer>)cb
{
   CHECK(!((MockEncoder *)cb)->open, "no encoder is open");
   CHECK(c && z && m && o, "all of its textures are set");
   CHECK(c.width == d->iw && c.height == d->ih && c.pixelFormat == d->color, "the colour fits");
   CHECK(z.width == d->iw && z.height == d->ih && z.pixelFormat == d->depth, "the depth fits");
   CHECK(m.width == d->iw && m.height == d->ih && m.pixelFormat == d->motion, "the motion fits");
   CHECK(o.width == d->ow && o.height == d->oh && o.pixelFormat == d->output, "the output fits");
   CHECK((k != nil) == (d->mask != 0), "a mask where it is made for one");
   CHECK((o.usage & 7) == 7, "the output's usage");
   did.encodes++;
   did.color         = (__bridge const void *)c;
   did.depth         = (__bridge const void *)z;
   did.motion        = (__bridge const void *)m;
   did.mask          = (__bridge const void *)k;
   did.output        = (__bridge const void *)o;
   did.auto_exposure = d->automatic;
}
@end

@implementation MTLFXTemporalScalerDescriptor
+ (BOOL)supportsDevice:(id<MTLDevice>)device { return device != nil; }
+ (float)supportedInputContentMinScaleForDevice:(id<MTLDevice>)device
{ (void)device; return 1.0f; }
+ (float)supportedInputContentMaxScaleForDevice:(id<MTLDevice>)device
{ (void)device; return 3.0f; }
- (void)setColorTextureFormat:(MTLPixelFormat)f { color = f; }
- (void)setDepthTextureFormat:(MTLPixelFormat)f { depth = f; }
- (void)setMotionTextureFormat:(MTLPixelFormat)f { motion = f; }
- (void)setOutputTextureFormat:(MTLPixelFormat)f { output = f; }
- (void)setInputWidth:(NSUInteger)w { iw = w; }
- (void)setInputHeight:(NSUInteger)h { ih = h; }
- (void)setOutputWidth:(NSUInteger)w { ow = w; }
- (void)setOutputHeight:(NSUInteger)h { oh = h; }
- (void)setAutoExposureEnabled:(BOOL)v { automatic = v; }
- (void)setReactiveMaskTextureEnabled:(BOOL)v { CHECK(v, "enabled"); }
- (void)setReactiveMaskTextureFormat:(MTLPixelFormat)f { mask = f; }
- (id)newTemporalScalerWithDevice:(id<MTLDevice>)device
{
   MockScaler *s;
   (void)device;
   did.scalers++;
   if (color == no_scaler_for)
      return nil;
   s    = [MockScaler new];
   s->d = RARCH_RETAIN(self);
   return s;
}
@end

#define RARCH_LOG(...)  do { } while (0)
#define RARCH_WARN(...) do { } while (0)
typedef struct metal_context { __unsafe_unretained MockEncoder *buffer; } metal_context_t;
static id<MTLCommandBuffer> metal_context_blit_command_buffer(metal_context_t *context)
{ return context->buffer; }

static const struct retro_hw_upscaler_inputs *inputs;
static unsigned output_told;
const struct retro_hw_upscaler_inputs *video_upscaler_take_inputs(void)
{ const struct retro_hw_upscaler_inputs *in = inputs; inputs = NULL; return in; }
void video_upscaler_note_output(bool used) { (void)used; }
bool video_upscaler_show_original(void) { return false; }
void video_upscaler_set_output(unsigned dims) { output_told = dims; }

/* SHIPPING_FX */

#define DIMS VIDEO_SCALE_PACK
static struct retro_hw_upscaler_image image(MockTexture *t)
{
   struct retro_hw_upscaler_image i;
   memset(&i, 0, sizeof(i));
   i.image  = (uint64_t)(uintptr_t)(__bridge void *)t;
   i.format = (unsigned)t->format;
   i.width  = (unsigned)t->w;
   i.height = (unsigned)t->h;
   return i;
}

int main(void)
{
   metal_fx_t fx;
   metal_context_t context;
   MockEncoder *buffer = [MockEncoder new];
   MockDevice *device  = [MockDevice new];
   struct retro_hw_upscaler_inputs in;
   unsigned render, least, most, dims, i;
   const void *output;
   id<MTLTexture> shown;
   MockTexture *color, *next, *depth, *motion, *mask, *array, *odd;

   context.buffer = buffer;
   @autoreleasepool
   {
      color  = texture(MTLPixelFormatBGRA8Unorm, 1280, 960, 5);
      next   = texture(MTLPixelFormatBGRA8Unorm, 1280, 960, 5);
      odd    = texture(MTLPixelFormatRGBA16Float, 1280, 960, 5);
      depth  = texture(MTLPixelFormatDepth32Float, 1280, 1056, 5);
      motion = texture(MTLPixelFormatRG16Float, 1280, 1056, 5);
      mask   = texture(MTLPixelFormatR8Unorm, 1280, 960, 5);
      array  = texture(MTLPixelFormatDepth32Float, 1280, 960, 5);
      array->type = MTLTextureType2DArray;

      CHECK(video_upscaler_metalfx_present(), "it is found");
      CHECK(metal_fx_init(&fx, device), "it starts");
      CHECK(metal_fx_backend.optimal(&fx, VIDEO_TEMPORAL_UPSCALER_QUALITY_QUALITY,
               DIMS(1920, 1440), &render, &least, &most), "it says what it wants");
      CHECK(render == DIMS(1280, 960) && least == DIMS(640, 480) && most == DIMS(1920, 1440),
            "a size, and the range around it");
      metal_fx_optimal(&fx, VIDEO_TEMPORAL_UPSCALER_QUALITY_NATIVE, DIMS(1920, 1440),
            &render, &least, &most);
      CHECK(render == DIMS(1920, 1440), "native");
      metal_fx_optimal(&fx, VIDEO_TEMPORAL_UPSCALER_QUALITY_ULTRA_PERFORMANCE,
            DIMS(1921, 1441), &render, &least, &most);
      CHECK(render == least && metal_fx_takes(&fx, VIDEO_SCALE_W(render), 1921)
            && metal_fx_takes(&fx, VIDEO_SCALE_H(render), 1441), "what it wants it takes");
      CHECK(!metal_fx_optimal(&fx, 0, 0, &render, &least, &most), "no output, no size");

      /* Without inputs the core's own is shown */
      dims  = DIMS(1280, 960);
      shown = metal_fx_frame(&fx, &context, color, &dims, DIMS(1920, 1440));
      CHECK(shown == (id<MTLTexture>)color && dims == DIMS(1280, 960), "as it is");
      CHECK(output_told == DIMS(1920, 1440), "the output is told");

      memset(&in, 0, sizeof(in));
      in.flags          = RETRO_HW_UPSCALER_DEPTH_INVERTED;
      in.depth          = image(depth);
      in.motion_vectors = image(motion);
      in.jitter_x       = 0.25f;
      in.jitter_y       = -0.125f;
      in.mv_scale_y     = 2.0f;
      for (i = 0; i < 3; i++)
      {
         MockTexture *t = (i & 1) ? next : color;
         inputs = &in;
         dims   = DIMS(1280, 960);
         shown  = metal_fx_frame(&fx, &context, t, &dims, DIMS(1920, 1440));
         CHECK(dims == DIMS(1920, 1440) && shown.width == 1920 && shown.height == 1440,
               "the output is shown");
         CHECK(did.color == (__bridge const void *)t, "the colour is read where it is");
         CHECK(did.depth != (const void *)(uintptr_t)in.depth.image, "a larger depth is not");
         CHECK(did.output == (__bridge const void *)shown, "what was written");
         CHECK(did.reset == (i == 0), "a history from the second on");
      }
      CHECK(did.encodes == 3 && did.scalers == 1, "one scaler for all of them");
      CHECK(did.copies == 6 && did.copy_w == 1280 && did.copy_h == 960,
            "the depth and motion cut to size");
      CHECK(did.content_w == 1280 && did.content_h == 960, "all of it is content");
      CHECK(did.jitter_x == 0.25f && did.jitter_y == -0.125f, "the jitter as it comes");
      CHECK(did.scale_x == 1.0f && did.scale_y == 2.0f, "the scales, 0 as 1");
      CHECK(did.reversed && !did.auto_exposure, "the depth's direction, no exposure");

      /* Drawn again it stays, and nothing runs */
      output = (__bridge const void *)shown;
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, color, &dims, DIMS(1920, 1440));
      CHECK((__bridge const void *)shown == output && dims == DIMS(1920, 1440)
            && did.encodes == 3, "a frame drawn again");
      /* The core's next brings none */
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, next, &dims, DIMS(1920, 1440));
      CHECK(shown == (id<MTLTexture>)next && dims == DIMS(1280, 960), "one without inputs");
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, color, &dims, DIMS(1920, 1440));
      CHECK(shown == (id<MTLTexture>)color, "nor is an old output shown for the next");
      inputs = &in;
      shown  = metal_fx_frame(&fx, &context, next, &dims, DIMS(1920, 1440));
      CHECK(did.reset && did.scalers == 1, "history starts over after those");
      in.flags |= RETRO_HW_UPSCALER_RESET;
      inputs    = &in;
      dims      = DIMS(1280, 960);
      metal_fx_frame(&fx, &context, color, &dims, DIMS(1920, 1440));
      CHECK(did.reset, "and where the core says so");
      in.flags &= ~RETRO_HW_UPSCALER_RESET;

      /* Another window size */
      inputs = &in;
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, next, &dims, DIMS(2560, 1920));
      CHECK(did.scalers == 2 && shown.width == 2560 && dims == DIMS(2560, 1920),
            "a scaler for another output");
      /* Out of its range */
      inputs = &in;
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, color, &dims, DIMS(1024, 768));
      CHECK(shown == (id<MTLTexture>)color && did.scalers == 2, "never smaller");
      /* A texture it cannot read */
      in.depth = image(array);
      inputs   = &in;
      shown    = metal_fx_frame(&fx, &context, next, &dims, DIMS(2560, 1920));
      CHECK(shown == (id<MTLTexture>)next, "2D textures alone");
      in.depth = image(depth);

      /* A mask and unbounded light */
      in.transparency_mask = image(mask);
      in.flags            |= RETRO_HW_UPSCALER_HDR;
      inputs = &in;
      dims   = DIMS(1280, 960);
      metal_fx_frame(&fx, &context, odd, &dims, DIMS(2560, 1920));
      CHECK(did.mask && did.auto_exposure && did.scalers == 3, "the mask and the exposure");
      memset(&in.transparency_mask, 0, sizeof(in.transparency_mask));
      in.flags = 0;

      /* Motion that no such system can use */
      in.flags = RETRO_HW_UPSCALER_MV_JITTERED;
      inputs   = &in;
      shown    = metal_fx_frame(&fx, &context, color, &dims, DIMS(2560, 1920));
      CHECK(shown == (id<MTLTexture>)color && did.scalers == 3, "jittered motion, unknown");
      in.flags = 0;

      /* A format it has none for is asked for once */
      no_scaler_for = MTLPixelFormatRGBA16Float;
      for (i = 0; i < 3; i++)
      {
         inputs = &in;
         dims   = DIMS(1280, 960);
         shown  = metal_fx_frame(&fx, &context, odd, &dims, DIMS(2560, 1920));
         CHECK(shown == (id<MTLTexture>)odd && dims == DIMS(1280, 960), "shown as it is");
      }
      CHECK(did.scalers == 4, "asked for once");
      inputs = &in;
      dims   = DIMS(1280, 960);
      shown  = metal_fx_frame(&fx, &context, color, &dims, DIMS(2560, 1920));
      CHECK(dims == DIMS(2560, 1920) && did.scalers == 5, "and the next has one");
      shown  = nil;
      metal_fx_free(&fx);
      CHECK(!metal_fx_optimal(&fx, 0, DIMS(1920, 1440), &render, &least, &most), "gone");
      RARCH_RELEASE_NIL(color);
      RARCH_RELEASE_NIL(next);
      RARCH_RELEASE_NIL(odd);
      RARCH_RELEASE_NIL(depth);
      RARCH_RELEASE_NIL(motion);
      RARCH_RELEASE_NIL(mask);
      RARCH_RELEASE_NIL(array);
   }
   RARCH_RELEASE_NIL(buffer);
   RARCH_RELEASE_NIL(device);
   CHECK(!live, "nothing is left retained");
   if (failures)
      return 1;
   puts("PASS: Metal temporal upscaler");
   return 0;
}
