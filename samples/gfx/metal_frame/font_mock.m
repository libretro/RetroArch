/* Exercise the shipping font pipeline cache and draw path without a Metal GPU. */
#import <Foundation/Foundation.h>
#include <assert.h>
#include <stdbool.h>

/* SHADERS */
enum { MTLPixelFormatBGRA8Unorm, MTLBlendFactorSourceAlpha,
   MTLBlendFactorOneMinusSourceAlpha, FONT_ATLAS_FORMAT_A16,
   BufferIndexUniforms, BufferIndexPositions, TextureIndexColor,
   SamplerIndexDraw, MTLPrimitiveTypeTriangle, TEXTURE_FILTER_LINEAR = 0 };
#define RARCH_AUTORELEASE_R(x) [(x) autorelease]
#define RARCH_STRUCT_ASSIGN(dst, src) ((dst) = [(id)(src) retain])
#define metal_context_sprite_vertex_descriptor(c) nil
#define metal_context_reset_viewport(c, v) ((void)0)

@protocol MTLRenderPipelineState
@end
@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
@property int pixelFormat, blendingEnabled, sourceAlphaBlendFactor, sourceRGBBlendFactor;
@property int destinationAlphaBlendFactor, destinationRGBBlendFactor;
@end
@interface MTLRenderPipelineDescriptor : NSObject
{
   id vertex, fragment;
   MTLRenderPipelineColorAttachmentDescriptor *attachments[1];
}
@property(assign) id label, vertexDescriptor, vertexFunction, fragmentFunction;
@property int sampleCount;
- (MTLRenderPipelineColorAttachmentDescriptor **)colorAttachments;
- (id)newFunctionWithName:(NSString *)name;
@end
@implementation MTLRenderPipelineDescriptor
@dynamic label, vertexDescriptor, sampleCount;
@synthesize vertexFunction = vertex, fragmentFunction = fragment;
- (void)setLabel:(id)label {}
- (void)setVertexDescriptor:(id)d {}
- (void)setSampleCount:(int)n {}
- (MTLRenderPipelineColorAttachmentDescriptor **)colorAttachments { return attachments; }
- (id)newFunctionWithName:(NSString *)name { return [name retain]; }
@end

typedef struct {
   MTLRenderPipelineDescriptor *library;
   id<MTLRenderPipelineState> font_states[METAL_FONT_COUNT][2];
   id states[1][2], states_f16[1][2];
   id samplers[1];
   bool hdr_enabled;
} metal_context_t;
static unsigned builds, uploads, updates;
static bool fail;
static id compile_state(MTLRenderPipelineDescriptor *psd, bool hdr)
{
   builds++;
   assert([psd.vertexFunction isEqual:@"sprite_vertex"]);
   return fail ? nil : [[NSString alloc] initWithFormat:@"%@-%d", psd.fragmentFunction, hdr];
}
#define metal_context_twin_f16(c, d) compile_state(d, true)
#define metal_context_sdr_state(c, d, e) ((void)(e), compile_state(d, false))
/* PIPELINE */

#define __IPHONE_OS_VERSION_MAX_ALLOWED 130000
enum { VIDEO_SHADER_STOCK_BLEND, MTLGPUFamilyApple2, MTLGPUFamilyMac2,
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

int main(void)
{
   @autoreleasepool {
      metal_context_t ctx = {0};
      atlas_t atlas = {0};
      metal_font_t a = {0}, b;
      unsigned i, j;
      ctx.library = [MTLRenderPipelineDescriptor new];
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
      assert([(id)ctx.font_states[METAL_FONT_PLASTIC][1] isEqual:@"xmb_font_fragment-1"]);
      assert(builds == 5 && updates == 4);
      a.texture = [[[Atlas alloc] init] autorelease];
      assert(!metal_font_coverage_view(a.texture));
      family = MTLGPUFamilyApple2;
      a.coverage_view = metal_font_coverage_view(a.texture);
      ctx.states_f16[0][1] = @"stock HDR";
      ctx.states[0][1] = @"stock SDR";
      a.vertices = 6;
      metal_font_flush(&a);
      assert(builds == 5 && [bound_state isEqual:@"stock HDR"]);
      assert([bound_texture isEqual:@"coverage"]);
      a.xmb_plastic = true;
      a.vertices = 6;
      metal_font_flush(&a);
      assert(bound_texture == a.texture && [bound_state isEqual:@"xmb_font_fragment-1"]);
      family = MTLGPUFamilyMac2;
      a.coverage_view = metal_font_coverage_view(a.texture);
      a.xmb_plastic = false;
      ctx.hdr_enabled = false;
      a.vertices = 6;
      metal_font_flush(&a);
      assert(builds == 5 && [bound_state isEqual:@"stock SDR"]);
      assert([bound_texture isEqual:@"coverage"]);
      for (i = 0; i < METAL_FONT_COUNT; i++)
         for (j = 0; j < 2; j++)
            [(id)ctx.font_states[i][j] release];
      [ctx.library release];
      puts("Metal font pipeline reuse and upload retry PASS");
   }
   return 0;
}
