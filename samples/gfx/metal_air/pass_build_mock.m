/* The Metal driver's pass builder, as metal.m has it, on a Metal that
 * is not there: metal_air.py puts its code where marked. The device
 * reads what it is given - a .metallib by its bytes, MSL by its text -
 * and can turn down either library, its entry point or the pipeline. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#import <Foundation/Foundation.h>
#include <Block.h>

#include <boolean.h>
#include <gfx/shaders/rslc.h>
#include <defines/cocoa_defines.h>

#include "gfx/video_shader_parse.h"
#include "gfx/drivers_shader/slang_process.h"
#include "gfx/drivers_shader/slang_blob.h"

#define TARGET_OS_SIMULATOR 0
#define TARGET_OS_OSX 1
#define PLATFORM_METAL_RESOURCE_STORAGE_MODE 0

static unsigned warnings, errors;
#undef RARCH_WARN
#undef RARCH_ERR
#undef RARCH_LOG
#define RARCH_WARN(...) (warnings++, (void)0)
#define RARCH_ERR(...)  (errors++, (void)0)
#define RARCH_LOG(...)  ((void)0)

/* --- libdispatch's data ---------------------------------------------- */

static unsigned data_live, data_made;
typedef void (^mock_block)(void);
@interface MockData : NSObject
{ @public const void *bytes; size_t len; mock_block done; }
@end
@implementation MockData
- (void)dealloc { done(); Block_release(done); data_live--; [super dealloc]; }
@end
typedef MockData *dispatch_data_t;
#define DISPATCH_QUEUE_PRIORITY_DEFAULT 0
#define dispatch_get_global_queue(p, f) NULL
static dispatch_data_t dispatch_data_create(const void *b, size_t n, void *q, mock_block done)
{
   MockData *d = [MockData new];
   (void)q;
   d->bytes = b; d->len = n; d->done = Block_copy(done);
   data_live++; data_made++;
   return d;
}
#define dispatch_release(d) [(d) release]

/* --- Metal ------------------------------------------------------------ */

enum { MTLVertexFormatFloat4, MTLVertexFormatFloat2, MTLVertexStepFunctionPerVertex };
enum { MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha };
typedef unsigned MTLPixelFormat;
enum { MTLPixelFormatRGBA16Float = 90, MTLPixelFormatRGB10A2Unorm };
#define SelectOptimalPixelFormat(f) (f)
#define glslang_format_to_metal(f)  ((MTLPixelFormat)(f))

@interface MockItem : NSObject
{ unsigned long offset, stride; int format, stepFunction, bufferIndex; }
@property unsigned long offset; @property unsigned long stride;
@property int format; @property int stepFunction; @property int bufferIndex;
@end
@implementation MockItem
@synthesize offset, stride, format, stepFunction, bufferIndex;
@end
@interface MTLVertexDescriptor : NSObject
{ MockItem *item; }
- (MockItem *)at:(unsigned)i;
- (MTLVertexDescriptor *)attributes;
- (MTLVertexDescriptor *)layouts;
@end
@implementation MTLVertexDescriptor
- (id)init { if ((self = [super init])) item = [MockItem new]; return self; }
- (void)dealloc { [item release]; [super dealloc]; }
- (MockItem *)at:(unsigned)i { (void)i; return item; }
- (MTLVertexDescriptor *)attributes { return self; }
- (MTLVertexDescriptor *)layouts { return self; }
@end
@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
{ MTLPixelFormat pixelFormat; BOOL blendingEnabled; int sourceAlphaBlendFactor, sourceRGBBlendFactor,
   destinationAlphaBlendFactor, destinationRGBBlendFactor; }
@property MTLPixelFormat pixelFormat; @property BOOL blendingEnabled;
@property int sourceAlphaBlendFactor; @property int sourceRGBBlendFactor;
@property int destinationAlphaBlendFactor; @property int destinationRGBBlendFactor;
@end
@implementation MTLRenderPipelineColorAttachmentDescriptor
@synthesize pixelFormat, blendingEnabled, sourceAlphaBlendFactor, sourceRGBBlendFactor,
   destinationAlphaBlendFactor, destinationRGBBlendFactor;
@end

@protocol MTLFunction <NSObject> @end
@protocol MTLBuffer <NSObject> @end
@protocol MTLRenderPipelineState <NSObject> @end
@protocol MTLLibrary <NSObject>
- (id<MTLFunction>)newFunctionWithName:(NSString *)name;
@end

static struct
{
   /* which binary to turn down, from 1: its library, its entry point,
    * and whether the pipeline made of binaries */
   unsigned library, function, pipeline;
   unsigned binaries, sources, pipelines;
} dev;

@interface MockFunction : NSObject <MTLFunction> { @public bool binary; } @end
@implementation MockFunction @end
@interface MockLibrary : NSObject <MTLLibrary>
{ @public MockData *data; unsigned index; }
@end
@implementation MockLibrary
- (void)dealloc { [data release]; [super dealloc]; }
- (id<MTLFunction>)newFunctionWithName:(NSString *)name
{
   MockFunction *f;
   assert([name isEqualToString:@"main0"]);
   if (data && index == dev.function)
      return nil;
   f = [MockFunction new];
   f->binary = data != nil;
   return f;
}
@end
@interface MTLRenderPipelineDescriptor : NSObject
{ NSString *label; id<MTLFunction> vertexFunction, fragmentFunction; int sampleCount;
  MTLVertexDescriptor *vertexDescriptor; MTLRenderPipelineColorAttachmentDescriptor *ca; }
@property(copy) NSString *label; @property int sampleCount;
@property(retain) id<MTLFunction> vertexFunction; @property(retain) id<MTLFunction> fragmentFunction;
@property(retain) MTLVertexDescriptor *vertexDescriptor;
- (MTLRenderPipelineDescriptor *)colorAttachments;
- (MTLRenderPipelineColorAttachmentDescriptor *)at:(unsigned)i;
@end
@implementation MTLRenderPipelineDescriptor
@synthesize label, sampleCount, vertexFunction, fragmentFunction, vertexDescriptor;
- (id)init { if ((self = [super init])) ca = [MTLRenderPipelineColorAttachmentDescriptor new]; return self; }
- (void)dealloc
{ [label release]; [(id)vertexFunction release]; [(id)fragmentFunction release];
  [vertexDescriptor release]; [ca release]; [super dealloc]; }
- (MTLRenderPipelineDescriptor *)colorAttachments { return self; }
- (MTLRenderPipelineColorAttachmentDescriptor *)at:(unsigned)i { (void)i; return ca; }
@end
@interface MockState : NSObject <MTLRenderPipelineState> { @public bool binary; } @end
@implementation MockState @end
@interface MockBuffer : NSObject <MTLBuffer> @end
@implementation MockBuffer @end

@protocol MTLDevice <NSObject>
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)d error:(NSError **)e;
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)s options:(id)o error:(NSError **)e;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d
      error:(NSError **)e;
- (id<MTLBuffer>)newBufferWithLength:(unsigned long)n options:(int)o;
@end
@interface MockDevice : NSObject <MTLDevice> @end
@implementation MockDevice
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)d error:(NSError **)e
{
   MockLibrary *l;
   const uint32_t *w = d->bytes;
   assert(d->len > 88 && !memcmp(w, "MTLB", 4) && w[4] == d->len);
   if (++dev.binaries == dev.library)
   {
      *e = [NSError errorWithDomain:@"mock" code:1 userInfo:nil];
      return nil;
   }
   l = [MockLibrary new];
   l->data  = [d retain]; /* Metal keeps the bytes it was lent */
   l->index = dev.binaries;
   return l;
}
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)s options:(id)o error:(NSError **)e
{
   (void)o; (void)e;
   assert(s && [s rangeOfString:@"main0"].length);
   dev.sources++;
   return [MockLibrary new];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d
      error:(NSError **)e
{
   MockFunction *v = (MockFunction *)d.vertexFunction, *f = (MockFunction *)d.fragmentFunction;
   MockState *s;
   assert(v && f && v->binary == f->binary); /* one path for a pass */
   if (v->binary && dev.pipeline)
   {
      *e = [NSError errorWithDomain:@"mock" code:2 userInfo:nil];
      return nil;
   }
   dev.pipelines++;
   s = [MockState new];
   s->binary = v->binary;
   return s;
}
- (id<MTLBuffer>)newBufferWithLength:(unsigned long)n options:(int)o
{ (void)n; (void)o; return [MockBuffer new]; }
@end

/* --- the driver's types the builder uses ------------------------------ */

typedef struct { float m[16]; } matrix_float4x4;
typedef struct { float position[4]; float texCoord[2]; } VertexSlang;
typedef struct { id view; float size_data[4]; } texture_t;
typedef struct
{
   matrix_float4x4 mvp, mvp_last_pass;
   struct { texture_t texture[GFX_MAX_FRAME_HISTORY + 1]; float output_size[4]; } frame;
   struct
   {
      id<MTLBuffer> buffers[SLANG_CBUFFER_MAX];
      texture_t rt, feedback;
/* SHIPPING_FIELDS */
      pass_semantics_t semantics, viewer_semantics;
      float viewer_colour_rows[12];
      id<MTLRenderPipelineState> _state, _viewerState;
   } pass[GFX_MAX_SHADERS];
   texture_t luts[GFX_MAX_TEXTURES];
} engine_t;
typedef struct { id<MTLDevice> device; } metal_context_t;
typedef struct
{
   metal_context_t *context;
   engine_t engine;
   bool hdr_enabled, shader_emits_hdr10, shader_emits_hdr16;
} metal_main_view_t;

static unsigned msl_version = 20000;
static unsigned metal_msl_version(void) { return msl_version; }

/* SHIPPING_BUILD_PASS */

/* --- the checks ------------------------------------------------------- */

static struct video_shader shader;
static slang_lent_t lent;
static metal_main_view_t view;

static void preset(const char *a, const char *b)
{
   memset(&shader, 0, sizeof(shader));
   memset(&lent, 0, sizeof(lent));
   shader.passes = 2;
   strcpy(shader.pass[0].source.path, a);
   strcpy(shader.pass[1].source.path, b);
   memset(&dev, 0, sizeof(dev));
   metal_air_refused = false;
   warnings = errors = data_made = 0;
}

/* Which passes were made of binaries, a bit each, the HDR ones from 4 */
static unsigned build(bool lend)
{
   unsigned i, j, made = 0;
   if (lend)
      for (i = 0; i < shader.passes; i++)
         slang_preprocess_parse_parameters(shader.pass[i].source.path, &shader, i);
   for (i = 0; i < shader.passes; i++)
   {
      pass_semantics_t *sem = &view.engine.pass[i].semantics;
      BOOL ok = metal_main_view_build_pass(&view, i, &shader, lend ? &lent : NULL, &view.engine);
      assert(ok);
      assert(!sem->air[0] && !sem->air[1]);
      assert(sem->texture_count == 1 && sem->textures && sem->cbuffers[SLANG_CBUFFER_UBO].uniforms
            && sem->cbuffers[SLANG_CBUFFER_PC].binding == 1);
      assert(!shader.pass[i].source.string.vertex && !shader.pass[i].source.string.fragment
            && !lent.vertex[i] && !lent.fragment[i]);
      assert(view.engine.pass[i]._state && !view.engine.pass[i]._viewerState == !(view.hdr_enabled && !lend));
      if (((MockState *)view.engine.pass[i]._state)->binary)
         made |= 1u << i;
      if (view.engine.pass[i]._viewerState && ((MockState *)view.engine.pass[i]._viewerState)->binary)
         made |= 16u << i;
      RARCH_STRUCT_ASSIGN(view.engine.pass[i]._state, nil);
      RARCH_STRUCT_ASSIGN(view.engine.pass[i]._viewerState, nil);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         RARCH_STRUCT_ASSIGN(view.engine.pass[i].buffers[j], nil);
      metal_pass_semantics_clear(sem);
      metal_pass_semantics_clear(&view.engine.pass[i].viewer_semantics);
   }
   assert(shader.num_parameters == 1 && !errors);
   assert(!data_live); /* every binary's bytes were let go */
   return made;
}

int main(void)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   metal_context_t context;
   unsigned hdr, k;
   size_t live;
   unsigned reused;

   context.device = [MockDevice new];
   view.context   = &context;

   /* not asked for: the source, and nothing else is tried */
   unsetenv("RETROARCH_METAL_AIR");
   preset("plain.slang", "plain.slang");
   assert(build(false) == 0 && dev.sources == 4 && !data_made && !warnings);
   setenv("RETROARCH_METAL_AIR", "0", 1);
   preset("plain.slang", "plain.slang");
   assert(build(false) == 0 && dev.sources == 4 && !data_made && !warnings);

   setenv("RETROARCH_METAL_AIR", "1", 1);
   /* a Metal older than the binary's */
   msl_version = 10200;
   preset("plain.slang", "plain.slang");
   assert(build(false) == 0 && dev.sources == 4 && !data_made);
   msl_version = 20000;

   for (hdr = 0; hdr < 2; hdr++)
   {
      unsigned stages = hdr ? 8 : 4;
      unsigned all    = hdr ? 0x33 : 3;
      view.hdr_enabled = hdr != 0;

      preset("plain.slang", "plain.slang");
      assert(build(false) == all && !dev.sources && dev.binaries == stages && !warnings);
      preset("plain.slang", "plain.slang");
      assert(build(true) == 3 && !dev.sources && dev.binaries == 4 && !warnings);

      /* rslc has no binary for the first: that pass alone is source, and
       * the next preset still gets binaries */
      preset("source-only.slang", "plain.slang");
      assert(build(false) == (all & 0x22) && dev.sources == stages / 2 && dev.binaries == stages / 2);
      assert(!metal_air_refused);

      /* Metal turns down a library, an entry point or the pipeline of
       * some pass: that one and all after it are source */
      for (k = 1; k <= stages; k++)
      {
         /* in the order built: each pass, then its HDR variant */
         static const unsigned order[2][4] = { { 1, 2 }, { 1, 0x10, 2, 0x20 } };
         unsigned j, before = 0;
         for (j = 0; j < (k - 1) / 2; j++)
            before |= order[hdr][j];
         preset("plain.slang", "plain.slang");
         dev.library = k;
         assert(build(false) == before && metal_air_refused);
         assert(dev.sources == stages - 2 * ((k - 1) / 2) && dev.pipelines == stages / 2 && warnings);
         preset("plain.slang", "plain.slang");
         dev.function = k;
         assert(build(false) == before && metal_air_refused);
      }
      preset("plain.slang", "plain.slang");
      dev.pipeline = 1;
      assert(build(false) == 0 && metal_air_refused && dev.sources == stages && dev.binaries == 2);
      /* and is not asked again */
      {
         bool refused = metal_air_refused;
         preset("plain.slang", "plain.slang");
         metal_air_refused = refused;
      }
      assert(build(false) == 0 && !data_made);
      preset("plain.slang", "plain.slang");
      dev.pipeline = 1;
      assert(build(true) == 0 && metal_air_refused && dev.sources == 4);
   }

   slang_blob_table_stats(&live, &reused);
   assert(!live);
   [context.device release];
   [pool release];
   puts("Metal pass builder: binaries, passes left as source, refusals and the bytes' lifetime passed");
   return 0;
}
