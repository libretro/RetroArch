#import <Foundation/Foundation.h>
#include <assert.h>
#include <string.h>
/* DISPLAY_HEADER */
typedef struct { float v[4]; } vector_float4;
typedef struct { vector_float4 columns[4]; } matrix_float4x4;
static vector_float4 simd_make_float4(float a, float b, float c, float d)
{ vector_float4 v = { { a, b, c, d } }; return v; }
@protocol MTLRenderPipelineState <NSObject>
@end
typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { NSUInteger x, y, z; } MTLOrigin;
static MTLSize MTLSizeMake(NSUInteger w, NSUInteger h, NSUInteger d) { MTLSize s = {w,h,d}; return s; }
static MTLOrigin MTLOriginMake(NSUInteger x, NSUInteger y, NSUInteger z) { MTLOrigin s = {x,y,z}; return s; }
enum { MTLPixelFormatBGRA8Unorm, MTLPixelFormatRGBA8Unorm };
typedef unsigned MTLPrimitiveType;
enum { MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeTriangle,
   MTLIndexTypeUInt16, BufferIndexUniforms, BufferIndexPositions,
   TextureIndexColor, SamplerIndexDraw, kFullscreenViewport };
typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
@interface MeshBuffer : NSObject { @public unsigned char bytes[4096]; }
@end
@implementation MeshBuffer
@end
typedef struct { void *data; NSUInteger offset; id buffer; } BufferRange;
@interface Texture : NSObject
- (Texture *)texture;
- (unsigned)pixelFormat;
- (NSUInteger)width;
- (NSUInteger)height;
- (id)sampler;
@end
@implementation Texture
- (Texture *)texture { return self; }
- (unsigned)pixelFormat { return MTLPixelFormatBGRA8Unorm; }
- (NSUInteger)width { return 484; }
- (NSUInteger)height { return 256; }
- (id)sampler { return self; }
@end
@protocol MTLBlitCommandEncoder
- (void)copyFromBuffer:(MeshBuffer *)buffer sourceOffset:(NSUInteger)offset sourceBytesPerRow:(NSUInteger)pitch sourceBytesPerImage:(NSUInteger)bytes sourceSize:(MTLSize)size toTexture:(Texture *)texture destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)origin;
- (void)endEncoding;
@end
@interface MeshBlit : NSObject <MTLBlitCommandEncoder> { @public MeshBuffer *buffer; NSUInteger offset; unsigned rows; }
@end
@implementation MeshBlit
- (void)copyFromBuffer:(MeshBuffer *)b sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)pitch sourceBytesPerImage:(NSUInteger)bytes sourceSize:(MTLSize)size toTexture:(Texture *)texture destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)origin
{ assert(pitch == 2048 && bytes == 2048 && size.width == 484 && size.height == 1 && texture && !slice && !level && origin.y < 256); buffer=b; offset=o; rows++; }
- (void)endEncoding {}
@end
@protocol MTLRenderCommandEncoder
- (void)setViewport:(MTLViewport)v;
- (void)setScissorRect:(unsigned)s;
- (void)setRenderPipelineState:(id)s;
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(unsigned)i;
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(unsigned)i;
- (void)setFragmentTexture:(id)t atIndex:(unsigned)i;
- (void)setFragmentSamplerState:(id)s atIndex:(unsigned)i;
- (void)setVertexTexture:(id)t atIndex:(unsigned)i;
- (void)setVertexSamplerState:(id)s atIndex:(unsigned)i;
- (void)drawIndexedPrimitives:(MTLPrimitiveType)p indexCount:(unsigned)n indexType:(unsigned)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o;
- (void)drawPrimitives:(MTLPrimitiveType)p vertexStart:(unsigned)s vertexCount:(unsigned)n;
@end
@interface MeshEncoder : NSObject <MTLRenderCommandEncoder>
{ @public id buffer; NSUInteger offset; unsigned draws; }
@end
@implementation MeshEncoder
- (void)setViewport:(MTLViewport)v { assert(v.width == 640 && v.height == 480); }
- (void)setScissorRect:(unsigned)s { (void)s; }
- (void)setRenderPipelineState:(id)s { assert(s); }
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(unsigned)i {
   const matrix_float4x4 *m = (const matrix_float4x4 *)p;
   assert(i == BufferIndexUniforms && n == 80);
   assert(m->columns[3].v[0] == 4 && m->columns[3].v[1] == -4);
   assert(m->columns[3].v[2] == 5 && m->columns[3].v[3] == 2);
}
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(unsigned)i { (void)i; buffer = b; offset = o; }
- (void)setFragmentTexture:(id)t atIndex:(unsigned)i { (void)i; assert(t); }
- (void)setFragmentSamplerState:(id)s atIndex:(unsigned)i { (void)i; assert(s); }
- (void)setVertexTexture:(id)t atIndex:(unsigned)i { (void)i; assert(t); }
- (void)setVertexSamplerState:(id)s atIndex:(unsigned)i { (void)i; assert(s); }
- (void)drawIndexedPrimitives:(MTLPrimitiveType)p indexCount:(unsigned)n indexType:(unsigned)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o
{ (void)p; (void)n; (void)t; (void)b; (void)o; assert(0); }
- (void)drawPrimitives:(MTLPrimitiveType)p vertexStart:(unsigned)s vertexCount:(unsigned)n { assert(p == MTLPrimitiveTypeTriangle && !s && n == 3); draws++; }
@end
struct mesh_viewport { unsigned full_dims; };
@interface MeshContext : NSObject
{ @public NSMutableArray *stores; MeshEncoder *encoder; BOOL refuse, hdr_enabled; MeshBlit *blit; struct mesh_viewport viewport; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
@end
@implementation MeshContext
- (id)init { if ((self = [super init])) { stores = [NSMutableArray new]; encoder = [MeshEncoder new]; blit = [MeshBlit new]; viewport.full_dims = VIDEO_SCALE_PACK(640, 480); } return self; }
- (void)dealloc { [stores release]; [encoder release]; [blit release]; [super dealloc]; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return blit; }
@end
typedef MeshContext metal_context_t;
static id<MTLRenderCommandEncoder> metal_context_rce(metal_context_t *context) { return context->encoder; }
static MeshContext *metal_context_blit_command_buffer(metal_context_t *context) { return context; }
static bool metal_context_alloc_range(metal_context_t *context, BufferRange *range, NSUInteger length)
{ if (context->refuse) return false; assert(length == 60 || length == 2048); MeshBuffer *b = [MeshBuffer new]; memset(b->bytes, 0xab, sizeof(b->bytes)); [context->stores addObject:b]; range->buffer = b; range->offset = 128; range->data = b->bytes + 128; [b release]; return true; }
/* PIPELINE_RESULT */
typedef struct
{
   metal_context_t *context;
   RArchMetalRenderPipeline *mesh_pipeline[2];
   id mesh_vbo[4], mesh_ibo[4];
   uint64_t mesh_last[4], mesh_draws;
   struct { matrix_float4x4 projectionMatrix; } uniforms;
   unsigned scissor;
   bool scissor_on;
} metal_display_t;
static Texture *metal_display_white(metal_display_t *disp) { (void)disp; return nil; }
#define RARCH_AUTORELEASE_R(x) [(x) autorelease]
#define RARCH_STRUCT_ASSIGN(dst, src) do { (dst) = [(src) retain]; } while (0)
typedef NSObject MTLRenderPipelineDescriptor;
static unsigned requests;
static MTLRenderPipelineDescriptor *metal_mesh_descriptor(metal_context_t *ctx, bool music)
{
   assert(music == (requests != 0));
   return ctx;
}
static void metal_compile_render_pipeline(metal_context_t *ctx,
      RArchMetalRenderPipeline *result, MTLRenderPipelineDescriptor *psd)
{
   assert(ctx == psd && !result->ready);
   requests++;
}
static void finish_pipeline(RArchMetalRenderPipeline *result, id state)
{
   result->state = [state retain];
   __atomic_store_n(&result->ready, true, __ATOMIC_RELEASE);
}
/* MESH_PREPARE */
/* SHIPPING_MUSIC_UPLOAD */
static int metal_display_mesh_slot(metal_display_t *disp, const gfx_display_mesh_t *mesh) { (void)disp; (void)mesh; return -1; }
/* SHIPPING_MESH_DRAW */
static unsigned writes;
static bool short_write;
static unsigned mesh_write(void *user, gfx_display_mesh_vertex_t *out)
{ unsigned i; assert(user == &writes); writes++; for (i = 0; i < 3; i++) { memset(&out[i], 0, sizeof(out[i])); out[i].x = (float)writes; } return short_write ? 0 : 3; }
int main(void)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   MeshContext *context = [MeshContext new];
   metal_display_t display;
   Texture *texture = [Texture new];
   gfx_display_mesh_stream_t stream = { mesh_write, &writes, 3 };
   gfx_display_mesh_t mesh;
   float mvp[16] = { [12] = 3, -1, 5, 2 }, tint[4] = { 1, 1, 1, 1 };
   MeshBuffer *first;
   uint8_t row[1936];
   memset(&display, 0, sizeof(display)); display.context = context;
   memset(&mesh, 0, sizeof(mesh)); mesh.vertices = (gfx_display_mesh_vertex_t*)&stream; mesh.vertex_count = 3;
   assert(!metal_display_draw_mesh(&display, &mesh, mvp, (uintptr_t)texture, tint, VIDEO_SCALE_PACK(640, 480)));
   assert(!writes && requests == 1 && !context->encoder->draws);
   finish_pipeline(display.mesh_pipeline[0], context);
   assert(metal_display_draw_mesh(&display, &mesh, mvp, (uintptr_t)texture, tint, VIDEO_SCALE_PACK(640, 480)));
   first = context->encoder->buffer;
   assert(context->encoder->offset == 128 && context->encoder->draws == 1);
   assert(first->bytes[127] == 0xab && first->bytes[188] == 0xab);
   assert(metal_display_draw_mesh(&display, &mesh, mvp, (uintptr_t)texture, tint, VIDEO_SCALE_PACK(640, 480)));
   assert(((gfx_display_mesh_vertex_t *)(first->bytes + 128))->x == 1.0f);
   context->refuse = YES;
   assert(!metal_display_draw_mesh(&display, &mesh, mvp, (uintptr_t)texture, tint, VIDEO_SCALE_PACK(640, 480)) && writes == 2);
   context->refuse = NO; short_write = true;
   assert(!metal_display_draw_mesh(&display, &mesh, mvp, (uintptr_t)texture, tint, VIDEO_SCALE_PACK(640, 480)) && context->encoder->draws == 2);
   memset(row, 0x37, sizeof(row));
   assert(metal_display_update_music(&display, texture, 255, row) == VIDEO_TEXTURE_UPDATE_DROPPED);
   assert(metal_display_update_music(&display, texture, 255, row) == VIDEO_TEXTURE_UPDATE_DROPPED);
   assert(requests == 2 && !context->blit->rows);
   finish_pipeline(display.mesh_pipeline[1], context);
   assert(metal_display_update_music(&display, texture, 255, row) == VIDEO_TEXTURE_UPDATE_DONE);
   memset(row, 0, sizeof(row));
   assert(context->blit->rows == 1 && context->blit->offset == 128);
   assert(context->blit->buffer->bytes[128] == 0x37 && context->blit->buffer->bytes[2063] == 0x37);
   context->refuse = YES;
   assert(metal_display_update_music(&display, texture, 0, row) == VIDEO_TEXTURE_UPDATE_DROPPED);
   assert(metal_display_update_music(&display, texture, 256, row) == VIDEO_TEXTURE_UPDATE_REFUSED);
   [display.mesh_pipeline[0] release];
   [display.mesh_pipeline[1] release];
   display.mesh_pipeline[1] = nil;
   assert(metal_mesh_prepare(&display, true) == VIDEO_TEXTURE_UPDATE_DROPPED);
   finish_pipeline(display.mesh_pipeline[1], nil);
   assert(metal_mesh_prepare(&display, true) == VIDEO_TEXTURE_UPDATE_REFUSED && requests == 3);
   [display.mesh_pipeline[1] release];
   [texture release]; [context release]; [pool drain];
   puts("PASS: shipping Metal mesh draw uses the offset frame lend and preserves queued geometry");
   return 0;
}
