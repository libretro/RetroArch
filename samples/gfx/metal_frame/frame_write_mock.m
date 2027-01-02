/* A frame's pixels on their way into the texture it is drawn from: where
 * the GPU is told to read them, against what it then finds there. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Foundation/Foundation.h>
#include <Block.h>
#include <boolean.h>
#include <defines/cocoa_defines.h>
/* DISPLAY_HEADER */

typedef enum { RPixelFormatInvalid, RPixelFormatBGRA4Unorm, RPixelFormatB5G6R5Unorm,
   RPixelFormatBGRA8Unorm, RPixelFormatCount } RPixelFormat;
#define metal_format_direct(format) ((format) == RPixelFormatBGRA8Unorm)
#define RPixelFormatToBPP(format)   (metal_format_direct(format) ? 4u : 2u)
#undef RARCH_ERR
#define RARCH_ERR(...) ((void)0)

enum { MTLPixelFormatR16Uint, MTLPixelFormatBGRA8Unorm };
enum { MTLStorageModePrivate = 2 };
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger width, height, depth; } MTLSize;
static MTLOrigin MTLOriginMake(NSUInteger x, NSUInteger y, NSUInteger z) { MTLOrigin o = { x, y, z }; return o; }
static MTLSize MTLSizeMake(NSUInteger w, NSUInteger h, NSUInteger d) { MTLSize s = { w, h, d }; return s; }

#define WIDTH  37
#define HEIGHT 5

static unsigned failures;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL: %s\n", s); failures++; } } while (0)

@protocol MTLBuffer <NSObject>
- (uint8_t *)contents;
@end
@interface WriteBuffer : NSObject <MTLBuffer> { @public uint8_t bytes[65536]; }
@end
@implementation WriteBuffer
- (uint8_t *)contents { return bytes; }
@end

@protocol MTLTexture <NSObject>
- (NSUInteger)width;
- (NSUInteger)height;
- (uint32_t *)pixels;
@end
@interface WriteTexture : NSObject <MTLTexture> { @public uint32_t pixels[HEIGHT][WIDTH]; }
@end
@implementation WriteTexture
- (NSUInteger)width { return WIDTH; }
- (NSUInteger)height { return HEIGHT; }
- (uint32_t *)pixels { return pixels[0]; }
@end

@interface MTLTextureDescriptor : NSObject { NSUInteger storageMode; }
@property(nonatomic) NSUInteger storageMode;
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)format width:(NSUInteger)w
      height:(NSUInteger)h mipmapped:(BOOL)mipmapped;
@end
@implementation MTLTextureDescriptor
@synthesize storageMode;
+ (id)texture2DDescriptorWithPixelFormat:(NSUInteger)format width:(NSUInteger)w
      height:(NSUInteger)h mipmapped:(BOOL)mipmapped
{ CHECK(format == MTLPixelFormatR16Uint && w == WIDTH && h == HEIGHT && !mipmapped, "the staging texture"); return [[self new] autorelease]; }
@end
@protocol MTLComputePipelineState <NSObject>
@end
@protocol MTLFunction <NSObject>
@end
/* CONVERSION_RESULT */
typedef void (^Completion)(id<MTLComputePipelineState>, NSError *);
static Completion pending;
static unsigned requests;
static void complete(id<MTLComputePipelineState> state)
{
   pending(state, nil);
   Block_release(pending);
   pending = NULL;
}
@protocol MTLDevice <NSObject>
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)td;
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function
      completionHandler:(Completion)completion;
- (id<MTLFunction>)newFunctionWithName:(NSString *)name;
@end
@interface WriteDevice : NSObject <MTLDevice>
@end
@implementation WriteDevice
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)td
{ CHECK(td.storageMode == MTLStorageModePrivate, "private storage"); return [WriteTexture new]; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name { return (id)[name retain]; }
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function
      completionHandler:(Completion)completion
{
   static NSString *names[] = { @"convert_rgb565_buffer", @"convert_bgra4444_buffer",
         @"convert_bgra4444_to_bgra8888" };
   CHECK(!pending && requests < 3 && [function isEqual:names[requests]], "kernel selection");
   requests++;
   pending = Block_copy(completion);
}
@end
@interface WriteKernel : NSObject <MTLComputePipelineState> { @public bool from_buffer; }
@end
@implementation WriteKernel
@end

@protocol MTLBlitCommandEncoder <NSObject>
- (void)copyFromBuffer:(id<MTLBuffer>)b sourceOffset:(NSUInteger)at sourceBytesPerRow:(NSUInteger)pitch
      sourceBytesPerImage:(NSUInteger)image sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)t
      destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)origin;
- (void)endEncoding;
@end
@protocol MTLComputeCommandEncoder <NSObject>
- (void)setComputePipelineState:(id<MTLComputePipelineState>)k;
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i;
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)at atIndex:(NSUInteger)i;
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i;
- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)size;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer <NSObject>
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (id<MTLComputeCommandEncoder>)computeCommandEncoder;
@end

static unsigned bpp, open_encoders;

/* Runs what it is told at once. A 16-bit pixel stays as it is: which one is
 * read, not what the kernel makes of it. */
@interface WriteCommands : NSObject <MTLCommandBuffer, MTLBlitCommandEncoder, MTLComputeCommandEncoder>
{ WriteKernel *kernel; id<MTLTexture> textures[2]; id<MTLBuffer> buffer; NSUInteger offset; uint32_t source[4]; }
@end
@implementation WriteCommands
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { open_encoders++; return self; }
- (id<MTLComputeCommandEncoder>)computeCommandEncoder { open_encoders++; return self; }
- (void)endEncoding { open_encoders--; }
- (void)copyFromBuffer:(id<MTLBuffer>)b sourceOffset:(NSUInteger)at sourceBytesPerRow:(NSUInteger)pitch
      sourceBytesPerImage:(NSUInteger)image sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)t
      destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)origin
{
   NSUInteger x, y;
   CHECK(!image && !slice && !level && !origin.x && !origin.y && at % bpp == 0, "a copy's arguments");
   for (y = 0; y < size.height; y++)
      for (x = 0; x < size.width; x++)
      {
         uint32_t pixel = 0;
         memcpy(&pixel, [b contents] + at + y * pitch + x * bpp, bpp);
         [t pixels][y * WIDTH + x] = pixel;
      }
}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)k { kernel = (WriteKernel *)k; }
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i { textures[i] = t; }
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)at atIndex:(NSUInteger)i
{ CHECK(!i && at % 4 == 0, "a buffer is bound at a multiple of four"); buffer = b; offset = at; }
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i
{ CHECK(i == 1 && n == sizeof(source), "the kernel's constants"); memcpy(source, p, n); }
- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)size
{
   NSUInteger x, y;
   CHECK(groups.width * size.width >= WIDTH && (groups.width - 1) * size.width < WIDTH
         && groups.height * size.height >= HEIGHT && (groups.height - 1) * size.height < HEIGHT, "groups cover the frame");
   for (y = 0; y < groups.height * size.height; y++)
      for (x = 0; x < groups.width * size.width; x++)
      {
         if (kernel->from_buffer)
         {
            uint16_t pixel;
            if (x >= source[2] || y >= source[3])
               continue;
            memcpy(&pixel, [buffer contents] + offset + 2 * (source[0] + y * source[1] + x), 2);
            [textures[0] pixels][y * WIDTH + x] = pixel;
         }
         else if (x < WIDTH && y < HEIGHT)
            [textures[1] pixels][y * WIDTH + x] = [textures[0] pixels][y * WIDTH + x];
      }
}
@end

typedef struct { void *data; NSUInteger offset; __unsafe_unretained id<MTLBuffer> buffer; } BufferRange;

typedef struct
{
   __unsafe_unretained id<MTLDevice> device;
   __unsafe_unretained id<MTLDevice> library;
   __unsafe_unretained RArchMetalConversion *conversion[RPixelFormatCount];
   __unsafe_unretained id<MTLTexture> filter_src;
   WriteCommands *commands;
   WriteBuffer *ring;
   bool full;
} metal_context_t;
static id<MTLCommandBuffer> metal_context_blit_command_buffer(metal_context_t *context) { return context->commands; }
static bool metal_context_alloc_range(metal_context_t *context, BufferRange *range, NSUInteger length)
{
   WriteBuffer *ring = context->ring;
   if (context->full || length + 256 > sizeof(ring->bytes))
      return false;
   range->buffer = ring; range->offset = 256; range->data = ring->bytes + 256;
   return true;
}
/* SHIPPING_WRITE */

static bool shows(WriteTexture *t, const uint8_t *from, NSUInteger pitch)
{
   NSUInteger x, y;
   for (y = 0; y < HEIGHT; y++)
      for (x = 0; x < WIDTH; x++)
      {
         uint32_t want = 0;
         memcpy(&want, from + y * pitch + x * bpp, bpp);
         if (t->pixels[y][x] != want)
            return false;
      }
   return true;
}

static void check_expansion(void)
{
   unsigned i;
   for (i = 0; i <= 65535; i++)
   {
      uint16_t p = (uint16_t)i;
      uint32_t v;
      unsigned r = (unsigned)((p >> 11) * 255.0 / 31 + 0.5);
      unsigned g = (unsigned)(((p >> 5) & 63) * 255.0 / 63 + 0.5);
      unsigned b = (unsigned)((p & 31) * 255.0 / 31 + 0.5);
      metal_expand_16(&v, (const uint8_t*)&p, 2, 1, 1, RPixelFormatB5G6R5Unorm);
      CHECK(v == (0xff000000u | r << 16 | g << 8 | b), "RGB565 normalized");
      metal_expand_16(&v, (const uint8_t*)&p, 2, 1, 1, RPixelFormatBGRA4Unorm);
      CHECK((v >> 24) == (p & 15) * 17u && ((v >> 16) & 255) == ((p >> 4) & 15) * 17u
            && ((v >> 8) & 255) == ((p >> 8) & 15) * 17u && (v & 255) == (p >> 12) * 17u,
            "BGRA4444 normalized");
   }
}

int main(void)
{
   @autoreleasepool
   {
      static const RPixelFormat formats[] = { RPixelFormatBGRA8Unorm, RPixelFormatB5G6R5Unorm, RPixelFormatBGRA4Unorm };
      metal_context_t *context = (metal_context_t *)calloc(1, sizeof(*context));
      WriteTexture *dst = [WriteTexture new];
      WriteBuffer *mem  = [WriteBuffer new];
      WriteKernel *from_buffer = [WriteKernel new], *from_texture = [WriteKernel new];
      unsigned i, k, extra, dims = VIDEO_SCALE_PACK(WIDTH, HEIGHT);

      from_buffer->from_buffer = true;
      context->device  = [WriteDevice new];
      context->commands = [WriteCommands new];
      context->ring     = [WriteBuffer new];
      for (i = 0; i < sizeof(mem->bytes); i++)
         mem->bytes[i] = (uint8_t)(i * 31 + (i >> 8) * 7);

      check_expansion();
      context->library = context->device;
      bpp = 4;
      CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes, WIDTH * 4,
            RPixelFormatBGRA8Unorm) && !requests, "direct frames need no kernel");
      mem->bytes[2] = 0;
      mem->bytes[3] = 0xf8;
      CHECK(metal_context_write_buffer(context, dst, dims, mem, 2, WIDTH * 2 + 2,
            RPixelFormatB5G6R5Unorm) && dst->pixels[0][0] == 0xffff0000u, "first borrowed frame");
      CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes + 2, WIDTH * 2 + 2,
            RPixelFormatB5G6R5Unorm) && dst->pixels[0][0] == 0xffff0000u && requests == 1,
            "host frame during compilation");
      complete(from_buffer);
      bpp = 2;
      CHECK(metal_context_write_buffer(context, dst, dims, mem, 2, WIDTH * 2 + 2,
            RPixelFormatB5G6R5Unorm) && shows(dst, mem->bytes + 2, WIDTH * 2 + 2), "buffer kernel ready");
      bpp = 4;
      CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes + 2, WIDTH * 2,
            RPixelFormatBGRA4Unorm) && dst->pixels[0][0] == 0x000088ffu, "first menu frame");
      complete(nil);
      CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes + 2, WIDTH * 2,
            RPixelFormatBGRA4Unorm) && requests == 3, "try older library kernel");
      complete(nil);
      CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes + 2, WIDTH * 2,
            RPixelFormatBGRA4Unorm) && requests == 3 && dst->pixels[0][0] == 0x000088ffu,
            "no repeated compilation after failure");
      for (k = 0; k < 2; k++)
      {
         for (i = 0; i < 3; i++)
         {
            RPixelFormat format = formats[i];
            if (i)
            {
               RArchMetalConversion *result = context->conversion[format];
               result->from_buffer = !k;
               RARCH_ASSIGN(result->state, k ? from_texture : from_buffer);
            }
            bpp = RPixelFormatToBPP(format);
            for (extra = 0; extra < 4; extra++)
            {
               NSUInteger pitch = (WIDTH + extra * 3) * bpp;
               NSUInteger at    = 1000 * bpp + extra * bpp;
               memset(dst->pixels, 0, sizeof(dst->pixels));
               CHECK(metal_context_write_buffer(context, dst, dims, mem, at, pitch, format)
                     && shows(dst, mem->bytes + at, pitch), "frame memory is read where it lies");
               memset(dst->pixels, 0, sizeof(dst->pixels));
               CHECK(metal_context_write_pixels(context, dst, dims, mem->bytes + at, pitch, format)
                     && shows(dst, mem->bytes + at, pitch), "a frame of the core's own");
            }
         }
      }
      bpp = 2;
      for (i = 0; i < RPixelFormatCount; i++)
         RARCH_STRUCT_ASSIGN(context->conversion[i], nil);
      CHECK(!metal_context_write_buffer(context, nil, dims, mem, 0, WIDTH * 2, RPixelFormatBGRA8Unorm), "no texture");
      CHECK(!metal_context_write_buffer(context, dst, VIDEO_SCALE_PACK(WIDTH + 1, HEIGHT), mem, 0, WIDTH * 8,
            RPixelFormatBGRA8Unorm), "a frame larger than its texture");
      context->full = true;
      CHECK(!metal_context_write_pixels(context, dst, dims, mem->bytes, WIDTH * 4, RPixelFormatBGRA8Unorm), "no memory");
      CHECK(!open_encoders, "every encoder is ended");
      free(context);
   }
   if (!failures)
      printf("Metal frame writes: every format, pitch and offset, by either kernel\n");
   return failures ? 1 : 0;
}
