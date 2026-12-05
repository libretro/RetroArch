#import <Foundation/Foundation.h>
#include <assert.h>
#include <string.h>
/* DISPLAY_HEADER */
typedef struct { float m[16]; } matrix_float4x4;
typedef struct { float v[4]; } vector_float4;
static matrix_float4x4 make_matrix_float4x4(const float *m)
{ matrix_float4x4 v; memcpy(v.m, m, sizeof(v.m)); return v; }
static matrix_float4x4 simd_mul(matrix_float4x4 a, matrix_float4x4 b) { (void)b; return a; }
static vector_float4 simd_make_float4(float a, float b, float c, float d)
{ vector_float4 v = { { a, b, c, d } }; return v; }
typedef unsigned MTLPrimitiveType;
enum { MTLPrimitiveTypeTriangleStrip, MTLPrimitiveTypeTriangle,
   MTLIndexTypeUInt16, BufferIndexUniforms, BufferIndexPositions,
   TextureIndexColor, SamplerIndexDraw, kFullscreenViewport };
typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
@interface MeshBuffer : NSObject { @public unsigned char bytes[256]; }
@end
@implementation MeshBuffer
@end
typedef struct { void *data; NSUInteger offset; id buffer; } BufferRange;
@interface Texture : NSObject
- (id)texture;
- (id)sampler;
@end
@implementation Texture
- (id)texture { return self; }
- (id)sampler { return self; }
@end
@protocol MTLRenderCommandEncoder
- (void)setViewport:(MTLViewport)v;
- (void)setScissorRect:(unsigned)s;
- (void)setRenderPipelineState:(id)s;
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(unsigned)i;
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(unsigned)i;
- (void)setFragmentTexture:(id)t atIndex:(unsigned)i;
- (void)setFragmentSamplerState:(id)s atIndex:(unsigned)i;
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
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(unsigned)i { (void)i; assert(p && n); }
- (void)setVertexBuffer:(id)b offset:(NSUInteger)o atIndex:(unsigned)i { (void)i; buffer = b; offset = o; }
- (void)setFragmentTexture:(id)t atIndex:(unsigned)i { (void)i; assert(t); }
- (void)setFragmentSamplerState:(id)s atIndex:(unsigned)i { (void)i; assert(s); }
- (void)drawIndexedPrimitives:(MTLPrimitiveType)p indexCount:(unsigned)n indexType:(unsigned)t indexBuffer:(id)b indexBufferOffset:(NSUInteger)o
{ (void)p; (void)n; (void)t; (void)b; (void)o; assert(0); }
- (void)drawPrimitives:(MTLPrimitiveType)p vertexStart:(unsigned)s vertexCount:(unsigned)n { assert(p == MTLPrimitiveTypeTriangle && !s && n == 3); draws++; }
@end
struct mesh_viewport { unsigned full_dims; };
@interface MeshContext : NSObject
{ @public NSMutableArray *stores; MeshEncoder *encoder; BOOL refuse; struct mesh_viewport vp; }
- (id<MTLRenderCommandEncoder>)rce;
- (BOOL)hdrEnabled;
- (struct mesh_viewport *)viewport;
- (bool)allocRange:(BufferRange *)range length:(NSUInteger)length;
- (void)resetRenderViewport:(unsigned)v;
- (void)drawQuadX:(float)x y:(float)y w:(float)w h:(float)h r:(float)r g:(float)g b:(float)b a:(float)a;
@end
@implementation MeshContext
- (id)init { if ((self = [super init])) { stores = [NSMutableArray new]; encoder = [MeshEncoder new]; vp.full_dims = VIDEO_SCALE_PACK(640, 480); } return self; }
- (void)dealloc { [stores release]; [encoder release]; [super dealloc]; }
- (id<MTLRenderCommandEncoder>)rce { return encoder; }
- (BOOL)hdrEnabled { return NO; }
- (struct mesh_viewport *)viewport { return &vp; }
- (bool)allocRange:(BufferRange *)range length:(NSUInteger)length
{ if (refuse) return false; assert(length == 60); MeshBuffer *b = [MeshBuffer new]; memset(b->bytes, 0xab, sizeof(b->bytes)); [stores addObject:b]; range->buffer = b; range->offset = 128; range->data = b->bytes + 128; [b release]; return true; }
- (void)resetRenderViewport:(unsigned)v { (void)v; }
- (void)drawQuadX:(float)x y:(float)y w:(float)w h:(float)h r:(float)r g:(float)g b:(float)b a:(float)a
{ (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b; (void)a; }
@end
@interface MeshDisplay : NSObject
{
   MeshContext *_context;
   id _meshState, _meshStateF16;
   BOOL _meshStateFailed, _clearNextRender, _useScissorRect;
   unsigned _scissorRect;
   id _meshVbo[4], _meshIbo[4];
   uint64_t _meshLast[4], _meshDraws;
   struct { matrix_float4x4 projectionMatrix; } _uniforms;
   struct { float red, green, blue, alpha; } _clearColor;
}
- (id)initWithContext:(MeshContext *)c;
- (Texture *)_whiteTexture;
- (BOOL)_initMeshState;
- (int)_meshSlot:(const gfx_display_mesh_t *)mesh;
- (BOOL)drawMesh:(const gfx_display_mesh_t *)mesh mvp:(const float *)mvp texture:(uintptr_t)texture tint:(const float *)tint dims:(unsigned)video_dims;
@end
@implementation MeshDisplay
- (id)initWithContext:(MeshContext *)c { if ((self = [super init])) { _context = c; _meshState = c; } return self; }
- (Texture *)_whiteTexture { return nil; }
- (BOOL)_initMeshState { return NO; }
- (int)_meshSlot:(const gfx_display_mesh_t *)mesh { (void)mesh; return -1; }
/* SHIPPING_MESH_DRAW */
@end
static unsigned writes;
static bool short_write;
static unsigned mesh_write(void *user, gfx_display_mesh_vertex_t *out)
{ unsigned i; assert(user == &writes); writes++; for (i = 0; i < 3; i++) { memset(&out[i], 0, sizeof(out[i])); out[i].x = (float)writes; } return short_write ? 0 : 3; }
int main(void)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   MeshContext *context = [MeshContext new];
   MeshDisplay *display = [[MeshDisplay alloc] initWithContext:context];
   Texture *texture = [Texture new];
   gfx_display_mesh_stream_t stream = { mesh_write, &writes, 3 };
   gfx_display_mesh_t mesh;
   float mvp[16] = { 0 }, tint[4] = { 1, 1, 1, 1 };
   MeshBuffer *first;
   memset(&mesh, 0, sizeof(mesh)); mesh.vertices = (gfx_display_mesh_vertex_t*)&stream; mesh.vertex_count = 3;
   assert([display drawMesh:&mesh mvp:mvp texture:(uintptr_t)texture tint:tint dims:VIDEO_SCALE_PACK(640, 480)]);
   first = context->encoder->buffer;
   assert(context->encoder->offset == 128 && context->encoder->draws == 1);
   assert(first->bytes[127] == 0xab && first->bytes[188] == 0xab);
   assert([display drawMesh:&mesh mvp:mvp texture:(uintptr_t)texture tint:tint dims:VIDEO_SCALE_PACK(640, 480)]);
   assert(((gfx_display_mesh_vertex_t *)(first->bytes + 128))->x == 1.0f);
   context->refuse = YES;
   assert(![display drawMesh:&mesh mvp:mvp texture:(uintptr_t)texture tint:tint dims:VIDEO_SCALE_PACK(640, 480)] && writes == 2);
   context->refuse = NO; short_write = true;
   assert(![display drawMesh:&mesh mvp:mvp texture:(uintptr_t)texture tint:tint dims:VIDEO_SCALE_PACK(640, 480)] && context->encoder->draws == 2);
   [texture release]; [display release]; [context release]; [pool drain];
   puts("PASS: shipping Metal mesh draw uses the offset frame lend and preserves queued geometry");
   return 0;
}
