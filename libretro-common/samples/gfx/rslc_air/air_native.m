/* On a Mac: every stage rslc_air_test wrote, loaded by Metal from its
 * .metallib and from its source, set up the way the filter chain does,
 * drawn with both, and the two pictures compared.
 *
 *   air_native <dir>
 *
 * This is what says whether Apple's own code takes what rslc writes;
 * everything the test does elsewhere is a stand-in for it. */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include <math.h>
#include <simd/simd.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define SIDE 64

static const char *const fragments[] = { "stock_fs", "colour_fs", "flow_fs", "texel_fs", "edge_fs" };

typedef struct { simd_float4 position; simd_float2 uv; } corner_t;

static id<MTLLibrary> load(id<MTLDevice> device, NSString *dir, const char *name, BOOL air)
{
   NSError *err     = nil;
   NSString *path   = [dir stringByAppendingPathComponent:[NSString stringWithFormat:@"%s.%s", name,
      air ? "metallib" : "metal"]];
   id<MTLLibrary> lib = nil;
   if (air)
   {
      /* handed over as the driver would, without a copy; Metal may keep it */
      NSData *data = [NSData dataWithContentsOfFile:path];
      if (data)
      {
         dispatch_data_t d = dispatch_data_create(data.bytes, data.length, nil, ^{ (void)data; });
         lib = [device newLibraryWithData:d error:&err];
      }
   }
   else
   {
      NSString *src = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&err];
      if (src)
         lib = [device newLibraryWithSource:src options:nil error:&err];
   }
   if (!lib)
      printf("FAIL %s: %s\n", path.UTF8String, err ? err.localizedDescription.UTF8String : "no data");
   return lib;
}

static id<MTLRenderPipelineState> pipeline(id<MTLDevice> device, id<MTLLibrary> vs, id<MTLLibrary> fs,
      const char *what)
{
   NSError *err = nil;
   MTLRenderPipelineDescriptor *psd = [MTLRenderPipelineDescriptor new];
   MTLVertexDescriptor *vd = [MTLVertexDescriptor new];
   id<MTLRenderPipelineState> state;
   vd.attributes[0].format      = MTLVertexFormatFloat4;
   vd.attributes[0].offset      = offsetof(corner_t, position);
   vd.attributes[0].bufferIndex = 4;
   vd.attributes[1].format      = MTLVertexFormatFloat2;
   vd.attributes[1].offset      = offsetof(corner_t, uv);
   vd.attributes[1].bufferIndex = 4;
   vd.layouts[4].stride         = sizeof(corner_t);
   psd.vertexDescriptor         = vd;
   psd.vertexFunction           = [vs newFunctionWithName:@"main0"];
   psd.fragmentFunction         = [fs newFunctionWithName:@"main0"];
   psd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
   if (!psd.vertexFunction || !psd.fragmentFunction)
   {
      printf("FAIL %s: no main0\n", what);
      return nil;
   }
   state = [device newRenderPipelineStateWithDescriptor:psd error:&err];
   if (!state)
      printf("FAIL %s: %s\n", what, err.localizedDescription.UTF8String);
   return state;
}

static void draw(id<MTLCommandQueue> queue, id<MTLRenderPipelineState> state, id<MTLTexture> source,
      id<MTLSamplerState> sampler, id<MTLBuffer> out)
{
   /* std140: MVP, SourceSize, tint[3], gain, steps, count, turn; then the
    * push block: OutputSize, bend, cut, frame */
   static const corner_t quad[4] = {
      { { -1, -1, 0, 1 }, { 0, 1 } }, { { 1, -1, 0, 1 }, { 1, 1 } },
      { { -1,  1, 0, 1 }, { 0, 0 } }, { {  1, 1, 0, 1 }, { 1, 0 } } };
   struct { simd_float4x4 mvp; simd_float4 size, tint[3]; float gain; int steps; uint32_t count, pad;
      simd_float4 turn[3]; } ubo;
   struct { simd_float4 size; float bend, cut; uint32_t frame, pad; } push;
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
      MTLPixelFormatRGBA32Float width:SIDE height:SIDE mipmapped:NO];
   MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   id<MTLRenderCommandEncoder> rce;
   id<MTLBlitCommandEncoder> bce;
   id<MTLTexture> target;

   memset(&ubo, 0, sizeof(ubo));
   memset(&push, 0, sizeof(push));
   ubo.mvp     = matrix_identity_float4x4;
   ubo.size    = simd_make_float4(SIDE, SIDE, 1.0f / SIDE, 1.0f / SIDE);
   ubo.tint[0] = simd_make_float4(1, 1, 1, 1);
   ubo.tint[1] = simd_make_float4(0.9f, 0.8f, 1.0f, 1);
   ubo.gain    = 0.4f;
   ubo.steps   = 1;
   ubo.count   = 5;
   ubo.turn[0] = simd_make_float4(0.8f, 0.1f, 0.1f, 0);
   ubo.turn[1] = simd_make_float4(0.2f, 0.7f, 0.1f, 0);
   ubo.turn[2] = simd_make_float4(0.0f, 0.2f, 0.9f, 0);
   push.size   = ubo.size;
   push.bend   = 0.12f;
   push.cut    = 0.45f;
   push.frame  = 1;

   td.usage       = MTLTextureUsageRenderTarget;
   td.storageMode = MTLStorageModePrivate;
   target         = [queue.device newTextureWithDescriptor:td];
   rpd.colorAttachments[0].texture     = target;
   rpd.colorAttachments[0].loadAction  = MTLLoadActionClear;
   rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
   rce = [cb renderCommandEncoderWithDescriptor:rpd];
   [rce setRenderPipelineState:state];
   [rce setVertexBytes:quad length:sizeof(quad) atIndex:4];
   [rce setVertexBytes:&ubo length:sizeof(ubo) atIndex:0];
   [rce setVertexBytes:&push length:sizeof(push) atIndex:1];
   [rce setFragmentBytes:&ubo length:sizeof(ubo) atIndex:0];
   [rce setFragmentBytes:&push length:sizeof(push) atIndex:1];
   [rce setFragmentTexture:source atIndex:2];
   [rce setFragmentSamplerState:sampler atIndex:2];
   [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   [rce endEncoding];
   bce = [cb blitCommandEncoder];
   [bce copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(SIDE, SIDE, 1) toBuffer:out destinationOffset:0
 destinationBytesPerRow:SIDE * 16 destinationBytesPerImage:SIDE * SIDE * 16];
   [bce endEncoding];
   [cb commit];
   [cb waitUntilCompleted];
   if (cb.error)
      printf("FAIL draw: %s\n", cb.error.localizedDescription.UTF8String);
}

/* The time from a pass's bytes to its pipeline, over 16 passes no Metal
 * has seen, taken in turn as source and as rslc's library */
static int time_passes(id<MTLDevice> device, NSString *dir, id<MTLLibrary> __strong *vs, unsigned steps)
{
   double ms[2][2] = { { 0, 0 }, { 0, 0 } };
   unsigned i, k;
   for (i = 0; i < 16; i++)
      for (k = 0; k < 2; k++)
      {
         unsigned air  = (i + k) & 1;
         NSString *name = [NSString stringWithFormat:@"time_%u_%u", steps, i];
         CFAbsoluteTime t0 = CFAbsoluteTimeGetCurrent(), t1;
         id<MTLLibrary> fs = load(device, dir, name.UTF8String, air != 0);
         t1 = CFAbsoluteTimeGetCurrent();
         if (!fs || !pipeline(device, vs[air], fs, name.UTF8String))
            return 1;
         ms[air][0] += (t1 - t0) * 1000.0 / 16;
         ms[air][1] += (CFAbsoluteTimeGetCurrent() - t1) * 1000.0 / 16;
      }
   /* on the run's page, where it is read without signing in */
   printf("::notice title=A pass of %u texture reads::source %.2f ms (library %.2f, pipeline %.2f), "
         "rslc's library %.2f ms (library %.2f, pipeline %.2f), on %s\n", steps,
         ms[0][0] + ms[0][1], ms[0][0], ms[0][1], ms[1][0] + ms[1][1], ms[1][0], ms[1][1],
         device.name.UTF8String);
   return 0;
}

int main(int argc, char **argv)
{
   @autoreleasepool
   {
      id<MTLDevice> device = MTLCreateSystemDefaultDevice();
      id<MTLCommandQueue> queue = [device newCommandQueue];
      NSString *dir = [NSString stringWithUTF8String:argc > 1 ? argv[1] : "."];
      MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
         MTLPixelFormatRGBA8Unorm width:SIDE height:SIDE mipmapped:NO];
      MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
      static uint8_t pixels[SIDE * SIDE * 4];
      id<MTLTexture> source;
      id<MTLSamplerState> sampler;
      id<MTLLibrary> vs[2];
      unsigned i, k, bad = 0;

      if (!device)
      {
         printf("no Metal device: nothing was checked\n");
         return 77;
      }
      printf("%s\n", device.name.UTF8String);
      for (i = 0; i < SIDE * SIDE; i++)
      {
         unsigned x = i % SIDE, y = i / SIDE;
         pixels[4 * i]     = (uint8_t)(x * 4);
         pixels[4 * i + 1] = (uint8_t)(y * 4);
         pixels[4 * i + 2] = (uint8_t)(((x / 8 + y / 8) & 1) * 200 + 20);
         pixels[4 * i + 3] = 255;
      }
      source = [device newTextureWithDescriptor:td];
      [source replaceRegion:MTLRegionMake2D(0, 0, SIDE, SIDE) mipmapLevel:0 withBytes:pixels
                bytesPerRow:SIDE * 4];
      sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
      sampler      = [device newSamplerStateWithDescriptor:sd];
      vs[0] = load(device, dir, "stock_vs", NO);
      vs[1] = load(device, dir, "stock_vs", YES);
      if (!vs[0] || !vs[1])
         return 1;
      if (argc > 2 && !strcmp(argv[2], "time"))
         return time_passes(device, dir, vs, 2) || time_passes(device, dir, vs, 50);

      for (i = 0; i < sizeof(fragments) / sizeof(fragments[0]); i++)
      {
         id<MTLBuffer> out[2];
         unsigned off = 0;
         float worst  = 0;
         BOOL ok      = YES;
         for (k = 0; k < 2; k++)
         {
            id<MTLLibrary> fs = load(device, dir, fragments[i], k == 1);
            id<MTLRenderPipelineState> state = fs ? pipeline(device, vs[k], fs, fragments[i]) : nil;
            out[k] = [device newBufferWithLength:SIDE * SIDE * 16 options:MTLResourceStorageModeShared];
            if (state)
               draw(queue, state, source, sampler, out[k]);
            else
               ok = NO;
         }
         if (ok)
         {
            const float *a = (const float*)out[0].contents, *b = (const float*)out[1].contents;
            BOOL drawn = NO;
            for (k = 0; k < SIDE * SIDE; k++)
            {
               float d = 0;
               unsigned c;
               for (c = 0; c < 4; c++)
               {
                  float e = fabsf(a[4 * k + c] - b[4 * k + c]);
                  d       = e > d || e != e ? (e == e ? e : 9.0f) : d;
                  drawn  |= a[4 * k + c] != 0;
               }
               off  += d > 0.002f;
               worst = d > worst ? d : worst;
            }
            /* two compilers may round apart where a value is cut in two */
            ok = drawn && off * 200 <= SIDE * SIDE;
         }
         printf("%s %s: %u of %u pixels apart, at most %g\n", ok ? "ok  " : "FAIL", fragments[i], off,
               SIDE * SIDE, worst);
         bad += !ok;
      }
      return bad != 0;
   }
}
