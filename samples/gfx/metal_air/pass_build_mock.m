/* The Metal driver's preset load, as metal.m has it, on a Metal that
 * is not there: metal_air.py puts its code where marked. The device
 * reads what it is given - a .metallib by its bytes, MSL by its text -
 * and can turn down either library, its entry point or the pipeline.
 * Loads are run whole on one thread, as set_shader() has them, and as
 * the frontend has them: the passes stepped on another thread, each
 * built by a task, the end on this one. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#import <Foundation/Foundation.h>
#include <Block.h>

#include <boolean.h>
#include <gfx/shaders/rslc.h>
#include <defines/cocoa_defines.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <queues/task_queue.h>
#include <compat/strl.h>
#include <formats/image.h>

#include "gfx/video_driver.h"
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
#define UP(n)   __atomic_add_fetch(&(n), 1, __ATOMIC_SEQ_CST)
#define DOWN(n) __atomic_sub_fetch(&(n), 1, __ATOMIC_SEQ_CST)
#define RARCH_WARN(...) ((void)UP(warnings))
#define RARCH_ERR(...)  ((void)UP(errors))
#define RARCH_LOG(...)  ((void)0)

/* --- libdispatch's data ---------------------------------------------- */

static unsigned data_live, data_made;
typedef void (^mock_block)(void);
@interface MockData : NSObject
{ @public const void *bytes; size_t len; mock_block done; }
@end
@implementation MockData
- (void)dealloc { done(); Block_release(done); DOWN(data_live); [super dealloc]; }
@end
typedef MockData *dispatch_data_t;
#define DISPATCH_QUEUE_PRIORITY_DEFAULT 0
#define dispatch_get_global_queue(p, f) NULL
static dispatch_data_t dispatch_data_create(const void *b, size_t n, void *q, mock_block done)
{
   MockData *d = [MockData new];
   (void)q;
   d->bytes = b; d->len = n; d->done = Block_copy(done);
   UP(data_live); UP(data_made);
   return d;
}
#define dispatch_release(d) [(d) release]

/* --- Metal ------------------------------------------------------------ */

enum { MTLVertexFormatFloat4, MTLVertexFormatFloat2, MTLVertexStepFunctionPerVertex };
enum { MTLBlendFactorSourceAlpha, MTLBlendFactorOneMinusSourceAlpha };
typedef unsigned MTLPixelFormat;
enum { MTLPixelFormatRGBA8Unorm = 70, MTLPixelFormatRGBA16Float = 90, MTLPixelFormatRGB10A2Unorm };
enum { MTLTextureUsageShaderRead = 1 };
typedef struct { unsigned long x, y, z, width, height, depth; } MTLRegion;
static MTLRegion MTLRegionMake2D(unsigned long x, unsigned long y, unsigned long w, unsigned long h)
{ MTLRegion r = { x, y, 0, w, h, 1 }; return r; }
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
@protocol MTLTexture <NSObject>
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(unsigned long)l withBytes:(const void *)b
      bytesPerRow:(unsigned long)n;
@end
@protocol MTLBlitCommandEncoder <NSObject>
- (void)generateMipmapsForTexture:(id<MTLTexture>)t;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer <NSObject>
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
@end
@protocol MTLRenderPipelineState <NSObject> @end
@protocol MTLLibrary <NSObject>
- (id<MTLFunction>)newFunctionWithName:(NSString *)name;
@end

static struct
{
   /* which binary to turn down, from 1: its library, its entry point,
    * and whether the pipeline made of binaries */
   unsigned library, function, pipeline;
   unsigned bad_source;              /* from 1: the source that won't compile */
   unsigned binaries, sources, pipelines, slow;
   unsigned live;                    /* pipelines, buffers and textures */
   unsigned mips, encoders;
} dev;
static pthread_t draw_thread;

@interface MTLTextureDescriptor : NSObject
{ unsigned long width, height, mipmapLevelCount; int usage; }
@property unsigned long width; @property unsigned long height;
@property unsigned long mipmapLevelCount; @property int usage;
+ (id)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)f width:(unsigned long)w
      height:(unsigned long)h mipmapped:(BOOL)m;
@end
@implementation MTLTextureDescriptor
@synthesize width, height, mipmapLevelCount, usage;
+ (id)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)f width:(unsigned long)w
      height:(unsigned long)h mipmapped:(BOOL)m
{
   MTLTextureDescriptor *d = [[self new] autorelease];
   (void)f; (void)m;
   d.width = w; d.height = h; d.mipmapLevelCount = 1;
   return d;
}
@end
@interface MockTexture : NSObject <MTLTexture> { @public unsigned pixel; unsigned long levels; } @end
@implementation MockTexture
- (id)init { if ((self = [super init])) UP(dev.live); return self; }
- (void)dealloc { DOWN(dev.live); [super dealloc]; }
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(unsigned long)l withBytes:(const void *)b
      bytesPerRow:(unsigned long)n
{ (void)l; assert(n == 4 * r.width); memcpy(&pixel, b, 4); }
@end
@interface MockCommands : NSObject <MTLCommandBuffer, MTLBlitCommandEncoder> @end
@implementation MockCommands
- (id<MTLBlitCommandEncoder>)blitCommandEncoder
{
   assert(pthread_equal(pthread_self(), draw_thread)); /* the frame's own */
   dev.encoders++;
   return self;
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)t { assert(((MockTexture *)t)->levels > 1); dev.mips++; }
- (void)endEncoding { dev.encoders--; }
@end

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
@implementation MockState
- (id)init { if ((self = [super init])) UP(dev.live); return self; }
- (void)dealloc { DOWN(dev.live); [super dealloc]; }
@end
@interface MockBuffer : NSObject <MTLBuffer> @end
@implementation MockBuffer
- (id)init { if ((self = [super init])) UP(dev.live); return self; }
- (void)dealloc { DOWN(dev.live); [super dealloc]; }
@end

@protocol MTLDevice <NSObject>
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)d error:(NSError **)e;
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)s options:(id)o error:(NSError **)e;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d
      error:(NSError **)e;
- (id<MTLBuffer>)newBufferWithLength:(unsigned long)n options:(int)o;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d;
@end
@interface MockDevice : NSObject <MTLDevice> @end
@implementation MockDevice
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)d error:(NSError **)e
{
   MockLibrary *l;
   const uint32_t *w = d->bytes;
   unsigned n        = UP(dev.binaries);
   assert(d->len > 88 && !memcmp(w, "MTLB", 4) && w[4] == d->len);
   if (n == dev.library)
   {
      *e = [NSError errorWithDomain:@"mock" code:1 userInfo:nil];
      return nil;
   }
   l = [MockLibrary new];
   l->data  = [d retain]; /* Metal keeps the bytes it was lent */
   l->index = n;
   return l;
}
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)s options:(id)o error:(NSError **)e
{
   unsigned n = UP(dev.sources);
   (void)o;
   assert(s && [s rangeOfString:@"main0"].length);
   if (dev.slow)
      usleep(dev.slow);
   if (n == dev.bad_source)
   {
      *e = [NSError errorWithDomain:@"mock" code:3 userInfo:nil];
      return nil;
   }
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
   UP(dev.pipelines);
   s = [MockState new];
   s->binary = v->binary;
   return s;
}
- (id<MTLBuffer>)newBufferWithLength:(unsigned long)n options:(int)o
{ (void)n; (void)o; return [MockBuffer new]; }
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d
{ MockTexture *t = [MockTexture new]; t->levels = d.mipmapLevelCount; return t; }
@end

/* --- the driver's types the builder uses ------------------------------ */

typedef struct { float m[16]; } matrix_float4x4;
typedef struct { float position[4]; float texCoord[2]; } VertexSlang;
typedef struct { float x, y, z, w; } float4_t;
typedef struct { id view; float4_t size_data; } texture_t;
typedef struct
{
   matrix_float4x4 mvp, mvp_last_pass;
   struct { texture_t texture[GFX_MAX_FRAME_HISTORY + 1]; float4_t output_size; } frame;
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
   const struct video_shader *shader;
   slang_lent_t *lent;
} engine_t;
typedef struct { id<MTLDevice> device; unsigned hdr_active_output_mode; } metal_context_t;
typedef struct
{
   metal_context_t *context;
   struct video_shader *shader;
   engine_t engine;
   unsigned sensor_readers;
   slang_lent_t *viewer_lent;
   bool viewer_used, viewer_wanted, viewer_tried;
   bool hdr_enabled, shader_emits_hdr10, shader_emits_hdr16;
   bool resize_render_targets, init_history;
} metal_main_view_t;
typedef struct { engine_t engine; unsigned refs; } metal_view_chain_t;
typedef struct { unsigned finalized; } mock_views_own_t;
typedef struct { struct { bool preset_failed; } chains; mock_views_own_t own; unsigned freed;
   metal_view_chain_t *media_chain; bool media_shader_attempted; } metal_views_t;

static unsigned msl_version = 20000;
static unsigned metal_msl_version(void) { return msl_version; }

static metal_views_t views;
static metal_view_chain_t *built_tpl;
static unsigned images_live;
static bool image_missing, emitted, writes_hdr, loads_come;
bool video_driver_views_load_want(void) { return loads_come; }

static void metal_sensor_readers_sync(const engine_t *e, unsigned *n) { (void)e; (void)n; }
static void metal_context_set_hdr_shader_emits(metal_context_t *c, bool a, bool b)
{ (void)c; (void)a; (void)b; emitted = true; }
static id<MTLCommandBuffer> metal_context_blit_command_buffer(metal_context_t *c)
{ (void)c; return [[MockCommands new] autorelease]; }
static void metal_media_chain_free(metal_views_t *vs);
static void metal_views_free_chains(metal_views_t *vs, unsigned n)
{ (void)n; vs->freed++; metal_media_chain_free(vs); }
static bool metal_own_writes_hdr(const metal_view_chain_t *c) { (void)c; return writes_hdr; }
static void metal_view_chain_free(metal_view_chain_t *c) { free(c); }
static void metal_own_unref(metal_views_t *vs, metal_view_chain_t *c)
{
   unsigned i;
   (void)vs;
   if (!c || --c->refs)
      return;
   for (i = 0; i < GFX_MAX_SHADERS; i++)
      assert(!c->engine.pass[i]._state && !c->engine.pass[i].semantics.textures);
   slang_lent_free(c->engine.lent);
   free(c);
}
static bool metal_vv_own_finalize(metal_views_t *vs, mock_views_own_t *own,
      metal_view_chain_t *tpl, unsigned slot, int gen, bool drawable)
{ (void)vs; assert(slot == 1 && gen == 7 && drawable == !writes_hdr); own->finalized++; built_tpl = tpl; return drawable; }

bool image_texture_load(struct texture_image *img, const char *path)
{
   (void)path;
   if (image_missing)
      return false;
   img->width  = 4;
   img->height = 2;
   img->pixels = (uint32_t *)malloc(32);
   memset(img->pixels, 0x5a, 32);
   UP(images_live);
   return true;
}
void image_texture_free(struct texture_image *img)
{ free(img->pixels); img->pixels = NULL; DOWN(images_live); }

/* the task queue's clock */
retro_time_t cpu_features_get_time_usec(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return (retro_time_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static struct video_shader shader; /* what the preset's file says */
struct video_shader *video_shader_deferred_preset(shader_load_deferred_t *d)
{
   struct video_shader *s = d->parsed;
   d->parsed = NULL;
   if (s)
      return s;
   if (strcmp(d->preset_path, "test.slangp"))
      return NULL;
   if ((s = (struct video_shader*)malloc(sizeof(*s))))
      memcpy(s, &shader, sizeof(*s));
   return s;
}
bool video_shader_check_hdr_output(const struct video_shader *s, unsigned mode)
{ (void)s; (void)mode; return true; }

/* SHIPPING_VIEW */
/* SHIPPING_BUILD_PASS */

/* --- the checks ------------------------------------------------------- */

static metal_main_view_t view;

enum { WHOLE, AWAY, AWAY_TASKS };
static const char *const mode_name[] = { "whole", "away", "away with tasks" };

static void preset(const char *a, const char *b)
{
   memset(&shader, 0, sizeof(shader));
   shader.passes = 2;
   strcpy(shader.pass[0].source.path, a);
   strcpy(shader.pass[1].source.path, b);
   assert(!dev.live && !dev.encoders);
   memset(&dev, 0, sizeof(dev));
   retro_atomic_int_init(&metal_air_state, METAL_AIR_UNKNOWN);
   warnings = errors = data_made = 0;
}

static bool refused(void)
{ return retro_atomic_load_acquire_int(&metal_air_state) == METAL_AIR_REFUSED; }

static void *step_passes(void *data)
{
   shader_load_deferred_t *d = (shader_load_deferred_t *)data;
   NSAutoreleasePool *pool   = [NSAutoreleasePool new];
   slang_blob_table_claim();
   while (d->current_pass < d->total_passes && metal_load_step(&view, &views, d));
   slang_blob_table_release();
   [pool release];
   return NULL;
}

/* The load the frontend has asked for: a preset, or the variants of the
 * one on screen */
static bool views_load;

static bool load_one(int mode, bool lend)
{
   shader_load_deferred_t d;
   pthread_t thread;
   if (mode == WHOLE && views_load)
   {
      loads_come = false;
      return metal_viewer_ready(&view, &views);
   }
   if (mode == WHOLE && !lend)
      return metal_main_view_set_shader(&view, &views, "test.slangp");
   memset(&d, 0, sizeof(d));
   strcpy(d.preset_path, "test.slangp");
   d.views = views_load;
   if (lend)
   {
      d.lent = &shader; d.screen_slot = 1; d.screen_gen = 7;
   }
   if (!metal_load_new(&view, &d))
      return false;
   d.state = SHADER_LOAD_COMPILING;
   if (mode == WHOLE)
      ((metal_load_t *)d.driver_data)->here = true;
   pthread_create(&thread, NULL, step_passes, &d);
   pthread_join(thread, NULL);
   while (d.state == SHADER_LOAD_COMPILING)
   {
      bool more;
      assert(d.driver_data);
      more = metal_load_step(&view, &views, &d);
      assert(more == (d.state == SHADER_LOAD_COMPILING));
      if (more)
         usleep(200);
   }
   assert(!d.driver_data);
   return d.state == SHADER_LOAD_DONE;
}

/* The preset loaded, for a screen with @lend; true once it is in. The
 * driver's entry points have a pool each. */
static bool load(int mode, bool lend)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   bool ret                = load_one(mode, lend);
   [pool release];
   return ret;
}

static void template_drop(void)
{
   unsigned i, j;
   engine_t *e = &built_tpl->engine;
   for (i = 0; i < shader.passes; i++)
   {
      RARCH_STRUCT_ASSIGN(e->pass[i]._state, nil);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         RARCH_STRUCT_ASSIGN(e->pass[i].buffers[j], nil);
      metal_pass_semantics_clear(&e->pass[i].semantics);
   }
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      RARCH_STRUCT_ASSIGN(e->luts[i].view, nil);
   metal_own_unref(&views, built_tpl);
   built_tpl = NULL;
}

/* The passes' parameters, which the frontend reads for a screen's */
static void preset_again(void)
{
   unsigned i;
   for (i = 0; i < shader.passes; i++)
      slang_preprocess_parse_parameters(shader.pass[i].source.path, &shader, i);
}

/* Which passes were made of binaries, a bit each, the HDR ones from 4 */
static unsigned build(int mode, bool lend)
{
   unsigned i, made = 0;
   engine_t *e;
   const struct video_shader *s;
   if (lend)
      preset_again();
   /* the last preset had an HDR picture drawn with it */
   view.viewer_used = view.hdr_enabled;
   if (!load(mode, lend))
      return ~0u;
   e = lend ? &built_tpl->engine : &view.engine;
   s = lend ? &shader : view.shader;
   assert(e->shader == s);
   for (i = 0; i < s->passes; i++)
   {
      pass_semantics_t *sem = &e->pass[i].semantics;
      assert(!sem->air[0] && !sem->air[1]);
      assert(sem->texture_count == 1 && sem->textures && sem->cbuffers[SLANG_CBUFFER_UBO].uniforms
            && sem->cbuffers[SLANG_CBUFFER_PC].binding == 1);
      /* it reads this chain's textures, wherever it was made */
      assert((uintptr_t)sem->textures[0].texture_data >= (uintptr_t)e
            && (uintptr_t)sem->textures[0].texture_data < (uintptr_t)(e + 1));
      assert(!s->pass[i].source.string.vertex && !s->pass[i].source.string.fragment);
      assert(!lend || (!e->lent->vertex[i] && !e->lent->fragment[i]));
      assert(e->pass[i]._state && !e->pass[i]._viewerState == !(view.hdr_enabled && !lend && i == 0));
      assert(e->pass[i].buffers[SLANG_CBUFFER_UBO] && e->pass[i].buffers[SLANG_CBUFFER_PC]);
      if (((MockState *)e->pass[i]._state)->binary)
         made |= 1u << i;
      if (e->pass[i]._viewerState && ((MockState *)e->pass[i]._viewerState)->binary)
         made |= 16u << i;
   }
   assert(s->num_parameters == 1 && !errors);
   if (lend)
      template_drop();
   else
   {
      assert(view.resize_render_targets && view.init_history && emitted);
      metal_main_view_clear_shader(&view);
      assert(!view.shader && !view.engine.pass[0]._state);
   }
   assert(!data_live); /* every binary's bytes were let go */
   return made;
}

/* An HDR picture is drawn with the preset on screen, as the frames have
 * it: without the preset while a load makes the variants. True if there
 * are some then. */
static bool picture(int mode)
{
   bool ret;
   views.media_chain            = (metal_view_chain_t*)calloc(1, sizeof(*views.media_chain));
   views.media_shader_attempted = true;
   views_load                   = true;
   if (mode != WHOLE)
   {
      loads_come = true;
      assert(!metal_viewer_ready(&view, &views));
      assert(view.viewer_wanted && views.media_chain);
   }
   ret = load(mode, false);
   assert(mode == WHOLE || ret);
   /* the next draw makes its chain again, of these */
   assert(!views.media_chain && !views.media_shader_attempted);
   assert(view.viewer_tried && !view.viewer_wanted && view.viewer_used);
   ret = metal_viewer_ready(&view, &views);
   /* and there is nothing for another load to do */
   assert(!view.viewer_wanted);
   if (mode != WHOLE)
   {
      shader_load_deferred_t d;
      memset(&d, 0, sizeof(d));
      d.views = true;
      assert(!metal_load_new(&view, &d) && !d.driver_data);
   }
   views_load = false;
   return ret;
}

/* The variants HDR pictures are drawn with: made for the first one drawn,
 * the passes they are of left alone, and with the preset after it. One
 * that can't be had costs the pictures the preset, not the screen. */
static void check_viewer(int mode)
{
   unsigned k;
   for (k = 0; k < 9; k++)
   {
      struct video_shader *was;
      id state;
      unsigned sources, binaries, live;
      bool air = k < 4;
      if (air)
         unsetenv("RETROARCH_METAL_AIR");
      else
         setenv("RETROARCH_METAL_AIR", "0", 1);
      preset(k == 3 ? "source-only.slang" : k == 8 ? "fixed.slang" : "plain.slang", "plain.slang");
      view.hdr_enabled = true;
      view.viewer_used = false;
      /* no picture was drawn: the passes alone */
      assert(load(mode, false) && !view.viewer_tried && !view.viewer_used);
      assert(!view.engine.pass[0]._viewerState && !view.engine.pass[1]._viewerState);
      if (k != 8)
         assert(dev.binaries == (air ? k == 3 ? 2 : 4 : 0)
               && dev.sources == (air ? k == 3 ? 2 : 0 : 4));
      was      = view.shader;
      state    = view.engine.pass[0]._state;
      sources  = dev.sources;
      binaries = dev.binaries;
      live     = dev.live;
      warnings = errors = 0;
      if (k == 1)
         dev.library = binaries + 1;       /* a binary refused only now */
      if (k == 2)
         dev.pipeline = 1;
      if (k == 5 || k == 6)
         dev.bad_source = sources + k - 4; /* one that won't compile */
      if (k == 7 && mode != WHOLE)
      {
         /* cancelled, and asked for again */
         unsigned n;
         for (n = 0; n < 2; n++)
         {
            NSAutoreleasePool *pool = [NSAutoreleasePool new];
            shader_load_deferred_t d;
            memset(&d, 0, sizeof(d));
            d.views    = true;
            loads_come = true;
            assert(!metal_viewer_ready(&view, &views) && metal_load_new(&view, &d));
            d.state = SHADER_LOAD_COMPILING;
            if (n)
               metal_load_step(&view, &views, &d);
            d.current_pass = d.total_passes;
            d.state        = SHADER_LOAD_FAILED;
            assert(!metal_load_step(&view, &views, &d) && !d.driver_data);
            assert(!view.viewer_tried && !view.engine.pass[0]._viewerState);
            [pool release];
         }
         if (mode == AWAY_TASKS)
            task_queue_wait(NULL, NULL);
         assert(dev.live == live);
         sources = dev.sources;
      }
      if (k == 5 || k == 6 || k == 8)
      {
         assert(!picture(mode) && warnings && !view.engine.pass[0]._viewerState);
         assert(dev.live == live);
      }
      else
      {
         assert(picture(mode) && view.engine.pass[0]._viewerState && !errors);
         assert(!view.engine.pass[1]._viewerState && view.viewer_lent);
         assert(view.engine.pass[0].viewer_semantics.texture_count == 1);
         assert(dev.live == live + 1);
         assert(((MockState *)view.engine.pass[0]._viewerState)->binary == (k == 0));
         assert(refused() == (k == 1 || k == 2));
         assert(dev.sources - sources == (k ? 2 : 0));
      }
      assert(view.shader == was && view.engine.pass[0]._state == state);
      /* the preset after it brings its own, or is without them */
      if (k >= 5)
      {
         if (k == 5 || k == 6)
         {
            dev.sources    = 0;
            dev.bad_source = k - 2; /* after the pass's own two */
         }
         warnings = errors = 0;
         assert(view.viewer_used && load(mode, false) && !view.viewer_used);
         assert(view.viewer_tried && view.engine.pass[0]._state);
         assert(!view.engine.pass[0]._viewerState == (k != 7) && !warnings == (k == 7));
         assert(!view.viewer_lent);
         /* once is enough */
         loads_come = true;
         assert(metal_viewer_ready(&view, &views) == (k == 7) && !view.viewer_wanted);
      }
      metal_main_view_clear_shader(&view);
      assert(!view.viewer_lent && !view.viewer_tried && !dev.live && !data_live);
   }
   memset(&dev, 0, sizeof(dev));
   view.hdr_enabled = view.viewer_used = false;
   errors = 0;
   unsetenv("RETROARCH_METAL_AIR");
}

static void check(id<MTLDevice> device)
{
   int mode;
   unsigned hdr, k;
   (void)device;
   for (mode = WHOLE; mode <= AWAY_TASKS; mode++)
   {
      if (mode == AWAY_TASKS)
         task_queue_init(true, NULL);
      /* turned off: the source, and nothing else is tried */
      setenv("RETROARCH_METAL_AIR", "0", 1);
      preset("plain.slang", "plain.slang");
      assert(build(mode, false) == 0 && dev.sources == 4 && !data_made && !warnings);

      unsetenv("RETROARCH_METAL_AIR");
      /* a Metal older than the binary's */
      msl_version = 10200;
      preset("plain.slang", "plain.slang");
      assert(build(mode, false) == 0 && dev.sources == 4 && !data_made);
      msl_version = 20000;

      for (hdr = 0; hdr < 2; hdr++)
      {
         /* Only the first pass reads the frame. The second samples its output. */
         unsigned first   = hdr ? 4 : 2;
         unsigned stages  = first + 2;
         unsigned all     = hdr ? 0x13 : 3;
         view.hdr_enabled = hdr != 0;

         preset("plain.slang", "plain.slang");
         assert(build(mode, false) == all && !dev.sources && dev.binaries == stages && !warnings);
         preset("plain.slang", "plain.slang");
         assert(build(mode, true) == 3 && !dev.sources && dev.binaries == 4 && !warnings);

         /* rslc has no binary for the first: that pass alone is source, and
          * the next preset still gets binaries */
         preset("source-only.slang", "plain.slang");
         assert(build(mode, false) == (all & 0x22) && dev.sources == first && dev.binaries == 2);
         assert(!refused());

         /* Metal turns down a library, an entry point or the pipeline of
          * some pass: that one, with its HDR variant, and all after it are
          * source, and those before it stay */
         for (k = 1; k <= stages; k++)
         {
            unsigned kept   = k > first;
            unsigned before = kept ? all & 0x11 : 0;
            preset("plain.slang", "plain.slang");
            dev.library = k;
            assert(build(mode, false) == before && refused());
            assert(dev.sources == stages - kept * first && warnings);
            preset("plain.slang", "plain.slang");
            dev.function = k;
            assert(build(mode, false) == before && refused());
         }
         preset("plain.slang", "plain.slang");
         dev.pipeline = 1;
         assert(build(mode, false) == 0 && refused() && dev.sources == stages && dev.binaries == 2);
         /* and is not asked again */
         preset("plain.slang", "plain.slang");
         retro_atomic_store_release_int(&metal_air_state, METAL_AIR_REFUSED);
         assert(build(mode, false) == 0 && !data_made);
         preset("plain.slang", "plain.slang");
         dev.pipeline = 1;
         assert(build(mode, true) == 0 && refused() && dev.sources == 4);
      }
      check_viewer(mode);

      /* Lookup textures: read by the last pass, their smaller levels made
       * with the frame's commands; one missing ends the load */
      preset("plain.slang", "lut.slang");
      shader.luts = 2; /* the second is read by none */
      strcpy(shader.lut[0].id, "LUT");
      strcpy(shader.lut[1].id, "OTHER");
      shader.lut[0].mipmap = true;
      assert(load(mode, false));
      assert(view.engine.luts[0].view && !view.engine.luts[1].view && !images_live);
      assert(((MockTexture *)view.engine.luts[0].view)->pixel == 0x5a5a5a5a);
      assert(dev.mips == 1 && !dev.encoders && view.engine.luts[0].size_data.x == 4);

      /* A load that fails or is cancelled in the background leaves the
       * one on screen; one asked for whole leaves the stock picture */
      {
         struct video_shader *was = view.shader;
         unsigned live            = dev.live;
         image_missing            = true;
         assert(!load(mode, false));
         image_missing            = false;
         assert(mode == WHOLE ? !view.shader && !dev.live
               : view.shader == was && dev.live == live);
      }
      setenv("RETROARCH_METAL_AIR", "0", 1);
      for (k = 1; k <= 4; k++)
      {
         struct video_shader *was = view.shader;
         dev.sources    = 0;
         dev.bad_source = k;
         assert(!load(mode, false) && errors);
         errors         = 0;
         assert(view.shader == was);
      }
      dev.bad_source = 0;
      /* A screen's preset that writes HDR is built and then failed; one
       * without passes, or with too many, is not begun */
      {
         static struct video_shader none;
         struct video_shader kept = shader;
         shader_load_deferred_t d;
         memset(&d, 0, sizeof(d));
         d.lent      = &none;
         assert(!metal_load_new(&view, &d));
         none.passes = GFX_MAX_SHADERS + 1;
         assert(!metal_load_new(&view, &d));
         preset_again();
         writes_hdr  = true;
         assert(!load(mode, true) && built_tpl);
         writes_hdr  = false;
         template_drop();
         shader      = kept;
      }
      if (mode != WHOLE)
      {
         shader_load_deferred_t d;
         struct video_shader *was = view.shader;
         static struct video_shader own;
         own = shader;
         for (k = 0; k < own.passes; k++)
            slang_preprocess_parse_parameters(own.pass[k].source.path, &own, k);
         dev.slow = 3000;
         for (k = 0; k < 6; k++)
         {
            unsigned n;
            NSAutoreleasePool *pool = [NSAutoreleasePool new];
            memset(&d, 0, sizeof(d));
            strcpy(d.preset_path, "test.slangp");
            d.lent = (k & 1) ? &own : NULL;
            assert(metal_load_new(&view, &d));
            d.state = SHADER_LOAD_COMPILING;
            for (n = 0; n < k / 2; n++)
               assert(metal_load_step(&view, &views, &d));
            /* as video_driver_shader_deferred_cancel() has it */
            d.current_pass = d.total_passes;
            d.state        = SHADER_LOAD_FAILED;
            assert(!metal_load_step(&view, &views, &d) && !d.driver_data);
            assert(view.shader == was);
            [pool release];
         }
         if (mode == AWAY_TASKS)
            task_queue_wait(NULL, NULL);
         dev.slow = 0;
      }
      unsetenv("RETROARCH_METAL_AIR");
      memset(&shader, 0, sizeof(shader));
      metal_main_view_clear_shader(&view);
      if (mode == AWAY_TASKS)
      {
         task_queue_wait(NULL, NULL);
         task_queue_deinit();
      }
      assert(!dev.live && !images_live && !data_live);
      printf("[pass] presets loaded %s\n", mode_name[mode]);
   }
}

int main(void)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   metal_context_t context = {0};
   size_t live;
   unsigned reused;

   draw_thread    = pthread_self();
   context.device = [MockDevice new];
   view.context   = &context;
   check(context.device);
   assert([(MockDevice *)context.device retainCount] == 1);

   slang_blob_table_stats(&live, &reused);
   assert(!live);
   [context.device release];
   [pool release];
   puts("Metal preset load: binaries, passes left as source, refusals, failures, HDR pictures' variants, cancels and lifetimes passed");
   return 0;
}
