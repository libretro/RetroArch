/* On a Mac: every pass passes.c wrote, made by Metal from rslc's binary
 * and from its source, drawn with both, and the two pictures compared.
 *
 *   draw <dir>
 *
 * It fails when Metal turns a binary down whose source it takes. Pictures
 * that differ are listed: two compilers round apart, and a pass that cuts
 * a value in two shows it, so what is listed is for reading. */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define SIDE   64
#define PIXELS (SIDE * SIDE)

typedef struct { float position[4], uv[2], pad[2]; } corner_t;

enum verdict
{
   SAME = 0,   /* within rounding, on all but a hundredth of the pixels */
   APART,
   BLANK,      /* one value all over: nothing is seen of the shader */
   REFUSED,    /* the binary is, the source is not */
   NO_SOURCE   /* Metal does not take the source either */
};

typedef struct
{
   enum verdict verdict;
   unsigned     off;
   float        worst;
   double       ms[2];  /* bytes to pipeline, as source and as binary */
   char         why[400];
} result_t;

static id<MTLDevice>       device;
static id<MTLCommandQueue> queue;
static id<MTLTexture>      picture;
static id<MTLSamplerState> sampler;
static NSString           *dir;

static id<MTLFunction> load(unsigned n, const char *stage, BOOL air, result_t *r)
{
   NSError *err       = nil;
   NSString *path     = [NSString stringWithFormat:@"%@/%u.%s.%s", dir, n, stage, air ? "metallib" : "metal"];
   id<MTLLibrary> lib = nil;
   id<MTLFunction> fn = nil;
   if (air)
   {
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
   if (lib)
      fn = [lib newFunctionWithName:@"main0"];
   if (!fn)
      snprintf(r->why, sizeof(r->why), "%s: %s", stage, err ? err.localizedDescription.UTF8String : "no main0");
   return fn;
}

static id<MTLRenderPipelineState> make(unsigned n, BOOL air, result_t *r)
{
   NSError *err = nil;
   MTLRenderPipelineDescriptor *psd = [MTLRenderPipelineDescriptor new];
   MTLVertexDescriptor *vd = [MTLVertexDescriptor new];
   id<MTLRenderPipelineState> state;
   CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
   vd.attributes[0].format      = MTLVertexFormatFloat4;
   vd.attributes[0].offset      = offsetof(corner_t, position);
   vd.attributes[0].bufferIndex = 4;
   vd.attributes[1].format      = MTLVertexFormatFloat2;
   vd.attributes[1].offset      = offsetof(corner_t, uv);
   vd.attributes[1].bufferIndex = 4;
   vd.layouts[4].stride         = sizeof(corner_t);
   psd.vertexDescriptor         = vd;
   psd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA32Float;
   if (     !(psd.vertexFunction   = load(n, "vs", air, r))
         || !(psd.fragmentFunction = load(n, "fs", air, r)))
      return nil;
   state = [device newRenderPipelineStateWithDescriptor:psd error:&err];
   if (!state)
      snprintf(r->why, sizeof(r->why), "pipeline: %s", err ? err.localizedDescription.UTF8String : "no reason given");
   r->ms[air != NO] = (CFAbsoluteTimeGetCurrent() - t) * 1000.0;
   return state;
}

static BOOL draw(id<MTLRenderPipelineState> state, NSData *use, id<MTLBuffer> out, result_t *r)
{
   static const corner_t quad[4] = {
      { { -1, -1, 0, 1 }, { 0, 1 }, { 0, 0 } }, { { 1, -1, 0, 1 }, { 1, 1 }, { 0, 0 } },
      { { -1,  1, 0, 1 }, { 0, 0 }, { 0, 0 } }, { {  1, 1, 0, 1 }, { 1, 0 }, { 0, 0 } } };
   const uint32_t *head = (const uint32_t*)use.bytes;
   const uint8_t *at    = (const uint8_t*)use.bytes + 6 * sizeof(*head);
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
      MTLPixelFormatRGBA32Float width:SIDE height:SIDE mipmapped:NO];
   MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   id<MTLRenderCommandEncoder> rce;
   id<MTLBlitCommandEncoder> bce;
   id<MTLTexture> target;
   unsigned i;

   td.usage       = MTLTextureUsageRenderTarget;
   td.storageMode = MTLStorageModePrivate;
   target         = [device newTextureWithDescriptor:td];
   rpd.colorAttachments[0].texture     = target;
   rpd.colorAttachments[0].loadAction  = MTLLoadActionClear;
   rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
   rce = [cb renderCommandEncoderWithDescriptor:rpd];
   [rce setRenderPipelineState:state];
   [rce setVertexBytes:quad length:sizeof(quad) atIndex:4];
   for (i = 0; i < 4; i++)
      if (head[i])
      {
         /* a block of more than 4 KB does not go in with the commands */
         id<MTLBuffer> block = [device newBufferWithBytes:at length:head[i] options:MTLResourceStorageModeShared];
         if (i < 2)
            [rce setVertexBuffer:block offset:0 atIndex:i];
         else
            [rce setFragmentBuffer:block offset:0 atIndex:i - 2];
         at += head[i];
      }
   for (i = 0; i < 32; i++)
   {
      /* there are sixteen samplers, and more textures */
      if (head[4] >> i & 1)
      {
         [rce setVertexTexture:picture atIndex:i];
         if (i < 16)
            [rce setVertexSamplerState:sampler atIndex:i];
      }
      if (head[5] >> i & 1)
      {
         [rce setFragmentTexture:picture atIndex:i];
         if (i < 16)
            [rce setFragmentSamplerState:sampler atIndex:i];
      }
   }
   [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   [rce endEncoding];
   bce = [cb blitCommandEncoder];
   [bce copyFromTexture:target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(SIDE, SIDE, 1) toBuffer:out destinationOffset:0
 destinationBytesPerRow:SIDE * 16 destinationBytesPerImage:PIXELS * 16];
   [bce endEncoding];
   [cb commit];
   [cb waitUntilCompleted];
   if (cb.error)
      snprintf(r->why, sizeof(r->why), "draw: %s", cb.error.localizedDescription.UTF8String);
   return cb.error == nil;
}

static void compare(const float *a, const float *b, result_t *r)
{
   bool varies = false;
   unsigned i, c;
   for (i = 0; i < PIXELS; i++)
   {
      float worst = 0;
      for (c = 0; c < 4; c++)
      {
         float p = a[4 * i + c], q = b[4 * i + c], d;
         varies |= memcmp(&p, &a[c], sizeof(p)) != 0;
         if (p == q || (p != p && q != q))
            continue;
         d = fabsf(p - q) / fmaxf(1.0f, fabsf(p));
         if (!(d <= 9.0f)) /* a NaN or an infinity in one of the two */
            d = 9.0f;
         worst = fmaxf(worst, d);
      }
      r->off  += worst > 1.0f / 255.0f;
      r->worst = fmaxf(r->worst, worst);
   }
   r->verdict = r->off * 100 > PIXELS ? APART : varies ? SAME : BLANK;
}

static void one(unsigned n, result_t *r)
{
   id<MTLRenderPipelineState> state[2];
   id<MTLBuffer> out[2];
   NSData *use = [NSData dataWithContentsOfFile:[NSString stringWithFormat:@"%@/%u.use", dir, n]];
   unsigned k;
   r->verdict = NO_SOURCE;
   if (use.length < 24 || !(state[0] = make(n, NO, r)))
      return;
   r->verdict = REFUSED;
   if (!(state[1] = make(n, YES, r)))
      return;
   for (k = 0; k < 2; k++)
   {
      out[k] = [device newBufferWithLength:PIXELS * 16 options:MTLResourceStorageModeShared];
      if (!draw(state[k], use, out[k], r))
      {
         r->verdict = k ? REFUSED : NO_SOURCE;
         return;
      }
   }
   compare((const float*)out[0].contents, (const float*)out[1].contents, r);
}

int main(int argc, char **argv)
{
   @autoreleasepool
   {
      static uint8_t pixels[PIXELS * 4];
      static const char *const word[] = { "same", "APART", "blank", "REFUSED", "no source" };
      NSString *text;
      NSArray<NSString*> *lines;
      MTLTextureDescriptor *td    = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
         MTLPixelFormatRGBA8Unorm width:SIDE height:SIDE mipmapped:NO];
      MTLSamplerDescriptor *sd    = [MTLSamplerDescriptor new];
      result_t *results;
      unsigned count[5] = { 0, 0, 0, 0, 0 };
      double ms[2]      = { 0, 0 };
      unsigned i, total, timed = 0;

      dir    = [NSString stringWithUTF8String:argc > 1 ? argv[1] : "."];
      text   = [NSString stringWithContentsOfFile:[dir stringByAppendingPathComponent:@"passes.txt"]
                                         encoding:NSUTF8StringEncoding error:nil];
      lines  = [text componentsSeparatedByString:@"\n"];
      total  = lines.count ? (unsigned)lines.count - 1 : 0;
      device = MTLCreateSystemDefaultDevice();
      if (!device)
      {
         printf("no Metal device: nothing was checked\n");
         return 77;
      }
      if (!total || !(results = calloc(total, sizeof(*results))))
      {
         printf("FAIL no passes in %s\n", dir.UTF8String);
         return 1;
      }
      /* a ramp each way under squares of eight and a few lone pixels */
      for (i = 0; i < PIXELS; i++)
      {
         unsigned x = i % SIDE, y = i / SIDE;
         pixels[4 * i]     = (uint8_t)(x * 4);
         pixels[4 * i + 1] = (uint8_t)(y * 4);
         pixels[4 * i + 2] = (uint8_t)(((x / 8 + y / 8) & 1) * 200 + (i % 37 ? 20 : 55));
         pixels[4 * i + 3] = 255;
      }
      queue   = [device newCommandQueue];
      picture = [device newTextureWithDescriptor:td];
      [picture replaceRegion:MTLRegionMake2D(0, 0, SIDE, SIDE) mipmapLevel:0 withBytes:pixels
                bytesPerRow:SIDE * 4];
      sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
      sampler      = [device newSamplerStateWithDescriptor:sd];

      dispatch_apply(total, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^(size_t n)
      {
         @autoreleasepool
         {
            one((unsigned)n, &results[n]);
         }
      });

      for (i = 0; i < total; i++)
      {
         const result_t *r = &results[i];
         count[r->verdict]++;
         if (r->verdict <= BLANK)
         {
            ms[0] += r->ms[0];
            ms[1] += r->ms[1];
            timed++;
         }
         if (r->verdict == APART)
            printf("%-9s %s: %u of %u pixels, at most %g\n", word[r->verdict], lines[i].UTF8String,
                  r->off, PIXELS, r->worst);
         else if (r->verdict >= REFUSED)
            printf("%-9s %s: %s\n", word[r->verdict], lines[i].UTF8String, r->why);
      }
      /* on the run's page, where it is read without signing in */
      printf("::notice title=%u passes as rslc's binary and as source::%u draw one picture, %u differ, "
            "%u are of one colour, %u binaries refused, %u sources refused. From bytes to pipeline: "
            "%.1f ms a pass as source, %.1f as a binary, on %s\n", total, count[SAME], count[APART],
            count[BLANK], count[REFUSED], count[NO_SOURCE], timed ? ms[0] / timed : 0.0,
            timed ? ms[1] / timed : 0.0, device.name.UTF8String);
      for (i = 0, timed = 0; i < total && timed < 40; i++)
         if (results[i].verdict == APART)
            timed++;
      if (timed)
      {
         /* one annotation: a run shows ten */
         unsigned shown = 0;
         printf("::warning title=Pictures that differ::");
         for (i = 0; i < total && shown < timed; i++)
            if (results[i].verdict == APART)
            {
               NSString *line = lines[i];
               printf("%s%s (%u, %.3g)", shown++ ? "%0A" : "", line.lastPathComponent.UTF8String,
                     results[i].off, results[i].worst);
            }
         printf("\n");
      }
      for (i = 0; i < 5; i++)
         printf("%s %u  ", word[i], count[i]);
      printf("\n");
      free(results);
      return count[REFUSED] != 0;
   }
}
