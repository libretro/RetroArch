/* Exercise the shipping font pipeline cache and draw path without a Metal GPU. */
#import <Foundation/Foundation.h>
#include <assert.h>
#include <stdbool.h>
#include <Block.h>

/* SHADERS */
enum { MTLPixelFormatBGRA8Unorm, MTLBlendFactorSourceAlpha,
   MTLBlendFactorOneMinusSourceAlpha, FONT_ATLAS_FORMAT_A16,
   BufferIndexUniforms, BufferIndexPositions, TextureIndexColor,
   SamplerIndexDraw, MTLPrimitiveTypeTriangle, TEXTURE_FILTER_LINEAR = 0 };
#define RARCH_AUTORELEASE_R(x) [(x) autorelease]
#define RARCH_STRUCT_ASSIGN(dst, src) do { id value = [(id)(src) retain]; [(id)(dst) release]; (dst) = value; } while (0)
#define metal_context_sprite_vertex_descriptor(c) nil
#define metal_context_reset_viewport(c, v) ((void)0)

@protocol MTLRenderPipelineState <NSObject>
@end
#define RARCH_RETAIN(x) [(x) retain]
/* RESULT */
/* BLOOM_TYPE */
enum { MTLBlendFactorZero = 0, MTLBlendFactorOneMinusBlendColor = 30 };
enum { MTLBlendFactorOne = 10, MTLPixelFormatRGBA16Float,
   VIDEO_SHADER_STOCK_BLEND = 1, VIDEO_SHADER_XMB_PLASTIC, VIDEO_SHADER_PROGRAM_COUNT };
typedef void (^Completion)(id<MTLRenderPipelineState>, NSError *);
static Completion pending;
static unsigned requests;
static bool effect_fp16, effect_blend, effect_mesh;
static void complete(id state)
{
   assert(pending);
   pending(state, nil);
   Block_release(pending);
   pending = NULL;
}
typedef int MTLPixelFormat;
enum { MTLPixelFormatRGB10A2Unorm = 20 };
@protocol MTLFunction <NSObject>
@end
@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
{
   int pixelFormat, blendingEnabled, sourceAlphaBlendFactor, sourceRGBBlendFactor;
   int destinationAlphaBlendFactor, destinationRGBBlendFactor;
}
@property int pixelFormat, blendingEnabled, sourceAlphaBlendFactor, sourceRGBBlendFactor;
@property int destinationAlphaBlendFactor, destinationRGBBlendFactor;
@end
@implementation MTLRenderPipelineColorAttachmentDescriptor
@synthesize pixelFormat, blendingEnabled, sourceAlphaBlendFactor, sourceRGBBlendFactor;
@synthesize destinationAlphaBlendFactor, destinationRGBBlendFactor;
@end
@protocol MTLLibrary <NSObject>
- (id)newFunctionWithName:(NSString *)name;
@end
@interface MTLRenderPipelineDescriptor : NSObject <MTLLibrary>
{
   id vertex, fragment;
   MTLRenderPipelineColorAttachmentDescriptor *attachments[1];
}
@property(assign) id label, vertexDescriptor, vertexFunction, fragmentFunction;
@property int sampleCount;
- (MTLRenderPipelineColorAttachmentDescriptor **)colorAttachments;
- (id)newFunctionWithName:(NSString *)name;
@end
static id compile_state(MTLRenderPipelineDescriptor *psd, bool hdr);
@implementation MTLRenderPipelineDescriptor
@dynamic label, vertexDescriptor, sampleCount;
@synthesize vertexFunction = vertex, fragmentFunction = fragment;
- (void)setLabel:(id)label {}
- (void)setVertexDescriptor:(id)d {}
- (void)setSampleCount:(int)n {}
- (MTLRenderPipelineColorAttachmentDescriptor **)colorAttachments
{
   if (!attachments[0])
      attachments[0] = [MTLRenderPipelineColorAttachmentDescriptor new];
   return attachments;
}
- (void)dealloc { [attachments[0] release]; [super dealloc]; }
- (id)newFunctionWithName:(NSString *)name { return [name retain]; }
- (id)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)psd error:(NSError **)error
{
   return compile_state(psd, false);
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)psd
      completionHandler:(Completion)handler
{
   assert(!pending);
   if ([psd.fragmentFunction isEqual:@"bloom_fragment"])
   {
      MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
      assert([psd.vertexFunction isEqual:@"bloom_vertex"]);
      assert(ca.pixelFormat == (requests == 2 || requests == 3
               ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA16Float));
      assert(ca.blendingEnabled == (requests != 0));
      if (ca.blendingEnabled)
      {
         assert(ca.sourceRGBBlendFactor == MTLBlendFactorOne);
         assert(ca.destinationRGBBlendFactor == (requests >= 3
                  ? MTLBlendFactorOneMinusBlendColor : MTLBlendFactorOne));
         assert(ca.sourceAlphaBlendFactor == MTLBlendFactorZero);
         assert(ca.destinationAlphaBlendFactor == MTLBlendFactorOne);
      }
   }
   else if ([psd.fragmentFunction isEqual:@"effect"])
   {
      MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
      assert(ca.pixelFormat == (effect_fp16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatBGRA8Unorm));
      assert(ca.blendingEnabled == effect_blend);
      if (effect_blend)
      {
         assert(ca.sourceAlphaBlendFactor == (effect_fp16 ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne));
         assert(ca.sourceRGBBlendFactor == (effect_mesh ? MTLBlendFactorOne : MTLBlendFactorSourceAlpha));
         assert(ca.destinationRGBBlendFactor == (effect_mesh ? MTLBlendFactorOne : MTLBlendFactorOneMinusSourceAlpha));
      }
   }
   else if (requests < 3)
      assert([psd.fragmentFunction isEqual:requests ? @"xmb_plastic_fragment" : @"xmb_font_fragment"]);
   else
   {
      assert([psd.fragmentFunction isEqual:requests == 3 ? @"views_rect" : @"views_media"]);
      assert(psd.colorAttachments[0].pixelFormat == (requests == 3
               ? MTLPixelFormatBGRA8Unorm : MTLPixelFormatRGBA16Float));
   }
   requests++;
   pending = Block_copy(handler);
}
@end

typedef struct {
   MTLRenderPipelineDescriptor *library, *device;
   struct metal_effect *effects;
   unsigned bloom_dims;
   RArchMetalRenderPipeline *bloom[METAL_BLOOM_COUNT];
   MTLPixelFormat bloom_formats[METAL_BLOOM_COUNT];
   enum metal_bloom_shader bloom_output;
   RArchMetalRenderPipeline *plastic[2][2];
   id<MTLRenderPipelineState> font_states[METAL_FONT_COUNT][2];
   id stock[2];
   id samplers[1], linear_state_f16;
   MTLPixelFormat hdr_drawable_format;
   id hdr_composite_state, hdr_menu_composite_state;
   id hdr_tonemap_state, hdr_movie_composite_state;
   void *frame_sdr_pipeline;
   bool hdr_enabled;
} metal_context_t;
static unsigned builds, uploads, updates;
static bool fail;
static unsigned fail_at;
static id compile_state(MTLRenderPipelineDescriptor *psd, bool hdr)
{
   builds++;
   if ([psd.vertexFunction isEqual:@"hdr_composite_vertex"])
   {
      MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
      if (builds == fail_at)
         return nil;
      return [[NSString alloc] initWithFormat:@"%@-%d-%d", psd.fragmentFunction,
            ca.pixelFormat, ca.blendingEnabled];
   }
   assert([psd.vertexFunction isEqual:@"sprite_vertex"] ||
         [psd.vertexFunction isEqual:@"stock_vertex"]);
   return fail ? nil : [[NSString alloc] initWithFormat:@"%@-%d", psd.fragmentFunction, hdr];
}
#define metal_context_twin_f16(c, d) compile_state(d, true)
#define metal_context_sdr_state(c, d, e) ((void)(e), compile_state(d, false))
/* DESCRIPTOR */
#define RARCH_ERR(...) ((void)0)
#define RARCH_WARN(...) ((void)0)
/* HDR */
/* MENU */
enum { GFX_EFFECT_MESH = 1, GFX_EFFECT_RIBBON = 8 };
typedef struct {
   const char *metal_vertex, *metal_fragment;
   unsigned flags;
} gfx_display_effect_desc_t;
/* COMPILE */
/* BLOOM_PREPARE */
/* BLOOM_ADD */

static void check_bloom(void)
{
   metal_context_t ctx = {0};
   ctx.device = ctx.library = [MTLRenderPipelineDescriptor new];
   assert(!metal_bloom_prepare(&ctx, METAL_BLOOM_PLAIN, MTLPixelFormatRGBA16Float));
   assert(!metal_bloom_prepare(&ctx, METAL_BLOOM_PLAIN, MTLPixelFormatRGBA16Float));
   complete(@"plain");
   assert(metal_bloom_prepare(&ctx, METAL_BLOOM_PLAIN, MTLPixelFormatRGBA16Float));
   assert(!metal_bloom_prepare(&ctx, METAL_BLOOM_ADD_FP16, MTLPixelFormatRGBA16Float));
   complete(@"add");
   assert(metal_context_bloom_add_state(&ctx, MTLPixelFormatRGBA16Float));
   assert(ctx.bloom_output == METAL_BLOOM_ADD_FP16 && requests == 2);
   assert(!metal_context_bloom_add_state(&ctx, MTLPixelFormatBGRA8Unorm));
   complete(@"output");
   assert(metal_context_bloom_add_state(&ctx, MTLPixelFormatBGRA8Unorm));
   assert(!metal_bloom_prepare(&ctx, METAL_BLUR_MIX, MTLPixelFormatBGRA8Unorm));
   complete(nil);
   assert(!metal_bloom_prepare(&ctx, METAL_BLUR_MIX, MTLPixelFormatBGRA8Unorm));
   assert(!metal_bloom_prepare(&ctx, METAL_BLUR_MIX, MTLPixelFormatRGBA16Float));
   complete(@"mix");
   assert(metal_bloom_prepare(&ctx, METAL_BLUR_MIX, MTLPixelFormatRGBA16Float));
   assert(requests == 5 && !builds);
   for (unsigned i = 0; i < METAL_BLOOM_COUNT; i++)
      [ctx.bloom[i] release];
   [ctx.library release];
   requests = 0;
}
/* EFFECT_TYPE */
/* EFFECT_INSTALL */
/* EFFECT_STATE */

static void check_effect(bool hdr, unsigned flags)
{
   metal_context_t ctx = {0};
   gfx_display_effect_desc_t desc = { "stock_vertex", "effect", flags };
   bool mesh = (flags & GFX_EFFECT_MESH) != 0;
   bool glow = (flags & GFX_EFFECT_RIBBON) != 0;
   ctx.device = ctx.library = [MTLRenderPipelineDescriptor new];
   ctx.hdr_enabled = hdr;
   metal_effect_t *fx = metal_context_install_effect(&ctx, &desc);
   assert(fx && !builds && !requests);
   effect_mesh = mesh;
   for (unsigned pass = 0; pass <= (unsigned)glow; pass++)
   {
      ctx.bloom_dims = pass;
      effect_fp16 = hdr || pass;
      for (unsigned i = 0; i < 2; i++)
      {
         effect_blend = !mesh || i;
         if ((!pass || !hdr) && (!i || mesh))
         {
            assert(!metal_context_effect_state(&ctx, fx, i));
            assert(!metal_context_effect_state(&ctx, fx, i));
            complete(@"ready");
         }
         assert([(id)metal_context_effect_state(&ctx, fx, i) isEqual:@"ready"]);
      }
   }
   assert(!builds && requests == (mesh ? 2u : 1u) * (!hdr && glow ? 2u : 1u));
   metal_effect_free(fx);
   ctx.effects = NULL;
   fx = metal_context_install_effect(&ctx, &desc);
   assert(!metal_context_effect_state(&ctx, fx, true));
   complete(nil);
   assert(!metal_context_effect_state(&ctx, fx, true) && !pending);
   metal_effect_free(fx);
   [ctx.library release];
   requests = 0;
}
typedef int MTLBlendFactor;

typedef struct {
   metal_context_t *context;
   RArchMetalRenderPipeline *media_pipeline[2];
   id rect;
} metal_views_t;
/* VIEW_DESC */
/* MEDIA_PIPE */
/* PLASTIC */
/* STOCK */
/* PIPELINE */

#define __IPHONE_OS_VERSION_MAX_ALLOWED 130000
enum { MTLGPUFamilyApple2 = 1, MTLGPUFamilyMac2,
   MTLTextureSwizzleOne, MTLTextureSwizzleRed, MTLTextureType2D };
typedef struct { int r, g, b, a; } MTLTextureSwizzleChannels;
#define MTLTextureSwizzleChannelsMake(r,g,b,a) ((MTLTextureSwizzleChannels){r,g,b,a})
@protocol MTLTexture <NSObject>
@property(readonly) id device;
@property(readonly) int pixelFormat;
- (id)newTextureViewWithPixelFormat:(int)format textureType:(int)type
      levels:(NSRange)levels slices:(NSRange)slices swizzle:(MTLTextureSwizzleChannels)channels;
@end
static int family;
@interface Atlas : NSObject <MTLTexture>
@end
@implementation Atlas
- (id)device { return self; }
- (int)pixelFormat { return 16; }
- (BOOL)supportsFamily:(int)value { return value == family; }
- (id)newTextureViewWithPixelFormat:(int)format textureType:(int)type
      levels:(NSRange)levels slices:(NSRange)slices swizzle:(MTLTextureSwizzleChannels)c
{
   assert(format == self.pixelFormat && type == MTLTextureType2D);
   assert(!levels.location && levels.length == 1 && !slices.location && slices.length == 1);
   assert(c.r == MTLTextureSwizzleOne && c.g == c.r && c.b == c.r && c.a == MTLTextureSwizzleRed);
   return [@"coverage" retain];
}
@end
/* VIEW */

@protocol MTLRenderCommandEncoder
- (void)setRenderPipelineState:(id)s;
- (void)setVertexBytes:(void *)p length:(size_t)n atIndex:(int)i;
- (void)setVertexBuffer:(id)b offset:(size_t)n atIndex:(int)i;
- (void)setFragmentTexture:(id)t atIndex:(int)i;
- (void)setFragmentSamplerState:(id)s atIndex:(int)i;
- (void)drawPrimitives:(int)p vertexStart:(int)s vertexCount:(unsigned)n;
@end
static id bound_state, bound_texture;
@interface Encoder : NSObject <MTLRenderCommandEncoder>
@end
@implementation Encoder
- (void)setRenderPipelineState:(id)s { bound_state = s; }
- (void)setVertexBytes:(void *)p length:(size_t)n atIndex:(int)i {}
- (void)setVertexBuffer:(id)b offset:(size_t)n atIndex:(int)i {}
- (void)setFragmentTexture:(id)t atIndex:(int)i { bound_texture = t; }
- (void)setFragmentSamplerState:(id)s atIndex:(int)i {}
- (void)drawPrimitives:(int)p vertexStart:(int)s vertexCount:(unsigned)n {}
@end
#define metal_context_rce(c) [[[Encoder alloc] init] autorelease]
typedef int Uniforms;
typedef struct { int format; } atlas_t;
typedef struct {
   metal_context_t *context;
   atlas_t *atlas;
   id texture, coverage_view;
   bool xmb_plastic;
   unsigned vertices;
   Uniforms uniforms;
   struct { id buffer; size_t offset; } range;
} metal_font_t;
static bool metal_font_make_texture(metal_font_t *font)
{
   if (++uploads == 1)
      return false;
   font->texture = @"texture";
   return true;
}
static void metal_font_update_dirty(metal_font_t *font) { assert(font->texture); updates++; }
/* FLUSH */

enum { METAL_HDR_MODE_OFF, METAL_HDR_MODE_HDR10, METAL_HDR_MODE_SCRGB };
typedef NSString *CFStringRef;
typedef NSString *CGColorSpaceRef;
#define kCGColorSpaceSRGB @"sRGB"
#define kCGColorSpaceExtendedLinearSRGB @"linear"
#define metal_colorspace_name_pq() @"PQ"
static bool available, missing;
static unsigned formats, spaces, flags, clears;
#define apple_runtime_available(a,b,c) available
#define CGColorSpaceCreateWithName(name) (missing ? nil : [(name) retain])
#define CGColorSpaceRelease(space) [(space) release]
#define metal_layer_set_wants_edr(layer, value) do { flags++; (layer)->edr = (value); } while (0)
#define metal_layer_set_edr_metadata(layer, value) ((void)clears++)
@interface CAMetalLayer : NSObject
{
@public
   bool edr;
   int format;
   NSString *space;
}
@property int pixelFormat;
@property(assign) NSString *colorspace;
@end
@implementation CAMetalLayer
@dynamic pixelFormat, colorspace;
- (void)setPixelFormat:(int)value { formats++; format = value; }
- (void)setColorspace:(NSString *)value { spaces++; space = value; }
@end
/* LAYER */

static void check_layer(void)
{
   CAMetalLayer *layer = [CAMetalLayer new];
   available = true;
   assert(metal_apply_hdr_layer_config(layer, METAL_HDR_MODE_HDR10));
   assert(layer->format == MTLPixelFormatRGB10A2Unorm && [layer->space isEqual:@"PQ"]);
   assert(layer->edr && formats == 1 && spaces == 1 && flags == 1);
   assert(metal_apply_hdr_layer_config(layer, METAL_HDR_MODE_SCRGB));
   assert(layer->format == MTLPixelFormatRGBA16Float && [layer->space isEqual:@"linear"]);
   assert(layer->edr && formats == 2 && spaces == 2 && flags == 2);
   missing = true;
   assert(!metal_apply_hdr_layer_config(layer, METAL_HDR_MODE_HDR10));
   assert([layer->space isEqual:@"linear"] && spaces == 2);
   missing = false;
   assert(metal_apply_hdr_layer_config(layer, METAL_HDR_MODE_OFF));
   assert(!layer->edr && clears == 1 && [layer->space isEqual:@"sRGB"]);
   available = false;
   assert(!metal_apply_hdr_layer_config(layer, METAL_HDR_MODE_HDR10));
   assert(layer->format == MTLPixelFormatBGRA8Unorm && flags == 4 && spaces == 3);
   [layer release];
}

static void check_hdr_states(MTLPixelFormat format, bool imports)
{
   metal_context_t ctx = {0};
   NSString *core = [NSString stringWithFormat:@"hdr_composite_fragment-%d-0", format];
   NSString *menu = [NSString stringWithFormat:@"hdr_composite_fragment-%d-1", format];
   NSString *movie = [NSString stringWithFormat:@"hdr_movie_fragment-%d-0", format];
   MTLPixelFormat other = format == MTLPixelFormatRGB10A2Unorm
         ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGB10A2Unorm;
   ctx.device = ctx.library = [MTLRenderPipelineDescriptor new];
   ctx.hdr_drawable_format = format;
   ctx.frame_sdr_pipeline = imports ? &ctx : NULL;
   assert(metal_context_init_hdr_pipelines(&ctx, format));
   assert(builds == (imports ? 4u : 3u) && [ctx.hdr_composite_state isEqual:core]);
   assert([ctx.hdr_menu_composite_state isEqual:menu]);
   assert(imports ? [ctx.hdr_movie_composite_state isEqual:movie] : !ctx.hdr_movie_composite_state);
   assert([ctx.hdr_tonemap_state isEqual:@"hdr_tonemap_fragment-0-0"]);
   assert(metal_context_init_hdr_pipelines(&ctx, format) && builds == (imports ? 4u : 3u));
   fail_at = builds + 2;
   assert(!metal_context_init_hdr_pipelines(&ctx, other));
   assert([ctx.hdr_composite_state isEqual:core] && [ctx.hdr_menu_composite_state isEqual:menu]);
   fail_at = builds + 3;
   assert(metal_context_init_hdr_pipelines(&ctx, other));
   assert(builds == (imports ? 9u : 7u) && !ctx.hdr_movie_composite_state);
   [ctx.hdr_composite_state release];
   [ctx.hdr_menu_composite_state release];
   [ctx.hdr_tonemap_state release];
   [ctx.library release];
   builds = fail_at = 0;
}

static void check_menu_states(bool hdr)
{
   metal_context_t ctx = {0};
   unsigned i;
   ctx.device = ctx.library = [MTLRenderPipelineDescriptor new];
   ctx.hdr_enabled = hdr;
   assert(metal_context_init_menu_states(&ctx));
   assert(builds == (hdr ? 3u : 2u));
   for (i = 0; i < 2; i++)
   {
      assert([ctx.stock[i] isEqual:hdr ? @"stock_fragment-1" : @"stock_fragment-0"]);
      assert(metal_context_stock_shader(&ctx, VIDEO_SHADER_STOCK_BLEND, i) == ctx.stock[i]);
      [ctx.stock[i] release];
   }
   if (hdr)
      assert([ctx.linear_state_f16 isEqual:@"stock_fragment_linear-1"]);
   else
      assert(!ctx.linear_state_f16);
   [ctx.linear_state_f16 release];
   [ctx.library release];
   builds = 0;
}

int main(void)
{
   @autoreleasepool {
      metal_context_t ctx = {0};
      atlas_t atlas = {0};
      metal_font_t a = {0}, b;
      unsigned i, j;
      check_layer();
      check_hdr_states(MTLPixelFormatRGB10A2Unorm, false);
      check_hdr_states(MTLPixelFormatRGB10A2Unorm, true);
      check_hdr_states(MTLPixelFormatRGBA16Float, false);
      check_hdr_states(MTLPixelFormatRGBA16Float, true);
      for (unsigned hdr = 0; hdr < 2; hdr++)
      {
         check_effect(hdr, 0);
         check_effect(hdr, GFX_EFFECT_MESH);
         check_effect(hdr, GFX_EFFECT_MESH | GFX_EFFECT_RIBBON);
      }
      check_bloom();
      check_menu_states(false);
      check_menu_states(true);
      ctx.device = ctx.library = [MTLRenderPipelineDescriptor new];
      a.context = &ctx;
      a.atlas = &atlas;
      metal_font_flush(&a);
      assert(!builds && !uploads);
      a.vertices = 6;
      b = a;
      metal_font_flush(&a);
      assert(!a.texture && builds == 0 && uploads == 1);
      metal_font_flush(&a);
      metal_font_flush(&b);
      assert(!a.vertices && !b.vertices && builds == 1 && uploads == 3);
      assert([(id)ctx.font_states[METAL_FONT_A8][0] isEqual:@"sprite_fragment_a8-0"]);
      ctx.hdr_enabled = true;
      a.vertices = 6;
      metal_font_flush(&a);
      assert(builds == 2 && updates == 1);
      atlas.format = FONT_ATLAS_FORMAT_A16;
      b.vertices = 6;
      fail = true;
      metal_font_flush(&b);
      assert(builds == 3 && updates == 2 && !ctx.font_states[METAL_FONT_A16][1]);
      fail = false;
      metal_font_flush(&b);
      assert([(id)ctx.font_states[METAL_FONT_A16][1] isEqual:@"sprite_fragment_a16-1"]);
      b.xmb_plastic = true;
      b.vertices = 6;
      metal_font_flush(&b);
      assert([bound_state isEqual:@"sprite_fragment_a16-1"]);
      b.vertices = 6;
      metal_font_flush(&b);
      assert(builds == 4 && requests == 1 && updates == 5);
      complete(@"xmb_font_fragment-1");
      a.texture = [[[Atlas alloc] init] autorelease];
      assert(!metal_font_coverage_view(a.texture));
      family = MTLGPUFamilyApple2;
      a.coverage_view = metal_font_coverage_view(a.texture);
      ctx.stock[1] = @"stock HDR";
      a.vertices = 6;
      metal_font_flush(&a);
      assert(builds == 4 && [bound_state isEqual:@"stock HDR"]);
      assert([bound_texture isEqual:@"coverage"]);
      a.xmb_plastic = true;
      a.vertices = 6;
      metal_font_flush(&a);
      assert(bound_texture == a.texture && [bound_state isEqual:@"xmb_font_fragment-1"]);
      family = MTLGPUFamilyMac2;
      a.coverage_view = metal_font_coverage_view(a.texture);
      a.xmb_plastic = false;
      ctx.hdr_enabled = false;
      ctx.stock[1] = @"stock SDR";
      a.vertices = 6;
      metal_font_flush(&a);
      assert(builds == 4 && [bound_state isEqual:@"stock SDR"]);
      assert([bound_texture isEqual:@"coverage"]);
      assert([(id)metal_context_stock_shader(&ctx, VIDEO_SHADER_XMB_PLASTIC, false)
            isEqual:@"stock SDR"]);
      assert(requests == 2);
      complete(nil);
      assert([(id)metal_context_stock_shader(&ctx, VIDEO_SHADER_XMB_PLASTIC, true)
            isEqual:@"stock SDR"]);
      assert(requests == 2);
      ctx.hdr_enabled = true;
      ctx.stock[1] = @"stock HDR";
      assert([(id)metal_context_stock_shader(&ctx, VIDEO_SHADER_XMB_PLASTIC, true)
            isEqual:@"stock HDR"]);
      complete(@"plastic HDR");
      assert([(id)metal_context_stock_shader(&ctx, VIDEO_SHADER_XMB_PLASTIC, true)
            isEqual:@"plastic HDR"]);
      assert(requests == 3);
      {
         metal_views_t vs = {0};
         vs.context = &ctx;
         assert(!metal_media_pipeline(&vs, false));
         assert(!metal_media_pipeline(&vs, false));
         complete(@"SDR");
         assert([(id)metal_media_pipeline(&vs, false) isEqual:@"SDR"]);
         assert(!metal_media_pipeline(&vs, true));
         complete(nil);
         assert(!metal_media_pipeline(&vs, true));
         assert(requests == 5);
         [vs.media_pipeline[0] release];
         [vs.media_pipeline[1] release];
      }
      for (i = 0; i < 2; i++)
         for (j = 0; j < 2; j++)
            [ctx.plastic[i][j] release];
      for (i = 0; i < METAL_FONT_COUNT; i++)
         for (j = 0; j < 2; j++)
            [(id)ctx.font_states[i][j] release];
      [ctx.library release];
      puts("Metal font pipeline reuse and upload retry PASS");
   }
   return 0;
}
