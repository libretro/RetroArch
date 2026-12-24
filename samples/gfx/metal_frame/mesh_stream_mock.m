#import <Foundation/Foundation.h>
#include <assert.h>
#include <string.h>
/* DISPLAY_HEADER */
typedef struct { float v[4]; } vector_float4;
typedef struct { vector_float4 columns[4]; } matrix_float4x4;
static vector_float4 simd_make_float4(float a, float b, float c, float d)
{ vector_float4 v = { { a, b, c, d } }; return v; }
@protocol MTLRenderPipelineState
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
{ @public NSMutableArray *stores; MeshEncoder *encoder; BOOL refuse; MeshBlit *blit; struct mesh_viewport vp; }
- (id<MTLRenderCommandEncoder>)rce;
- (BOOL)hdrEnabled;
- (MeshContext *)blitCommandBuffer;
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (struct mesh_viewport *)viewport;
- (bool)allocRange:(BufferRange *)range length:(NSUInteger)length;
- (void)resetRenderViewport:(unsigned)v;
- (void)drawQuadX:(float)x y:(float)y w:(float)w h:(float)h r:(float)r g:(float)g b:(float)b a:(float)a;
@end
@implementation MeshContext
- (id)init { if ((self = [super init])) { stores = [NSMutableArray new]; encoder = [MeshEncoder new]; blit = [MeshBlit new]; vp.full_dims = VIDEO_SCALE_PACK(640, 480); } return self; }
- (void)dealloc { [stores release]; [encoder release]; [blit release]; [super dealloc]; }
- (id<MTLRenderCommandEncoder>)rce { return encoder; }
- (BOOL)hdrEnabled { return NO; }
- (MeshContext *)blitCommandBuffer { return self; }
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { return blit; }
- (struct mesh_viewport *)viewport { return &vp; }
- (bool)allocRange:(BufferRange *)range length:(NSUInteger)length
{ if (refuse) return false; assert(length == 60 || length == 2048); MeshBuffer *b = [MeshBuffer new]; memset(b->bytes, 0xab, sizeof(b->bytes)); [stores addObject:b]; range->buffer = b; range->offset = 128; range->data = b->bytes + 128; [b release]; return true; }
- (void)resetRenderViewport:(unsigned)v { (void)v; }
- (void)drawQuadX:(float)x y:(float)y w:(float)w h:(float)h r:(float)r g:(float)g b:(float)b a:(float)a
{ (void)x; (void)y; (void)w; (void)h; (void)r; (void)g; (void)b; (void)a; }
@end
@interface MeshDisplay : NSObject
{
   MeshContext *_context;
   id _meshState, _meshStateF16, _musicState, _musicStateF16;
   BOOL _musicStateFailed;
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
- (BOOL)_initMusicState;
- (enum video_texture_update)updateMusicTexture:(Texture *)texture row:(unsigned)row pixels:(const void *)pixels;
- (int)_meshSlot:(const gfx_display_mesh_t *)mesh;
- (BOOL)drawMesh:(const gfx_display_mesh_t *)mesh mvp:(const float *)mvp texture:(uintptr_t)texture tint:(const float *)tint dims:(unsigned)video_dims;
@end
@implementation MeshDisplay
- (id)initWithContext:(MeshContext *)c { if ((self = [super init])) { _context = c; _meshState = c; } return self; }
- (Texture *)_whiteTexture { return nil; }
- (BOOL)_initMeshState { return NO; }
- (BOOL)_initMusicState { _musicState = _context; return YES; }
/* SHIPPING_MUSIC_UPLOAD */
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
   float mvp[16] = { [12] = 3, -1, 5, 2 }, tint[4] = { 1, 1, 1, 1 };
   MeshBuffer *first;
   uint8_t row[1936];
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
   memset(row, 0x37, sizeof(row));
   assert([display updateMusicTexture:texture row:255 pixels:row] == VIDEO_TEXTURE_UPDATE_DONE);
   memset(row, 0, sizeof(row));
   assert(context->blit->rows == 1 && context->blit->offset == 128);
   assert(context->blit->buffer->bytes[128] == 0x37 && context->blit->buffer->bytes[2063] == 0x37);
   context->refuse = YES;
   assert([display updateMusicTexture:texture row:0 pixels:row] == VIDEO_TEXTURE_UPDATE_DROPPED);
   assert([display updateMusicTexture:texture row:256 pixels:row] == VIDEO_TEXTURE_UPDATE_REFUSED);
   [texture release]; [display release]; [context release]; [pool drain];
   puts("PASS: shipping Metal mesh draw uses the offset frame lend and preserves queued geometry");
   return 0;
}
