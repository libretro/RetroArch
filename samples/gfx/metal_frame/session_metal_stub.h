/* <Metal/Metal.h> for session_mock.m: what a session's compositor uses */
#ifndef SESSION_METAL_STUB_H
#define SESSION_METAL_STUB_H
#include <Foundation/Foundation.h>
typedef enum { MTLPixelFormatInvalid = 0, MTLPixelFormatBGRA8Unorm = 80, MTLPixelFormatRGBA16Float = 115 } MTLPixelFormat;
enum { MTLStorageModePrivate = 2 };
enum { MTLTextureUsageShaderRead = 1, MTLTextureUsageRenderTarget = 4 };
enum { MTLLoadActionClear = 2, MTLStoreActionStore = 1 };
typedef struct { NSUInteger x, y, z; } MTLOrigin;
typedef struct { NSUInteger width, height, depth; } MTLSize;
typedef struct { double red, green, blue, alpha; } MTLClearColor;
#define MTLOriginMake(x, y, z)       ((MTLOrigin){ (x), (y), (z) })
#define MTLSizeMake(w, h, d)         ((MTLSize){ (w), (h), (d) })
#define MTLClearColorMake(r, g, b, a) ((MTLClearColor){ (r), (g), (b), (a) })
@protocol MTLDevice;
@protocol MTLTexture <NSObject>
@property(nonatomic, retain) NSString *label;
- (id<MTLDevice>)device;
- (NSUInteger)width;
- (NSUInteger)height;
- (MTLPixelFormat)pixelFormat;
@end
@interface MTLTextureDescriptor : NSObject
{ NSUInteger width, height, usage, storageMode; MTLPixelFormat pixelFormat; }
@property(nonatomic) NSUInteger width, height, usage, storageMode;
@property(nonatomic) MTLPixelFormat pixelFormat;
+ (id)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)format width:(NSUInteger)w
      height:(NSUInteger)h mipmapped:(BOOL)mipmapped;
@end
@protocol MTLDevice <NSObject>
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)td;
@end
@interface MTLRenderPassColorAttachmentDescriptor : NSObject
{ id<MTLTexture> texture; NSUInteger loadAction, storeAction; MTLClearColor clearColor; }
@property(nonatomic, retain) id<MTLTexture> texture;
@property(nonatomic) NSUInteger loadAction, storeAction;
@property(nonatomic) MTLClearColor clearColor;
@end
/* Without the runtime's subscripts, an array */
@interface MTLRenderPassDescriptor : NSObject
{ MTLRenderPassColorAttachmentDescriptor *one[1]; }
- (MTLRenderPassColorAttachmentDescriptor **)colorAttachments;
@end
@protocol MTLRenderCommandEncoder <NSObject>
- (void)endEncoding;
@end
@protocol MTLBlitCommandEncoder <NSObject>
- (void)copyFromTexture:(id<MTLTexture>)a sourceSlice:(NSUInteger)as sourceLevel:(NSUInteger)al
      sourceOrigin:(MTLOrigin)ao sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)b
      destinationSlice:(NSUInteger)bs destinationLevel:(NSUInteger)bl destinationOrigin:(MTLOrigin)bo;
- (void)endEncoding;
@end
@protocol MTLCommandBuffer <NSObject>
@property(nonatomic, retain) NSString *label;
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)pass;
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (void)commit;
@end
@protocol MTLCommandQueue <NSObject>
- (id<MTLCommandBuffer>)commandBuffer;
@end
#endif
