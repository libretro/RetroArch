/* The consoles of a session on Metal: gfx/video_session_metal.m as it is,
 * on textures of plain memory. What each console hands over goes into its
 * own cell of the one the driver gets, and nothing is left retained. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define HAVE_METAL
#define HAVE_RUNAHEAD
#define HAVE_DYNAMIC
#include "Metal/Metal.h"

static unsigned failures, textures_alive, textures_made, copies, clears, commits;
#define CHECK(c, s) do { if (!(c)) { printf("FAIL: %s\n", s); failures++; } } while (0)

@implementation MTLTextureDescriptor
@synthesize width, height, usage, storageMode, pixelFormat;
+ (id)texture2DDescriptorWithPixelFormat:(MTLPixelFormat)format width:(NSUInteger)w
      height:(NSUInteger)h mipmapped:(BOOL)mipmapped
{
   MTLTextureDescriptor *td = [[self new] autorelease];
   CHECK(!mipmapped, "one level");
   td.width = w; td.height = h; td.pixelFormat = format;
   return td;
}
@end
@implementation MTLRenderPassColorAttachmentDescriptor
@synthesize texture, loadAction, storeAction, clearColor;
- (void)dealloc { [(id)texture release]; [super dealloc]; }
@end
@implementation MTLRenderPassDescriptor
- (id)init { if ((self = [super init])) one[0] = [MTLRenderPassColorAttachmentDescriptor new]; return self; }
- (void)dealloc { [one[0] release]; [super dealloc]; }
- (MTLRenderPassColorAttachmentDescriptor **)colorAttachments { return one; }
@end

@interface SessionTexture : NSObject <MTLTexture>
{ @public id gpu; NSUInteger w, h; MTLPixelFormat kind; unsigned *pixels; NSString *label; }
@end
@implementation SessionTexture
@synthesize label;
- (id<MTLDevice>)device { return gpu; }
- (NSUInteger)width { return w; }
- (NSUInteger)height { return h; }
- (MTLPixelFormat)pixelFormat { return kind; }
- (void)dealloc { textures_alive--; free(pixels); [super dealloc]; }
@end
static SessionTexture *texture_new(id gpu, NSUInteger w, NSUInteger h, MTLPixelFormat kind, unsigned colour)
{
   SessionTexture *t = [SessionTexture new];
   NSUInteger i;
   t->gpu = gpu; t->w = w; t->h = h; t->kind = kind;
   t->pixels = (unsigned *)malloc(w * h * sizeof(unsigned));
   for (i = 0; i < w * h; i++)
      t->pixels[i] = colour + (unsigned)i;
   textures_alive++;
   return t;
}
@interface SessionDevice : NSObject <MTLDevice>
@end
@implementation SessionDevice
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)td
{
   CHECK(td.storageMode == MTLStorageModePrivate, "the GPU's own memory");
   CHECK(td.usage == (MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget), "sampled and cleared");
   textures_made++;
   return texture_new(self, td.width, td.height, td.pixelFormat, 0xEE000000u);
}
@end
/* Runs what it is told at once: a queue runs in the order of commits, and
 * there is one here */
@interface SessionQueue : NSObject <MTLCommandQueue, MTLCommandBuffer, MTLRenderCommandEncoder, MTLBlitCommandEncoder>
{ @public id gpu; unsigned open; NSString *label; }
@end
@implementation SessionQueue
@synthesize label;
- (id<MTLCommandBuffer>)commandBuffer { return self; }
- (void)commit { CHECK(!open, "encoders are ended"); commits++; }
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)pass
{
   MTLRenderPassColorAttachmentDescriptor *c = pass.colorAttachments[0];
   SessionTexture *t = (SessionTexture *)c.texture;
   CHECK(c.loadAction == MTLLoadActionClear && c.storeAction == MTLStoreActionStore, "a clear that is kept");
   CHECK(t->gpu == gpu, "on its own device");
   memset(t->pixels, 0, t->w * t->h * sizeof(unsigned));
   clears++; open++;
   return self;
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder { open++; return self; }
- (void)endEncoding { open--; }
- (void)copyFromTexture:(id<MTLTexture>)a sourceSlice:(NSUInteger)as sourceLevel:(NSUInteger)al
      sourceOrigin:(MTLOrigin)ao sourceSize:(MTLSize)size toTexture:(id<MTLTexture>)b
      destinationSlice:(NSUInteger)bs destinationLevel:(NSUInteger)bl destinationOrigin:(MTLOrigin)bo
{
   SessionTexture *s = (SessionTexture *)a, *d = (SessionTexture *)b;
   NSUInteger y;
   bool ok = !as && !al && !bs && !bl && size.width && size.height && size.depth == 1
      && s->gpu == gpu && d->gpu == gpu && s->kind == d->kind
      && ao.x + size.width <= s->w && ao.y + size.height <= s->h
      && bo.x + size.width <= d->w && bo.y + size.height <= d->h;
   CHECK(ok, "a copy that Metal takes");
   if (ok)
      for (y = 0; y < size.height; y++)
         memcpy(d->pixels + (bo.y + y) * d->w + bo.x, s->pixels + (ao.y + y) * s->w + ao.x, size.width * sizeof(unsigned));
   copies++;
}
@end

#include "gfx/video_session_metal.m"

static video_driver_state_t state;
video_driver_state_t *video_state_get_ptr(void) { return &state; }
static unsigned errors;
void RARCH_ERR(const char *fmt, ...) { (void)fmt; errors++; }

static SessionTexture *handed;
static unsigned hands;
static void driver_set_texture(void *handle, void *texture)
{ CHECK(handle == &hands, "the driver's handle"); handed = (SessionTexture *)texture; hands++; }
static unsigned driver_index(void *handle) { (void)handle; return 7; }

static unsigned at(unsigned x, unsigned y) { return handed->pixels[y * handed->w + x]; }
static bool cell(unsigned k, const SessionTexture *t, unsigned w, unsigned h)
{
   unsigned x, y, ox = VIDEO_POS_X(state.session_origins[k]), oy = VIDEO_POS_Y(state.session_origins[k]);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
         if (at(ox + x, oy + y) != t->pixels[y * t->w + x])
            return false;
   return true;
}
static const struct retro_hw_render_interface_metal *console(unsigned k, struct retro_hw_render_interface_metal *driver)
{
   return (const struct retro_hw_render_interface_metal *)
      video_session_metal_interface(k, (const struct retro_hw_render_interface *)driver);
}
static void present(unsigned k, const struct retro_hw_render_interface_metal *core, SessionTexture *t, unsigned w, unsigned h)
{
   core->set_texture(core->handle, t);
   state.session_frames[k].data   = RETRO_HW_FRAME_BUFFER_VALID;
   state.session_frames[k].width  = w;
   state.session_frames[k].height = h;
   video_session_metal_staged(k);
}

int main(void)
{
   NSAutoreleasePool *pool = [NSAutoreleasePool new];
   SessionDevice *gpu      = [SessionDevice new], *other = [SessionDevice new];
   SessionQueue *queue     = [SessionQueue new], *other_queue = [SessionQueue new];
   SessionTexture *a       = texture_new(gpu, 8, 6, MTLPixelFormatBGRA8Unorm, 0x1000);
   SessionTexture *b       = texture_new(gpu, 8, 6, MTLPixelFormatBGRA8Unorm, 0x2000);
   SessionTexture *b2      = texture_new(gpu, 12, 9, MTLPixelFormatBGRA8Unorm, 0x3000);
   SessionTexture *odd     = texture_new(gpu, 8, 6, MTLPixelFormatRGBA16Float, 0x4000);
   SessionTexture *moved   = texture_new(other, 8, 6, MTLPixelFormatBGRA8Unorm, 0x5000);
   struct retro_hw_render_interface_metal driver, none;
   const struct retro_hw_render_interface_metal *core[2], *held;
   unsigned made;

   queue->gpu = gpu; other_queue->gpu = other;
   memset(&driver, 0, sizeof(driver));
   none                       = driver;
   driver.interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   driver.interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   driver.handle              = &hands;
   driver.device              = gpu;
   driver.command_queue       = queue;
   driver.set_texture         = driver_set_texture;
   driver.get_sync_index      = driver_index;
   none.interface_type        = RETRO_HW_RENDER_INTERFACE_VULKAN;
   state.session_consoles     = 2;
   state.session_frame_dims   = VIDEO_SCALE_PACK(16, 6);
   state.session_cell_dims    = VIDEO_SCALE_PACK(8, 6);
   state.session_origins[1]   = VIDEO_POS_PACK(8, 0);

   CHECK(!video_session_metal_compose(3, true), "nothing without a driver");
   CHECK(!console(0, &none) && !console(0, NULL) && !console(VIDEO_SESSION_CONSOLES, &driver), "no other interface");
   core[0] = console(0, &driver);
   core[1] = console(1, &driver);
   CHECK(core[0] && core[1] && core[0] != core[1] && core[0]->handle != core[1]->handle, "one for each console");
   CHECK(console(0, &driver) == core[0], "the same one each time");
   CHECK(core[1]->device == gpu && core[1]->command_queue == queue, "on the driver's device and queue");
   CHECK(core[1]->get_sync_index_mask(core[1]->handle) == 7, "three indices");
   CHECK(!video_session_metal_compose(3, true) && !commits, "nothing before a picture");

   /* Only the first has drawn: its picture, and black */
   present(0, core[0], a, 8, 6);
   CHECK(core[0]->get_sync_index(core[0]->handle) == 1 && !core[1]->get_sync_index(core[1]->handle),
         "each has an index of its own");
   CHECK(video_session_metal_compose(1, false) && hands == 1 && clears == 1, "a new frame is cleared");
   CHECK(cell(0, a, 8, 6) && !at(8, 0) && !at(15, 5), "one picture and black");
   present(1, core[1], b, 8, 6);
   CHECK(video_session_metal_compose(2, false) && clears == 1 && copies == 2, "only what is new is copied");
   CHECK(cell(0, a, 8, 6) && cell(1, b, 8, 6), "both, each in its cell");
   /* a texture is held for as long as it can be read again */
   CHECK([a retainCount] == 2, "the one handed over is kept");
   CHECK(video_session_metal_compose(0, true) && copies == 4 && cell(0, a, 8, 6) && cell(1, b, 8, 6), "all of them again");

   /* Larger than its cell, and said to be larger than it is */
   present(1, core[1], b2, 12, 9);
   CHECK(video_session_metal_compose(2, false) && cell(1, b2, 8, 6) && cell(0, a, 8, 6), "a cell keeps to itself");
   CHECK([b retainCount] == 1, "the one before is let go");
   present(1, core[1], b, 100, 100);
   CHECK(video_session_metal_compose(2, false) && cell(1, b, 8, 6), "no more than there is");
   CHECK(core[1]->get_sync_index(core[1]->handle) == 0, "the index comes round");

   /* Another map */
   made = textures_made;
   state.session_frame_dims = VIDEO_SCALE_PACK(8, 12);
   state.session_origins[1] = VIDEO_POS_PACK(0, 6);
   CHECK(video_session_metal_compose(0, true) && textures_made == made + 1 && handed->w == 8 && handed->h == 12,
         "a frame of another size");
   CHECK(cell(0, a, 8, 6) && cell(1, b, 8, 6), "with everything in it");
   CHECK(video_session_metal_compose(3, false) && textures_made == made + 1, "made once");

   /* A format that cannot be copied, and no texture */
   present(1, core[1], odd, 8, 6);
   video_session_metal_compose(2, false);
   CHECK(video_session_metal_compose(2, false) && errors == 1 && cell(1, b, 8, 6), "said once, and left out");
   core[1]->set_texture(core[1]->handle, NULL);
   CHECK(video_session_metal_compose(2, false) && cell(1, b, 8, 6), "withdrawn");
   CHECK(!video_session_metal_refresh(1, (const struct retro_hw_render_interface *)&driver), "a restart on the same GPU");

   /* Back on another GPU: good until asked for again */
   held                 = core[1];
   driver.device        = other;
   driver.command_queue = other_queue;
   CHECK(video_session_metal_refresh(1, (const struct retro_hw_render_interface *)&driver), "a restart on another one");
   CHECK(held->device == gpu && held->command_queue == queue, "what it holds is still the first");
   CHECK(console(0, &driver) == core[0] && core[0]->device == other && [a retainCount] == 1, "then the other");
   CHECK(held->device == gpu, "each when it asks");
   CHECK(console(1, &driver) == held && held->device == other
         && !video_session_metal_refresh(1, (const struct retro_hw_render_interface *)&driver), "and settled");
   present(0, core[0], moved, 8, 6);
   CHECK(video_session_metal_compose(1, false) && handed->gpu == other && cell(0, moved, 8, 6) && !at(0, 6),
         "a frame on the other GPU");

   video_session_metal_free();
   core[0]->set_texture(core[0]->handle, NULL);
   CHECK(!video_session_metal_compose(3, true), "nothing after the end");
   [a release]; [b release]; [b2 release]; [odd release]; [moved release];
   [pool release];
   CHECK(!textures_alive, "every texture is let go");
   [gpu release]; [other release]; [queue release]; [other_queue release];
   if (!failures)
      printf("Metal session consoles: cells, reuse, another map, another GPU and release\n");
   return failures ? 1 : 0;
}
