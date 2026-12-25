/* On a Mac: every pass passes.c wrote, made by Metal from rslc's binary
 * and from its source, drawn with both, and the two pictures compared.
 *
 *   draw <dir>
 *
 * It fails when Metal turns a binary down whose source it takes. A binary
 * that ran into the GPU's time limit is not one of those where its source
 * took long as well: a virtual GPU gets through some passes on one run
 * and not on the next. Pictures
 * that differ are listed: two compilers round apart, and a pass that cuts
 * a value in two shows it, so what is listed is for reading. Those that
 * were read are in known[], and only another is a warning.
 *
 * Once a draw goes wrong on the GPU, Metal ignores all that the process
 * draws after it. So the passes are drawn by a process of their own, one
 * at a time, and what it leaves is for the next one. */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <math.h>
#include <spawn.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define SIDE   64
#define PIXELS (SIDE * SIDE)

typedef struct { float position[4], uv[2], pad[2]; } corner_t;

extern char **environ;

enum verdict
{
   PENDING = 0,
   SAME,       /* within rounding, on all but a hundredth of the pixels */
   APART,
   BLANK,      /* one value all over: nothing is seen of the shader */
   REFUSED,    /* the binary is, the source is not */
   NO_SOURCE,  /* Metal does not take the source either */
   TOO_SLOW,   /* the binary met the GPU's time limit, the source all but */
   VERDICTS
};

/* What a source has to take for the binary's timeout to be the pass's.
 * All but a few take thousandths of it. */
#define SLOW_SECONDS 0.5

typedef struct
{
   enum verdict verdict;
   unsigned     drawing; /* 1 its source, 2 its binary: seen if that is the end */
   unsigned     off;
   float        worst;
   double       ms[2];  /* bytes to pipeline, as source and as binary */
   double       gpu;    /* seconds the source's picture took */
   char         why[400];
} result_t;

/* Passes whose two pictures differ through no fault of the binary */
static const char *const known[] = {
   /* never write their alpha, or add to variables they never set */
   "fizzer-power-coils.slang",
   "mattz-gabor-to-the-power-of-2.slang",
   "sdf-platform.slang",
   /* comparisons of distances that are all but equal, as bits */
   "xbr-lv3-pass0.slang",
   /* a hash of a sine's last digits, or a ray's last step at an edge */
   "vt220.slang",
   "bergi-cave-quest.slang",
   "leon-spell-demons-souls.slang",
   "reinder-alotofspheres.slang",
   "shane-quasi-infinite-zoom-voronoi.slang"
};

static BOOL is_known(const char *name)
{
   unsigned i;
   for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
      if (!strcmp(name, known[i]))
         return YES;
   return NO;
}

static id<MTLDevice>       device;
static id<MTLCommandQueue> queue;
static id<MTLTexture>      picture;
static id<MTLSamplerState> sampler;
static NSString           *dir;
static dispatch_queue_t    turns; /* one draw at a time */
static BOOL                dead;  /* a draw went wrong: on @turns */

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

/* 0, 1 when this draw went wrong, 2 when one before it did */
static int draw(id<MTLRenderPipelineState> state, NSData *use, id<MTLBuffer> out, result_t *r)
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
   if (!cb.error)
   {
      if (r->drawing == 1)
         r->gpu = cb.GPUEndTime - cb.GPUStartTime;
      return 0;
   }
   if (cb.error.code == MTLCommandBufferErrorAccessRevoked)
      return 2;
   snprintf(r->why, sizeof(r->why), "draw: %s; the source took %.3f s",
         cb.error.localizedDescription.UTF8String, r->gpu);
   return cb.error.code == MTLCommandBufferErrorTimeout ? 3 : 1;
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
   __block BOOL gone = NO;
   dispatch_sync(turns, ^{ gone = dead; });
   if (gone)
      return;
   if (use.length < 24 || !(state[0] = make(n, NO, r)))
   {
      r->verdict = NO_SOURCE;
      return;
   }
   if (!(state[1] = make(n, YES, r)))
   {
      r->verdict = REFUSED;
      return;
   }
   for (k = 0; k < 2; k++)
   {
      id<MTLRenderPipelineState> with = state[k];
      id<MTLBuffer> to = [device newBufferWithLength:PIXELS * 16 options:MTLResourceStorageModeShared];
      __block int bad  = 2;
      out[k]           = to;
      dispatch_sync(turns, ^
      {
         if (dead)
            return;
         r->drawing = k + 1;
         bad        = draw(with, use, to, r);
         r->drawing = 0;
         dead       = bad != 0;
      });
      if (bad == 3 && k && r->gpu >= SLOW_SECONDS)
         r->verdict = TOO_SLOW;
      else if (bad == 1 || bad == 3)
         r->verdict = k ? REFUSED : NO_SOURCE;
      if (bad)
         return;
   }
   compare((const float*)out[0].contents, (const float*)out[1].contents, r);
}

/* Draws what is left; 3 when it was cut short */
static int draw_passes(unsigned total, result_t *results)
{
   static uint8_t pixels[PIXELS * 4];
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
      MTLPixelFormatRGBA8Unorm width:SIDE height:SIDE mipmapped:NO];
   MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
   unsigned i;
   /* a ramp each way under squares of eight and a few lone pixels */
   for (i = 0; i < PIXELS; i++)
   {
      unsigned x = i % SIDE, y = i / SIDE;
      pixels[4 * i]     = (uint8_t)(x * 4);
      pixels[4 * i + 1] = (uint8_t)(y * 4);
      pixels[4 * i + 2] = (uint8_t)(((x / 8 + y / 8) & 1) * 200 + (i % 37 ? 20 : 55));
      pixels[4 * i + 3] = 255;
   }
   turns   = dispatch_queue_create("turns", DISPATCH_QUEUE_SERIAL);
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
         if (results[n].verdict == PENDING)
            one((unsigned)n, &results[n]);
      }
   });
   return dead ? 3 : 0;
}

static unsigned pending(const result_t *results, unsigned total)
{
   unsigned i, n = 0;
   for (i = 0; i < total; i++)
      n += results[i].verdict == PENDING;
   return n;
}

/* One process after another, for as long as each gets something done */
static void draw_all(const char *self, unsigned total, result_t *results)
{
   unsigned i, left = pending(results, total);
   while (left)
   {
      char *args[] = { (char*)self, (char*)dir.UTF8String, "-", NULL };
      pid_t pid;
      int status     = 0;
      unsigned after;
      fflush(stdout);
      if (posix_spawn(&pid, self, NULL, NULL, args, environ) || waitpid(pid, &status, 0) != pid)
      {
         printf("FAIL cannot start %s\n", self);
         return;
      }
      for (i = 0; i < total; i++)
         if (results[i].verdict == PENDING && results[i].drawing)
         {
            results[i].verdict = results[i].drawing == 2 ? REFUSED : NO_SOURCE;
            results[i].drawing = 0;
            snprintf(results[i].why, sizeof(results[i].why), "draw: the process ended, status 0x%x", status);
         }
      after = pending(results, total);
      if (after == left)
      {
         printf("FAIL %u passes are left, and status 0x%x\n", left, status);
         return;
      }
      left = after;
   }
}

int main(int argc, char **argv)
{
   @autoreleasepool
   {
      static const char *const word[] = { "PENDING", "same", "APART", "blank", "REFUSED", "no source", "too slow" };
      NSString *text;
      NSArray<NSString*> *lines;
      result_t *results = MAP_FAILED;
      unsigned count[VERDICTS] = { 0 };
      double ms[2]      = { 0, 0 };
      unsigned i, total, timed = 0;
      BOOL worker       = argc > 2;
      int fd;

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
      /* the processes' answers, in a file that they share */
      fd = open([dir stringByAppendingPathComponent:@"results"].UTF8String,
            O_RDWR | O_CREAT | (worker ? 0 : O_TRUNC), 0644);
      if (total && fd >= 0 && !ftruncate(fd, (off_t)total * sizeof(*results)))
         results = mmap(NULL, total * sizeof(*results), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (results == MAP_FAILED)
      {
         printf("FAIL no passes in %s\n", dir.UTF8String);
         return 1;
      }
      if (worker)
         return draw_passes(total, results);
      draw_all(argv[0], total, results);
      for (i = 0; i < total; i++)
      {
         const result_t *r = &results[i];
         count[r->verdict]++;
         if (r->verdict >= SAME && r->verdict <= BLANK)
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
            "%u are of one colour, %u binaries refused, %u sources refused, %u too slow. From bytes to pipeline: "
            "%.1f ms a pass as source, %.1f as a binary, on %s\n", total, count[SAME], count[APART],
            count[BLANK], count[REFUSED], count[NO_SOURCE], count[TOO_SLOW], timed ? ms[0] / timed : 0.0,
            timed ? ms[1] / timed : 0.0, device.name.UTF8String);
      if (count[REFUSED])
      {
         unsigned shown = 0;
         printf("::error title=Binaries that Metal refuses::");
         for (i = 0; i < total && shown < 20; i++)
            if (results[i].verdict == REFUSED)
               printf("%s%s (%u): %.120s", shown++ ? "%0A" : "", lines[i].lastPathComponent.UTF8String, i,
                     results[i].why);
         printf("\n");
      }
      /* a source that no GPU gets through says nothing of the binary, but
       * is not to pass unseen */
      for (i = 0, timed = 0; i < total; i++)
         timed += results[i].verdict == NO_SOURCE;
      if (timed)
      {
         unsigned shown = 0;
         printf("::notice title=Sources that Metal refuses::");
         for (i = 0; i < total && shown < 20; i++)
            if (results[i].verdict == NO_SOURCE)
               printf("%s%s (%u): %.120s", shown++ ? "%0A" : "", lines[i].lastPathComponent.UTF8String, i,
                     results[i].why);
         printf("\n");
      }
      {
         /* one annotation: a run shows ten */
         unsigned shown = 0;
         for (i = 0; i < total && shown < 40; i++)
         {
            const char *name = lines[i].lastPathComponent.UTF8String;
            if (results[i].verdict != APART || is_known(name))
               continue;
            printf("%s%s (%u, %.3g)", shown++ ? "%0A" : "::warning title=Pictures that differ::",
                  name, results[i].off, results[i].worst);
         }
         if (shown)
            printf("\n");
      }
      for (i = 0; i < VERDICTS; i++)
         printf("%s %u  ", word[i], count[i]);
      printf("\n");
      return count[REFUSED] || count[PENDING];
   }
}
