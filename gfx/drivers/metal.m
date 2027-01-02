/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018      - Stuart Carnie
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <Foundation/Foundation.h>
#include "../../apple_runtime.h"
#include <Metal/Metal.h>
#include <MetalKit/MetalKit.h>
#include <CoreVideo/CoreVideo.h>
#include <QuartzCore/QuartzCore.h>

#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <memory.h>
#include <string.h>

#include <simd/simd.h>

#include <encodings/utf.h>
#include <compat/strl.h>
#include "../gpu_names.h"
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <formats/image_yuv_blit.h>
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <retro_math.h>
#include <retro_assert.h>
#include <retro_atomic.h>
#include <queues/task_queue.h>
#include <features/features_cpu.h>
#include <libretro.h>
#include <libretro_metal.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../../record/drivers/record_metal.h"
#include "../font_driver.h"
#include "../video_driver.h"
#include "../video_frame_held.h"
#include "../common/media_history.h"
#include "../common/media_history_ring.h"
#include "../gfx_instrument.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif
#include "../video_thread_hw_fence.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include <dlfcn.h>
#include "../video_upscaler.h"
#endif

#include "metal.h"
#include "../common/hdr_readback.h"
#include "../common/record_ring.h"
#include "../../record/record_driver.h"
#include "../common/rgba16_pack.h"
#include "../gfx_display.h"
#include "../drivers_shader/slang_process.h"
#include "../drivers_shader/slang_blob.h"
#ifdef HAVE_RSLC
#include <gfx/shaders/rslc.h>
#endif

#ifdef HAVE_COCOATOUCH
#define PLATFORM_METAL_RESOURCE_STORAGE_MODE MTLResourceStorageModeShared
#else
#define PLATFORM_METAL_RESOURCE_STORAGE_MODE MTLResourceStorageModeManaged
#endif

/*! @brief maximum inflight frames for triple buffering */
#define MAX_INFLIGHT 3
/* One more than can be in flight, so that the next is free */
#define CHAIN_LENGTH (MAX_INFLIGHT + 1)
/* Frames a buffer of a chain lies unused before it is let go of */
#define CHAIN_IDLE_FRAMES 240

/* macOS requires constants in a buffer to have a 256 byte alignment. */
#ifdef TARGET_OS_MAC
#define kMetalBufferAlignment 256
#else
#define kMetalBufferAlignment 4
#endif

#define MTL_ALIGN_BUFFER(size) ((size + kMetalBufferAlignment - 1) & (~(kMetalBufferAlignment - 1)))

/* HDR output modes — internal to the Metal driver.
 * Kept distinct from the shader struct enum because the shader-side enum
 * includes an extra mode (3 = PQ->scRGB for shader-emitted HDR) that is
 * an internal detail of the composite fragment. */
#define METAL_HDR_OUTPUT_OFF    0u
#define METAL_HDR_OUTPUT_HDR10  1u
#define METAL_HDR_OUTPUT_SCRGB  2u

/* Forward declarations for C functions defined later in this file but
 * called from earlier @implementations. */
static MTLPixelFormat glslang_format_to_metal(glslang_format fmt);
static MTLPixelFormat SelectOptimalPixelFormat(MTLPixelFormat fmt);

/* The language version preset passes are written in, up to 2.0: the
 * system compiles them, so it has to know it */
static unsigned metal_msl_version(void)
{
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 13, 0),
            APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(11, 0, 0)))
      return 20000;
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 12, 0),
            APPLE_RUNTIME_VER(10, 0, 0), APPLE_RUNTIME_VER(10, 0, 0)))
      return 10200;
   return 10100;
}

/* MTLPixelFormatBGR10A2Unorm, which 10-bit frames and images go into.
 * Without it the frontend narrows them to 8 bits. */
static bool metal_has_bgr10a2(void)
{
   return apple_runtime_available(APPLE_RUNTIME_VER(10, 13, 0),
         APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(11, 0, 0));
}

/* When a drawable reached the display (macOS 10.15.4, iOS/tvOS 10.3).
 * Declared here rather than taken from the SDK, so the driver builds
 * against any SDK and decides at runtime whether to ask. */
@protocol MetalPresentedDrawable
- (void)addPresentedHandler:(void (^)(id<MTLDrawable> drawable))block;
- (CFTimeInterval)presentedTime;
@end

#ifdef RETRO_ATOMIC_HAS_64
/* When the last presented drawable reached the display, on the
 * cpu_features_get_time_usec() clock, 0 for not known. Written by the
 * presented handler on whatever thread Metal runs it, read on the video
 * thread. File scope rather than in the context, so the handler holds
 * no reference to it: a context torn down with a present in flight is
 * still released on the thread that owns it. One layer presents at a
 * time; a late report from a previous one is still a vblank of the same
 * display. */
static retro_atomic_64_t metal_presented_at;
#endif

#pragma mark - Pixel Formats

typedef NS_ENUM(NSUInteger, RPixelFormat)
{

   RPixelFormatInvalid,

   /* 16-bit formats */
   RPixelFormatBGRA4Unorm,
   RPixelFormatB5G6R5Unorm,

   RPixelFormatBGRA8Unorm,
   RPixelFormatBGRX8Unorm, /* RetroArch XRGB */

   /* RetroArch XRGB2101010 (10-bit per channel). BGR10A2 matches the ABI's
    * packed layout (R in bits [29:20], G [19:10], B [9:0]) with no swizzle,
    * and is directly sampleable, so it uses the same direct-encoder draw
    * path as BGRA8/BGRX8 rather than a conversion filter. */
   RPixelFormatBGR10A2Unorm,

   RPixelFormatCount
};

typedef NS_ENUM(NSUInteger, RTextureFilter)
{
   RTextureFilterNearest,
   RTextureFilterLinear,
   RTextureFilterCount
};

@interface Texture : NSObject
@property (nonatomic, readonly) id<MTLTexture> texture;
@property (nonatomic, readonly) id<MTLSamplerState> sampler;
@end

typedef struct
{
   void *data;
   NSUInteger offset;
   __unsafe_unretained id<MTLBuffer> buffer;
} BufferRange;

typedef NS_ENUM(NSUInteger, ViewportResetMode) {
   kFullscreenViewport,
   kVideoViewport
};

/* HDR availability gate.
 *
 * Compile-time: the SDK must expose CAMetalLayer's
 * wantsExtendedDynamicRangeContent property and the PQ colour space name.
 * The PQ colour space name (kCGColorSpaceITUR_2100_PQ) is the binding
 * constraint on macOS — introduced in 10.15.4 but gated to macOS 11.0 in
 * the public headers.  On iOS the EDR surface area on CAMetalLayer was
 * only exposed in the 16.x SDKs.  tvOS never got a public EDR path:
 * wantsExtendedDynamicRangeContent / edrMetadata are not part of the
 * public tvOS interface regardless of SDK version, so HDR is unsupported
 * there and the driver stays in SDR.
 *
 * We key the compile gate off the Availability.h __MAC_... / __IPHONE_...
 * version tokens rather than AvailabilityMacros.h MAC_OS_X_VERSION_*
 * constants: the former are defined consistently across all recent SDKs,
 * while the latter were phased out for newer point releases and checking
 * them fails silently even when the APIs are in fact present.
 *
 * Runtime: the HDR paths are still guarded with cached runtime version
 * checks (apple_runtime_available) because RetroArch's Apple deployment
 * targets (macOS 10.13, iOS 11) are lower than the first HDR-capable OS
 * release on each platform.  When the runtime gate is false the driver
 * stays in SDR mode.
 *
 * METAL_HDR_AVAILABLE guards compile-time only. Whenever we touch an
 * HDR-specific API inside those blocks, an apple_runtime_available
 * check guards runtime dispatch. */
#include <Availability.h>
#include <TargetConditionals.h>
#if defined(TARGET_OS_TV) && TARGET_OS_TV
#  define METAL_HDR_AVAILABLE 0
#elif TARGET_OS_OSX && defined(__MAC_11_0)
#  define METAL_HDR_AVAILABLE 1
#elif defined(HAVE_COCOATOUCH) && defined(__IPHONE_16_0)
#  define METAL_HDR_AVAILABLE 1
#else
#  define METAL_HDR_AVAILABLE 0
#endif

#include "../common/menu_bloom.h"

typedef struct metal_context metal_context_t;

typedef NS_ENUM(NSInteger, ViewDrawState)
{
   ViewDrawStateNone    = 0x00,
   ViewDrawStateContext = 0x01,
   ViewDrawStateEncoder = 0x02,

   ViewDrawStateAll     = 0x03
};

/* The size and kind of the frames a view is given */
typedef struct
{
   RPixelFormat format;
   RTextureFilter filter;
   CGSize size;
} metal_view_desc_t;

/* The ones the GPU samples as they are; the others are converted */
static INLINE bool metal_format_direct(RPixelFormat format)
{
   return format == RPixelFormatBGRA8Unorm
       || format == RPixelFormatBGRX8Unorm
       || format == RPixelFormatBGR10A2Unorm;
}

#include "../common/hdr_viewer_colour.h"

#pragma mark - Driver Classes

/* A view's copy of the preset's chain (metal_main_view_chain_new) */
typedef struct metal_view_chain metal_view_chain_t;

typedef struct metal_main_view metal_main_view_t;

/* The frame a menu driver draws in memory (RGUI): the driver's, as the two
 * below are. What they name of the context's is not retained, as the
 * driver holds the context for longer. */
typedef struct
{
   metal_context_t *context;
   __unsafe_unretained id<MTLTexture> texture;
   RPixelFormat format;
   RTextureFilter filter;
   unsigned dims;
   bool has_frame;
   bool enabled;
} metal_menu_t;

/* The input overlay's page: a texture and four vertices per image */
typedef struct
{
   metal_context_t *context;
   __unsafe_unretained id<MTLTexture> *images; /* each retained */
   SpriteVertex *quads;                       /* four vertices each */
   unsigned count;
   unsigned capacity;
   bool enabled;
   bool fullscreen;
} metal_overlay_t;

#define METAL_DISPLAY_MESHES 4

/* What gfx_display draws with */
typedef struct
{
   metal_context_t *context;
   MTLScissorRect scissor;
   Uniforms uniforms;
   /* gfx_display meshes: the pipelines, and each mesh's buffers by id */
   __unsafe_unretained id<MTLRenderPipelineState> mesh_state;
   __unsafe_unretained id<MTLRenderPipelineState> mesh_state_f16; /* the HDR UI overlay's */
   __unsafe_unretained id<MTLRenderPipelineState> music_state;
   __unsafe_unretained id<MTLRenderPipelineState> music_state_f16;
   __unsafe_unretained id<MTLBuffer> mesh_vbo[METAL_DISPLAY_MESHES];
   __unsafe_unretained id<MTLBuffer> mesh_ibo[METAL_DISPLAY_MESHES];
   uint64_t mesh_last[METAL_DISPLAY_MESHES];
   uint32_t mesh_id[METAL_DISPLAY_MESHES];
   uint64_t mesh_draws;
   __unsafe_unretained id<MTLBuffer> ribbon_vbo;
   uint32_t ribbon_mesh_id;
   /* Sampled by a quad drawn with no texture: solid colour */
   __unsafe_unretained Texture *white;
   bool blend;
   bool scissor_on;
   bool mesh_state_failed;
   bool music_state_failed;
} metal_display_t;

@interface MetalDriver : NSObject<MTKViewDelegate>
{
@public
   metal_menu_t _menu;
   metal_overlay_t _overlay;
   metal_display_t _display;
}

@property(nonatomic, readonly) video_viewport_t *viewport;
@property(nonatomic, readwrite) bool keepAspect;
@property(nonatomic, readonly) metal_main_view_t *frameView;
@property(nonatomic, readonly) metal_context_t *context;
@property(nonatomic, readonly) Uniforms *viewportMVP;

/* What the last frame said the menu filter should be:
 * set_texture_frame() is applied by the video thread from
 * thread_update_driver_state(), and reading the setting there races
 * the menu writing it. Both users are MetalDriver - this was
 * declared on the context, where nothing referred to it. */
@property(nonatomic, readwrite) bool frameMenuLinearFilter;

- (instancetype)initWithVideo:(const video_info_t *)video;

- (void)setVideo:(const video_info_t *)video;
- (bool)renderFrame:(const void *)frame
                     data:(void*)data
                        width:(unsigned)width
                       height:(unsigned)height
                  frameCount:(uint64_t)frameCount
                        pitch:(unsigned)pitch
                          msg:(const char *)msg
                         info:(video_frame_info_t *)video_info;

/*! @brief setNeedsResize triggers a display resize */
- (void)setNeedsResize;
- (void)setViewportDims:(unsigned)dims forceFull:(BOOL)forceFull allowRotate:(BOOL)allowRotate;
- (void)setRotation:(unsigned)rotation;
/*! @brief applyVideoMode sizes the window, or takes it full screen, on
 * the main thread; a zero axis means the view's current size.  Returns
 * the size applied. */
- (unsigned)applyVideoMode:(unsigned)dims fullscreen:(bool)fullscreen;

@end

#include "../../driver.h"
#include "../../configuration.h"

#include "../../retroarch.h"
#include "../../input/input_driver.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif
#include "../../verbosity.h"

#include "../../ui/drivers/cocoa/apple_platform.h"
#include "../../ui/drivers/cocoa/cocoa_common.h"
#include <defines/cocoa_defines.h>

/* Reference ownership in this file goes through the RARCH_* ARC/MRR
 * layer in <defines/cocoa_defines.h> (RARCH_RETAIN,
 * RARCH_AUTORELEASE_R, RARCH_RELEASE_NIL, RARCH_ASSIGN, the bridge
 * transfer forms, RARCH_STRUCT_ASSIGN for the unretained engine and
 * buffer-chain slots, RARCH_WEAK, RARCH_SUPER_DEALLOC,
 * RARCH_RETURN_INIT_FAILURE); see that header for the semantics of
 * each form and for why the file must compile under both modes. */

/* METAL_FRAME_LEASE_BEGIN */
#include "../common/metal_frame.h"
#include <limits.h>

/* Local protocols keep older SDK builds independent of shared-event types. */
@protocol RArchMetalSharedEvent <NSObject>
- (id<MTLDevice>)device;
- (uint64_t)signaledValue;
- (void)setSignaledValue:(uint64_t)value;
- (void)notifyListener:(id)listener atValue:(uint64_t)value
      block:(void (^)(id, uint64_t))block;
@end

@protocol RArchMetalEventCommandBuffer <MTLCommandBuffer>
- (void)encodeWaitForEvent:(id)event value:(uint64_t)value;
- (void)encodeSignalEvent:(id)event value:(uint64_t)value;
@end

@interface RArchMetalFrameLease : NSObject
{
@public
   id<MTLDevice> device;
   id<MTLTexture> planes[2];
   id<RArchMetalSharedEvent> ready;
   id<RArchMetalSharedEvent> done;
   id listener;
   CFTypeRef backing[3];
   uint64_t ready_value, done_value;
   metal_frame_view_t view;
}
@end

@implementation RArchMetalFrameLease
- (void)dealloc
{
   unsigned i;
   for (i = 0; i < 3; i++)
      if (backing[i])
         CFRelease(backing[i]);
#if !__has_feature(objc_arc)
   [device release];
   [planes[0] release];
   [planes[1] release];
   [ready release];
   [done release];
   [listener release];
#endif
   RARCH_SUPER_DEALLOC();
}
@end

static void metal_frame_abandon(void *owner, uint64_t unused_done,
      uint64_t unused_value)
{
   RArchMetalFrameLease *lease = (__bridge RArchMetalFrameLease *)owner;
   (void)unused_done;
   (void)unused_value;
   [lease->ready notifyListener:lease->listener atValue:lease->ready_value
      block:^(id event, uint64_t value) {
         @autoreleasepool
         {
            RArchMetalFrameLease *finished =
               RARCH_BRIDGE_TRANSFER(RArchMetalFrameLease *, owner);
            (void)event;
            (void)value;
            [finished->done setSignaledValue:finished->done_value];
         }
      }];
}

static bool metal_frame_event_valid(id event, id device)
{
   return event
      && [event respondsToSelector:@selector(device)]
      && [event respondsToSelector:@selector(signaledValue)]
      && [event respondsToSelector:@selector(setSignaledValue:)]
      && [event respondsToSelector:@selector(notifyListener:atValue:block:)]
      /* Shared events can span devices and report a nil device. */
      && (![(id<RArchMetalSharedEvent>)event device]
            || [(id<RArchMetalSharedEvent>)event device] == device);
}

static bool metal_frame_texture_valid(id<MTLTexture> texture, id device,
      MTLPixelFormat format)
{
   return texture && texture.device == device
      && texture.textureType == MTLTextureType2D
      && texture.sampleCount == 1 && texture.arrayLength == 1
      && texture.depth == 1 && texture.pixelFormat == format
      && texture.width <= UINT_MAX && texture.height <= UINT_MAX;
}

bool metal_frame_create(const metal_frame_source_t *source,
      video_hw_frame_t *output)
{
   id<MTLDevice> device;
   id<MTLTexture> y, uv;
   id<RArchMetalSharedEvent> ready, done;
   MTLPixelFormat format, uv_format = MTLPixelFormatInvalid;
   Class listener_class = NSClassFromString(@"MTLSharedEventListener");
   bool planar;
   unsigned i;
   if (!source || !output || !source->device || !source->planes[0]
         || !source->done_value || !listener_class
         || ![(__bridge id)source->listener isKindOfClass:listener_class])
      return false;
   device = (__bridge id<MTLDevice>)source->device;
   y      = (__bridge id<MTLTexture>)source->planes[0];
   uv     = (__bridge id<MTLTexture>)source->planes[1];
   ready  = (__bridge id<RArchMetalSharedEvent>)source->ready;
   done   = (__bridge id<RArchMetalSharedEvent>)source->done;
   planar = source->pixfmt == IMAGE_PIXFMT_NV12
      || source->pixfmt == IMAGE_PIXFMT_P010;
   if (source->chroma_position > 2 || (!planar && source->chroma_position))
      return false;
   switch (source->pixfmt)
   {
      case IMAGE_PIXFMT_8888:
         format = y.pixelFormat;
         if (format != MTLPixelFormatBGRA8Unorm
               && format != MTLPixelFormatRGBA8Unorm)
            return false;
         break;
      case IMAGE_PIXFMT_FP16:
         format = MTLPixelFormatRGBA16Float;
         break;
      case IMAGE_PIXFMT_NV12:
         format = MTLPixelFormatR8Unorm;
         uv_format = MTLPixelFormatRG8Unorm;
         break;
      case IMAGE_PIXFMT_P010:
         format = MTLPixelFormatR16Unorm;
         uv_format = MTLPixelFormatRG16Unorm;
         break;
      default:
         return false;
   }
   if (!metal_frame_texture_valid(y, device, format)
         || (planar ? !metal_frame_texture_valid(uv, device, uv_format) : !!uv)
         || !metal_frame_geometry_valid(source->pixfmt,
            source->width, source->height, source->crop_x, source->crop_y,
            (unsigned)y.width, (unsigned)y.height,
            planar ? (unsigned)uv.width : 0,
            planar ? (unsigned)uv.height : 0)
         || !metal_frame_event_valid(ready, device)
         || !metal_frame_event_valid(done, device)
         || done.signaledValue >= source->done_value
         || (ready == done && source->done_value <= source->ready_value))
      return false;
   @autoreleasepool
   {
      RArchMetalFrameLease *lease = RARCH_AUTORELEASE_R([RArchMetalFrameLease new]);
      video_hw_frame_t frame;
      if (!lease)
         return false;
      lease->device = RARCH_RETAIN(device);
      lease->planes[0] = RARCH_RETAIN(y);
      lease->planes[1] = RARCH_RETAIN(uv);
      lease->ready = RARCH_RETAIN(ready);
      lease->done = RARCH_RETAIN(done);
      lease->listener = RARCH_RETAIN((__bridge id)source->listener);
      for (i = 0; i < 3; i++)
         if (source->backing[i])
            lease->backing[i] = CFRetain(source->backing[i]);
      lease->ready_value = source->ready_value;
      lease->done_value = source->done_value;
      lease->view.planes[0] = source->planes[0];
      lease->view.planes[1] = source->planes[1];
      lease->view.color = source->color;
      lease->view.pixfmt = source->pixfmt;
      lease->view.width = source->width;
      lease->view.height = source->height;
      lease->view.crop_x = source->crop_x;
      lease->view.crop_y = source->crop_y;
      lease->view.yuv = source->yuv;
      lease->view.chroma_position = source->chroma_position;
      memset(&frame, 0, sizeof(frame));
      frame.owner = RARCH_BRIDGE_RETAINED(lease);
      frame.image = (uint64_t)(uintptr_t)frame.owner;
      frame.wait = (uint64_t)(uintptr_t)source->ready;
      frame.done = (uint64_t)(uintptr_t)source->done;
      frame.wait_value = source->ready_value;
      frame.done_value = source->done_value;
      frame.abandon = metal_frame_abandon;
      frame.width = source->width;
      frame.height = source->height;
      frame.crop_x = source->crop_x;
      frame.crop_y = source->crop_y;
      frame.pixfmt = source->pixfmt;
      frame.yuv = source->yuv;
      frame.color = source->color;
      frame.api = VIDEO_HW_API_METAL;
      *output = frame;
   }
   return true;
}

static RArchMetalFrameLease *metal_frame_validate(
      const struct video_frame_import *frame, void *device, void *command_buffer)
{
   RArchMetalFrameLease *lease;
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)command_buffer;
   if (!frame || frame->abandon != metal_frame_abandon || !frame->owner
         || frame->image != (uint64_t)(uintptr_t)frame->owner
         || !buffer)
      return nil;
   lease = (__bridge RArchMetalFrameLease *)frame->owner;
   if ((__bridge void *)lease->device != device || buffer.device != lease->device
         || buffer.status > MTLCommandBufferStatusEnqueued
         || ![buffer respondsToSelector:@selector(encodeWaitForEvent:value:)]
         || ![buffer respondsToSelector:@selector(encodeSignalEvent:value:)]
         || frame->wait != (uint64_t)(uintptr_t)(__bridge void *)lease->ready
         || frame->done != (uint64_t)(uintptr_t)(__bridge void *)lease->done
         || frame->wait_value != lease->ready_value
         || frame->done_value != lease->done_value
         || frame->pixfmt != lease->view.pixfmt
         || frame->dims != VIDEO_SCALE_PACK(lease->view.width, lease->view.height)
         || frame->crop_x != lease->view.crop_x || frame->crop_y != lease->view.crop_y
         || frame->layout || frame->array_slice || frame->plane_views[0] || frame->plane_views[1])
      return nil;
   return lease;
}

bool metal_frame_encode(const struct video_frame_import *frame,
      void *device, void *command_buffer,
      bool (*encode)(void *, const metal_frame_view_t *, void *), void *user)
{
   RArchMetalFrameLease *lease;
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)command_buffer;
   void *owner;
   if (!encode || !(lease = metal_frame_validate(frame, device, command_buffer)))
      return false;
   [(id<RArchMetalEventCommandBuffer>)buffer encodeWaitForEvent:(id)lease->ready value:lease->ready_value];
   if (!encode(user, &lease->view, command_buffer))
      return false;
   owner = frame->owner;
   [buffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
      @autoreleasepool
      {
         if (completed.status == MTLCommandBufferStatusCompleted)
         {
            RArchMetalFrameLease *finished =
               RARCH_BRIDGE_TRANSFER(RArchMetalFrameLease *, owner);
            (void)finished;
         }
         else
            metal_frame_abandon(owner, 0, 0);
      }
   }];
   [(id<RArchMetalEventCommandBuffer>)buffer encodeSignalEvent:(id)lease->done value:lease->done_value];
   return true;
}

static bool metal_frame_copy_encode(void *user, const metal_frame_view_t *view,
      void *commands)
{
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)commands;
   id<MTLBlitCommandEncoder> encoder = [buffer blitCommandEncoder];
   if (!encoder)
      return false;
   [encoder copyFromTexture:(__bridge id<MTLTexture>)view->planes[0]
      sourceSlice:0 sourceLevel:0
      sourceOrigin:MTLOriginMake(view->crop_x, view->crop_y, 0)
      sourceSize:MTLSizeMake(view->width, view->height, 1)
      toTexture:(__bridge id<MTLTexture>)user destinationSlice:0
      destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
   [encoder endEncoding];
   return true;
}

bool metal_frame_copy(const struct video_frame_import *frame,
      void *device, void *command_buffer, void *destination)
{
   RArchMetalFrameLease *lease = metal_frame_validate(frame, device, command_buffer);
   id<MTLTexture> texture = (__bridge id<MTLTexture>)destination;
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)command_buffer;
   unsigned output;
   if (!lease || !texture || !buffer.retainedReferences)
      return false;
   output = frame->output_pixfmt ? frame->output_pixfmt : IMAGE_PIXFMT_8888;
   if ((lease->view.pixfmt != IMAGE_PIXFMT_8888 && lease->view.pixfmt != IMAGE_PIXFMT_FP16)
         || output != lease->view.pixfmt || texture == lease->planes[0]
         || !metal_frame_texture_valid(texture, lease->device, lease->planes[0].pixelFormat)
         || texture.width != lease->view.width || texture.height != lease->view.height
         || texture.mipmapLevelCount != 1)
      return false;
   return metal_frame_encode(frame, device, command_buffer,
         metal_frame_copy_encode, destination);
}
/* METAL_FRAME_LEASE_END */

/* METAL_FRAME_SDR_PIPELINE_BEGIN */
void *metal_frame_sdr_pipeline_create(void *device, void *library)
{
   id<MTLDevice> dev = (__bridge id<MTLDevice>)device;
   if (!dev)
      return NULL;
   @autoreleasepool
   {
      id<MTLFunction> function = RARCH_AUTORELEASE_R([(__bridge id<MTLLibrary>)library
         newFunctionWithName:@"frame_sdr"]);
      id<MTLComputePipelineState> pipeline = function ? RARCH_AUTORELEASE_R([dev
         newComputePipelineStateWithFunction:function error:NULL]) : nil;
      if (!pipeline || pipeline.maxTotalThreadsPerThreadgroup < 64)
         return NULL;
      return (void *)RARCH_BRIDGE_RETAINED(pipeline);
   }
}
/* METAL_FRAME_SDR_PIPELINE_END */

/* METAL_FRAME_SDR_CONVERT_BEGIN */
#include "../common/metal_frame_convert.h"

typedef struct metal_frame_sdr_copy
{
   void *pipeline, *destination;
   metal_frame_sdr_params_t params;
} metal_frame_sdr_copy_t;

static bool metal_frame_sdr_encode(void *user, const metal_frame_view_t *view,
      void *commands)
{
   metal_frame_sdr_copy_t *copy = (metal_frame_sdr_copy_t *)user;
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)commands;
   id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
   if (!encoder)
      return false;
   [encoder setComputePipelineState:(__bridge id<MTLComputePipelineState>)copy->pipeline];
   [encoder setTexture:(__bridge id<MTLTexture>)view->planes[0] atIndex:0];
   [encoder setTexture:(__bridge id<MTLTexture>)view->planes[1] atIndex:1];
   [encoder setTexture:(__bridge id<MTLTexture>)copy->destination atIndex:2];
   [encoder setBytes:&copy->params length:sizeof(copy->params) atIndex:0];
   [encoder dispatchThreadgroups:MTLSizeMake((view->width + 7u) / 8u,
      (view->height + 7u) / 8u, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
   [encoder endEncoding];
   return true;
}

static bool metal_frame_convert_planar(const struct video_frame_import *frame,
      void *device, void *command_buffer, void *pipeline, void *destination, bool hdr)
{
   RArchMetalFrameLease *lease = metal_frame_validate(frame, device, command_buffer);
   id<MTLCommandBuffer> buffer = (__bridge id<MTLCommandBuffer>)command_buffer;
   id<MTLTexture> texture = (__bridge id<MTLTexture>)destination;
   id<MTLComputePipelineState> kernel = (__bridge id<MTLComputePipelineState>)pipeline;
   metal_frame_sdr_copy_t copy;
   if (!lease || !texture || !kernel || !buffer.retainedReferences
         || kernel.device != lease->device || kernel.maxTotalThreadsPerThreadgroup < 64
         || (frame->output_pixfmt && frame->output_pixfmt != (hdr ? IMAGE_PIXFMT_FP16 : IMAGE_PIXFMT_8888))
         || texture == lease->planes[0] || texture == lease->planes[1]
         || !metal_frame_texture_valid(texture, lease->device, hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm)
         || texture.width != lease->view.width || texture.height != lease->view.height
         || texture.mipmapLevelCount != 1 || !(texture.usage & MTLTextureUsageShaderWrite)
         || !(hdr ? metal_frame_hdr_params(&lease->view, &copy.params)
               : metal_frame_sdr_params(&lease->view, &copy.params)))
      return false;
   copy.pipeline = pipeline;
   copy.destination = destination;
   return metal_frame_encode(frame, device, command_buffer, metal_frame_sdr_encode, &copy);
}
bool metal_frame_convert_sdr(const struct video_frame_import *frame,
      void *device, void *command_buffer, void *pipeline, void *destination)
{
   return metal_frame_convert_planar(frame, device, command_buffer, pipeline, destination, false);
}
bool metal_frame_convert_hdr(const struct video_frame_import *frame,
      void *device, void *command_buffer, void *pipeline, void *destination)
{
   return metal_frame_convert_planar(frame, device, command_buffer, pipeline, destination, true);
}
/* METAL_FRAME_SDR_CONVERT_END */

/* METAL_FRAME_CV_BEGIN */
static bool metal_frame_cv_color(CVPixelBufferRef pixels,
      video_color_metadata_t *color)
{
   struct
   {
      CFStringRef key, values[4];
      unsigned codes[4];
      unsigned *field;
   } tags[] = {
      { kCVImageBufferColorPrimariesKey,
         { kCVImageBufferColorPrimaries_ITU_R_709_2,
           kCVImageBufferColorPrimaries_ITU_R_2020, NULL, NULL },
         { 1, 9, 0, 0 }, &color->primaries },
      { kCVImageBufferTransferFunctionKey,
         { kCVImageBufferTransferFunction_ITU_R_709_2,
           kCVImageBufferTransferFunction_sRGB,
           kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ,
           kCVImageBufferTransferFunction_ITU_R_2100_HLG },
         { 1, 13, 16, 18 }, &color->transfer },
      { kCVImageBufferYCbCrMatrixKey,
         { kCVImageBufferYCbCrMatrix_ITU_R_709_2,
           kCVImageBufferYCbCrMatrix_ITU_R_2020, NULL, NULL },
         { 1, 9, 0, 0 }, &color->matrix }
   };
   unsigned i, j;
   for (i = 0; i < (sizeof(tags) / sizeof(tags[0])); i++)
   {
      /* Borrowed reads preserve the pre-macOS 12 deployment floor. */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
      CFTypeRef value = CVBufferGetAttachment(pixels, tags[i].key, NULL);
#pragma clang diagnostic pop
      if (!value)
         continue;
      for (j = 0; j < (sizeof(tags[i].values) / sizeof(tags[i].values[0])); j++)
         if (tags[i].values[j] && CFEqual(value, tags[i].values[j]))
            break;
      if (j == (sizeof(tags[i].values) / sizeof(tags[i].values[0]))
            || (*tags[i].field && *tags[i].field != 2
               && *tags[i].field != tags[i].codes[j]))
         return false;
      *tags[i].field = tags[i].codes[j];
   }
   return true;
}

bool metal_frame_create_cv(const metal_frame_source_t *source,
      void *pixel_buffer, void *texture_cache, video_hw_frame_t *output)
{
   CVPixelBufferRef pixels = (CVPixelBufferRef)pixel_buffer;
   CVMetalTextureCacheRef cache = (CVMetalTextureCacheRef)texture_cache;
   CVMetalTextureRef views[2] = { NULL, NULL };
   metal_frame_source_t local;
   MTLPixelFormat formats[2];
   unsigned range, pixfmt, i;
   bool result = false;
   if (!source || !pixels || !cache || !output || source->planes[0]
         || source->planes[1] || source->backing[0] || source->backing[1]
         || source->backing[2] || !CVPixelBufferIsPlanar(pixels)
         || CVPixelBufferGetPlaneCount(pixels) != 2)
      return false;
   switch (CVPixelBufferGetPixelFormatType(pixels))
   {
      case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
      case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
         pixfmt = IMAGE_PIXFMT_NV12;
         range = CVPixelBufferGetPixelFormatType(pixels)
            == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ? 2 : 1;
         formats[0] = MTLPixelFormatR8Unorm;
         formats[1] = MTLPixelFormatRG8Unorm;
         break;
      case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
      case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
         pixfmt = IMAGE_PIXFMT_P010;
         range = CVPixelBufferGetPixelFormatType(pixels)
            == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange ? 2 : 1;
         formats[0] = MTLPixelFormatR16Unorm;
         formats[1] = MTLPixelFormatRG16Unorm;
         break;
      default:
         return false;
   }
   if (source->pixfmt != pixfmt
         || (source->color.range && source->color.range != range))
      return false;
   local = *source;
   local.color.range = range;
   if (!metal_frame_cv_color(pixels, &local.color))
      return false;
   local.yuv = (local.yuv & ~IMAGE_YUV_FLAG_FULL_RANGE)
      | (range == 2 ? IMAGE_YUV_FLAG_FULL_RANGE : 0);
   local.backing[0] = pixels;
   for (i = 0; i < 2; i++)
   {
      size_t width = CVPixelBufferGetWidthOfPlane(pixels, i);
      size_t height = CVPixelBufferGetHeightOfPlane(pixels, i);
      /* CoreVideo calls upper-left texture coordinates flipped. */
      if (!width || !height || width > UINT_MAX || height > UINT_MAX
            || CVMetalTextureCacheCreateTextureFromImage(NULL, cache, pixels,
               NULL, formats[i], width, height, i, &views[i]) != kCVReturnSuccess
            || !views[i] || !CVMetalTextureIsFlipped(views[i]))
         goto done;
      local.planes[i] = (__bridge void *)CVMetalTextureGetTexture(views[i]);
      local.backing[i + 1] = views[i];
   }
   result = metal_frame_create(&local, output);
done:
   for (i = 0; i < 2; i++)
      if (views[i])
         CFRelease(views[i]);
   return result;
}
/* METAL_FRAME_CV_END */

/* METAL_FRAME_CV_POOL_BEGIN */
struct metal_frame_cv_pool
{
   const void *device, *cache, *ready, *listener, *done[32];
   uint64_t value[32];
   unsigned count, next;
};

void metal_frame_cv_pool_free(metal_frame_cv_pool_t *pool)
{
   unsigned i;
   if (!pool) return;
   for (i = 0; i < pool->count; i++)
      if (pool->done[i]) CFRelease(pool->done[i]);
   if (pool->listener) CFRelease(pool->listener);
   if (pool->ready) CFRelease(pool->ready);
   if (pool->cache) CFRelease(pool->cache);
   if (pool->device) CFRelease(pool->device);
   free(pool);
}

metal_frame_cv_pool_t *metal_frame_cv_pool_new(void *device, void *cache,
      void *ready, void *listener, void *const *done, unsigned count)
{
   metal_frame_cv_pool_t *pool;
   unsigned i, j;
   Class listener_class = NSClassFromString(@"MTLSharedEventListener");
   if (!device || !cache || !listener_class || !listener || !done
         || !count || count > 32
         || ![(__bridge id)listener isKindOfClass:listener_class]
         || !metal_frame_event_valid((__bridge id)ready, (__bridge id)device)
         || [(id<RArchMetalSharedEvent>)(__bridge id)ready signaledValue] < 1)
      return NULL;
   for (i = 0; i < count; i++)
   {
      if (done[i] == ready
            || !metal_frame_event_valid((__bridge id)done[i], (__bridge id)device)
            || [(id<RArchMetalSharedEvent>)(__bridge id)done[i] signaledValue])
         return NULL;
      for (j = 0; j < i; j++) if (done[i] == done[j]) return NULL;
   }
   pool = (metal_frame_cv_pool_t*)calloc(1, sizeof(*pool));
   if (!pool) return NULL;
   pool->count = count;
   pool->device = CFRetain(device); pool->cache = CFRetain(cache);
   pool->ready = CFRetain(ready); pool->listener = CFRetain(listener);
   for (i = 0; i < count; i++) pool->done[i] = CFRetain(done[i]);
   return pool;
}

int metal_frame_cv_pool_export(metal_frame_cv_pool_t *pool,
      const metal_frame_view_t *metadata, void *image, video_hw_frame_t *out)
{
   unsigned n;
   if (!pool || !metadata || !image || !out
         || metadata->planes[0] || metadata->planes[1]) return -1;
   for (n = 0; n < pool->count; n++)
   {
      unsigned i = (pool->next + n) % pool->count;
      id<RArchMetalSharedEvent> done = (__bridge id<RArchMetalSharedEvent>)pool->done[i];
      metal_frame_source_t source;
      if (pool->value[i] == ~(uint64_t)0 || done.signaledValue < pool->value[i])
         continue;
      memset(&source, 0, sizeof(source));
      source.device = (void*)pool->device; source.ready = (void*)pool->ready;
      source.done = (void*)pool->done[i]; source.listener = (void*)pool->listener;
      source.ready_value = 1; source.done_value = pool->value[i] + 1;
      source.pixfmt = metadata->pixfmt; source.width = metadata->width;
      source.height = metadata->height; source.crop_x = metadata->crop_x;
      source.crop_y = metadata->crop_y; source.yuv = metadata->yuv;
      source.chroma_position = metadata->chroma_position;
      source.color = metadata->color;
      if (!metal_frame_create_cv(&source, image, (void*)pool->cache, out)) return -1;
      pool->value[i] = source.done_value; pool->next = (i + 1) % pool->count;
      return 0;
   }
   return 1;
}
/* METAL_FRAME_CV_POOL_END */

/* METAL_FRAME_CV_POOL_SETUP_BEGIN */
#include <dispatch/dispatch.h>
@protocol RArchMetalPoolDevice <MTLDevice>
- (id)newSharedEvent;
@end
@protocol RArchMetalPoolListener <NSObject>
- (id)initWithDispatchQueue:(dispatch_queue_t)queue;
@end

metal_frame_cv_pool_t *metal_frame_cv_pool_create(void *opaque, unsigned count)
{
   @autoreleasepool
   {
      id<RArchMetalPoolDevice> device = (__bridge id<RArchMetalPoolDevice>)opaque;
      Class listener_class = NSClassFromString(@"MTLSharedEventListener");
      id<RArchMetalSharedEvent> ready = nil;
      id events[32] = { nil }, listener = nil;
      void *done[32];
      CVMetalTextureCacheRef cache = NULL;
      metal_frame_cv_pool_t *pool = NULL;
      unsigned i;
      if (!device || !count || count > 32 || !listener_class
            || ![device respondsToSelector:@selector(newSharedEvent)]) return NULL;
      ready = [device newSharedEvent];
      listener = [(id<RArchMetalPoolListener>)[listener_class alloc]
         initWithDispatchQueue:dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0)];
      if (!ready || !listener
            || CVMetalTextureCacheCreate(NULL, NULL, device, NULL, &cache) != kCVReturnSuccess
            || !cache) goto done;
      [ready setSignaledValue:1];
      for (i = 0; i < count; i++)
      {
         events[i] = [device newSharedEvent];
         if (!events[i]) goto done;
         done[i] = (__bridge void*)events[i];
      }
      pool = metal_frame_cv_pool_new(opaque, cache, (__bridge void*)ready,
            (__bridge void*)listener, done, count);
done:
      if (cache) CFRelease(cache);
      for (i = 0; i < count; i++) RARCH_RELEASE(events[i]);
      RARCH_RELEASE(ready); RARCH_RELEASE(listener);
      return pool;
   }
}
/* METAL_FRAME_CV_POOL_SETUP_END */

#if (defined(HAVE_RMP4) || defined(HAVE_RWEBM)) && defined(HAVE_THREADS) \
      && ((defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 101300) \
         || (defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 110000) \
         || (defined(__TV_OS_VERSION_MAX_ALLOWED) && __TV_OS_VERSION_MAX_ALLOWED >= 110000))
#include "../common/metal_hevc_driver.h"
#ifdef METAL_HEVC_DRIVER
static bool metal_hevc_decode_enabled(void *unused)
{
   const settings_t *settings = config_get_ptr();
   (void)unused;
   return !settings || settings->uints.video_hw_decode == VIDEO_HW_DECODE_AUTO
      || settings->uints.video_hw_decode == VIDEO_HW_DECODE_VIDEOTOOLBOX;
}
#endif
#endif

/* video_hdr_mode values — must match the rest of RetroArch. */
#define METAL_HDR_MODE_OFF    0u
#define METAL_HDR_MODE_HDR10  1u
#define METAL_HDR_MODE_SCRGB  2u

#if METAL_HDR_AVAILABLE
/* Configure the CAMetalLayer's drawable pixel format, colour space, and
 * wantsExtendedDynamicRangeContent flag for the requested HDR mode.
 *
 * Call this BEFORE any render pipelines are compiled against the layer —
 * every MTLRenderPipelineState baked against _layer.pixelFormat needs to
 * know the final format up front.  That means pre-_initMetal for the
 * driver's own pipelines, before there is a context, for the menu/font
 * pipelines compiled inside _initMenuStates, and pre-metal_main_view_set_shader
 * for slang shader pipelines.
 *
 * At RetroArch's current deploy targets (macOS 10.13 / iOS 11 / tvOS 12.1)
 * the EDR APIs aren't available without a runtime check, so this function
 * no-ops on older OSes and leaves the layer as BGRA8.  The caller can
 * inspect the returned format to see what actually got applied. */
/* Tell the display what luminances the frame carries, as the D3D and
 * Vulkan drivers do with their own metadata: the peak is the display's
 * where Use Display Peak supplies one, else the user's Peak Brightness.
 * opticalOutputScale is nits per 1.0 of the layer's values - 10,000 for
 * PQ, 80 for extended-linear scRGB, the SDR reference white the
 * extended sRGB space is defined against. CAEDRMetadata is macOS 10.15
 * and iOS 16, at or below this file's EDR floor, so the compile-time
 * gate covers it; a display that ignores the metadata behaves as
 * before. */
/* The EDR calls on the layer, sent by selector: the deployment floor
 * is below the OS that introduced them, and every caller sits behind
 * the apple_runtime_available() check above. */
/* kCGColorSpaceITUR_2100_PQ is in CoreGraphics from 10.15.4 but declared
 * for macOS 11, so it is looked up by name. NULL where it is not
 * exported: the callers then make no colour space, which they handle. */
static CFStringRef metal_colorspace_name_pq(void)
{
   static CFStringRef name;
   if (!name)
   {
      void **p = apple_rt_constant_addr("kCGColorSpaceITUR_2100_PQ");
      if (p)
         name = (CFStringRef)*p;
   }
   return name;
}

/* The main window's outcome: mode @made for ask @asked, a
 * video_hdr_reason @why */
static void metal_hdr_outcome_publish(unsigned made, unsigned asked,
      unsigned why)
{
   video_driver_set_hdr_main_outcome(video_hdr_outcome_table(made, asked,
         metal_colorspace_name_pq() ? 1 : 0, 2, why));
}

static void metal_layer_set_wants_edr(CAMetalLayer *layer, BOOL v)
{
   apple_rt_send_bool(layer, sel_registerName(
         "setWantsExtendedDynamicRangeContent:"), v);
}

static void metal_layer_set_edr_metadata(CAMetalLayer *layer, id metadata)
{
   apple_rt_send_id(layer, sel_registerName("setEDRMetadata:"), metadata);
}

/* +[CAEDRMetadata HDR10MetadataWithMinLuminance:maxLuminance:opticalOutputScale:] */
static id metal_hdr10_metadata(float min_nits, float max_nits, float scale)
{
   id cls = apple_rt_class("CAEDRMetadata");
   if (!cls)
      return nil;
   return ((id (*)(id, SEL, float, float, float))objc_msgSend)(cls,
         sel_registerName(
            "HDR10MetadataWithMinLuminance:maxLuminance:opticalOutputScale:"),
         min_nits, max_nits, scale);
}

static void metal_apply_hdr_metadata(CAMetalLayer *layer, unsigned hdr_mode)
{
   float peak;

   if (!layer || hdr_mode == METAL_HDR_MODE_OFF)
      return;
   if (!apple_runtime_available(APPLE_RUNTIME_VER(10, 15, 0),
            APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
      return;
   if ((peak = video_driver_get_hdr_max_nits()) <= 0.0f)
      return;

   metal_layer_set_edr_metadata(layer, metal_hdr10_metadata(0.005f, peak,
         (hdr_mode == METAL_HDR_MODE_SCRGB) ? 80.0f : 10000.0f));
}

static MTLPixelFormat metal_apply_hdr_layer_config(CAMetalLayer *layer,
      unsigned hdr_mode)
{
   if (!layer)
      return MTLPixelFormatBGRA8Unorm;

   if (hdr_mode == METAL_HDR_MODE_OFF)
   {
      layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
      if (apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
      {
         CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
         if (cs)
         {
            layer.colorspace = cs;
            CGColorSpaceRelease(cs);
         }
         metal_layer_set_wants_edr(layer, NO);
         /* Claim no luminance range in SDR */
         metal_layer_set_edr_metadata(layer, nil);
      }
      return MTLPixelFormatBGRA8Unorm;
   }

   if (apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
   {
      MTLPixelFormat fmt = (hdr_mode == METAL_HDR_MODE_SCRGB)
         ? MTLPixelFormatRGBA16Float
         : MTLPixelFormatRGB10A2Unorm;
      CFStringRef csName = (hdr_mode == METAL_HDR_MODE_SCRGB)
         ? kCGColorSpaceExtendedLinearSRGB
         : metal_colorspace_name_pq();

      layer.pixelFormat = fmt;
      CGColorSpaceRef cs = csName ? CGColorSpaceCreateWithName(csName) : NULL;
      if (cs)
      {
         layer.colorspace = cs;
         CGColorSpaceRelease(cs);
      }
      metal_layer_set_wants_edr(layer, YES);
      metal_apply_hdr_metadata(layer, hdr_mode);
      return fmt;
   }

   /* HDR requested but OS too old: quietly fall back to SDR. */
   RARCH_WARN("[Metal] HDR requested but OS is below the minimum for EDR APIs; falling back to SDR.\n");
   layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
   return MTLPixelFormatBGRA8Unorm;
}

/* Query whether any connected display currently has EDR headroom above 1.0,
 * i.e. is HDR-capable in its current state.  This is best-effort: on
 * multi-display setups we check the main screen, mirroring Vulkan's
 * single-display assumption.  Returns false when the API isn't available,
 * so HDR support flags won't be announced on older OSes. */
static bool metal_display_supports_edr(void)
{
#if TARGET_OS_OSX
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 15, 0), 0, 0))
   {
      NSScreen *screen = [NSScreen mainScreen];
      /* Potential, not current: the value reflects what the display *could*
       * produce if EDR were enabled, not what's being used right now.
       * That's the right signal for "is HDR an available mode".  SDR-only
       * displays return exactly 1.0. */
      /* CGFloat, a double: Metal builds are 64-bit only */
      if (screen)
         return apple_rt_get_double(screen, sel_registerName(
                  "maximumPotentialExtendedDynamicRangeColorComponentValue")) > 1.0;
   }
#elif defined(HAVE_COCOATOUCH)
   /* TARGET_OS_TV / TARGET_OS_IOS are always defined to 0 or 1, not
    * just present — have to test the value, not defined-ness. */
#if TARGET_OS_TV
   /* tvOS: no NSScreen/UIScreen EDR API parallel to macOS.  The device
    * itself (Apple TV 4K) advertises HDR capability via AVDisplayCriteria
    * but that's AVFoundation, not a layer we can plumb into here without
    * a deeper refactor.  Assume HDR is available when the tvOS gate
    * passes — the user has to opt in to enable it anyway, and tvOS 16
    * is only shipping on HDR-capable hardware (Apple TV 4K). */
   if (apple_runtime_available(0, 0, APPLE_RUNTIME_VER(16, 0, 0)))
      return true;
#else
   if (apple_runtime_available(0, APPLE_RUNTIME_VER(16, 0, 0), 0))
   {
      UIScreen *screen = [UIScreen mainScreen];
      if (screen)
         return apple_rt_get_double(screen,
               sel_registerName("potentialEDRHeadroom")) > 1.0;
   }
#endif
#endif
   return false;
}
#endif /* METAL_HDR_AVAILABLE */

/*
 * COMMON
 */

static NSUInteger RPixelFormatToBPP(RPixelFormat format)
{
   if (   format == RPixelFormatB5G6R5Unorm
       || format == RPixelFormatBGRA4Unorm      )
      return 2;
   return 4;
}

/* Metal maps the unit square to clip space with Y down and Z unchanged. */
static matrix_float4x4 metal_unit_projection(void)
{
   matrix_float4x4 mat = {
      simd_make_float4( 2,  0, 0, 0),
      simd_make_float4( 0, -2, 0, 0),
      simd_make_float4( 0,  0, 1, 0),
      simd_make_float4(-1,  1, 0, 1)
   };
   return mat;
}

/*
 * CONTEXT
 */

/* Per-frame transient-buffer suballocator.
 *
 * Plain C89 aggregates rather than Objective-C classes: allocRange runs
 * once per draw batch and the node walks run per frame, making this the
 * one piece of driver-internal state whose accessor dispatch multiplies
 * with scene complexity.  As C structs with static functions the
 * allocator inlines into its callers, drops the per-node isa/refcount
 * words, and (measured on arm64 -O2 against the class version) halves
 * the instruction count and cuts total memory operations by more than a
 * third -- objc_msgSend boundaries otherwise force the compiler to
 * reload every field after each opaque call.  The MTLBuffer / MTLDevice
 * references are owned through RARCH_STRUCT_ASSIGN, exactly like the engine's
 * unretained slots, so the ownership discipline is identical in ARC and
 * MRC builds. */
typedef struct buffer_node
{
   __unsafe_unretained id<MTLBuffer> src; /* owned: one ref per node */
   NSUInteger allocated;
   unsigned idle;                       /* times unused in a row */
   struct buffer_node *next;
} buffer_node_t;

typedef struct buffer_chain
{
   __unsafe_unretained id<MTLDevice> device; /* owned */
   NSUInteger block_len;
   buffer_node_t *head;
   NSUInteger offset;                        /* offset into *cur */
   buffer_node_t *cur;                       /* borrow into head list */
   NSUInteger length;
   NSUInteger allocated;
} buffer_chain_t;

static void buffer_chain_init(buffer_chain_t *chain,
      id<MTLDevice> device, NSUInteger block_len);
static void buffer_chain_clear(buffer_chain_t *chain);
static void buffer_chain_destroy(buffer_chain_t *chain);
static bool buffer_chain_alloc_range(buffer_chain_t *chain,
      BufferRange *range, NSUInteger length);
static void buffer_chain_commit_ranges(buffer_chain_t *chain);
static void buffer_chain_discard(buffer_chain_t *chain);

/* Staging slots per streaming texture: one per frame the GPU can
 * have in flight, so a texture updated every frame finds a free slot
 * rather than dropping every frame whose predecessor's blit has not
 * finished yet. */
#define METAL_STAGING_SLOTS MAX_INFLIGHT

@interface Texture()
{
@public
   /* Slot i of the staging buffer is busy from the commit of a blit
    * that reads it until that command buffer completes. Hazard
    * tracking orders one GPU access against another; it says nothing
    * about the CPU writing a slot the GPU still reads, so a frame
    * whose next slot is busy is dropped. Set by the updating thread
    * only when clear and cleared by the completed handler only when
    * set, each through __atomic stores: the handler runs on whatever
    * thread Metal finishes on. */
   int      _stagingBusy[METAL_STAGING_SLOTS];
   gfx_media_history_t _mediaHistory;
   /* The producer and viewer share these immutable texture versions.
    * Only the render owner touches the pool; staging lends stay separate. */
   __unsafe_unretained id<MTLTexture> *_mediaTextures;
   unsigned _mediaTextureCount;
   bool _mediaBorrowable;
   unsigned _stagingNext;
   /* Slots lent to a producer (metal_texture_lend), which writes them
    * itself: an update from other memory never uses them. Touched
    * only on the thread that updates. */
   unsigned _stagingLent;
   /* Made by newPlanarTexture: its updates are planar frames */
   bool     _planar;
}
@property (nonatomic, readwrite, strong) id<MTLTexture> texture;
@property (nonatomic, readwrite, strong) id<MTLSamplerState> sampler;
/* Staging for a streaming update: the pixels go here and the GPU
 * copies them into the texture, so the copy is ordered against the
 * draws that sample it (see metal_update_texture). One buffer of
 * METAL_STAGING_SLOTS frame-sized slots, made on the first update and
 * kept, since a streaming texture updates every frame. */
@property (nonatomic, readwrite, strong) id<MTLBuffer> staging;
@end

/* An installed menu effect: [0] unblended, [1] blended, each for the
 * BGRA8 targets and for the RGBA16Float HDR overlay and glow */
typedef struct metal_effect
{
   struct metal_effect *next; /* the context's others */
   __unsafe_unretained id<MTLRenderPipelineState> states[2];
   __unsafe_unretained id<MTLRenderPipelineState> states_f16[2];
   unsigned flags;
} metal_effect_t;

static void metal_effect_free(metal_effect_t *fx)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      RARCH_STRUCT_ASSIGN(fx->states[i], nil);
      RARCH_STRUCT_ASSIGN(fx->states_f16[i], nil);
   }
   free(fx);
}

/* The completion block owns this result independently of the context.
 * Publish once, after the pipeline has been retained. */
@interface RArchMetalPlasticPipeline : NSObject
{
@public
   bool ready;
   id<MTLRenderPipelineState> state;
}
@end

@implementation RArchMetalPlasticPipeline
#if !__has_feature(objc_arc)
- (void)dealloc
{
   [state release];
   [super dealloc];
}
#endif
@end

/* METAL_CONVERSION_RESULT_BEGIN */
/* Completion can outlive the context. The render thread reads state only
 * after the completion handler publishes it. */
@interface RArchMetalConversion : NSObject
{
@public
   bool ready;
   bool from_buffer;
   id<MTLComputePipelineState> state;
}
@end

@implementation RArchMetalConversion
#if !__has_feature(objc_arc)
- (void)dealloc
{
   [state release];
   [super dealloc];
}
#endif
@end
/* METAL_CONVERSION_RESULT_END */

enum metal_font_shader
{
   METAL_FONT_A8,
   METAL_FONT_A16,
   METAL_FONT_COUNT
};

/* What the frames are drawn with: the queue, the drawables and the memory
 * the CPU writes for them, and the pipelines the menu and the text share.
 * One for as long as the driver; whoever else has it has it borrowed. The
 * objects in it are owned (RARCH_STRUCT_ASSIGN). */
struct metal_context
{
   __unsafe_unretained id<MTLDevice> device;
   __unsafe_unretained id<MTLLibrary> library;
   /* The command buffer of the frame */
   __unsafe_unretained id<MTLCommandBuffer> command_buffer;
   /* The installed menu effects, kept for as long as the context */
   metal_effect_t *effects;
   /* Every pass is begun from this one, which holds no texture between */
   __unsafe_unretained MTLRenderPassDescriptor *pass;
   /* What rce draws into, and what it did before a glow */
   __unsafe_unretained id<MTLTexture> target;
   __unsafe_unretained id<MTLTexture> bloom_restore;
   __unsafe_unretained id<MTLTexture> bloom_tex[2];
   __unsafe_unretained id<MTLRenderPipelineState> bloom_state;
   __unsafe_unretained id<MTLRenderPipelineState> bloom_small_add_state;
   __unsafe_unretained id<MTLRenderPipelineState> bloom_add_state;
   menu_bloom_pass_t bloom_plan[MENU_BLOOM_PASSES];
   unsigned bloom_passes;
   MTLPixelFormat bloom_format;
   unsigned bloom_dims;
   BOOL bloom_failed;
   /* The menu's backdrop blur: the rect halved into
    * blur_tex[MENU_BLUR_COPY] from the target itself where it can be
    * read and is drawn whole, else from blur_copy; blurred between
    * blur_tex[0] and [1], laid back over the rect by blur_mix_state */
   __unsafe_unretained id<MTLTexture> blur_tex[3];
   __unsafe_unretained id<MTLTexture> blur_copy;
   __unsafe_unretained id<MTLRenderPipelineState> blur_mix_state;
   MTLPixelFormat blur_mix_format;
   unsigned blur_dims;
   BOOL blur_failed;
   void *frame_sdr_pipeline;
   __unsafe_unretained id<MTLCommandQueue> command_queue;
   __unsafe_unretained CAMetalLayer *layer;
   __unsafe_unretained id<CAMetalDrawable> drawable;
   video_viewport_t viewport;
   __unsafe_unretained RArchMetalPlasticPipeline *plastic[2][2]; /* text, HDR */
   /* Shared across font faces and sizes, indexed by shader and HDR target. */
   __unsafe_unretained id<MTLRenderPipelineState> font_states[METAL_FONT_COUNT][2];
   __unsafe_unretained id<MTLSamplerState> samplers[TEXTURE_FILTER_MIPMAP_NEAREST + 1];
   /* 16-bit pixels to BGRA8888, out of a buffer; and out of a texture, for
    * a library that has no such kernels, with that texture */
   __unsafe_unretained RArchMetalConversion *conversion[RPixelFormatCount];
   __unsafe_unretained id<MTLTexture> filter_src;

   /* Main render pass state */
   __unsafe_unretained id<MTLRenderCommandEncoder> rce;
   /* The drawable has been drawn into this frame: a pass on it again
    * loads it */
   bool drawable_begun;

   __unsafe_unretained id<MTLCommandBuffer> blit_command_buffer;

   /* The planar conversion (metal_context_planar_kernel) */
   __unsafe_unretained id<MTLComputePipelineState> planar_kernel;
   volatile bool planar_failed;

   NSUInteger current_chain;
   buffer_chain_t chain[CHAIN_LENGTH];
   /* The command buffer that last read each: it is written again once
    * that has completed */
   __unsafe_unretained id<MTLCommandBuffer> chain_reader[CHAIN_LENGTH];
   MTLClearColor clear_color;

   __unsafe_unretained id<MTLRenderPipelineState> states[VIDEO_SHADER_PROGRAM_COUNT][2];
   __unsafe_unretained id<MTLRenderPipelineState> clear_state;
   /* The same for the HDR UI overlay, which is RGBA16Float: every UI
    * draw goes there while HDR is on (see rce), and a pipeline's colour
    * format must be its target's. metal_context_stock_shader picks one. */
   __unsafe_unretained id<MTLRenderPipelineState> states_f16[VIDEO_SHADER_PROGRAM_COUNT][2];
   __unsafe_unretained id<MTLRenderPipelineState> clear_state_f16;
   /* An RGBA16Float texture, linear scRGB, into the overlay */
   __unsafe_unretained id<MTLRenderPipelineState> linear_state_f16;

   bool capture_enabled;
   __unsafe_unretained id<MTLTexture> back_buffer;
   __unsafe_unretained id<MTLBuffer> read_buffer; /* of metal_context_read_rect */

   /* A GPU recording: each frame's command buffer ends in a copy of its
    * viewport into one of these, and the recorder reads them in turn */
   record_ring_t record_ring;
   struct
   {
      __unsafe_unretained id<MTLBuffer> pixels;
      struct metal_record_loan *loan;  /* what @pixels is lent by */
      __unsafe_unretained id<MTLCommandBuffer> copy; /* nil: it is done */
      MTLRegion rect;                  /* metal_context_visible_rect's */
      unsigned at;
      unsigned dims;                   /* the viewport's, 0 if it failed */
   } record_slot[RECORD_RING_SLOTS];
   bool record_kept;                   /* there are buffers to let go */
   bool record_frame;                  /* this frame is one to record, */
   bool record_game_only;              /* before the UI is drawn on it */

   unsigned rotation;

   Uniforms uniforms;
   Uniforms uniforms_no_rotate;

   /* HDR: left at zero where METAL_HDR_AVAILABLE is 0 */
   bool hdr_enabled;
   unsigned hdr_output_mode;            /* METAL_HDR_OUTPUT_* */
   unsigned hdr_active_output_mode;
   MTLPixelFormat hdr_offscreen_format; /* RGBA16Float / RGB10A2Unorm etc. */
   MTLPixelFormat hdr_drawable_format;  /* swapchain format when HDR on */
   __unsafe_unretained id<MTLTexture> hdr_readback_tex; /* BGRA8, for screenshots */

   /* SDR overlay offscreen.  In HDR mode, all menu / overlay / OSD / font
    * draws render into this BGRA8 texture via the stock SDR pipelines (all
    * compiled against BGRA8).  The HDR composite pass at end-of-frame
    * samples both the core video source and this overlay, encodes the core
    * into the HDR drawable's colour space, then alpha-blends the SDR
    * overlay on top (after applying paper-white scaling so UI brightness
    * matches the user's configured menu_nits). */
   __unsafe_unretained id<MTLTexture> sdr_overlay_tex;
   NSUInteger sdr_overlay_w, sdr_overlay_h;
   /* True when the SDR overlay encoder has been opened at least once
    * this frame (and therefore the overlay has been cleared).  If no
    * UI drew anything, the overlay stays untouched from the previous
    * frame — we'd either blend in stale or uninitialised content.
    * metal_context_hdr_composite skips the UI when this is false. */
   bool sdr_overlay_dirty;

   /* Composite pipelines.  Forward-HDR-encode the core source into the
    * drawable (blending off; drawable just got cleared), and then encode
    * the BGRA8 SDR overlay on top with Metal alpha blending to composite
    * the UI layer over the core.  Two variants per HDR output mode. */
   __unsafe_unretained id<MTLRenderPipelineState> hdr_composite_state_hdr10;
   __unsafe_unretained id<MTLRenderPipelineState> hdr_composite_state_scrgb;
   __unsafe_unretained id<MTLRenderPipelineState> hdr_movie_composite_state_hdr10;
   __unsafe_unretained id<MTLRenderPipelineState> hdr_movie_composite_state_scrgb;
   __unsafe_unretained id<MTLRenderPipelineState> hdr_menu_composite_state_hdr10;
   __unsafe_unretained id<MTLRenderPipelineState> hdr_menu_composite_state_scrgb;
   /* Tonemap ("run HDR offscreen back down to BGRA8 for readback"). */
   __unsafe_unretained id<MTLRenderPipelineState> hdr_tonemap_state;
   /* Sampler used for both composite and tonemap source reads. */
   __unsafe_unretained id<MTLSamplerState> hdr_sampler_linear;

   HDRUniforms hdr_uniforms;
   /* Per-mode override flags that track the Vulkan
    * set_hdr_inverse_tonemap()/set_hdr10() calls. */
   bool hdr_shader_emits_hdr10;
   bool hdr_shader_emits_hdr16;
};

static void metal_context_set_display_sync(metal_context_t *context,
      bool displaySyncEnabled);
static id<MTLRenderPipelineState> metal_context_sdr_state(metal_context_t *context,
      MTLRenderPipelineDescriptor *psd, NSError **err);
static id<MTLRenderPipelineState> metal_context_twin_f16(metal_context_t *context,
      MTLRenderPipelineDescriptor *psd);
static MTLVertexDescriptor *metal_context_sprite_vertex_descriptor(metal_context_t *context);
static bool metal_context_init_clear_state(metal_context_t *context);
static bool metal_context_init_menu_states(metal_context_t *context);
static id<MTLTexture> metal_context_new_image(metal_context_t *context,
      struct texture_image image, bool mipmapped);
static id<CAMetalDrawable> metal_context_next_drawable(metal_context_t *context);
static id<MTLCommandBuffer> metal_context_blit_command_buffer(metal_context_t *context);
static id<MTLRenderCommandEncoder> metal_context_pass_into(metal_context_t *context,
      id<MTLTexture> texture, MTLLoadAction load, MTLClearColor clear,
      id<MTLCommandBuffer> cb);
static void metal_context_end_drawing(metal_context_t *context);
static void metal_context_record_free(metal_context_t *context);
static void metal_context_record_take(metal_context_t *context);
static void metal_context_begin_layer(metal_context_t *context,
      id<MTLTexture> tex);
static void metal_context_end_layer(metal_context_t *context);
static bool metal_context_alloc_range(metal_context_t *context,
      BufferRange *range, NSUInteger length);

/* Drops the frame's encoder and everything else the context has */
static void metal_context_free(metal_context_t *context)
{
   unsigned i, j;

   if (!context)
      return;
   if (context->frame_sdr_pipeline)
      CFRelease(context->frame_sdr_pipeline);
   while (context->effects)
   {
      metal_effect_t *next = context->effects->next;
      metal_effect_free(context->effects);
      context->effects = next;
   }
   for (i = 0; i < CHAIN_LENGTH; i++)
   {
      buffer_chain_destroy(&context->chain[i]);
      RARCH_STRUCT_ASSIGN(context->chain_reader[i], nil);
   }
   for (i = 0; i < 2; i++)
      for (j = 0; j < 2; j++)
         RARCH_STRUCT_ASSIGN(context->plastic[i][j], nil);
   for (i = 0; i < METAL_FONT_COUNT; i++)
      for (j = 0; j < 2; j++)
         RARCH_STRUCT_ASSIGN(context->font_states[i][j], nil);
   for (i = 0; i <= TEXTURE_FILTER_MIPMAP_NEAREST; i++)
      RARCH_STRUCT_ASSIGN(context->samplers[i], nil);
   for (i = 0; i < RPixelFormatCount; i++)
      RARCH_STRUCT_ASSIGN(context->conversion[i], nil);
   for (i = 0; i < VIDEO_SHADER_PROGRAM_COUNT; i++)
   {
      for (j = 0; j < 2; j++)
      {
         RARCH_STRUCT_ASSIGN(context->states[i][j], nil);
         RARCH_STRUCT_ASSIGN(context->states_f16[i][j], nil);
      }
   }
   for (i = 0; i < 2; i++)
      RARCH_STRUCT_ASSIGN(context->bloom_tex[i], nil);
   for (i = 0; i < 3; i++)
      RARCH_STRUCT_ASSIGN(context->blur_tex[i], nil);
   RARCH_STRUCT_ASSIGN(context->pass, nil);
   RARCH_STRUCT_ASSIGN(context->target, nil);
   RARCH_STRUCT_ASSIGN(context->bloom_restore, nil);
   RARCH_STRUCT_ASSIGN(context->bloom_state, nil);
   RARCH_STRUCT_ASSIGN(context->bloom_small_add_state, nil);
   RARCH_STRUCT_ASSIGN(context->bloom_add_state, nil);
   RARCH_STRUCT_ASSIGN(context->blur_copy, nil);
   RARCH_STRUCT_ASSIGN(context->blur_mix_state, nil);
   RARCH_STRUCT_ASSIGN(context->drawable, nil);
   RARCH_STRUCT_ASSIGN(context->filter_src, nil);
   RARCH_STRUCT_ASSIGN(context->rce, nil);
   RARCH_STRUCT_ASSIGN(context->blit_command_buffer, nil);
   RARCH_STRUCT_ASSIGN(context->planar_kernel, nil);
   RARCH_STRUCT_ASSIGN(context->clear_state, nil);
   RARCH_STRUCT_ASSIGN(context->clear_state_f16, nil);
   RARCH_STRUCT_ASSIGN(context->linear_state_f16, nil);
   RARCH_STRUCT_ASSIGN(context->back_buffer, nil);
   RARCH_STRUCT_ASSIGN(context->read_buffer, nil);
   metal_context_record_free(context);
   RARCH_STRUCT_ASSIGN(context->hdr_readback_tex, nil);
   RARCH_STRUCT_ASSIGN(context->sdr_overlay_tex, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_composite_state_hdr10, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_composite_state_scrgb, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_hdr10, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_scrgb, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_menu_composite_state_hdr10, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_menu_composite_state_scrgb, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_tonemap_state, nil);
   RARCH_STRUCT_ASSIGN(context->hdr_sampler_linear, nil);
   RARCH_STRUCT_ASSIGN(context->command_buffer, nil);
   RARCH_STRUCT_ASSIGN(context->command_queue, nil);
   RARCH_STRUCT_ASSIGN(context->layer, nil);
   RARCH_STRUCT_ASSIGN(context->library, nil);
   RARCH_STRUCT_ASSIGN(context->device, nil);
   free(context);
}

/* NULL when the library has not the pipelines everything is drawn with. A
 * @queue is the one to go on with, that a core has; nil for a new one. */
static metal_context_t *metal_context_new(id<MTLDevice> d,
      id<MTLCommandQueue> queue, CAMetalLayer *layer, id<MTLLibrary> library)
{
   unsigned i;
   metal_context_t *context = (metal_context_t *)calloc(1, sizeof(*context));

   if (!context)
      return NULL;

   RARCH_STRUCT_ASSIGN(context->device, d);
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 14, 0), APPLE_RUNTIME_VER(12, 0, 0), APPLE_RUNTIME_VER(12, 0, 0)))
      context->frame_sdr_pipeline = metal_frame_sdr_pipeline_create(
            (__bridge void *)d, (__bridge void *)library);
   RARCH_STRUCT_ASSIGN(context->layer, layer);
#ifdef RETRO_ATOMIC_HAS_64
   retro_atomic_store_release_64(&metal_presented_at, 0);
#endif
#if TARGET_OS_OSX
   context->layer.framebufferOnly = NO;
   metal_context_set_display_sync(context, true);
#endif
   /* Configure drawable pool for triple-buffering */
   if (apple_runtime_available(APPLE_RUNTIME_VER(10, 15, 4), APPLE_RUNTIME_VER(13, 0, 0), APPLE_RUNTIME_VER(13, 0, 0)))
      apple_rt_send_long(context->layer,
            sel_registerName("setMaximumDrawableCount:"), MAX_INFLIGHT);
   RARCH_STRUCT_ASSIGN(context->library, library);
   RARCH_STRUCT_ASSIGN(context->command_queue, queue
         ? queue : RARCH_AUTORELEASE_R([d newCommandQueue]));
   context->clear_color = MTLClearColorMake(0, 0, 0, 1);
   RARCH_STRUCT_ASSIGN(context->pass,
         RARCH_AUTORELEASE_R([MTLRenderPassDescriptor new]));
   context->pass.colorAttachments[0].storeAction = MTLStoreActionStore;
   context->uniforms_no_rotate.projectionMatrix = metal_unit_projection();
   context->uniforms.projectionMatrix = context->uniforms_no_rotate.projectionMatrix;

   {
      MTLSamplerDescriptor *sd = RARCH_AUTORELEASE_R([MTLSamplerDescriptor new]);

      sd.label = @"NEAREST";
      RARCH_STRUCT_ASSIGN(context->samplers[TEXTURE_FILTER_NEAREST],
            RARCH_AUTORELEASE_R([d newSamplerStateWithDescriptor:sd]));

      sd.mipFilter = MTLSamplerMipFilterNearest;
      sd.label = @"MIPMAP_NEAREST";
      RARCH_STRUCT_ASSIGN(context->samplers[TEXTURE_FILTER_MIPMAP_NEAREST],
            RARCH_AUTORELEASE_R([d newSamplerStateWithDescriptor:sd]));

      sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
      sd.minFilter = MTLSamplerMinMagFilterLinear;
      sd.magFilter = MTLSamplerMinMagFilterLinear;
      sd.label = @"LINEAR";
      RARCH_STRUCT_ASSIGN(context->samplers[TEXTURE_FILTER_LINEAR],
            RARCH_AUTORELEASE_R([d newSamplerStateWithDescriptor:sd]));

      sd.mipFilter = MTLSamplerMipFilterLinear;
      sd.label = @"MIPMAP_LINEAR";
      RARCH_STRUCT_ASSIGN(context->samplers[TEXTURE_FILTER_MIPMAP_LINEAR],
            RARCH_AUTORELEASE_R([d newSamplerStateWithDescriptor:sd]));
   }

   if (  !metal_context_init_clear_state(context)
       || !metal_context_init_menu_states(context))
   {
      metal_context_free(context);
      return NULL;
   }

   for (i = 0; i < CHAIN_LENGTH; i++)
      buffer_chain_init(&context->chain[i], context->device, 65536);

#if METAL_HDR_AVAILABLE
   /* HDR composite & tonemap pipelines are compiled lazily the first
    * time HDR is enabled; compiling them here would waste memory when
    * HDR is never turned on.  Just set defaults. */
   context->hdr_output_mode             = METAL_HDR_OUTPUT_OFF;
   context->hdr_active_output_mode      = METAL_HDR_OUTPUT_OFF;
   context->hdr_offscreen_format        = MTLPixelFormatInvalid;
   context->hdr_drawable_format         = context->layer.pixelFormat;
   context->hdr_uniforms.mvp            = context->uniforms_no_rotate.projectionMatrix;
   context->hdr_uniforms.BrightnessNits = 200.0f;
   context->hdr_uniforms.SubpixelLayout = 0u;
   context->hdr_uniforms.Scanlines      = 0.0f;
   context->hdr_uniforms.ExpandGamut    = 0u;
   context->hdr_uniforms.InverseTonemap = 1.0f;
   context->hdr_uniforms.HDR10          = 1.0f;
   context->hdr_uniforms.HDRMode        = 0u;
   context->hdr_uniforms.PaperWhiteNits = 200.0f;
   context->hdr_uniforms.Rotation       = 0u;
#endif
   return context;
}

static BOOL metal_context_movie_hdr_supported(metal_context_t *context)
{
#if METAL_HDR_AVAILABLE
   return context->hdr_enabled && context->hdr_movie_composite_state_hdr10 && context->hdr_movie_composite_state_scrgb;
#else
   return NO;
#endif
}

static void metal_context_set_viewport(metal_context_t *context,
      video_viewport_t *viewport)
{
   context->viewport            = *viewport;
   context->uniforms.outputSize = simd_make_float2(VIDEO_SCALE_W(context->viewport.full_dims), VIDEO_SCALE_H(context->viewport.full_dims));
}

#pragma mark - HDR

/* HDR-specific setters exposed for the poke interface. */
static void metal_context_set_hdr_paper_white_nits(metal_context_t *context,
      float nits)
{
#if METAL_HDR_AVAILABLE
   /* Clamp to avoid division-by-zero / negative paper-white in the shader.
    * The Vulkan driver does not clamp, but settings UI lets values go to 0
    * and our Tonemap function would collapse. */
   if (nits < 1.0f)
      nits = 1.0f;
   context->hdr_uniforms.BrightnessNits = nits;
#else
   (void)nits;
#endif
}

static void metal_context_set_hdr_menu_nits(metal_context_t *context,
      float nits)
{
#if METAL_HDR_AVAILABLE
   /* Drives the SDR-overlay blend paper-white independently of the core
    * video paper-white (context->hdr_uniforms.BrightnessNits).  The composite
    * fragment scales the decoded sRGB overlay by PaperWhiteNits / 80 in
    * scRGB mode, and inverse-tonemaps the overlay to PaperWhiteNits
    * before PQ encoding in HDR10 mode.  Matches Vulkan's menu composite
    * pass having its own brightness value. */
   context->hdr_uniforms.PaperWhiteNits = nits;
#else
   (void)nits;
#endif
}

static void metal_context_set_hdr_expand_gamut(metal_context_t *context,
      unsigned expandGamut)
{
#if METAL_HDR_AVAILABLE
   context->hdr_uniforms.ExpandGamut = expandGamut;
#else
   (void)expandGamut;
#endif
}

static void metal_context_set_hdr_scanlines(metal_context_t *context,
      bool scanlines)
{
#if METAL_HDR_AVAILABLE
   context->hdr_uniforms.Scanlines = scanlines ? 1.0f : 0.0f;
#else
   (void)scanlines;
#endif
}

static void metal_context_set_hdr_subpixel_layout(metal_context_t *context,
      unsigned layout)
{
#if METAL_HDR_AVAILABLE
   context->hdr_uniforms.SubpixelLayout = layout;
#else
   (void)layout;
#endif
}

/* Shader-emitted HDR path: set by metal_load_finalize after parsing a shader preset,
 * tells the composite fragment to pass the final pass through without
 * inverse-tonemap / PQ encode. */
static void metal_context_set_hdr_shader_emits(metal_context_t *context,
      bool emitsHDR10, bool emitsHDR16)
{
#if METAL_HDR_AVAILABLE
   context->hdr_shader_emits_hdr10 = emitsHDR10;
   context->hdr_shader_emits_hdr16 = emitsHDR16;

   /* Mirror the Vulkan vulkan_set_hdr_inverse_tonemap / set_hdr10 logic:
    * when the chain already outputs in the target HDR space, the
    * composite pass bypasses inverse-tonemap + PQ encode and either
    * passes through (mode match) or converts (PQ -> scRGB, mode 3).  */
   if (context->hdr_output_mode == METAL_HDR_OUTPUT_SCRGB)
   {
      if (emitsHDR16)
      {
         /* Shader emits FP16 scRGB-compatible content — passthrough. */
         context->hdr_uniforms.HDRMode        = METAL_HDR_OUTPUT_SCRGB;
         context->hdr_uniforms.InverseTonemap = 0.0f;
         context->hdr_uniforms.HDR10          = 0.0f;
      }
      else if (emitsHDR10)
      {
         /* Shader emits PQ HDR10 but swapchain is scRGB — convert. */
         context->hdr_uniforms.HDRMode        = 3u;
         context->hdr_uniforms.InverseTonemap = 0.0f;
         context->hdr_uniforms.HDR10          = 0.0f;
      }
      else
      {
         /* SDR shader output -> scRGB via inverse-tonemap. */
         context->hdr_uniforms.HDRMode        = METAL_HDR_OUTPUT_SCRGB;
         context->hdr_uniforms.InverseTonemap = 1.0f;
         context->hdr_uniforms.HDR10          = 0.0f;
      }
   }
   else if (context->hdr_output_mode == METAL_HDR_OUTPUT_HDR10)
   {
      if (emitsHDR10 || emitsHDR16)
      {
         /* Shader emits native HDR that the swapchain can accept — passthrough. */
         context->hdr_uniforms.HDRMode        = METAL_HDR_OUTPUT_HDR10;
         context->hdr_uniforms.InverseTonemap = 0.0f;
         context->hdr_uniforms.HDR10          = 0.0f;
      }
      else
      {
         /* SDR shader output -> HDR10 via inverse-tonemap + PQ encode. */
         context->hdr_uniforms.HDRMode        = METAL_HDR_OUTPUT_HDR10;
         context->hdr_uniforms.InverseTonemap = 1.0f;
         context->hdr_uniforms.HDR10          = 1.0f;
      }
   }
   else
   {
      context->hdr_uniforms.HDRMode        = 0u;
      context->hdr_uniforms.InverseTonemap = 0.0f;
      context->hdr_uniforms.HDR10          = 0.0f;
   }
#else
   (void)emitsHDR10;
   (void)emitsHDR16;
#endif
}

static void metal_context_set_rotation(metal_context_t *context,
      unsigned rotation)
{
   float cz, sz;
   matrix_float4x4 *m = &context->uniforms.projectionMatrix;
   if (context->rotation == rotation)
      return;
   context->rotation = rotation;

   /* Rotate the unit projection directly. The Z column stays fixed. */
   __sincosf((float)(M_PI * (270 * rotation) / 180.0f), &sz, &cz);
   m->columns[0] = simd_make_float4(2 * cz, -2 * sz, 0, 0);
   m->columns[1] = simd_make_float4(-2 * sz, -2 * cz, 0, 0);
   m->columns[3] = simd_make_float4(sz - cz, sz + cz, 0, 1);
}

static void metal_context_set_display_sync(metal_context_t *context,
      bool displaySyncEnabled)
{
#if TARGET_OS_OSX
   /* Before macOS 10.13 a layer always waits for the display */
   if ([context->layer respondsToSelector:@selector(setDisplaySyncEnabled:)])
      context->layer.displaySyncEnabled = displaySyncEnabled;
#endif
}

#pragma mark - shaders

static MTLRenderPipelineDescriptor *metal_sprite_descriptor(metal_context_t *context,
      NSString *vertex, NSString *fragment)
{
   MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.label = fragment;
   MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
   /* HDR callers switch this descriptor to the RGBA16Float overlay. */
   ca.pixelFormat                 = MTLPixelFormatBGRA8Unorm;
   ca.blendingEnabled             = YES;
   ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
   ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
   ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
   ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
   psd.sampleCount                = 1;
   psd.vertexDescriptor           = metal_context_sprite_vertex_descriptor(context);
   psd.vertexFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:vertex]);
   psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:fragment]);
   return psd;
}

/* Start only the effect requested by this draw. Use stock blending while
 * compilation is pending or if this library lacks the optional effect. */
static id<MTLRenderPipelineState> metal_plastic_pipeline(metal_context_t *context,
      bool text)
{
   bool hdr = context->hdr_enabled;
   RArchMetalPlasticPipeline *result = context->plastic[text][hdr];
   if (!result)
   {
      MTLRenderPipelineDescriptor *psd;
      result = RARCH_AUTORELEASE_R([RArchMetalPlasticPipeline new]);
      if (!result)
         return nil;
      RARCH_STRUCT_ASSIGN(context->plastic[text][hdr], result);
      psd = metal_sprite_descriptor(context, text ? @"sprite_vertex" : @"stock_vertex",
            text ? @"xmb_font_fragment" : @"xmb_plastic_fragment");
      if (!psd.vertexFunction || !psd.fragmentFunction)
         return nil;
      if (hdr)
         psd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
      else
         psd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorOne;
      [context->device newRenderPipelineStateWithDescriptor:psd
            completionHandler:^(id<MTLRenderPipelineState> pipeline, NSError *error) {
               (void)error;
               result->state = RARCH_RETAIN(pipeline);
               __atomic_store_n(&result->ready, true, __ATOMIC_RELEASE);
            }];
   }
   return __atomic_load_n(&result->ready, __ATOMIC_ACQUIRE) ? result->state : nil;
}

static id<MTLRenderPipelineState> metal_context_stock_shader(metal_context_t *context,
      int index, bool blend)
{
   assert(index > 0 && index < VIDEO_SHADER_PROGRAM_COUNT);

   if (index == VIDEO_SHADER_XMB_PLASTIC)
   {
      id<MTLRenderPipelineState> state = metal_plastic_pipeline(context, false);
      if (state)
         return state;
      blend = YES;
   }
   index = VIDEO_SHADER_STOCK_BLEND;
   return context->hdr_enabled && context->states_f16[index][blend ? 1 : 0]
      ? context->states_f16[index][blend ? 1 : 0]
      : context->states[index][blend ? 1 : 0];
}

/* A menu effect's pipelines, made from its desc: an object the context
 * keeps until it goes, NULL when they cannot be had */
static void *metal_context_install_effect(metal_context_t *context,
      const gfx_display_effect_desc_t *desc)
{
   NSError *err = nil;
   metal_effect_t *fx;
   MTLRenderPipelineDescriptor *psd;
   MTLRenderPipelineColorAttachmentDescriptor *ca;
   bool mesh;
   if (!desc || !desc->metal_vertex || !desc->metal_fragment || !context->library)
      return NULL;
   mesh = (desc->flags & GFX_EFFECT_MESH) != 0;
   psd  = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   ca   = psd.colorAttachments[0];
   /* As the stock pipelines: BGRA8Unorm, the SDR overlay or the drawable */
   ca.pixelFormat                 = MTLPixelFormatBGRA8Unorm;
   ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
   ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
   ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
   ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
   psd.sampleCount                = 1;
   psd.vertexDescriptor           = metal_context_sprite_vertex_descriptor(context);
   psd.label                      = [NSString stringWithUTF8String:desc->metal_fragment];
   psd.vertexFunction             = RARCH_AUTORELEASE_R([context->library
         newFunctionWithName:[NSString stringWithUTF8String:desc->metal_vertex]]);
   psd.fragmentFunction           = RARCH_AUTORELEASE_R([context->library
         newFunctionWithName:[NSString stringWithUTF8String:desc->metal_fragment]]);
   if (!psd.vertexFunction || !psd.fragmentFunction)
      return NULL;

   if (!(fx = (metal_effect_t *)calloc(1, sizeof(*fx))))
      return NULL;
   fx->flags  = desc->flags;
   /* The mesh effects are drawn unblended too, and blended by adding;
    * the others blended by their alpha only */
   if (mesh)
   {
      ca.blendingEnabled           = NO;
      RARCH_STRUCT_ASSIGN(fx->states[0], RARCH_AUTORELEASE_R(
               [context->device newRenderPipelineStateWithDescriptor:psd error:&err]));
      RARCH_STRUCT_ASSIGN(fx->states_f16[0],
            RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
      ca.sourceRGBBlendFactor      = MTLBlendFactorOne;
      ca.destinationRGBBlendFactor = MTLBlendFactorOne;
   }
   ca.blendingEnabled              = YES;
   RARCH_STRUCT_ASSIGN(fx->states[1],
         RARCH_AUTORELEASE_R(metal_context_sdr_state(context, psd, &err)));
   RARCH_STRUCT_ASSIGN(fx->states_f16[1],
         RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
   if (!fx->states[1] || (mesh && !fx->states[0]))
   {
      RARCH_ERR("[Metal] Error creating a menu effect's pipeline state %s.\n",
            err ? err.localizedDescription.UTF8String : "");
      metal_effect_free(fx);
      return NULL;
   }
   fx->next = context->effects;
   context->effects = fx;
   return fx;
}

/* An installed effect's pipeline for the target bound now */
static id<MTLRenderPipelineState> metal_context_effect_state(metal_context_t *context,
      void *effect, bool blend)
{
   const metal_effect_t *fx = (const metal_effect_t *)effect;
   unsigned i               = blend ? 1 : 0;
   if (!fx)
      return nil;
   if (!fx->states[i])
      i = 1;
   /* The glow's small images are RGBA16Float */
   if (context->bloom_dims)
      return fx->states_f16[i];
   return context->hdr_enabled && fx->states_f16[i] ? fx->states_f16[i] : fx->states[i];
}

/* The overlay pipeline for an RGBA16Float (linear scRGB) texture while
 * HDR is on; nil otherwise. Takes the menu nits and the composite's
 * ExpandGamut as a float4 at fragment buffer 0. */
static id<MTLRenderPipelineState> metal_context_linear_shader(metal_context_t *context)
{
   return context->hdr_enabled ? context->linear_state_f16 : nil;
}

/* What the menu composite pass shows the UI at: the menu nits and the
 * gamut expansion, for stock_fragment_linear's inverse */
static float metal_context_hdr_menu_nits(metal_context_t *context)
{
   return context->hdr_uniforms.PaperWhiteNits;
}

static unsigned metal_context_hdr_expand_gamut(metal_context_t *context)
{
   return (unsigned)context->hdr_uniforms.ExpandGamut;
}

/* Alpha keeps coverage, which the views UI layer is composited by; the
 * drawable's alpha is not shown. @psd is left as it was. */
static id<MTLRenderPipelineState> metal_context_sdr_state(metal_context_t *context,
      MTLRenderPipelineDescriptor *psd, NSError **err)
{
   id<MTLRenderPipelineState> st;
   MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
   MTLBlendFactor was = ca.sourceAlphaBlendFactor;
   if (ca.blendingEnabled)
      ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
   st = [context->device newRenderPipelineStateWithDescriptor:psd error:err];
   ca.sourceAlphaBlendFactor = was;
   return st;
}

/* @psd as made for BGRA8, made again for the RGBA16Float HDR overlay;
 * @psd is left as it was. */
static id<MTLRenderPipelineState> metal_context_twin_f16(metal_context_t *context,
      MTLRenderPipelineDescriptor *psd)
{
   NSError *err = nil;
   id<MTLRenderPipelineState> st;
   MTLPixelFormat was = psd.colorAttachments[0].pixelFormat;
   psd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
   st = [context->device newRenderPipelineStateWithDescriptor:psd error:&err];
   psd.colorAttachments[0].pixelFormat = was;
   return st;
}

static MTLVertexDescriptor *metal_context_sprite_vertex_descriptor(metal_context_t *context)
{
   MTLVertexDescriptor *vd = RARCH_AUTORELEASE_R([MTLVertexDescriptor new]);
   vd.attributes[0].offset = 0;
   vd.attributes[0].format = MTLVertexFormatFloat2;
   vd.attributes[1].offset = offsetof(SpriteVertex, texCoord);
   vd.attributes[1].format = MTLVertexFormatFloat2;
   vd.attributes[2].offset = offsetof(SpriteVertex, color);
   vd.attributes[2].format = MTLVertexFormatUShort4Normalized;
   vd.layouts[0].stride    = sizeof(SpriteVertex);
   return vd;
}

static bool metal_context_init_clear_state(metal_context_t *context)
{
   NSError *err = nil;
   MTLVertexDescriptor          *vd = metal_context_sprite_vertex_descriptor(context);
   MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.label                        = @"clear_state";

   MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
   /* Always BGRA8Unorm — see comment on _t_pipelineState init.  Clear is
    * invoked on the SDR overlay offscreen when HDR is on. */
   ca.pixelFormat       = MTLPixelFormatBGRA8Unorm;

   psd.vertexDescriptor = vd;
   psd.vertexFunction   = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"stock_vertex"]);
   psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"stock_fragment_color"]);

   if (!psd.vertexFunction || !psd.fragmentFunction)
   {
      RARCH_ERR("[Metal] Failed to load clear state shader functions.\n");
      return NO;
   }

   RARCH_STRUCT_ASSIGN(context->clear_state,
         RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:&err]));
   RARCH_STRUCT_ASSIGN(context->clear_state_f16,
         RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
   if (err != nil)
   {
      RARCH_ERR("[Metal] Error creating clear pipeline state %s.\n", err.localizedDescription.UTF8String);
      return NO;
   }

   return YES;
}

static bool metal_context_init_menu_states(metal_context_t *context)
{
   NSError *err = nil;
   MTLVertexDescriptor          *vd = metal_context_sprite_vertex_descriptor(context);
   MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.label                      = @"stock";

   MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
   /* Always BGRA8Unorm — see _t_pipelineState init.  Menu / snow / ribbon /
    * widget pipelines all render into the SDR overlay offscreen in HDR
    * mode; in SDR mode the drawable is BGRA8Unorm anyway. */
   ca.pixelFormat                 = MTLPixelFormatBGRA8Unorm;
   ca.blendingEnabled             = NO;
   ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
   ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
   ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
   ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;

   psd.sampleCount      = 1;
   psd.vertexDescriptor = vd;
   psd.vertexFunction   = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"stock_vertex"]);
   psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"stock_fragment"]);

   if (!psd.vertexFunction || !psd.fragmentFunction)
   {
      RARCH_ERR("[Metal] Failed to load stock shader functions.\n");
      return NO;
   }

   RARCH_STRUCT_ASSIGN(context->states[VIDEO_SHADER_STOCK_BLEND][0],
         RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:&err]));
   RARCH_STRUCT_ASSIGN(context->states_f16[VIDEO_SHADER_STOCK_BLEND][0],
         RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
   if (err != nil)
   {
      RARCH_ERR("[Metal] Error creating pipeline state %s.\n", err.localizedDescription.UTF8String);
      return NO;
   }

   psd.label                            = @"stock_blend";
   ca.blendingEnabled                   = YES;
   RARCH_STRUCT_ASSIGN(context->states[VIDEO_SHADER_STOCK_BLEND][1],
         RARCH_AUTORELEASE_R(metal_context_sdr_state(context, psd, &err)));
   RARCH_STRUCT_ASSIGN(context->states_f16[VIDEO_SHADER_STOCK_BLEND][1],
         RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
   {
      /* The blended stock pipeline with stock_fragment_linear, for the
       * HDR overlay only */
      id<MTLFunction> stockFrag = psd.fragmentFunction;
      psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library
            newFunctionWithName:@"stock_fragment_linear"]);
      if (psd.fragmentFunction)
         RARCH_STRUCT_ASSIGN(context->linear_state_f16,
               RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd)));
      psd.fragmentFunction = stockFrag;
   }
   if (err != nil)
   {
      RARCH_ERR("[Metal] Error creating pipeline state %s.\n", err.localizedDescription.UTF8String);
      return NO;
   }

   return YES;
}

#if METAL_HDR_AVAILABLE

/* Build the HDR composite + tonemap pipelines.
 *
 * Three render pipeline states are created up front:
 *   - composite(HDR10)  : offscreen (RGBA16Float) -> drawable (RGB10A2Unorm)
 *   - composite(scRGB)  : offscreen (RGBA16Float) -> drawable (RGBA16Float)
 *   - tonemap           : offscreen/drawable HDR -> BGRA8Unorm readback
 *
 * We need separate composite pipelines because the color attachment's pixel
 * format is baked into a MTLRenderPipelineState.  The fragment shader itself
 * is the same in both cases — the HDRMode uniform selects the math.
 *
 * hdr_drawable_format must be populated before calling this; metal_context_set_hdr_output_mode
 * takes care of that when it transitions from OFF -> on. */
static bool metal_context_init_hdr_pipelines(metal_context_t *context)
{
   if (   context->hdr_composite_state_hdr10    && context->hdr_composite_state_scrgb
       && context->hdr_menu_composite_state_hdr10 && context->hdr_menu_composite_state_scrgb
       && context->hdr_tonemap_state)
      return YES;

   NSError *err = nil;
   id<MTLFunction> vs = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"hdr_composite_vertex"]);
   id<MTLFunction> fsComp = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"hdr_composite_fragment"]);
   id<MTLFunction> fsTone = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"hdr_tonemap_fragment"]);
   id<MTLFunction> fsMovie = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"hdr_movie_fragment"]);
   if (!vs || !fsComp || !fsTone)
   {
      RARCH_ERR("[Metal] HDR pipelines: missing shader functions.\n");
      return NO;
   }

   /* Helper block: create one composite pipeline variant with the given
    * pixel format, label, and blend-enable flag.  Blend mode when
    * enabled matches Vulkan's HDR pipeline (SRC_ALPHA / ONE_MINUS_SRC_ALPHA
    * for both colour and alpha channels). */
   id<MTLRenderPipelineState> (^makeComposite)(MTLPixelFormat, NSString *, BOOL, id<MTLFunction>) =
   ^id<MTLRenderPipelineState>(MTLPixelFormat fmt, NSString *label, BOOL blend, id<MTLFunction> fragment)
   {
      NSError *e = nil;
      MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      psd.label            = label;
      psd.vertexFunction   = vs;
      psd.fragmentFunction = fragment;
      MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
      ca.pixelFormat = fmt;
      if (blend)
      {
         ca.blendingEnabled             = YES;
         ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
         ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
         ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
         ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      }
      id<MTLRenderPipelineState> s = [context->device newRenderPipelineStateWithDescriptor:psd error:&e];
      if (e)
      {
         RARCH_ERR("[Metal] HDR %s pipeline: %s.\n",
                   label.UTF8String, e.localizedDescription.UTF8String);
      }
      return s;
   };

   RARCH_STRUCT_ASSIGN(context->hdr_composite_state_hdr10,
         RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGB10A2Unorm,
                                               @"HDR composite core (HDR10)",
                                               NO, fsComp)));
   if (!context->hdr_composite_state_hdr10) return NO;

   RARCH_STRUCT_ASSIGN(context->hdr_composite_state_scrgb,
         RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGBA16Float,
                                               @"HDR composite core (scRGB)",
                                               NO, fsComp)));
   if (!context->hdr_composite_state_scrgb) return NO;

   RARCH_STRUCT_ASSIGN(context->hdr_menu_composite_state_hdr10,
         RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGB10A2Unorm,
                                               @"HDR composite menu (HDR10)",
                                               YES, fsComp)));
   if (!context->hdr_menu_composite_state_hdr10) return NO;

   RARCH_STRUCT_ASSIGN(context->hdr_menu_composite_state_scrgb,
         RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGBA16Float,
                                               @"HDR composite menu (scRGB)",
                                               YES, fsComp)));
   if (!context->hdr_menu_composite_state_scrgb) return NO;

   /* Optional movie pipelines must not change the core HDR startup gate. */
   if (fsMovie)
   {
      RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_hdr10,
            RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGB10A2Unorm,
            @"HDR movie (linear scRGB to PQ)", NO, fsMovie)));
      RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_scrgb,
            RARCH_AUTORELEASE_R(makeComposite(MTLPixelFormatRGBA16Float,
            @"HDR movie (linear scRGB)", NO, fsMovie)));
      if (!context->hdr_movie_composite_state_hdr10 || !context->hdr_movie_composite_state_scrgb)
      {
         RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_hdr10, nil);
         RARCH_STRUCT_ASSIGN(context->hdr_movie_composite_state_scrgb, nil);
      }
   }

   /* Tonemap (for screenshot/readback path). */
   {
      MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      psd.label                        = @"HDR tonemap (readback)";
      psd.vertexFunction               = vs;
      psd.fragmentFunction             = fsTone;
      psd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
      RARCH_STRUCT_ASSIGN(context->hdr_tonemap_state,
            RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:&err]));
      if (err)
      {
         RARCH_ERR("[Metal] HDR tonemap pipeline: %s.\n",
                   err.localizedDescription.UTF8String);
         return NO;
      }
   }

   /* Dedicated linear sampler for composite/tonemap source reads.  We could
    * reuse context->samplers[TEXTURE_FILTER_LINEAR] but tying ownership to the HDR
    * block keeps the resources a single cohesive group. */
   {
      MTLSamplerDescriptor *sd = RARCH_AUTORELEASE_R([MTLSamplerDescriptor new]);
      sd.label                 = @"HDR composite/tonemap";
      sd.minFilter             = MTLSamplerMinMagFilterLinear;
      sd.magFilter             = MTLSamplerMinMagFilterLinear;
      sd.sAddressMode          = MTLSamplerAddressModeClampToEdge;
      sd.tAddressMode          = MTLSamplerAddressModeClampToEdge;
      RARCH_STRUCT_ASSIGN(context->hdr_sampler_linear,
            RARCH_AUTORELEASE_R([context->device newSamplerStateWithDescriptor:sd]));
   }

   return YES;
}

/* (Re)allocate the HDR readback landing-pad + SDR overlay textures to
 * match the drawable.  Called from setHDROutputMode on enable and from
 * readBackBuffer on size changes.  The composite path samples directly
 * from the shader chain's last-pass RT (or the raw frame texture) as
 * the core source, and from the SDR overlay here as the UI source. */
static void metal_context_resize_hdr(metal_context_t *context, NSUInteger w,
      NSUInteger h)
{
   if (!context->hdr_enabled || w == 0 || h == 0)
      return;
   if (context->sdr_overlay_tex && context->sdr_overlay_w == w && context->sdr_overlay_h == h)
      return;
   RARCH_STRUCT_ASSIGN(context->hdr_readback_tex, nil); /* of the size before */

   /* SDR overlay offscreen — BGRA8Unorm for direct compatibility with the
    * stock/menu/font/clear pipelines (all compiled against BGRA8).
    * Private storage: we only sample it from the composite fragment, never
    * CPU-read it. */
   context->sdr_overlay_w = w;
   context->sdr_overlay_h = h;
   {
      MTLTextureDescriptor *td = [MTLTextureDescriptor
                                   texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                width:w
                                                               height:h
                                                            mipmapped:NO];
      /* RGBA16Float: the UI's alpha keeps every step, and a linear
       * texture's values above menu white reach the composite. The UI
       * pipelines draw here through their F16 twins (metal_context_stock_shader). */
      td.storageMode = MTLStorageModePrivate;
      td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
      id<MTLTexture> sdr = RARCH_AUTORELEASE_R([context->device newTextureWithDescriptor:td]);
      sdr.label          = @"SDR overlay (HDR)";
      RARCH_STRUCT_ASSIGN(context->sdr_overlay_tex, sdr);
   }

   context->hdr_uniforms.SourceSize = simd_make_float4((float)w, (float)h,
                                              1.0f / (float)w, 1.0f / (float)h);
   context->hdr_uniforms.OutputSize = simd_make_float4((float)w, (float)h,
                                              1.0f / (float)w, 1.0f / (float)h);
}

/* Transition between HDR-off and HDR-on, or between HDR10 and scRGB.
 * Reconfigures the CAMetalLayer pixel format + colourspace + EDR flag,
 * compiles pipelines on demand, and sizes the offscreen buffers. */
static void metal_context_set_hdr_output_mode(metal_context_t *context,
      unsigned mode, unsigned w, unsigned h)
{
   if (mode == context->hdr_output_mode && context->hdr_enabled == (mode != METAL_HDR_OUTPUT_OFF))
   {
      /* Same mode, just resize. */
      metal_context_resize_hdr(context, w, h);
      return;
   }

   bool wantEnable = (mode != METAL_HDR_OUTPUT_OFF);
   unsigned output_mode;

   /* Pick drawable format + colourspace for the layer. */
   MTLPixelFormat newFmt    = context->layer.pixelFormat;
   CGColorSpaceRef newCS    = NULL;
   BOOL wantEDR             = NO;

   if (wantEnable)
   {
      if (apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
      {
         if (mode == METAL_HDR_OUTPUT_HDR10)
         {
            CFStringRef pq = metal_colorspace_name_pq();
            newFmt   = MTLPixelFormatRGB10A2Unorm;
            newCS    = pq ? CGColorSpaceCreateWithName(pq) : NULL;
            wantEDR  = YES;
         }
         else /* scRGB */
         {
            newFmt   = MTLPixelFormatRGBA16Float;
            newCS    = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
            wantEDR  = YES;
         }

         if (   !context->hdr_composite_state_hdr10     || !context->hdr_composite_state_scrgb
             || !context->hdr_menu_composite_state_hdr10 || !context->hdr_menu_composite_state_scrgb
             || !context->hdr_tonemap_state)
         {
            if (!metal_context_init_hdr_pipelines(context))
            {
               if (newCS) CGColorSpaceRelease(newCS);
               RARCH_ERR("[Metal] HDR enable failed: pipelines did not compile.\n");
               metal_hdr_outcome_publish(0, mode,
                     VIDEO_HDR_REASON_NOT_SUPPORTED);
               return;
            }
         }
      }
      else
      {
         /* HDR requested but OS too old.  Refuse quietly. */
         RARCH_WARN("[Metal] HDR requested but the OS does not expose the required APIs.\n");
         metal_hdr_outcome_publish(0, mode, VIDEO_HDR_REASON_NOT_SUPPORTED);
         return;
      }
   }
   else
   {
      /* Back to SDR. Reset to BGRA8Unorm — the layer's original default. */
      newFmt   = MTLPixelFormatBGRA8Unorm;
      newCS    = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
      wantEDR  = NO;
   }

   /* Apply to layer.  On HDR enable we flip wantsEDR _after_ setting format
    * + colourspace to avoid a momentary 1-frame state where the compositor
    * treats sRGB 8-bit content as extended range. */
   context->layer.pixelFormat = newFmt;
#if METAL_HDR_AVAILABLE
   if (apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), APPLE_RUNTIME_VER(16, 0, 0), APPLE_RUNTIME_VER(16, 0, 0)))
   {
      if (newCS)
         context->layer.colorspace = newCS;
      metal_layer_set_wants_edr(context->layer, wantEDR);
      if (wantEDR)
         metal_apply_hdr_metadata(context->layer, mode);
      else
         metal_layer_set_edr_metadata(context->layer, nil);
   }
#endif
   output_mode = (!wantEnable || newCS) ? mode : 0;
   context->hdr_active_output_mode = output_mode <= METAL_HDR_OUTPUT_SCRGB
      ? output_mode : METAL_HDR_OUTPUT_OFF;
   if (newCS)
      CGColorSpaceRelease(newCS);

   context->hdr_drawable_format = newFmt;
   context->hdr_output_mode     = mode;
   context->hdr_enabled         = wantEnable;
   video_driver_set_hdr_output_mode(output_mode);
   metal_hdr_outcome_publish(output_mode, mode, VIDEO_HDR_REASON_NONE);

   if (wantEnable)
   {
      context->hdr_offscreen_format = MTLPixelFormatRGBA16Float;
      metal_context_resize_hdr(context, w, h);
      /* Apply the current HDRMode + tonemap flags with the stored
       * emits-hdr state.  Bounces through the existing setter to keep
       * the logic in one place. */
      metal_context_set_hdr_shader_emits(context, context->hdr_shader_emits_hdr10,
            context->hdr_shader_emits_hdr16);
   }
   else
   {
      context->hdr_offscreen_format = MTLPixelFormatInvalid;
      RARCH_STRUCT_ASSIGN(context->hdr_readback_tex,  nil);
      RARCH_STRUCT_ASSIGN(context->sdr_overlay_tex,   nil);
      context->sdr_overlay_w               = context->sdr_overlay_h  = 0;
      context->hdr_uniforms.HDRMode        = 0u;
      context->hdr_uniforms.InverseTonemap = 0.0f;
      context->hdr_uniforms.HDR10          = 0.0f;
   }
}

/* Composite the core video and SDR UI overlay into the drawable.
 *
 * Runs two sequential passes:
 *
 *   1. Core pass:  pipeline with blending OFF.  Source texture is the
 *                  core video (shader chain output or raw frame
 *                  texture).  The composite fragment HDR-encodes
 *                  pixels inside CoreViewport and emits transparent
 *                  black outside.  Drawable is cleared at pass start.
 *
 *   2. Menu pass:  pipeline with SRC_ALPHA / ONE_MINUS_SRC_ALPHA
 *                  blending.  Source texture is _sdrOverlayTex (the
 *                  BGRA8 offscreen that menu/overlay/OSD rendered
 *                  into).  The composite fragment HDR-encodes the
 *                  SDR pixels with the overlay's own alpha, Metal's
 *                  blender then alpha-composites over the core.
 *                  The menu pass passes PaperWhiteNits in place of
 *                  BrightnessNits so UI brightness is driven by
 *                  video_hdr_menu_nits independent of core paper-white.
 *                  This second pass is skipped (optimisation) when
 *                  _sdrOverlayTex is nil.
 *
 * Called at end-of-frame.  Ends any in-flight _rce (the SDR overlay
 * encoder), opens the drawable, runs both passes, leaves _rce = nil. */
static void metal_context_hdr_composite(metal_context_t *context,
      const HDRUniforms *uniforms, id<MTLTexture> source, unsigned rotation,
      BOOL movieLinear)
{
   if (!context->hdr_enabled || !uniforms)
      return;
   if (context->command_buffer == nil)
      return;

   /* Close the SDR overlay encoder so Metal flushes menu/OSD draws
    * before the menu-composite pass samples context->sdr_overlay_tex. */
   metal_context_end_drawing(context);

   id<CAMetalDrawable> drawable = metal_context_next_drawable(context);
   if (!drawable || !drawable.texture)
   {
      RARCH_WARN("[Metal] HDR composite: no drawable.\n");
      return;
   }
   if (context->capture_enabled)
      RARCH_STRUCT_ASSIGN(context->back_buffer, drawable.texture);

   const BOOL scRGB = (context->hdr_output_mode == METAL_HDR_OUTPUT_SCRGB);

   /* One pass into the drawable: the core encoded into it, then the UI
    * blended over that. It is cleared first, so that with no source (no
    * core has rendered yet, as in a new driver's first frame) nothing
    * uninitialised is presented. */
   id<MTLRenderCommandEncoder> cre = metal_context_pass_into(context,
         drawable.texture, MTLLoadActionClear, context->clear_color, context->command_buffer);
   cre.label = @"HDR composite";
   [cre setFragmentSamplerState:context->hdr_sampler_linear atIndex:0];

   if (source)
   {
      id<MTLRenderPipelineState> state = scRGB
         ? (movieLinear ? context->hdr_movie_composite_state_scrgb : context->hdr_composite_state_scrgb)
         : (movieLinear ? context->hdr_movie_composite_state_hdr10 : context->hdr_composite_state_hdr10);

      /* Patch CoreViewport into a local uniforms copy; caller's buffer
       * stays untouched. */
      HDRUniforms local  = *uniforms;
      local.CoreViewport = simd_make_float4((float)VIDEO_POS_X(context->viewport.pos),
                                            (float)VIDEO_POS_Y(context->viewport.pos),
                                            (float)VIDEO_SCALE_W(context->viewport.dims),
                                            (float)VIDEO_SCALE_H(context->viewport.dims));
      /* Core content rotation.  Both sources arrive unrotated. */
      local.Rotation     = rotation & 3u;
      if (movieLinear) local.HDRMode = scRGB ? 2u : 1u;

      [cre setRenderPipelineState:state];
      [cre setFragmentBytes:&local length:sizeof(local) atIndex:0];
      [cre setFragmentTexture:source atIndex:0];
      [cre drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   }

   /* The UI, alpha blended */
   if (context->sdr_overlay_tex && context->sdr_overlay_dirty)
   {
      if (context->record_frame && context->record_game_only)
      {
         [cre endEncoding];
         metal_context_record_take(context);
         cre = metal_context_pass_into(context, drawable.texture,
               MTLLoadActionLoad, context->clear_color, context->command_buffer);
         cre.label = @"HDR composite, UI";
         [cre setFragmentSamplerState:context->hdr_sampler_linear atIndex:0];
      }
      id<MTLRenderPipelineState> state = scRGB
         ? context->hdr_menu_composite_state_scrgb
         : context->hdr_menu_composite_state_hdr10;

      /* Menu uniforms: CoreViewport covers the FULL drawable so the
       * overlay is sampled everywhere without letterboxing.  Use the
       * SDR-shader-path uniforms (InverseTonemap+HDR10 on for HDR10
       * mode, off for scRGB) regardless of what the caller's uniforms
       * said about shader-emitted HDR — the overlay is always SDR.
       * BrightnessNits is replaced with PaperWhiteNits so UI brightness
       * is independent of core paper-white.  Mirrors Vulkan's
       * is_menu_composite path. */
      HDRUniforms menuUni = *uniforms;
      menuUni.CoreViewport = simd_make_float4(0.0f, 0.0f,
                                              (float)drawable.texture.width,
                                              (float)drawable.texture.height);
      menuUni.BrightnessNits = uniforms->PaperWhiteNits;
      /* The menu / OSD overlay is never rotated. */
      menuUni.Rotation       = 0u;
      if (scRGB)
      {
         /* scRGB menu pass.  Force InverseTonemap=1 to bypass the
          * shader's shader-emitted-HDR16 passthrough shortcut — the
          * overlay is always SDR-encoded BGRA8 and must run through
          * the sRGB-decode + gamut + BrightnessNits/80 scale path.
          * HDR10 stays 0 (that flag only matters in HDR10 mode). */
         menuUni.InverseTonemap = 1.0f;
         menuUni.HDR10          = 0.0f;
         menuUni.HDRMode        = METAL_HDR_OUTPUT_SCRGB;
      }
      else
      {
         /* HDR10: legacy inverse tonemap + PQ encoding. */
         menuUni.InverseTonemap = 1.0f;
         menuUni.HDR10          = 1.0f;
         menuUni.HDRMode        = METAL_HDR_OUTPUT_HDR10;
      }
      /* Ignore any shader-emitted-HDR semantics for the menu overlay —
       * it's always SDR, so suppress scanline-mode too. */
      menuUni.Scanlines      = 0.0f;

      [cre setRenderPipelineState:state];
      [cre setFragmentBytes:&menuUni length:sizeof(menuUni) atIndex:0];
      [cre setFragmentTexture:context->sdr_overlay_tex atIndex:0];
      [cre drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   }
   [cre endEncoding];
   /* Reset the overlay-dirty flag so next frame starts fresh.  If the
    * next frame has no UI draws, pass 2 will skip and core-only content
    * appears. */
   context->sdr_overlay_dirty = false;
   /* Leaves context->rce = nil.  Presentation happens in MetalDriver's
    * end-of-frame via metal_context_end_recording. */
}

/* What is in @source, the drawable, as BGRA8, sRGB encoded, for a recording
 * or an SDR screenshot: drawn in @cb, before what reads it. nil when it
 * cannot be had. */
static id<MTLTexture> metal_context_tonemap(metal_context_t *context,
      id<MTLTexture> source, id<MTLCommandBuffer> cb)
{
   HDRUniforms u         = context->hdr_uniforms;
   id<MTLTexture> dst    = context->hdr_readback_tex;

   if (!context->hdr_tonemap_state || !source || !cb)
      return nil;
   if (dst.width != source.width || dst.height != source.height)
   {
      MTLTextureDescriptor *td = [MTLTextureDescriptor
         texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
         width:source.width height:source.height mipmapped:NO];
      td.storageMode = MTLStorageModePrivate;
      td.usage       = MTLTextureUsageRenderTarget;
      RARCH_STRUCT_ASSIGN(context->hdr_readback_tex,
            RARCH_AUTORELEASE_R([context->device newTextureWithDescriptor:td]));
      if (!(dst = context->hdr_readback_tex))
         return nil;
      dst.label      = @"HDR readback";
   }
   /* Signal the tonemap shader which backbuffer format it's reading.
    * We reuse HDRMode == 1/2 semantics so the tonemap fragment stays
    * parallel to the Vulkan hdr_tonemap.frag.  HDRMode-in-composite and
    * HDRMode-in-tonemap happen to use the same numbers. */
   u.HDRMode = (context->hdr_output_mode == METAL_HDR_OUTPUT_SCRGB)
      ? METAL_HDR_OUTPUT_SCRGB : METAL_HDR_OUTPUT_HDR10;

   id<MTLRenderCommandEncoder> cre = metal_context_pass_into(context, dst,
         MTLLoadActionDontCare, context->clear_color, cb);
   cre.label = @"HDR tonemap";
   [cre setRenderPipelineState:context->hdr_tonemap_state];
   MTLViewport vp = { 0, 0, (double)dst.width, (double)dst.height, 0.0, 1.0 };
   [cre setViewport:vp];
   [cre setFragmentBytes:&u length:sizeof(u) atIndex:0];
   [cre setFragmentTexture:source atIndex:0];
   [cre setFragmentSamplerState:context->hdr_sampler_linear atIndex:0];
   [cre drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   [cre endEncoding];
   return dst;
}

#endif /* METAL_HDR_AVAILABLE */

static Texture *metal_context_new_texture(metal_context_t *context,
      struct texture_image image, enum texture_filter_type filter)
{
   assert(filter >= TEXTURE_FILTER_LINEAR && filter <= TEXTURE_FILTER_MIPMAP_NEAREST);

   if (!image.pixels || !image.width || !image.height)
   {
      /* Create a dummy texture instead. */
#define T0 0xff000000u
#define T1 0xffffffffu
      static const uint32_t checkerboard[] = {
         T0, T1, T0, T1, T0, T1, T0, T1,
         T1, T0, T1, T0, T1, T0, T1, T0,
         T0, T1, T0, T1, T0, T1, T0, T1,
         T1, T0, T1, T0, T1, T0, T1, T0,
         T0, T1, T0, T1, T0, T1, T0, T1,
         T1, T0, T1, T0, T1, T0, T1, T0,
         T0, T1, T0, T1, T0, T1, T0, T1,
         T1, T0, T1, T0, T1, T0, T1, T0,
      };
#undef T0
#undef T1

      image.pixels = (uint32_t *)checkerboard;
      image.width = 8;
      image.height = 8;
      filter = TEXTURE_FILTER_MIPMAP_NEAREST;
   }

   BOOL mipmapped = filter == TEXTURE_FILTER_MIPMAP_LINEAR || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   Texture *tex   = [Texture new];
   tex.texture    = RARCH_AUTORELEASE_R(metal_context_new_image(context, image,
         mipmapped));
   tex.sampler    = context->samplers[filter];
   return tex;
}

/* False once the planar conversion has failed to compile: a flag, read
 * from any thread */
static bool metal_context_planar_available(metal_context_t *context)
{
   return !context->planar_failed;
}

/* The planar conversion, compiled the first time it is asked for; nil
 * from then on when it did not compile */
static id<MTLComputePipelineState> metal_context_planar_kernel(metal_context_t *context)
{
   NSError *err = nil;
   id<MTLFunction> fn;
   id<MTLComputePipelineState> k;
   if (context->planar_kernel || context->planar_failed)
      return context->planar_kernel;
   context->planar_failed = true;
   if (     !(fn  = RARCH_AUTORELEASE_R([context->library newFunctionWithName:
                  @"planar_yuv420"]))
         || !(k   = RARCH_AUTORELEASE_R([context->device
                  newComputePipelineStateWithFunction:fn error:&err])))
   {
      RARCH_WARN("[Metal] Planar conversion unavailable, frames are"
            " converted on the CPU: %s.\n",
            err ? err.localizedDescription.UTF8String : "");
      return nil;
   }
   RARCH_STRUCT_ASSIGN(context->planar_kernel, k);
   context->planar_failed = false;
   return context->planar_kernel;
}

static Texture *metal_context_new_planar_texture(metal_context_t *context,
      const struct texture_image *image, enum texture_filter_type filter)
{
   MTLTextureDescriptor *td;
   id<MTLTexture>        t;
   Texture              *tex;
   if (!image->width || !image->height || !metal_context_planar_kernel(context))
      return nil;
   td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
         MTLPixelFormatRGBA8Unorm width:image->width height:image->height
         mipmapped:NO];
   td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
   td.storageMode = MTLStorageModePrivate;
   if (!(t = [context->device newTextureWithDescriptor:td]))
      return nil;
   tex          = [Texture new];
   tex.texture  = RARCH_AUTORELEASE_R(t);
   tex.sampler  = context->samplers[(filter == TEXTURE_FILTER_NEAREST
         || filter == TEXTURE_FILTER_MIPMAP_NEAREST)
      ? TEXTURE_FILTER_NEAREST : TEXTURE_FILTER_LINEAR];
   tex->_planar = true;
   return tex;
}

/* An RGBA8 texture the planar conversion writes, at @image's size; the
 * frame is the caller's to put in (metal_planar_update). nil when the
 * conversion cannot be had. */
static Texture *metal_context_new_imported_texture(metal_context_t *context,
      MTLPixelFormat format, unsigned width, unsigned height,
      enum texture_filter_type filter)
{
   MTLTextureDescriptor *desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
      width:width height:height mipmapped:NO];
   desc.storageMode = MTLStorageModePrivate;
   desc.usage = MTLTextureUsageShaderRead;
   if (format == MTLPixelFormatRGBA8Unorm)
      desc.usage |= MTLTextureUsageShaderWrite;
   id<MTLTexture> image = RARCH_AUTORELEASE_R([context->device newTextureWithDescriptor:desc]);
   if (!image)
      return nil;
   Texture *texture = [Texture new];
   texture.texture = image;
   texture.sampler = context->samplers[filter];
   return texture;
}

static id<MTLTexture> metal_context_new_image(metal_context_t *context,
      struct texture_image image, bool mipmapped)
{
   /* A 10-bit (XRGB2101010) source uses BGR10A2Unorm, whose packed layout
    * (R in the high 10 bits, B in the low) matches the ABI with no swizzle,
    * exactly as in the Metal source-frame path; otherwise BGRA8. Both are 4
    * bytes/pixel so the row stride is unchanged. */
   /* RGBA half floats (fp16) are RGBA16Float, 8 bytes a pixel in the
    * same R,G,B,A order. */
   MTLPixelFormat        pf = image.fp16
         ? MTLPixelFormatRGBA16Float
         : image.pix10
         ? MTLPixelFormatBGR10A2Unorm
         : MTLPixelFormatBGRA8Unorm;
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
         width:image.width
         height:image.height
         mipmapped:mipmapped];

   id<MTLTexture> t = [context->device newTextureWithDescriptor:td];
   [t replaceRegion:MTLRegionMake2D(0, 0, image.width, image.height)
        mipmapLevel:0
        withBytes:image.pixels
        bytesPerRow:(image.fp16 ? 8 : 4) * image.width];

   if (mipmapped)
   {
      id<MTLCommandBuffer> cb = metal_context_blit_command_buffer(context);
      id<MTLBlitCommandEncoder> bce = [cb blitCommandEncoder];
      [bce generateMipmapsForTexture:t];
      [bce endEncoding];
   }

   return t;
}

#if TARGET_OS_OSX
static Texture *metal_context_new_compressed_texture(metal_context_t *context,
      const struct texture_compressed *tc, enum texture_filter_type filter)
{
   MTLPixelFormat        pf;
   MTLTextureDescriptor *td;
   id<MTLTexture>        t;
   Texture              *tex;
   unsigned              i;
   unsigned              block_bytes = 16;

   switch (tc->format)
   {
      case TEXTURE_GPU_FORMAT_BC1: pf = MTLPixelFormatBC1_RGBA;    block_bytes = 8; break;
      case TEXTURE_GPU_FORMAT_BC2: pf = MTLPixelFormatBC2_RGBA;                     break;
      case TEXTURE_GPU_FORMAT_BC3: pf = MTLPixelFormatBC3_RGBA;                     break;
      case TEXTURE_GPU_FORMAT_BC7: pf = MTLPixelFormatBC7_RGBAUnorm;                break;
      case TEXTURE_GPU_FORMAT_BC4: pf = MTLPixelFormatBC4_RUnorm;  block_bytes = 8; break;
      case TEXTURE_GPU_FORMAT_BC5: pf = MTLPixelFormatBC5_RGUnorm;                  break;
      default:                     return nil;
   }

   td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
         width:tc->mips[0].width
         height:tc->mips[0].height
         mipmapped:NO];
   td.mipmapLevelCount = tc->num_mips;

   t = [context->device newTextureWithDescriptor:td];
   for (i = 0; i < tc->num_mips; i++)
   {
      NSUInteger blocks_w = (tc->mips[i].width + 3u) >> 2;
      [t replaceRegion:MTLRegionMake2D(0, 0, tc->mips[i].width, tc->mips[i].height)
           mipmapLevel:i
             withBytes:tc->mips[i].data
           bytesPerRow:blocks_w * block_bytes];
   }

   tex         = [Texture new];
   tex.texture = RARCH_AUTORELEASE_R(t);
   tex.sampler = context->samplers[filter];
   return tex;
}
#endif

static id<CAMetalDrawable> metal_context_next_drawable(metal_context_t *context)
{
   if (context->drawable == nil)
      RARCH_STRUCT_ASSIGN(context->drawable, context->layer.nextDrawable);
   return context->drawable;
}

/* METAL_FRAME_WRITE_BEGIN */
/* Request only the format in use. Try the older texture kernel once if
 * the buffer kernel is missing or fails to compile. */
static RArchMetalConversion *metal_conversion(metal_context_t *context,
      RPixelFormat format)
{
   bool rgb565 = format == RPixelFormatB5G6R5Unorm;
   RArchMetalConversion *result = context->conversion[format];
   if (result)
   {
      if (!__atomic_load_n(&result->ready, __ATOMIC_ACQUIRE))
         return nil;
      if (result->state)
         return result;
      if (!result->from_buffer)
         return nil;
   }

   bool buffer = !result;
   result = RARCH_AUTORELEASE_R([RArchMetalConversion new]);
   if (!result)
      return nil;
   RARCH_STRUCT_ASSIGN(context->conversion[format], result);
   for (;;)
   {
      NSString *name = buffer
            ? (rgb565 ? @"convert_rgb565_buffer" : @"convert_bgra4444_buffer")
            : (rgb565 ? @"convert_rgb565_to_bgra8888" : @"convert_bgra4444_to_bgra8888");
      id<MTLFunction> function = RARCH_AUTORELEASE_R(
            [context->library newFunctionWithName:name]);
      if (function)
      {
         result->from_buffer = buffer;
         [context->device newComputePipelineStateWithFunction:function
               completionHandler:^(id<MTLComputePipelineState> pipeline, NSError *error) {
                  (void)error;
                  result->state = RARCH_RETAIN(pipeline);
                  __atomic_store_n(&result->ready, true, __ATOMIC_RELEASE);
               }];
         break;
      }
      if (!buffer)
         break;
      buffer = false;
   }
   return nil;
}

/* While compilation is pending, expand straight into the upload range.
 * Match the shaders' normalized channels rounded to BGRA8. */
static void metal_expand_16(uint32_t *out, const uint8_t *src, NSUInteger pitch,
      unsigned width, unsigned height, RPixelFormat format)
{
   unsigned x, y;
   for (y = 0; y < height; y++)
      for (x = 0; x < width; x++)
      {
         uint16_t p;
         memcpy(&p, src + y * pitch + x * 2, sizeof(p));
         if (format == RPixelFormatB5G6R5Unorm)
         {
            unsigned r = ((p >> 11) * 255 + 15) / 31;
            unsigned g = (((p >> 5) & 63) * 255 + 31) / 63;
            unsigned b = ((p & 31) * 255 + 15) / 31;
            *out++ = 0xff000000u | (r << 16) | (g << 8) | b;
         }
         else
            *out++ = (((uint32_t)(p & 15) << 24) | ((p & 240u) << 12)
                  | (p & 3840u) | (p >> 12)) * 17u;
      }
}


/* 16-bit pixels, by a shader library from before the kernels that read them
 * out of a buffer: through a texture */
static void metal_context_convert_through(metal_context_t *context,
      id<MTLBuffer> buffer, NSUInteger offset, NSUInteger pitch, unsigned dims,
      id<MTLComputePipelineState> state, id<MTLTexture> dst)
{
   NSUInteger width              = VIDEO_SCALE_W(dims);
   NSUInteger height             = VIDEO_SCALE_H(dims);
   id<MTLCommandBuffer> cb       = metal_context_blit_command_buffer(context);
   id<MTLBlitCommandEncoder> bce;
   id<MTLComputeCommandEncoder> ce;

   if (context->filter_src.width != width || context->filter_src.height != height)
   {
      MTLTextureDescriptor *td = [MTLTextureDescriptor
         texture2DDescriptorWithPixelFormat:MTLPixelFormatR16Uint
         width:width height:height mipmapped:NO];
      td.storageMode = MTLStorageModePrivate;
      RARCH_STRUCT_ASSIGN(context->filter_src,
            RARCH_AUTORELEASE_R([context->device newTextureWithDescriptor:td]));
   }
   bce = [cb blitCommandEncoder];
   [bce copyFromBuffer:buffer sourceOffset:offset sourceBytesPerRow:pitch
         sourceBytesPerImage:0 sourceSize:MTLSizeMake(width, height, 1)
         toTexture:context->filter_src destinationSlice:0 destinationLevel:0
         destinationOrigin:MTLOriginMake(0, 0, 0)];
   [bce endEncoding];
   ce = [cb computeCommandEncoder];
   [ce setComputePipelineState:state];
   [ce setTexture:context->filter_src atIndex:0];
   [ce setTexture:dst atIndex:1];
   [ce dispatchThreadgroups:MTLSizeMake((width + 15) / 16,
            (height + 15) / 16, 1)
      threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
   [ce endEncoding];
}

/* @width by @height pixels in @format of @buffer into @dst, by the
 * GPU: in order with the frames before, which may still be drawing from
 * @dst. False when they cannot be. */
static bool metal_context_write_frame(metal_context_t *context,
      id<MTLTexture> dst, unsigned dims, id<MTLBuffer> buffer,
      NSUInteger offset, NSUInteger pitch, RPixelFormat format, const void *pixels)
{
   NSUInteger width  = VIDEO_SCALE_W(dims);
   NSUInteger height = VIDEO_SCALE_H(dims);

   RArchMetalConversion *conversion = nil;
   if (     !dst || (!buffer && !pixels) || !width || !height
         || dst.width < width || dst.height < height)
      return false;
   if (!metal_format_direct(format))
   {
      if (format != RPixelFormatBGRA4Unorm && format != RPixelFormatB5G6R5Unorm)
         return false;
      conversion = metal_conversion(context, format);
      if (!conversion)
      {
         BufferRange range;
         if (!pixels)
         {
            const uint8_t *base = (const uint8_t *)buffer.contents;
            if (!base)
               return false;
            pixels = base + offset;
         }
         if (!metal_context_alloc_range(context, &range, width * height * 4))
            return false;
         metal_expand_16((uint32_t *)range.data, (const uint8_t *)pixels,
               pitch, width, height, format);
         buffer = range.buffer;
         offset = range.offset;
         pitch  = width * 4;
         pixels = NULL;
      }
   }
   if (pixels)
   {
      BufferRange range;
      NSUInteger y, row = width * RPixelFormatToBPP(format);
      if (!metal_context_alloc_range(context, &range, row * height))
         return false;
      if (pitch == row)
         memcpy(range.data, pixels, row * height);
      else
         for (y = 0; y < height; y++)
            memcpy((uint8_t *)range.data + y * row,
                  (const uint8_t *)pixels + y * pitch, row);
      buffer = range.buffer;
      offset = range.offset;
      pitch  = row;
   }
   if (!conversion)
   {
      id<MTLBlitCommandEncoder> bce =
         [metal_context_blit_command_buffer(context) blitCommandEncoder];
      [bce copyFromBuffer:buffer sourceOffset:offset sourceBytesPerRow:pitch
            sourceBytesPerImage:0 sourceSize:MTLSizeMake(width, height, 1)
            toTexture:dst destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
      [bce endEncoding];
      return true;
   }
   if (conversion->from_buffer)
   {
      /* A buffer is bound at a multiple of four bytes; the rest of the
       * way is the first pixel */
      uint32_t source[4];
      NSUInteger bound                = offset & ~(NSUInteger)3;
      id<MTLComputeCommandEncoder> ce =
         [metal_context_blit_command_buffer(context) computeCommandEncoder];
      source[0] = (uint32_t)((offset - bound) / sizeof(uint16_t));
      source[1] = (uint32_t)(pitch / sizeof(uint16_t));
      source[2] = (uint32_t)width;
      source[3] = (uint32_t)height;
      [ce setComputePipelineState:conversion->state];
      [ce setBuffer:buffer offset:bound atIndex:0];
      [ce setBytes:source length:sizeof(source) atIndex:1];
      [ce setTexture:dst atIndex:0];
      [ce dispatchThreadgroups:MTLSizeMake((width + 15) / 16,
               (height + 15) / 16, 1)
         threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
      [ce endEncoding];
      return true;
   }
   metal_context_convert_through(context, buffer, offset, pitch, dims,
         conversion->state, dst);
   return true;
}

static bool metal_context_write_buffer(metal_context_t *context,
      id<MTLTexture> dst, unsigned dims, id<MTLBuffer> buffer,
      NSUInteger offset, NSUInteger pitch, RPixelFormat format)
{
   return metal_context_write_frame(context, dst, dims, buffer, offset, pitch,
         format, NULL);
}

static bool metal_context_write_pixels(metal_context_t *context,
      id<MTLTexture> dst, unsigned dims, const void *pixels, NSUInteger pitch,
      RPixelFormat format)
{
   return metal_context_write_frame(context, dst, dims, nil, 0, pitch,
         format, pixels);
}
/* METAL_FRAME_WRITE_END */

static id<MTLCommandBuffer> metal_context_blit_command_buffer(metal_context_t *context)
{
   if (!context->blit_command_buffer)
   {
      RARCH_STRUCT_ASSIGN(context->blit_command_buffer, [context->command_queue commandBuffer]);
      context->blit_command_buffer.label = @"Blit command buffer";
   }
   return context->blit_command_buffer;
}

/* What the frame in @cb was drawn from is not touched before it is done */
static void metal_context_next_chain(metal_context_t *context,
      id<MTLCommandBuffer> cb)
{
   /* An empty frame does not supersede the last actual reader. */
   if (context->chain[context->current_chain].allocated)
      RARCH_STRUCT_ASSIGN(context->chain_reader[context->current_chain], cb);
   context->current_chain = (context->current_chain + 1) % CHAIN_LENGTH;
   buffer_chain_discard(&context->chain[context->current_chain]);
   if (!context->chain[context->current_chain].head)
      RARCH_STRUCT_ASSIGN(context->chain_reader[context->current_chain], nil);
}

/* The drawables from here on are ones that can be read. On iOS and tvOS a
 * layer has to be told, and the one held was not made for it; it is left
 * told, for what reads once is likely to again. */
static void metal_context_make_readable(metal_context_t *context)
{
#if !TARGET_OS_OSX
   if (context->layer.framebufferOnly)
   {
      context->layer.framebufferOnly = NO;
      RARCH_STRUCT_ASSIGN(context->drawable, nil);
   }
#else
   (void)context;
#endif
}

static void metal_context_set_capture_enabled(metal_context_t *context,
      bool captureEnabled)
{
   if (context->capture_enabled == captureEnabled)
      return;

   context->capture_enabled = captureEnabled;
   /* None but a frame drawn from here on, and none kept for no one */
   RARCH_STRUCT_ASSIGN(context->back_buffer, nil);
   if (captureEnabled)
      metal_context_make_readable(context);
}

/* METAL_READBACK_BEGIN */
/* The viewport's part of @texture: @rect is where it lies in the texture,
 * and @at where that lies in the viewport, which overscan ("Smart" and
 * "Overscale" integer scaling) has go past the texture's edges. False when
 * nothing of it is in the texture. */
static bool metal_context_visible_rect(metal_context_t *context,
      id<MTLTexture> texture, MTLRegion *rect, unsigned *at)
{
   int x      = VIDEO_POS_X(context->viewport.pos);
   int y      = VIDEO_POS_Y(context->viewport.pos);
   int left   = x < 0 ? -x : 0;
   int top    = y < 0 ? -y : 0;
   int right  = MIN((int)VIDEO_SCALE_W(context->viewport.dims), (int)texture.width  - x);
   int bottom = MIN((int)VIDEO_SCALE_H(context->viewport.dims), (int)texture.height - y);

   if (right <= left || bottom <= top)
      return false;
   *rect = MTLRegionMake2D(x + left, y + top, right - left, bottom - top);
   *at   = VIDEO_SCALE_PACK(left, top);
   return true;
}

/* The pixels in @rect of @texture, once every frame committed so far has
 * been drawn: a true read-back, which has to wait. In rows of @pitch, good
 * until the next one, NULL when it failed. */
static const uint8_t *metal_context_read_rect(metal_context_t *context,
      id<MTLTexture> texture, MTLRegion rect, NSUInteger bpp,
      NSUInteger *pitch)
{
   NSUInteger length;
   id<MTLCommandBuffer> cb;
   id<MTLBlitCommandEncoder> bce;

   *pitch    = rect.size.width * bpp;
   length    = *pitch * rect.size.height;
   if (context->read_buffer.length < length)
      RARCH_STRUCT_ASSIGN(context->read_buffer, RARCH_AUTORELEASE_R(
               [context->device newBufferWithLength:length
                                    options:MTLResourceStorageModeShared]));
   if (!context->read_buffer || !(cb = [context->command_queue commandBuffer]))
      return NULL;
   bce = [cb blitCommandEncoder];
   [bce copyFromTexture:texture sourceSlice:0 sourceLevel:0
           sourceOrigin:rect.origin sourceSize:rect.size toBuffer:context->read_buffer
      destinationOffset:0 destinationBytesPerRow:*pitch
      destinationBytesPerImage:length];
   [bce endEncoding];
   [cb commit];
   [cb waitUntilCompleted];
   if (cb.status != MTLCommandBufferStatusCompleted)
      return NULL;
   return (const uint8_t *)context->read_buffer.contents;
}

/* The viewport as BGR rows from the bottom, for a screenshot. What overscan
 * has outside the screen is black; the screenshot task crops it off. */
static bool metal_context_read_back_buffer(metal_context_t *context,
      uint8_t *buffer)
{
   id<MTLTexture> texture = context->back_buffer;
   unsigned width         = VIDEO_SCALE_W(context->viewport.dims);
   unsigned height        = VIDEO_SCALE_H(context->viewport.dims);
   NSUInteger stride      = (NSUInteger)width * 3;
   const uint8_t *src;
   NSUInteger pitch, y;
   MTLRegion rect;
   unsigned at;

   if (!buffer || !context->capture_enabled || !texture || !width || !height)
      return false;

#if METAL_HDR_AVAILABLE
   if (context->hdr_enabled)
   {
      id<MTLCommandBuffer> cb = [context->command_queue commandBuffer];
      if (!(texture = metal_context_tonemap(context, texture, cb)))
         return false;
      [cb commit];
   }
#endif
   if (texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
   {
      RARCH_WARN("[Metal] Unexpected pixel format %d for readback.\n",
            (int)texture.pixelFormat);
      return false;
   }

   if (!metal_context_visible_rect(context, texture, &rect, &at))
   {
      memset(buffer, 0, stride * height);
      return true;
   }
   if (!(src = metal_context_read_rect(context, texture, rect, 4, &pitch)))
      return false;
   if (rect.size.width != width || rect.size.height != height)
      memset(buffer, 0, stride * height);

   for (y = 0; y < rect.size.height; y++, src += pitch)
   {
      NSUInteger x;
      uint8_t *dst = buffer + (height - 1 - VIDEO_SCALE_H(at) - y) * stride
         + VIDEO_SCALE_W(at) * 3;
      for (x = 0; x < rect.size.width; x++, dst += 3)
      {
         dst[0] = src[4 * x + 0];
         dst[1] = src[4 * x + 1];
         dst[2] = src[4 * x + 2];
      }
   }
   RARCH_STRUCT_ASSIGN(context->read_buffer, nil);
   return true;
}

/* A screenshot under way: the rows it is copied into and what copies them */
typedef struct
{
   __unsafe_unretained id<MTLBuffer> pixels;
   __unsafe_unretained id<MTLCommandBuffer> copy;
   NSUInteger pitch;
   unsigned dims;
   bool scrgb;
} metal_readback_t;

static const void *metal_readback_wait(void *handle, ptrdiff_t *pitch)
{
   metal_readback_t *read = (metal_readback_t *)handle;
   @autoreleasepool
   {
      [read->copy waitUntilCompleted];
      if (read->copy.status != MTLCommandBufferStatusCompleted)
         return NULL;
      *pitch = (ptrdiff_t)read->pitch;
      return read->pixels.contents;
   }
}

#if METAL_HDR_AVAILABLE
/* As it was encoded, without a tonemap */
static bool metal_readback_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   metal_readback_t *read     = (metal_readback_t *)handle;
   hdr_readback_light_t light = {0};
   unsigned width             = VIDEO_SCALE_W(read->dims);
   unsigned height            = VIDEO_SCALE_H(read->dims);
   ptrdiff_t pitch;
   const uint8_t *src         = (const uint8_t *)metal_readback_wait(handle, &pitch);
   unsigned y;

   if (!src)
      return false;
   if (read->scrgb)
   {
      hdr_readback_half_rect(rgb, src, pitch, width, height, false, &light);
      hdr_readback_meta_scrgb(meta, &light, width, height);
   }
   else
   {
      for (y = 0; y < height; y++)
         hdr_readback_row_pq10(rgb + (size_t)y * width * 3,
               (const uint32_t *)(src + y * pitch), width, false, &light);
      hdr_readback_meta_hdr10(meta, &light, width, height);
   }
   return true;
}
#endif

static void metal_readback_release(void *handle)
{
   metal_readback_t *read = (metal_readback_t *)handle;
   @autoreleasepool
   {
      RARCH_STRUCT_ASSIGN(read->copy, nil);
      RARCH_STRUCT_ASSIGN(read->pixels, nil);
   }
   free(read);
}

/* What the screen shows of the viewport in the frame just drawn, copied by
 * the GPU into memory of the screenshot's own. Nothing waits here. With
 * @hdr an HDR frame is copied as it is. */
static bool metal_context_read_begin(metal_context_t *context,
      video_readback_t *rb, bool hdr)
{
   id<MTLTexture> texture = context->back_buffer;
   id<MTLCommandBuffer> cb;
   id<MTLBlitCommandEncoder> bce;
   metal_readback_t *read;
   MTLRegion rect;
   NSUInteger bpp = 4;
   unsigned at;

   if (     !context->capture_enabled || !texture
         || !metal_context_visible_rect(context, texture, &rect, &at)
         || !(cb = [context->command_queue commandBuffer]))
      return false;
#if METAL_HDR_AVAILABLE
   hdr = hdr && context->hdr_enabled
      && (  texture.pixelFormat == MTLPixelFormatRGBA16Float
         || texture.pixelFormat == MTLPixelFormatRGB10A2Unorm);
   if (hdr)
   {
      hdr_readback_light_t light = {0};
      if (texture.pixelFormat == MTLPixelFormatRGBA16Float)
         bpp = 8;
      else /* its table is made here, and not on two threads */
         hdr_readback_row_pq10(NULL, NULL, 0, false, &light);
   }
   else if (context->hdr_enabled)
      texture = metal_context_tonemap(context, texture, cb);
#else
   hdr = false;
#endif
   if (     !texture
         || (!hdr && texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
         || !(read = (metal_readback_t *)calloc(1, sizeof(*read))))
      return false;
   read->pitch = rect.size.width * bpp;
   read->scrgb = bpp == 8;
   read->dims  = VIDEO_SCALE_PACK((unsigned)rect.size.width,
         (unsigned)rect.size.height);
   RARCH_STRUCT_ASSIGN(read->pixels, RARCH_AUTORELEASE_R(
            [context->device newBufferWithLength:read->pitch * rect.size.height
                                 options:MTLResourceStorageModeShared]));
   if (!read->pixels)
   {
      metal_readback_release(read);
      return false;
   }
   RARCH_STRUCT_ASSIGN(read->copy, cb);
   bce = [cb blitCommandEncoder];
   [bce copyFromTexture:texture sourceSlice:0 sourceLevel:0
           sourceOrigin:rect.origin sourceSize:rect.size toBuffer:read->pixels
      destinationOffset:0 destinationBytesPerRow:read->pitch
      destinationBytesPerImage:read->pitch * rect.size.height];
   [bce endEncoding];
   [cb commit];

   rb->handle   = read;
   rb->release  = metal_readback_release;
   rb->dims     = read->dims;
   rb->wait     = hdr ? NULL : metal_readback_wait;
#if METAL_HDR_AVAILABLE
   rb->wait_hdr = hdr ? metal_readback_wait_hdr : NULL;
#else
   rb->wait_hdr = NULL;
#endif
   return true;
}

/* Held by the ring's slot and by whoever reads the frame in it, which may
 * be the encoder's thread when the driver is gone: the last to let go
 * frees the buffer */
struct metal_record_loan
{
   __unsafe_unretained id<MTLBuffer> pixels;
   retro_atomic_int_t holds;
};

static void metal_record_loan_drop(void *owner, unsigned slot)
{
   struct metal_record_loan *loan = (struct metal_record_loan *)owner;
   (void)slot;
   if (retro_atomic_fetch_sub_int(&loan->holds, 1) != 1)
      return;
   @autoreleasepool
   {
      RARCH_STRUCT_ASSIGN(loan->pixels, nil);
   }
   free(loan);
}

static bool metal_context_record_lent(const metal_context_t *context,
      unsigned slot)
{
   struct metal_record_loan *loan = context->record_slot[slot].loan;
   return loan && retro_atomic_load_acquire_int(&loan->holds) != 1;
}

/* A command buffer holds what it copies into until it is done */
static void metal_context_record_free(metal_context_t *context)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      RARCH_STRUCT_ASSIGN(context->record_slot[i].copy, nil);
      RARCH_STRUCT_ASSIGN(context->record_slot[i].pixels, nil);
      if (context->record_slot[i].loan)
         metal_record_loan_drop(context->record_slot[i].loan, i);
      context->record_slot[i].loan = NULL;
   }
   record_ring_reset(&context->record_ring);
   context->record_kept = false;
}

/* Copies the viewport out of @texture, the drawable the frame in @cb has
 * drawn, for the recorder to read once the GPU is through. The buffers are
 * made as they are needed. */
static void metal_context_record_capture(metal_context_t *context,
      id<MTLTexture> texture, id<MTLCommandBuffer> cb)
{
   int i, slot;
   unsigned busy     = 0;
   unsigned made     = 0;
   unsigned dims     = context->viewport.dims;
   NSUInteger pitch  = (NSUInteger)VIDEO_SCALE_W(dims) * 4;
   NSUInteger length = pitch * VIDEO_SCALE_H(dims);
   id<MTLBlitCommandEncoder> bce;

   if (!texture || !length)
      return;
   length           += 64; /* an encoder may read a little past the frame */
   if (!context->record_kept)
      record_ring_reset(&context->record_ring);
#if METAL_HDR_AVAILABLE
   if (context->hdr_enabled)
      texture = metal_context_tonemap(context, texture, cb);
#endif
   if (texture.pixelFormat != MTLPixelFormatBGRA8Unorm)
      return;

   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (metal_context_record_lent(context, i))
         busy |= 1u << i;
      if (context->record_slot[i].pixels.length >= length)
         made |= 1u << i;
   }
   if ((slot = record_ring_slot(&context->record_ring, busy, made)) < 0)
      return;
   if (context->record_slot[slot].pixels.length < length)
   {
      id<MTLBuffer> pixels = RARCH_AUTORELEASE_R(
            [context->device newBufferWithLength:length
                                 options:MTLResourceStorageModeShared]);
      if (!pixels)
      {
         RARCH_ERR("[Metal] No memory for the recording's frames.\n");
         return;
      }
      RARCH_STRUCT_ASSIGN(context->record_slot[slot].pixels, pixels);
      if (context->record_slot[slot].loan)
         metal_record_loan_drop(context->record_slot[slot].loan, slot);
      /* Without one it is copied */
      if ((context->record_slot[slot].loan = (struct metal_record_loan *)
               calloc(1, sizeof(struct metal_record_loan))))
      {
         RARCH_STRUCT_ASSIGN(context->record_slot[slot].loan->pixels, pixels);
         retro_atomic_int_init(&context->record_slot[slot].loan->holds, 1);
      }
      context->record_kept = true;
   }

   context->record_slot[slot].dims = dims;
   if (metal_context_visible_rect(context, texture,
            &context->record_slot[slot].rect, &context->record_slot[slot].at))
   {
      bce = [cb blitCommandEncoder];
      [bce copyFromTexture:texture sourceSlice:0 sourceLevel:0
              sourceOrigin:context->record_slot[slot].rect.origin
                sourceSize:context->record_slot[slot].rect.size
                  toBuffer:context->record_slot[slot].pixels
         destinationOffset:0 destinationBytesPerRow:pitch
         destinationBytesPerImage:pitch * context->record_slot[slot].rect.size.height];
      [bce endEncoding];
   }
   else
      context->record_slot[slot].rect = MTLRegionMake2D(0, 0, 0, 0);
   RARCH_STRUCT_ASSIGN(context->record_slot[slot].copy, cb);
   record_ring_shown(&context->record_ring, slot);
}

/* Whether the GPU is through with @slot, or has failed it, waited for with
 * @block. One never committed is not coming. */
static bool metal_context_record_there(metal_context_t *context, int slot,
      bool block)
{
   id<MTLCommandBuffer> copy = context->record_slot[slot].copy;
   if (!copy)
      return true;
   if (copy.status < MTLCommandBufferStatusCompleted)
   {
      if (!block)
         return false;
      if (copy.status >= MTLCommandBufferStatusCommitted)
         [copy waitUntilCompleted];
   }
   if (copy.status != MTLCommandBufferStatusCompleted)
      context->record_slot[slot].dims = 0;
   RARCH_STRUCT_ASSIGN(context->record_slot[slot].copy, nil);
   return true;
}

/* The frame in @slot, as BGRX rows from the top */
static bool metal_context_record_fetch(metal_context_t *context, int slot,
      uint8_t *buffer)
{
   unsigned dims    = context->record_slot[slot].dims;
   unsigned at      = context->record_slot[slot].at;
   MTLSize size     = context->record_slot[slot].rect.size;
   NSUInteger pitch = (NSUInteger)VIDEO_SCALE_W(dims) * 4;
   const uint8_t *src;
   NSUInteger y;

   if (!dims || dims != context->viewport.dims)
      return false;
   src = (const uint8_t *)context->record_slot[slot].pixels.contents;
   if (size.width == VIDEO_SCALE_W(dims) && size.height == VIDEO_SCALE_H(dims))
   {
      memcpy(buffer, src, pitch * size.height);
      return true;
   }
   memset(buffer, 0, pitch * VIDEO_SCALE_H(dims));
   for (y = 0; y < size.height; y++, src += pitch)
      memcpy(buffer + (VIDEO_SCALE_H(at) + y) * pitch + VIDEO_SCALE_W(at) * 4,
            src, size.width * 4);
   return true;
}

/* The next frame in turn. False when it is not there yet: the GPU is
 * waited for only where the recording would get too far behind. */
static bool metal_context_record_next(metal_context_t *context,
      uint8_t *buffer)
{
   bool ret;
   int slot;
   record_ring_t *ring = &context->record_ring;
   if (     !buffer || !context->record_kept
         || (slot = record_ring_next(ring)) < 0
         || !metal_context_record_there(context, slot,
               ring->behind >= RECORD_RING_FULL))
      return false;
   ret = metal_context_record_fetch(context, slot, buffer);
   record_ring_read(ring, slot);
   return ret;
}

/* The newest frame that is there, or -1, for the threaded wrapper: what it
 * does not take in time is as good as never shown */
static int metal_context_record_latest(metal_context_t *context)
{
   int slot;
   unsigned not_there  = 0;
   record_ring_t *ring = &context->record_ring;
   ring->shown         = false;
   while (     (slot = record_ring_newest(ring, not_there)) >= 0
            && !metal_context_record_there(context, slot, false))
      not_there       |= 1u << slot;
   return slot;
}

static bool metal_context_record_newest(metal_context_t *context,
      uint8_t *buffer)
{
   int slot;
   if (     !buffer || !context->record_kept
         || (slot = metal_context_record_latest(context)) < 0)
      return false;
   record_ring_skip(&context->record_ring, slot);
   return metal_context_record_fetch(context, slot, buffer);
}

/* Either's frame where it lies, but for one the viewport reaches out of,
 * whose margins are to be black: that is copied. */
static bool metal_context_record_acquire(metal_context_t *context,
      unsigned dims, bool in_turn, struct record_video_data *vid,
      struct record_video_lease *lease)
{
   int slot;
   record_ring_t *ring = &context->record_ring;
   vid->data           = NULL;
   if (!context->record_kept)
      return !in_turn;
   if (context->viewport.dims != dims)
      return false;
   if (in_turn)
   {
      unsigned i;
      unsigned lent = 0;
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         if (metal_context_record_lent(context, i))
            lent++;
      if (lent >= RECORD_RING_LENT)
         return false;
      if (     (slot = record_ring_next(ring)) < 0
            || !metal_context_record_there(context, slot,
                  ring->behind >= RECORD_RING_FULL))
         return true;
   }
   else if ((slot = metal_context_record_latest(context)) < 0)
      return true;
   if (     !context->record_slot[slot].loan
         || context->record_slot[slot].dims != dims
         || context->record_slot[slot].rect.size.width  != VIDEO_SCALE_W(dims)
         || context->record_slot[slot].rect.size.height != VIDEO_SCALE_H(dims))
      return false;
   if (in_turn)
      record_ring_read(ring, slot);
   else
      record_ring_skip(ring, slot);
   retro_atomic_fetch_add_int(&context->record_slot[slot].loan->holds, 1);
   lease->done         = metal_record_loan_drop;
   lease->owner        = context->record_slot[slot].loan;
   lease->slot         = 0;
   vid->data           = context->record_slot[slot].pixels.contents;
   vid->pitch          = (int)VIDEO_SCALE_W(dims) * 4;
   vid->rgba           = false;
   return true;
}
/* METAL_READBACK_END */

/* The drawable as it is now, between two passes, is the frame's recording */
static void metal_context_record_take(metal_context_t *context)
{
   id<CAMetalDrawable> drawable;
   if (!context->record_frame || !context->command_buffer)
      return;
   context->record_frame = false;
   if ((drawable = metal_context_next_drawable(context)))
      metal_context_record_capture(context, drawable.texture,
            context->command_buffer);
}

#if METAL_HDR_AVAILABLE
/* As it is encoded, without a tonemap: PQ codes of 16 bits, rows from the
 * bottom */
static bool metal_context_read_viewport_hdr(metal_context_t *context,
      uint16_t *buffer, struct rpng_hdr_metadata *meta)
{
   hdr_readback_light_t light = {0};
   id<MTLTexture> texture     = context->back_buffer;
   unsigned width             = VIDEO_SCALE_W(context->viewport.dims);
   unsigned height            = VIDEO_SCALE_H(context->viewport.dims);
   NSUInteger stride          = (NSUInteger)width * 3;
   bool scrgb                 = texture.pixelFormat == MTLPixelFormatRGBA16Float;
   NSUInteger pitch, y;
   MTLRegion rect;
   unsigned at;

   if (     !buffer || !context->hdr_enabled || !context->capture_enabled || !texture
         || !width || !height
         || (!scrgb && texture.pixelFormat != MTLPixelFormatRGB10A2Unorm))
      return false;

   if (!metal_context_visible_rect(context, texture, &rect, &at))
      memset(buffer, 0, stride * height * sizeof(*buffer));
   else
   {
      const uint8_t *src = metal_context_read_rect(context, texture, rect,
            scrgb ? 8 : 4, &pitch);
      if (!src)
         return false;
      if (scrgb && rect.size.width == width && rect.size.height == height)
         hdr_readback_half_rect(buffer, src, pitch, width, height, true, &light);
      else
      {
         if (rect.size.width != width || rect.size.height != height)
            memset(buffer, 0, stride * height * sizeof(*buffer));
         for (y = 0; y < rect.size.height; y++, src += pitch)
         {
            uint16_t *dst = buffer
               + (height - 1 - VIDEO_SCALE_H(at) - y) * stride
               + VIDEO_SCALE_W(at) * 3;
            if (scrgb)
               hdr_readback_row_half(dst, (const uint16_t *)src,
                     (unsigned)rect.size.width, &light);
            else
               hdr_readback_row_pq10(dst, (const uint32_t *)src,
                     (unsigned)rect.size.width, false, &light);
         }
      }
      RARCH_STRUCT_ASSIGN(context->read_buffer, nil);
   }

   if (meta && scrgb)
      hdr_readback_meta_scrgb(meta, &light, width, height);
   else if (meta)
      hdr_readback_meta_hdr10(meta, &light, width, height);
   return true;
}
#endif /* METAL_HDR_AVAILABLE */

static void metal_context_begin(metal_context_t *context)
{
   if (context->command_buffer != nil)
   {
      RARCH_WARN("[Metal] begin called with active command buffer - resetting\n");
      RARCH_STRUCT_ASSIGN(context->command_buffer, nil);
   }

   /* Don't use semaphore for frame pacing - let nextDrawable handle it.
    * CAMetalLayer.nextDrawable will block if no drawable is available,
    * which naturally paces us to the display refresh rate.
    * Using a semaphore on top of this causes timing mismatches because
    * the semaphore signals on presentation but the drawable isn't
    * released until the NEXT vsync. */

   RARCH_STRUCT_ASSIGN(context->command_buffer, [context->command_queue commandBuffer]);
   context->command_buffer.label = @"Frame command buffer";
   RARCH_STRUCT_ASSIGN(context->back_buffer, nil);
   context->drawable_begun = false;
}

/* A pass into @texture on @cb; the caller ends it */
static id<MTLRenderCommandEncoder> metal_context_pass_into(metal_context_t *context,
      id<MTLTexture> texture, MTLLoadAction load, MTLClearColor clear,
      id<MTLCommandBuffer> cb)
{
   MTLRenderPassColorAttachmentDescriptor *color = context->pass.colorAttachments[0];
   id<MTLRenderCommandEncoder> encoder;
   color.texture    = texture;
   color.loadAction = load;
   color.clearColor = clear;
   /* The encoder has a copy of it */
   encoder          = [cb renderCommandEncoderWithDescriptor:context->pass];
   color.texture    = nil;
   return encoder;
}

/* The frame's drawing goes into @texture from here on */
static void metal_context_draw_into(metal_context_t *context,
      id<MTLTexture> texture, MTLLoadAction load, MTLClearColor clear)
{
   RARCH_STRUCT_ASSIGN(context->target, texture);
   RARCH_STRUCT_ASSIGN(context->rce, metal_context_pass_into(context, texture, load,
         clear, context->command_buffer));
}

static void metal_context_end_drawing(metal_context_t *context)
{
   if (context->rce)
   {
      [context->rce endEncoding];
      RARCH_STRUCT_ASSIGN(context->rce, nil);
   }
}

static id<MTLRenderCommandEncoder> metal_context_rce(metal_context_t *context)
{
   if (context->command_buffer == nil)
   {
      RARCH_ERR("[Metal] rce called without active command buffer\n");
      return nil;
   }
   if (context->rce == nil)
   {
#if METAL_HDR_AVAILABLE
      /* HDR mode: the frame-encoder targets a BGRA8 SDR overlay offscreen.
       * Menu / overlay / OSD / widget draws land here through the stock
       * SDR pipelines (all compiled against BGRA8).  At end of frame the
       * HDR composite pass samples this texture and alpha-blends it over
       * the encoded core video into the HDR drawable.  This keeps the UI
       * rendering in native SDR colour space regardless of whether the
       * swapchain is PQ or scRGB encoded. */
      if (context->hdr_enabled)
      {
         if (!context->sdr_overlay_tex)
         {
            RARCH_ERR("[Metal] HDR: SDR overlay offscreen missing.\n");
            return nil;
         }
         /* Clear to fully-transparent black so the core video shows
          * through where no UI is drawn. */
         metal_context_draw_into(context, context->sdr_overlay_tex,
               context->sdr_overlay_dirty ? MTLLoadActionLoad : MTLLoadActionClear,
               MTLClearColorMake(0, 0, 0, 0));
         context->rce.label         = @"SDR overlay encoder (HDR frame)";
         context->sdr_overlay_dirty = true;
         return context->rce;
      }
#endif

      id<CAMetalDrawable> drawable = metal_context_next_drawable(context);
      if (!drawable || !drawable.texture)
      {
         RARCH_WARN("[Metal] Failed to acquire drawable - frame dropped\n");
         return nil;
      }

      metal_context_draw_into(context, drawable.texture,
            context->drawable_begun ? MTLLoadActionLoad : MTLLoadActionClear,
            context->clear_color);
      context->drawable_begun = true;
      if (context->capture_enabled)
         RARCH_STRUCT_ASSIGN(context->back_buffer, drawable.texture);
      context->rce.label = @"Frame command encoder";
   }
   return context->rce;
}

/* The additive glow into the target's format, made when it changes */
static BOOL metal_context_bloom_add_state(metal_context_t *context,
      MTLPixelFormat format)
{
   MTLRenderPipelineDescriptor *psd;
   if (context->bloom_add_state && context->bloom_format == format)
      return YES;
   psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.vertexFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_vertex"]);
   psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_fragment"]);
   psd.colorAttachments[0].pixelFormat = format;
   psd.colorAttachments[0].blendingEnabled = YES;
   psd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
   psd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
   psd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
   psd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
   RARCH_STRUCT_ASSIGN(context->bloom_add_state, nil);
   RARCH_STRUCT_ASSIGN(context->bloom_add_state,
         RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:nil]));
   if (!context->bloom_add_state)
      return NO;
   context->bloom_format = format;
   return YES;
}

/* The passes into the small RGBA16Float images, plain and added; the
 * backdrop blur draws with the first */
static BOOL metal_context_bloom_small_states(metal_context_t *context)
{
   if (!context->bloom_state || !context->bloom_small_add_state)
   {
      MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      psd.vertexFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_vertex"]);
      psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_fragment"]);
      psd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
      RARCH_STRUCT_ASSIGN(context->bloom_state, nil);
      RARCH_STRUCT_ASSIGN(context->bloom_small_add_state, nil);
      RARCH_STRUCT_ASSIGN(context->bloom_state,
            RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:nil]));
      psd.colorAttachments[0].blendingEnabled = YES;
      psd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      psd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne;
      psd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
      psd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
      RARCH_STRUCT_ASSIGN(context->bloom_small_add_state,
            RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:nil]));
   }
   return context->bloom_state && context->bloom_small_add_state;
}

/* Deferred, called before the frame's encoder exists: the small passes
 * get encoders of their own and the frame's is not split */
static unsigned metal_context_begin_bloom(metal_context_t *context,
      unsigned dims, BOOL defer)
{
   unsigned small_dims = menu_bloom_dims(dims);
   if (!small_dims || context->bloom_failed || !context->command_buffer)
      return 0;
   if (defer ? context->rce != nil : !metal_context_rce(context))
      return 0;
   if (!metal_context_bloom_small_states(context))
   {
      context->bloom_failed = YES;
      return 0;
   }
   if (!defer && !metal_context_bloom_add_state(context, context->target.pixelFormat))
   {
      context->bloom_failed = YES;
      return 0;
   }
   if (!context->bloom_tex[0] || context->bloom_tex[0].width != VIDEO_SCALE_W(small_dims)
         || context->bloom_tex[0].height != VIDEO_SCALE_H(small_dims)
         || context->bloom_tex[0].pixelFormat != MTLPixelFormatRGBA16Float)
   {
      unsigned i;
      MTLTextureDescriptor *td = [MTLTextureDescriptor
         texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:VIDEO_SCALE_W(small_dims)
         height:VIDEO_SCALE_H(small_dims) mipmapped:NO];
      td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModePrivate;
      for (i = 0; i < 2; i++)
      {
         RARCH_STRUCT_ASSIGN(context->bloom_tex[i], nil);
         RARCH_STRUCT_ASSIGN(context->bloom_tex[i],
               RARCH_AUTORELEASE_R([context->device newTextureWithDescriptor:td]));
         if (!context->bloom_tex[i])
         {
            context->bloom_failed = YES;
            return 0;
         }
      }
      context->bloom_passes = menu_bloom_plan(context->bloom_plan, small_dims, true);
   }
   if (!defer)
      RARCH_STRUCT_ASSIGN(context->bloom_restore, context->target);
   context->bloom_dims = small_dims;
   metal_context_begin_layer(context, context->bloom_tex[0]);
   return small_dims;
}

static void metal_context_end_bloom(metal_context_t *context, unsigned dims,
      BOOL defer)
{
   unsigned i;
   unsigned small_dims = context->bloom_dims;
   metal_context_end_layer(context);
   for (i = 0; i < context->bloom_passes; i++)
   {
      const menu_bloom_pass_t *pass = &context->bloom_plan[i];
      BOOL output = pass->dst == MENU_BLOOM_OUTPUT;
      id<MTLRenderCommandEncoder> encoder;
      MTLViewport vp = {0, 0, VIDEO_SCALE_W(small_dims), VIDEO_SCALE_H(small_dims), 0, 1};
      if (output)
      {
         if (defer)
            continue;
         metal_context_draw_into(context, context->bloom_restore, MTLLoadActionLoad,
               context->clear_color);
         vp.width = VIDEO_SCALE_W(dims);
         vp.height = VIDEO_SCALE_H(dims);
      }
      else if (pass->add)
         metal_context_draw_into(context, context->bloom_tex[pass->dst], MTLLoadActionLoad,
               context->clear_color);
      else /* covered whole */
         metal_context_draw_into(context, context->bloom_tex[pass->dst],
               MTLLoadActionDontCare, context->clear_color);
      encoder = context->rce;
      [encoder setViewport:vp];
      [encoder setRenderPipelineState:output ? context->bloom_add_state
         : (pass->add ? context->bloom_small_add_state : context->bloom_state)];
      [encoder setFragmentTexture:context->bloom_tex[pass->src] atIndex:0];
      [encoder setFragmentBytes:pass->params length:sizeof(pass->params) atIndex:0];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
      /* The last one leaves the frame's encoder open, as begin found it */
      if (!output || i + 1 < context->bloom_passes)
         metal_context_end_layer(context);
   }
   context->bloom_dims = 0;
   RARCH_STRUCT_ASSIGN(context->bloom_restore, nil);
}

/* Deferred plans are float: one output pass, the last */
static void metal_context_composite_bloom(metal_context_t *context,
      unsigned dims)
{
   const menu_bloom_pass_t *pass;
   id<MTLRenderCommandEncoder> encoder = metal_context_rce(context);
   MTLViewport vp = {0, 0, VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 0, 1};
   if (     !encoder || !context->bloom_passes
         || !metal_context_bloom_add_state(context, context->target.pixelFormat))
      return;
   pass = &context->bloom_plan[context->bloom_passes - 1];
   [encoder setViewport:vp];
   [encoder setRenderPipelineState:context->bloom_add_state];
   [encoder setFragmentTexture:context->bloom_tex[pass->src] atIndex:0];
   [encoder setFragmentBytes:pass->params length:sizeof(pass->params) atIndex:0];
   [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}

/* A blur image of @dims, private to the GPU */
static id<MTLTexture> metal_context_blur_image(metal_context_t *context,
      unsigned dims, MTLPixelFormat format, MTLTextureUsage usage)
{
   MTLTextureDescriptor *td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:format width:VIDEO_SCALE_W(dims)
      height:VIDEO_SCALE_H(dims) mipmapped:NO];
   td.usage       = usage;
   td.storageMode = MTLStorageModePrivate;
   return [context->device newTextureWithDescriptor:td];
}

/* One pass of the glow's shader from @src into @dst, a small image */
static void metal_context_blur_pass(metal_context_t *context,
      id<MTLTexture> src, id<MTLTexture> dst, const float *params)
{
   MTLViewport vp = {0, 0, dst.width, dst.height, 0, 1};
   metal_context_draw_into(context, dst, MTLLoadActionDontCare, context->clear_color);
   [context->rce setViewport:vp];
   [context->rce setRenderPipelineState:context->bloom_state];
   [context->rce setFragmentTexture:src atIndex:0];
   [context->rce setFragmentBytes:params length:4 * sizeof(float) atIndex:0];
   [context->rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   metal_context_end_layer(context);
}

static BOOL metal_context_blur_rect(metal_context_t *context,
      unsigned videoDims, int x, int y, unsigned dims, float alpha, float dim)
{
   static const float still[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   id<MTLTexture> target, src;
   id<MTLRenderCommandEncoder> encoder;
   float params[4], c;
   unsigned i, blur_size, rect;
   int x0, y0, x1, y1;
   if (context->blur_failed || context->bloom_dims || !context->command_buffer || !context->rce || !context->target)
      return NO;
   target = context->target;
   if (!target || target.framebufferOnly || target.sampleCount > 1)
      return NO;
   /* Clipped to the output and the target; nothing left, nothing to
    * blur */
   x0 = x < 0 ? 0 : x;
   y0 = y < 0 ? 0 : y;
   x1 = x + (int)VIDEO_SCALE_W(dims);
   y1 = y + (int)VIDEO_SCALE_H(dims);
   if (x1 > (int)VIDEO_SCALE_W(videoDims)) x1 = (int)VIDEO_SCALE_W(videoDims);
   if (y1 > (int)VIDEO_SCALE_H(videoDims)) y1 = (int)VIDEO_SCALE_H(videoDims);
   if (x1 > (int)target.width)             x1 = (int)target.width;
   if (y1 > (int)target.height)            y1 = (int)target.height;
   if (x1 - x0 < 8 || y1 - y0 < 8)
      return NO;
   rect  = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
   blur_size = menu_blur_dims(rect);
   if (!metal_context_bloom_small_states(context))
   {
      context->blur_failed = YES;
      return NO;
   }
   if (!context->blur_mix_state || context->blur_mix_format != target.pixelFormat)
   {
      MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      psd.vertexFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_vertex"]);
      psd.fragmentFunction = RARCH_AUTORELEASE_R([context->library newFunctionWithName:@"bloom_fragment"]);
      psd.colorAttachments[0].pixelFormat = target.pixelFormat;
      psd.colorAttachments[0].blendingEnabled = YES;
      psd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorOne;
      psd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusBlendColor;
      psd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
      psd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
      RARCH_STRUCT_ASSIGN(context->blur_mix_state, nil);
      RARCH_STRUCT_ASSIGN(context->blur_mix_state,
            RARCH_AUTORELEASE_R([context->device newRenderPipelineStateWithDescriptor:psd error:nil]));
      if (!context->blur_mix_state)
      {
         context->blur_failed = YES;
         return NO;
      }
      context->blur_mix_format = target.pixelFormat;
   }
   if (blur_size != context->blur_dims)
   {
      for (i = 0; i < 3; i++)
      {
         RARCH_STRUCT_ASSIGN(context->blur_tex[i], nil);
         RARCH_STRUCT_ASSIGN(context->blur_tex[i],
               RARCH_AUTORELEASE_R(metal_context_blur_image(context,
                     i == MENU_BLUR_COPY ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size,
                     MTLPixelFormatRGBA16Float,
                     MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead)));
         if (!context->blur_tex[i])
         {
            context->blur_failed = YES;
            return NO;
         }
      }
      context->blur_dims = blur_size;
   }

   /* Drawn into again below; the passes between let go of it */
   target = RARCH_RETAIN(target);
   metal_context_end_layer(context);
   /* The target read in place where it can be and is drawn whole; else
    * the rect copied out of it */
   if (     (target.usage & MTLTextureUsageShaderRead)
         && !x0 && !y0
         && (NSUInteger)x1 == target.width && (NSUInteger)y1 == target.height)
      src = target;
   else
   {
      id<MTLBlitCommandEncoder> blit;
      if (     !context->blur_copy || context->blur_copy.pixelFormat != target.pixelFormat
            || context->blur_copy.width != (NSUInteger)(x1 - x0)
            || context->blur_copy.height != (NSUInteger)(y1 - y0))
      {
         RARCH_STRUCT_ASSIGN(context->blur_copy, nil);
         RARCH_STRUCT_ASSIGN(context->blur_copy,
               RARCH_AUTORELEASE_R(metal_context_blur_image(context, rect,
                     target.pixelFormat, MTLTextureUsageShaderRead)));
      }
      if (!context->blur_copy)
         context->blur_failed = YES;
      else
      {
         blit = [context->command_buffer blitCommandEncoder];
         [blit copyFromTexture:target sourceSlice:0 sourceLevel:0
            sourceOrigin:MTLOriginMake(x0, y0, 0)
            sourceSize:MTLSizeMake(x1 - x0, y1 - y0, 1)
            toTexture:context->blur_copy destinationSlice:0 destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
         [blit endEncoding];
      }
      src = context->blur_copy;
   }

   if (src)
   {
      /* Halved at the source's texel centres, a 2x2 average; then the
       * blur's passes */
      metal_context_blur_pass(context, src, context->blur_tex[MENU_BLUR_COPY], still);
      menu_blur_plan(plan, blur_size);
      for (i = 0; i < MENU_BLUR_PASSES; i++)
         metal_context_blur_pass(context, context->blur_tex[plan[i].src],
               context->blur_tex[plan[i].dst], plan[i].params);
   }

   /* Back into the frame's pass, which loads what it holds */
   metal_context_draw_into(context, target, MTLLoadActionLoad, context->clear_color);
   RARCH_RELEASE(target);
   encoder = context->rce;
   if (src)
   {
      /* Over the rect: the gain darkens the blurred image and fades it
       * in, the blend colour darkens what it is faded over -
       * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
      MTLViewport vp = {x0, y0, x1 - x0, y1 - y0, 0, 1};
      params[0] = params[1] = params[2] = 0.0f;
      params[3] = (1.0f - dim) * alpha;
      c         = 1.0f - (1.0f - alpha) * (1.0f - dim);
      [encoder setViewport:vp];
      [encoder setRenderPipelineState:context->blur_mix_state];
      [encoder setBlendColorRed:c green:c blue:c alpha:c];
      [encoder setFragmentTexture:context->blur_tex[0] atIndex:0];
      [encoder setFragmentBytes:params length:sizeof(params) atIndex:0];
      [encoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   }
   {
      MTLViewport full = {0, 0, VIDEO_SCALE_W(videoDims), VIDEO_SCALE_H(videoDims), 0, 1};
      [encoder setViewport:full];
   }
   return src != nil;
}

/* What draws through rce lands in @tex, cleared, until endLayer */
static void metal_context_begin_layer(metal_context_t *context,
      id<MTLTexture> tex)
{
   if (context->command_buffer == nil)
      return;
   metal_context_end_drawing(context);
   metal_context_draw_into(context, tex, MTLLoadActionClear,
         MTLClearColorMake(0, 0, 0, 0));
   context->rce.label = @"Views UI layer";
}

static void metal_context_end_layer(metal_context_t *context)
{
   metal_context_end_drawing(context);
   RARCH_STRUCT_ASSIGN(context->target, nil);
}

/* resets the viewport for the main render encoder to @mode */
static void metal_context_reset_viewport(metal_context_t *context,
      ViewportResetMode mode)
{
   bool fullscreen = mode == kFullscreenViewport;
   MTLViewport vp  = {
      .originX = fullscreen ? 0 : VIDEO_POS_X(context->viewport.pos),
      .originY = fullscreen ? 0 : VIDEO_POS_Y(context->viewport.pos),
      .width   = fullscreen ? VIDEO_SCALE_W(context->viewport.full_dims) : VIDEO_SCALE_W(context->viewport.dims),
      .height  = fullscreen ? VIDEO_SCALE_H(context->viewport.full_dims) : VIDEO_SCALE_H(context->viewport.dims),
      .znear   = 0,
      .zfar    = 1,
   };
   [metal_context_rce(context) setViewport:vp];
}

/* resets the scissor rect for the main render encoder to the drawable size */
static void metal_context_reset_scissor(metal_context_t *context)
{
   MTLScissorRect sr = {
      .x       = 0,
      .y       = 0,
      .width   = VIDEO_SCALE_W(context->viewport.full_dims),
      .height  = VIDEO_SCALE_H(context->viewport.full_dims),
   };
   [metal_context_rce(context) setScissorRect:sr];
}

static void metal_context_end_recording(metal_context_t *context,
      video_frame_info_t *video_info)
{
   (void)video_info;
   if (context->command_buffer == nil)
   {
      RARCH_WARN("[Metal] end called without active command buffer\n");
      return;
   }

   buffer_chain_commit_ranges(&context->chain[context->current_chain]);

   if (context->blit_command_buffer)
   {
      /* Pending blits for mipmaps or render passes for slang shaders.
       * Metal command queues guarantee commit-order execution, so we don't
       * need to block the CPU waiting for completion. */
      [context->blit_command_buffer commit];
      RARCH_STRUCT_ASSIGN(context->blit_command_buffer, nil);
   }

   metal_context_end_drawing(context);

   RARCH_STRUCT_ASSIGN(context->target, nil);

   id<CAMetalDrawable> drawable = metal_context_next_drawable(context);
#ifdef HAVE_RECORD_METAL
   /* Final render encoder is closed. Capture the negotiated drawable into
    * the fixed encoder pool on this same retained-reference command buffer;
    * normal presentation commits it. Native capture never enables readback. */
   if (drawable && video_info && video_info->recording_gpu_capture)
      record_metal_gpu_capture(video_info->recording_gpu,(__bridge void*)context->command_buffer,
            (__bridge void*)drawable.texture,context->viewport.pos,context->viewport.dims,
            video_info->recording_gpu_timestamp,context->hdr_active_output_mode);
#endif
   metal_context_record_take(context);

   if (drawable)
   {
#ifdef RETRO_ATOMIC_HAS_64
      /* When it reached the display, for the threaded presenter to lay
       * its vblank grid on: presentedTime is on the host clock, bridged
       * to the frontend's by one paired read, since CLOCK_MONOTONIC
       * counts sleep and the host clock does not. 0 means the drawable
       * was never shown. */
      if (apple_runtime_available(APPLE_RUNTIME_VER(10, 15, 4),
               APPLE_RUNTIME_VER(10, 3, 0), APPLE_RUNTIME_VER(10, 3, 0)))
         [(id<MetalPresentedDrawable>)drawable addPresentedHandler:
            ^(id<MTLDrawable> _Nonnull shown) {
               CFTimeInterval at = [(id<MetalPresentedDrawable>)shown presentedTime];
               if (at > 0.0)
               {
                  retro_time_t   now = cpu_features_get_time_usec();
                  CFTimeInterval age = CACurrentMediaTime() - at;
                  if (age >= 0.0)
                     retro_atomic_store_release_64(&metal_presented_at,
                           (int64_t)(now - (retro_time_t)(age * 1000000.0)));
               }
            }];
#endif
      /* Use addScheduledHandler to present, following Apple's recommendation.
       * According to Apple (and used by MoltenVK), it is more performant to call
       * [drawable present] from within a scheduled-handler than to use
       * [commandBuffer presentDrawable:]. This provides better frame pacing
       * because presentation is queued when the command buffer is scheduled
       * (added to GPU queue), not when it completes. */
      [context->command_buffer addScheduledHandler:^(id<MTLCommandBuffer> _Nonnull buffer) {
         [drawable present];
      }];
   }

   [context->command_buffer commit];
   metal_context_next_chain(context, context->command_buffer);
   RARCH_STRUCT_ASSIGN(context->command_buffer, nil);
}

/* swapBuffers acquires the next drawable, blocking if needed for vsync.
 *  This should be called after end to match Vulkan's swap_buffers timing. */
static void metal_context_swap_buffers(metal_context_t *context)
{
   /* Acquire the next drawable after presentation, matching Vulkan's
    * swap_buffers timing where acquisition happens AFTER presenting.
    *
    * We explicitly clear context->drawable first to force a fresh acquisition.
    * nextDrawable will block if no drawable is available (all 3 are
    * in-flight), which naturally paces us to the display refresh rate.
    * This blocking behavior is intentional for proper frame pacing. */
   RARCH_STRUCT_ASSIGN(context->drawable, nil);
   RARCH_STRUCT_ASSIGN(context->drawable, context->layer.nextDrawable);
}

/* Lets go of the drawable just presented without taking the next
 *  one: the next frame acquires its own when it first draws. */
static void metal_context_release_drawable(metal_context_t *context)
{
   RARCH_STRUCT_ASSIGN(context->drawable, nil);
}

/* When the last presented drawable reached the display, on the
 *  cpu_features_get_time_usec() clock; 0 when the OS cannot say. */
static retro_time_t metal_context_last_present_time(metal_context_t *context)
{
#ifdef RETRO_ATOMIC_HAS_64
   retro_time_t at = (retro_time_t)retro_atomic_load_acquire_64(&metal_presented_at);
   if (at > 0)
      return at;
#endif
#if TARGET_OS_OSX
   /* No drawable has said when it was shown: the display's last vblank,
    * from the view's display link, where there is one. */
   {
      retro_time_t cocoa_last_vblank_time(void);
      return cocoa_last_vblank_time();
   }
#else
   return 0;
#endif
}

static bool metal_context_alloc_range(metal_context_t *context,
      BufferRange *range, NSUInteger length)
{
   id<MTLCommandBuffer> reader = context->chain_reader[context->current_chain];
   if (reader)
   {
      /* Both command buffers come from -commandBuffer and retain the
       * resources they use. If the GPU is still reading, relinquish our
       * references and start a fresh chain without waiting for it. */
      if (reader.status < MTLCommandBufferStatusCompleted)
         buffer_chain_clear(&context->chain[context->current_chain]);
      RARCH_STRUCT_ASSIGN(context->chain_reader[context->current_chain], nil);
   }
   return buffer_chain_alloc_range(&context->chain[context->current_chain], range, length);
}

@implementation Texture

- (void)dealloc
{
   unsigned i;
   for (i = 0; i < _mediaTextureCount; i++)
      RARCH_STRUCT_ASSIGN(_mediaTextures[i], nil);
   free(_mediaTextures);
#if !__has_feature(objc_arc)
   [(id)_texture release];
   [(id)_sampler release];
   [(id)_staging release];
   [super dealloc];
#endif
}

@end

static void buffer_chain_init(buffer_chain_t *chain,
      id<MTLDevice> device, NSUInteger block_len)
{
   memset(chain, 0, sizeof(*chain));
   RARCH_STRUCT_ASSIGN(chain->device, device);
   chain->block_len = block_len;
}

static void buffer_chain_clear(buffer_chain_t *chain)
{
   buffer_node_t *n = chain->head;
   while (n)
   {
      buffer_node_t *next = n->next;
      RARCH_STRUCT_ASSIGN(n->src, nil);
      free(n);
      n = next;
   }
   chain->head      = NULL;
   chain->cur       = NULL;
   chain->length    = 0;
   chain->offset    = 0;
   chain->allocated = 0;
}

static void buffer_chain_destroy(buffer_chain_t *chain)
{
   buffer_chain_clear(chain);
   RARCH_STRUCT_ASSIGN(chain->device, nil);
}

static buffer_node_t *buffer_node_new(id<MTLBuffer> src)
{
   buffer_node_t *n = (buffer_node_t *)calloc(1, sizeof(*n));
   if (!n || !src)
   {
      free(n);
      return NULL;
   }
   RARCH_STRUCT_ASSIGN(n->src, src);
   return n;
}

static void buffer_chain_commit_ranges(buffer_chain_t *chain)
{
#if TARGET_OS_OSX
   buffer_node_t *n;
   for (n = chain->head; n; n = n->next)
   {
      if (n->allocated > 0)
         [n->src didModifyRange:NSMakeRange(0, n->allocated)];
   }
#endif
}

static void buffer_chain_discard(buffer_chain_t *chain)
{
   buffer_node_t *n;
   buffer_node_t *keep = NULL;

   /* What a frame needed is kept for the next ones: a buffer made and let
    * go of again and again costs more than it holds. One that has not been
    * used for some seconds goes, with those behind it. */
   for (n = chain->head; n; n = n->next)
   {
      n->idle      = n->allocated ? 0 : n->idle + 1;
      n->allocated = 0;
      if (n->idle < CHAIN_IDLE_FRAMES / CHAIN_LENGTH)
         keep      = n;
   }
   if (!keep)
   {
      buffer_chain_clear(chain);
      return;
   }
   while (keep->next)
   {
      n             = keep->next;
      keep->next    = n->next;
      chain->length -= n->src.length;
      RARCH_STRUCT_ASSIGN(n->src, nil);
      free(n);
   }

   chain->cur       = chain->head;
   chain->offset    = 0;
   chain->allocated = 0;
}

static BOOL buffer_chain_sub_alloc(buffer_chain_t *chain,
      BufferRange *range, NSUInteger length)
{
   NSUInteger next_offset = chain->offset + length;
   id<MTLBuffer> src      = chain->cur->src;
   if (next_offset <= src.length)
   {
      chain->cur->allocated = next_offset;
      chain->allocated     += length;
      range->data           = (uint8_t *)src.contents + chain->offset;
      range->buffer         = src;
      range->offset         = chain->offset;
      chain->offset         = MTL_ALIGN_BUFFER(next_offset);
      return YES;
   }
   return NO;
}

static bool buffer_chain_alloc_range(buffer_chain_t *chain,
      BufferRange *range, NSUInteger length)
{
   buffer_node_t *node;
   NSUInteger block_len = length > chain->block_len ? length : chain->block_len;
   memset(range, 0, sizeof(*range));

   while (chain->cur)
   {
      if (buffer_chain_sub_alloc(chain, range, length))
         return true;
      if (!chain->cur->next)
         break;
      chain->cur    = chain->cur->next;
      chain->offset = 0;
   }

   /* A large first upload needs just one allocation, with no unused
    * default-sized block ahead of it. */
   node = buffer_node_new(RARCH_AUTORELEASE_R([chain->device
            newBufferWithLength:block_len options:PLATFORM_METAL_RESOURCE_STORAGE_MODE]));
   if (!node)
      return false;
   if (chain->cur)
      chain->cur->next = node;
   else
      chain->head = node;
   chain->length += block_len;
   chain->cur     = node;
   chain->offset  = 0;
   return buffer_chain_sub_alloc(chain, range, length);
}

/*
 * GFX_DISPLAY
 */

static void metal_display_init(metal_display_t *disp, metal_context_t *context)
{
   disp->context                   = context;
   disp->uniforms.projectionMatrix = metal_unit_projection();
}

static void metal_display_free(metal_display_t *disp)
{
   unsigned i;
   for (i = 0; i < METAL_DISPLAY_MESHES; i++)
   {
      RARCH_STRUCT_ASSIGN(disp->mesh_vbo[i], nil);
      RARCH_STRUCT_ASSIGN(disp->mesh_ibo[i], nil);
   }
   RARCH_STRUCT_ASSIGN(disp->ribbon_vbo, nil);
   RARCH_STRUCT_ASSIGN(disp->music_state, nil);
   RARCH_STRUCT_ASSIGN(disp->music_state_f16, nil);
   RARCH_STRUCT_ASSIGN(disp->mesh_state, nil);
   RARCH_STRUCT_ASSIGN(disp->mesh_state_f16, nil);
   RARCH_STRUCT_ASSIGN(disp->white, nil);
}

static Texture *metal_display_white(metal_display_t *disp)
{
   if (!disp->white)
   {
      static const uint32_t white = 0xffffffffu;
      struct texture_image image;
      memset(&image, 0, sizeof(image));
      image.pixels = (uint32_t *)&white;
      image.width  = 1;
      image.height = 1;
      RARCH_STRUCT_ASSIGN(disp->white, RARCH_AUTORELEASE_R(
               metal_context_new_texture(disp->context, image,
                     TEXTURE_FILTER_NEAREST)));
   }
   return disp->white;
}

static const float metal_display_vertices[8] = {
   0.0f, 0.0f,
   1.0f, 0.0f,
   0.0f, 1.0f,
   1.0f, 1.0f
};

static const float metal_display_tex_coords[8] = {
   0.0f, 1.0f,
   1.0f, 1.0f,
   0.0f, 0.0f,
   1.0f, 0.0f
};

static const float metal_display_colors[16] = {
   1.0f, 0.0f, 1.0f, 1.0f,
   1.0f, 0.0f, 1.0f, 1.0f,
   1.0f, 0.0f, 1.0f, 1.0f,
   1.0f, 0.0f, 1.0f, 1.0f
};

static void metal_display_draw_pipeline(metal_display_t *disp,
      gfx_display_ctx_draw_t *draw)
{
   static struct video_coords blank_coords;
   draw->pos               = VIDEO_POS_PACK(0, 0);
   draw->matrix_data       = NULL;
   disp->uniforms.outputSize    = simd_make_float2(VIDEO_SCALE_W(disp->context->viewport.full_dims), VIDEO_SCALE_H(disp->context->viewport.full_dims));
   draw->backend_data      = &disp->uniforms;
   draw->backend_data_size = sizeof(disp->uniforms);

   if (!draw->effect)
      return;
   if (((const metal_effect_t *)draw->effect)->flags & GFX_EFFECT_MESH)
   {
      if (!(draw->coords = gfx_display_effect_coords(disp_get_ptr())))
         return;
   }
   else
   {
      draw->coords          = &blank_coords;
      blank_coords.vertices = 4;
   }

   disp->uniforms.time = disp_get_ptr()->effect_time;
}

/* gfx_display meshes. The shader is compiled here from its source
 * rather than taken from the library the others come from, so a device
 * or OS that cannot compile it draws its meshes streamed instead. */
static bool metal_display_init_mesh(metal_display_t *disp)
{
   NSError *err                     = nil;
   id<MTLLibrary> lib               = disp->context->library;
   MTLVertexDescriptor *vd;
   MTLRenderPipelineDescriptor *psd;
   MTLRenderPipelineColorAttachmentDescriptor *ca;

   disp->mesh_state_failed = YES;

   /* Read as stored: three floats, then two 16-bit and four 8-bit
    * normalised integers */
   vd                                      = RARCH_AUTORELEASE_R([MTLVertexDescriptor new]);
   vd.attributes[0].offset                 = 0;
   vd.attributes[0].format                 = MTLVertexFormatFloat3;
   vd.attributes[0].bufferIndex            = BufferIndexPositions;
   vd.attributes[1].offset                 = 12;
   vd.attributes[1].format                 = MTLVertexFormatUShort2Normalized;
   vd.attributes[1].bufferIndex            = BufferIndexPositions;
   vd.attributes[2].offset                 = 16;
   vd.attributes[2].format                 = MTLVertexFormatUChar4Normalized;
   vd.attributes[2].bufferIndex            = BufferIndexPositions;
   vd.layouts[BufferIndexPositions].stride = sizeof(gfx_display_mesh_vertex_t);

   psd                            = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.label                      = @"mesh";
   ca                             = psd.colorAttachments[0];
   ca.pixelFormat                 = MTLPixelFormatBGRA8Unorm;
   ca.blendingEnabled             = YES;
   ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
   ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;
   ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
   ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
   psd.sampleCount                = 1;
   psd.vertexDescriptor           = vd;
   psd.vertexFunction             = RARCH_AUTORELEASE_R([lib newFunctionWithName:@"mesh_vertex"]);
   psd.fragmentFunction           = RARCH_AUTORELEASE_R([lib newFunctionWithName:@"mesh_fragment"]);
   if (!psd.vertexFunction || !psd.fragmentFunction)
      return NO;
   RARCH_STRUCT_ASSIGN(disp->mesh_state, RARCH_AUTORELEASE_R(
            metal_context_sdr_state(disp->context, psd, &err)));
   RARCH_STRUCT_ASSIGN(disp->mesh_state_f16,
         RARCH_AUTORELEASE_R(metal_context_twin_f16(disp->context, psd)));
   if (!disp->mesh_state)
   {
      RARCH_WARN("[Metal] Mesh pipeline unavailable, meshes are streamed: %s.\n",
            err ? err.localizedDescription.UTF8String : "");
      return NO;
   }
   disp->mesh_state_failed = NO;
   return YES;
}

/* The slot whose buffers hold @mesh, made the first time it is drawn;
 * the one drawn longest ago gives way when all are taken. A command
 * buffer keeps what it draws from alive, so letting go of a buffer here
 * is safe while a frame still reads it. -1 when none can be had. */
static bool metal_display_init_music(metal_display_t *disp)
{
   NSError *err = nil;
   id<MTLLibrary> lib = disp->context->library;
   MTLVertexDescriptor *vd;
   MTLRenderPipelineDescriptor *psd;
   disp->music_state_failed = YES;
   vd = RARCH_AUTORELEASE_R([MTLVertexDescriptor new]);
   vd.attributes[0].format = MTLVertexFormatFloat3; vd.attributes[0].offset = 0;
   vd.attributes[0].bufferIndex = BufferIndexPositions;
   vd.attributes[1].format = MTLVertexFormatUShort2Normalized; vd.attributes[1].offset = 12;
   vd.attributes[1].bufferIndex = BufferIndexPositions;
   vd.layouts[BufferIndexPositions].stride = sizeof(gfx_display_mesh_vertex_t);
   psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
   psd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
   psd.colorAttachments[0].blendingEnabled = YES;
   psd.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
   psd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
   psd.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorSourceAlpha;
   psd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
   psd.vertexDescriptor = vd;
   psd.vertexFunction = RARCH_AUTORELEASE_R([lib newFunctionWithName:@"music_vertex"]);
   psd.fragmentFunction = RARCH_AUTORELEASE_R([lib newFunctionWithName:@"music_fragment"]);
   if (!psd.vertexFunction || !psd.fragmentFunction) return NO;
   RARCH_STRUCT_ASSIGN(disp->music_state, RARCH_AUTORELEASE_R(
            metal_context_sdr_state(disp->context, psd, &err)));
   RARCH_STRUCT_ASSIGN(disp->music_state_f16,
         RARCH_AUTORELEASE_R(metal_context_twin_f16(disp->context, psd)));
   disp->music_state_failed = disp->music_state == nil;
   return disp->music_state != nil;
}

static enum video_texture_update metal_display_update_music(
      metal_display_t *disp, Texture *texture, unsigned row,
      const void *pixels)
{
   BufferRange range;
   id<MTLBlitCommandEncoder> bce;
   if (!disp->music_state && !disp->music_state_failed) metal_display_init_music(disp);
   if (!disp->music_state || !texture || !pixels || row >= 256
         || texture.texture.width != 484 || texture.texture.height != 256
         || (texture.texture.pixelFormat != MTLPixelFormatBGRA8Unorm
            && texture.texture.pixelFormat != MTLPixelFormatRGBA8Unorm)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!metal_context_alloc_range(disp->context, &range, 2048)) return VIDEO_TEXTURE_UPDATE_DROPPED;
   memcpy(range.data, pixels, 484 * 4);
   bce = [metal_context_blit_command_buffer(disp->context) blitCommandEncoder];
   if (!bce) return VIDEO_TEXTURE_UPDATE_DROPPED;
   [bce copyFromBuffer:range.buffer sourceOffset:range.offset sourceBytesPerRow:2048
         sourceBytesPerImage:2048 sourceSize:MTLSizeMake(484,1,1) toTexture:texture.texture
         destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0,row,0)];
   [bce endEncoding];
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static int metal_display_mesh_slot(metal_display_t *disp,
      const gfx_display_mesh_t *mesh)
{
   id<MTLDevice> device = disp->context->device;
   uint64_t oldest      = (uint64_t)-1;
   int slot             = -1;
   unsigned i;

   for (i = 0; i < METAL_DISPLAY_MESHES; i++)
   {
      if (disp->mesh_vbo[i] && disp->mesh_id[i] == mesh->id)
         return (int)i;
      if (!disp->mesh_vbo[i])
      {
         if (slot < 0 || disp->mesh_vbo[slot])
            slot = (int)i;
      }
      else if ((slot < 0 || disp->mesh_vbo[slot]) && disp->mesh_last[i] < oldest)
      {
         oldest = disp->mesh_last[i];
         slot   = (int)i;
      }
   }
   if (slot < 0 || !device)
      return -1;
   RARCH_STRUCT_ASSIGN(disp->mesh_vbo[slot], nil);
   RARCH_STRUCT_ASSIGN(disp->mesh_ibo[slot], nil);
   disp->mesh_id[slot]  = 0;

   RARCH_STRUCT_ASSIGN(disp->mesh_vbo[slot], RARCH_AUTORELEASE_R(
            [device newBufferWithBytes:mesh->vertices
               length:mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t)
               options:MTLResourceStorageModeShared]));
   if (!disp->mesh_vbo[slot])
      return -1;
   if (mesh->indices)
   {
      RARCH_STRUCT_ASSIGN(disp->mesh_ibo[slot], RARCH_AUTORELEASE_R(
               [device newBufferWithBytes:mesh->indices
                  length:mesh->index_count * sizeof(uint16_t)
                  options:MTLResourceStorageModeShared]));
      if (!disp->mesh_ibo[slot])
      {
         RARCH_STRUCT_ASSIGN(disp->mesh_vbo[slot], nil);
         return -1;
      }
   }
   disp->mesh_id[slot] = mesh->id;
   return slot;
}

static bool metal_display_draw_mesh(metal_display_t *disp,
      const gfx_display_mesh_t *mesh, const float *mvp, uintptr_t texture,
      const float *tint, unsigned video_dims)
{
   /* The vertex stage's constants: a float4x4, then a float4 */
   struct
   {
      matrix_float4x4 mvp;
      vector_float4   tint;
      vector_float4   music, music_view;
   } u;
   unsigned c;
   int slot = -1;
   id<MTLRenderPipelineState> state;
   BufferRange range;
   MTLPrimitiveType prim;
   Texture *tex                    = texture
      ? (__bridge Texture *)(void *)texture : metal_display_white(disp);
   id<MTLRenderCommandEncoder> rce = metal_context_rce(disp->context);

   if (!mesh || tex == nil || !rce)
      return NO;
   if (mesh->music)
   {
      if (!disp->music_state && !disp->music_state_failed) metal_display_init_music(disp);
      state = (disp->context->hdr_enabled && disp->music_state_f16) ? disp->music_state_f16 : disp->music_state;
   }
   else
   {
      if (!disp->mesh_state && !disp->mesh_state_failed) metal_display_init_mesh(disp);
      state = (disp->context->hdr_enabled && disp->mesh_state_f16) ? disp->mesh_state_f16 : disp->mesh_state;
   }
   if (!state) return NO;
   if (!mesh->id)
   {
      const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
      if (!metal_context_alloc_range(disp->context, &range,
            (NSUInteger)mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t))
            || !gfx_display_mesh_stream_fill(stream, mesh->vertex_count,
               (gfx_display_mesh_vertex_t*)range.data)) return NO;
   }
   else
   {
      if ((slot = metal_display_mesh_slot(disp, mesh)) < 0) return NO;
      disp->mesh_last[slot] = ++disp->mesh_draws;
      range.buffer = disp->mesh_vbo[slot];
      range.offset = 0;
   }

   /* The display's 0..1 space is bottom-up, as draw: bakes it: y
    * becomes w - y, the homogeneous 1 - y, before the projection */
   for (c = 0; c < 4; c++)
   {
      const float *v = mvp + c * 4;
      float w = v[3];
      u.mvp.columns[c] = simd_make_float4(2 * v[0] - w,
            w - 2 * (w - v[1]), v[2], w);
   }
   u.tint = simd_make_float4(tint[0], tint[1], tint[2], tint[3]);

   if (mesh->music)
   {
      memcpy(&u.music, mesh->music, 8 * sizeof(float));
      ((float*)&u.music_view)[3] = tex.texture.pixelFormat == MTLPixelFormatBGRA8Unorm ? 1.0f : 0.0f;
      [rce setVertexTexture:tex.texture atIndex:TextureIndexColor];
      [rce setVertexSamplerState:tex.sampler atIndex:SamplerIndexDraw];
   }
   {
      /* The whole display, as draw: sets it for a strip at the origin */
      MTLViewport vp = {
         .originX = 0,
         .originY = VIDEO_SCALE_H(disp->context->viewport.full_dims)
                  - VIDEO_SCALE_H(video_dims),
         .width   = VIDEO_SCALE_W(video_dims),
         .height  = VIDEO_SCALE_H(video_dims),
         .znear   = 0,
         .zfar    = 1,
      };
      [rce setViewport:vp];
   }
   if (disp->scissor_on)
      [rce setScissorRect:disp->scissor];

   prim = (mesh->topology == GFX_MESH_TRIANGLE_STRIP)
      ? MTLPrimitiveTypeTriangleStrip : MTLPrimitiveTypeTriangle;
   [rce setRenderPipelineState:state];
   [rce setVertexBytes:&u length:mesh->music ? sizeof(u) : sizeof(u.mvp) + sizeof(u.tint)
                 atIndex:BufferIndexUniforms];
   [rce setVertexBuffer:range.buffer offset:range.offset atIndex:BufferIndexPositions];
   [rce setFragmentTexture:tex.texture atIndex:TextureIndexColor];
   [rce setFragmentSamplerState:tex.sampler atIndex:SamplerIndexDraw];
   if (mesh->id && mesh->indices)
      [rce drawIndexedPrimitives:prim indexCount:mesh->index_count
         indexType:MTLIndexTypeUInt16 indexBuffer:disp->mesh_ibo[slot]
         indexBufferOffset:0];
   else
      [rce drawPrimitives:prim vertexStart:0 vertexCount:mesh->vertex_count];
   return YES;
}

static void metal_display_draw(metal_display_t *disp,
      gfx_display_ctx_draw_t *draw)
{
   unsigned i;
   BufferRange range;
   NSUInteger vertex_count = draw->coords->vertices;
   SpriteVertex *pv;
   const float *vertex    = draw->coords->vertex ?: metal_display_vertices;
   const float *tex_coord = draw->coords->tex_coord ?: metal_display_tex_coords;
   const float *color     = draw->coords->color ?: metal_display_colors;
   NSUInteger needed      = vertex_count * sizeof(SpriteVertex);
   if (     draw->effect
         && (((const metal_effect_t *)draw->effect)->flags & GFX_EFFECT_MESH))
   {
      const gfx_display_mesh_t *mesh = disp_get_ptr()->effect_mesh;
      if (!mesh)
         return;
      /* The whole mesh, once: effects draw the first vertex_count */
      if (!disp->ribbon_vbo || disp->ribbon_mesh_id != mesh->id)
      {
         RARCH_STRUCT_ASSIGN(disp->ribbon_vbo, RARCH_AUTORELEASE_R([disp->context->device
                  newBufferWithLength:mesh->vertex_count * sizeof(SpriteVertex)
                  options:MTLResourceStorageModeShared]));
         if (!disp->ribbon_vbo)
            return;
         pv     = (SpriteVertex *)disp->ribbon_vbo.contents;
         vertex = mesh->positions;
         for (i = 0; i < mesh->vertex_count; i++, pv++, vertex += 2)
         {
            pv->position = simd_make_float2(vertex[0], 1.0f - vertex[1]);
            pv->texCoord = simd_make_float2(0.0f, 0.0f);
            pv->color = RGBA16_WHITE;
         }
         disp->ribbon_mesh_id = mesh->id;
      }
      range.buffer = disp->ribbon_vbo;
      range.offset = 0;
   }
   else
   {
      if (!metal_context_alloc_range(disp->context, &range, needed))
         return;
      pv = (SpriteVertex *)range.data;
      for (i = 0; i < vertex_count; i++, pv++)
      {
         pv->position = simd_make_float2(vertex[0], 1.0f - vertex[1]);
         vertex += 2;
         pv->texCoord = simd_make_float2(tex_coord[0], tex_coord[1]);
         tex_coord += 2;
         pv->color = rgba16_pack(color);
         color += 4;
      }
   }

   id<MTLRenderCommandEncoder> rce = metal_context_rce(disp->context);

   MTLViewport vp = {
      .originX = VIDEO_POS_X(draw->pos),
      .originY = disp->context->bloom_dims ? 0 : VIDEO_POS_FLIP_Y(
            VIDEO_SCALE_H(disp->context->viewport.full_dims), draw->pos, draw->dims),
      .width   = VIDEO_SCALE_W(draw->dims),
      .height  = VIDEO_SCALE_H(draw->dims),
      .znear   = 0,
      .zfar    = 1,
   };
   [rce setViewport:vp];

   if (disp->scissor_on && !disp->context->bloom_dims)
      [rce setScissorRect:disp->scissor];

   switch (draw->effect ? 1 : 0)
   {
#if HAVE_SHADERPIPELINE
      case 1:
      {
         id<MTLRenderPipelineState> state = metal_context_effect_state(disp->context,
               draw->effect, disp->blend);
         if (!state)
            return;
         [rce setRenderPipelineState:state];
         [rce setVertexBytes:draw->backend_data length:draw->backend_data_size atIndex:BufferIndexUniforms];
         if (((const metal_effect_t *)draw->effect)->flags & GFX_EFFECT_RIBBON)
         {
            /* Lent straight from gfx_display; Metal takes its copy here */
            const float *ribbon = gfx_display_ribbon_data(disp_get_ptr());
            if (!ribbon)
               return;
            [rce setVertexBytes:ribbon length:GFX_DISPLAY_RIBBON_BYTES atIndex:BufferIndexRibbon];
         }
         [rce setVertexBuffer:range.buffer offset:range.offset atIndex:BufferIndexPositions];
         [rce setFragmentBytes:draw->backend_data length:draw->backend_data_size atIndex:BufferIndexUniforms];
         /* Menu draws use a triangle-strip layout. */
         [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:vertex_count];
         return;
      }
#endif
      default:
         break;
   }

   Texture *tex = draw->texture
      ? (__bridge Texture *)(void *)draw->texture : metal_display_white(disp);
   if (tex == nil)
      return;

   /* A half-float texture is linear scRGB: into the HDR overlay through
    * the inverse of the menu composite's encode */
   if (     tex.texture.pixelFormat == MTLPixelFormatRGBA16Float
         && metal_context_linear_shader(disp->context) != nil)
   {
      simd_float4 linParams = simd_make_float4(
            metal_context_hdr_menu_nits(disp->context),
            (float)metal_context_hdr_expand_gamut(disp->context),
            0.0f, 0.0f);
      [rce setRenderPipelineState:metal_context_linear_shader(disp->context)];
      [rce setFragmentBytes:&linParams length:sizeof(linParams) atIndex:0];
   }
   else
      [rce setRenderPipelineState:metal_context_stock_shader(disp->context,
      draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC ? VIDEO_SHADER_XMB_PLASTIC : VIDEO_SHADER_STOCK_BLEND,
      disp->blend)];

   /* Stock vertex shaders read only the projection. Keep the full
    * Uniforms binding for the compiled shader layout. */
   if (draw->matrix_data)
   {
      Uniforms uniforms;
      memcpy(&uniforms.projectionMatrix, draw->matrix_data, sizeof(uniforms.projectionMatrix));
      uniforms.outputSize = simd_make_float2(0, 0);
      uniforms.time = 0;
      [rce setVertexBytes:&uniforms length:sizeof(uniforms) atIndex:BufferIndexUniforms];
   }
   else
      [rce setVertexBytes:&disp->uniforms length:sizeof(disp->uniforms) atIndex:BufferIndexUniforms];
   [rce setVertexBuffer:range.buffer offset:range.offset atIndex:BufferIndexPositions];
   [rce setFragmentTexture:tex.texture atIndex:TextureIndexColor];
   [rce setFragmentSamplerState:tex.sampler atIndex:SamplerIndexDraw];
   [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:vertex_count];
}

#pragma mark - menu frame

static void metal_menu_free(metal_menu_t *menu)
{
   RARCH_STRUCT_ASSIGN(menu->texture, nil);
   menu->has_frame = false;
}

static void metal_menu_set_frame(metal_menu_t *menu, const void *frame,
      unsigned dims, RPixelFormat format, RTextureFilter filter)
{
   if (!menu->has_frame || menu->dims != dims || menu->format != format)
   {
      metal_menu_free(menu);
      menu->dims      = dims;
      menu->format    = format;
      menu->has_frame = true;
      if (VIDEO_SCALE_W(dims) && VIDEO_SCALE_H(dims))
      {
         bool direct              = metal_format_direct(format);
         MTLTextureDescriptor *td = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:
               (format == RPixelFormatBGR10A2Unorm)
               ? MTLPixelFormatBGR10A2Unorm : MTLPixelFormatBGRA8Unorm
            width:VIDEO_SCALE_W(dims) height:VIDEO_SCALE_H(dims)
            mipmapped:NO];
         td.storageMode = MTLStorageModePrivate;
         td.usage       = direct ? MTLTextureUsageShaderRead
            : (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
         RARCH_STRUCT_ASSIGN(menu->texture, RARCH_AUTORELEASE_R(
                  [menu->context->device newTextureWithDescriptor:td]));
      }
   }
   menu->filter = filter;
   /* Rows are as long as the frame is wide */
   if (frame && menu->texture)
      metal_context_write_pixels(menu->context, menu->texture, dims, frame,
            RPixelFormatToBPP(format) * VIDEO_SCALE_W(dims), format);
}

static void metal_menu_draw(const metal_menu_t *menu,
      id<MTLRenderCommandEncoder> rce)
{
   const Vertex v[4] = {
      {simd_make_float3(0, 1, 0), simd_make_float2(0, 1)},
      {simd_make_float3(1, 1, 0), simd_make_float2(1, 1)},
      {simd_make_float3(0, 0, 0), simd_make_float2(0, 0)},
      {simd_make_float3(1, 0, 0), simd_make_float2(1, 0)},
   };
   [rce setVertexBytes:v length:sizeof(v) atIndex:BufferIndexPositions];
   [rce setFragmentTexture:menu->texture atIndex:TextureIndexColor];
   [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
           vertexCount:4];
}

#ifdef HAVE_OVERLAY
#pragma mark - input overlay

/* The four vertices of image @index, or NULL when the page has no such
 * image. The setters are called whenever the frontend likes, not only
 * after a load that worked. */
static SpriteVertex *metal_overlay_quad(metal_overlay_t *overlay,
      NSUInteger index)
{
   if (index >= overlay->count)
      return NULL;
   return &overlay->quads[index * 4];
}

static void metal_overlay_set_color(metal_overlay_t *overlay,
      NSUInteger index, uint64_t color)
{
   unsigned i;
   SpriteVertex *v = metal_overlay_quad(overlay, index);
   if (!v)
      return;
   for (i = 0; i < 4; i++)
      v[i].color = color;
}

static void metal_overlay_set_vertices(metal_overlay_t *overlay,
      NSUInteger index, float x, float y, float w, float h)
{
   SpriteVertex *v = metal_overlay_quad(overlay, index);
   if (!v)
      return;
   v[0].position = simd_make_float2(x,     y);
   v[1].position = simd_make_float2(x + w, y);
   v[2].position = simd_make_float2(x,     y + h);
   v[3].position = simd_make_float2(x + w, y + h);
}

static void metal_overlay_set_coords(metal_overlay_t *overlay,
      NSUInteger index, float x, float y, float w, float h)
{
   SpriteVertex *v = metal_overlay_quad(overlay, index);
   if (!v)
      return;
   v[0].texCoord = simd_make_float2(x,     y);
   v[1].texCoord = simd_make_float2(x + w, y);
   v[2].texCoord = simd_make_float2(x,     y + h);
   v[3].texCoord = simd_make_float2(x + w, y + h);
}

static void metal_overlay_drop_images(metal_overlay_t *overlay)
{
   unsigned i;
   for (i = 0; i < overlay->count; i++)
      RARCH_STRUCT_ASSIGN(overlay->images[i], nil);
   overlay->count = 0;
}

static void metal_overlay_free(metal_overlay_t *overlay)
{
   metal_overlay_drop_images(overlay);
   free(overlay->images);
   free(overlay->quads);
   overlay->images   = NULL;
   overlay->quads    = NULL;
   overlay->capacity = 0;
}

/* A page: of @images, which are uploaded, or of @textures, the pack's
 * (metal_load_texture handles), which are retained and nothing more. One
 * that cannot be had ends the page there, with those before it. */
static bool metal_overlay_set_images(metal_overlay_t *overlay,
      const struct texture_image *images, const uintptr_t *textures,
      unsigned count)
{
   unsigned i;

   metal_overlay_drop_images(overlay);
   if (!count)
      return true;
   if (overlay->capacity < count)
   {
      metal_overlay_free(overlay);
      overlay->images = (__unsafe_unretained id<MTLTexture> *)
         calloc(count, sizeof(*overlay->images));
      overlay->quads  = (SpriteVertex *)
         calloc(count, 4 * sizeof(*overlay->quads));
      if (!overlay->images || !overlay->quads)
      {
         metal_overlay_free(overlay);
         return false;
      }
      overlay->capacity = count;
   }

   for (i = 0; i < count; i++)
   {
      id<MTLTexture> texture = images
         ? RARCH_AUTORELEASE_R(metal_context_new_image(overlay->context,
               images[i], NO))
         : ((__bridge Texture *)(void *)textures[i]).texture;
      if (!texture)
         return false;
      RARCH_STRUCT_ASSIGN(overlay->images[i], texture);
      overlay->count = i + 1;
      metal_overlay_set_vertices(overlay, i, 0, 0, 1, 1);
      metal_overlay_set_coords(overlay, i, 0, 0, 1, 1);
      metal_overlay_set_color(overlay, i, RGBA16_WHITE);
   }
   return true;
}

static void metal_overlay_draw(const metal_overlay_t *overlay,
      id<MTLRenderCommandEncoder> rce)
{
   unsigned i;
   BufferRange range;
   NSUInteger length = overlay->count * 4 * sizeof(*overlay->quads);

   /* The frame's own copy: a button pressed now changes no frame that the
    * GPU has yet to draw */
   if (!length || !metal_context_alloc_range(overlay->context, &range, length))
      return;
   memcpy(range.data, overlay->quads, length);
   [rce setVertexBuffer:range.buffer offset:range.offset
                atIndex:BufferIndexPositions];
   for (i = 0; i < overlay->count; i++)
   {
      [rce setFragmentTexture:overlay->images[i] atIndex:TextureIndexColor];
      [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:i * 4
              vertexCount:4];
   }
}
#endif

/*
 * DISPLAY DRIVER
 */

static const float *gfx_display_metal_get_default_vertices(void)
{
   return metal_display_vertices;
}

static const float *gfx_display_metal_get_default_tex_coords(void)
{
   return metal_display_tex_coords;
}

static void *gfx_display_metal_get_default_mvp(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return NULL;

   return (void *)&md.viewportMVP->projectionMatrix;
}

static void gfx_display_metal_blend_begin(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      md->_display.blend = true;
}

static void gfx_display_metal_blend_end(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      md->_display.blend = false;
}

static void gfx_display_metal_draw(gfx_display_ctx_draw_t *draw,
      void *data,
      unsigned video_dims)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md && draw)
      metal_display_draw(&md->_display, draw);
}

static bool gfx_display_metal_mesh_draw_static(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   return md && metal_display_draw_mesh(&md->_display, mesh, mvp, texture,
         tint, video_dims);
}
static bool gfx_display_metal_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   if (!mesh) return false;
   return gfx_display_metal_mesh_draw_static(data, video_dims, mesh, mvp, texture, tint);
}


static unsigned gfx_display_metal_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   return metal_context_begin_bloom(md.context, dims, defer);
}

static void gfx_display_metal_bloom_end(void *data, unsigned dims, bool defer)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   metal_context_end_bloom(md.context, dims, defer);
}

static bool gfx_display_metal_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return false;
   return metal_context_blur_rect(md.context, video_dims, x, y, dims, alpha,
         dim);
}

static void gfx_display_metal_bloom_composite(void *data, unsigned dims)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   metal_context_composite_bloom(md.context, dims);
}

static void gfx_display_metal_draw_pipeline(
      gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data,
      unsigned video_dims)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md && draw)
      metal_display_draw_pipeline(&md->_display, draw);
}

static void *gfx_display_metal_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   return md ? metal_context_install_effect(md.context, desc) : NULL;
}

static void gfx_display_metal_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   MTLScissorRect r;
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return;

   r.x      = (NSUInteger)x;
   r.y      = (NSUInteger)y;
   r.width  = width;
   r.height = height;
   md->_display.scissor    = r;
   md->_display.scissor_on = true;
}

static void gfx_display_metal_scissor_end(void *data, unsigned video_dims)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return;
   md->_display.scissor_on = false;
   metal_context_reset_scissor(md->_display.context);
}

/*
 * FONT DRIVER
 */

typedef struct
{
   metal_context_t *context;
   const font_renderer_driver_t *font_driver;
   void *font_data;
   struct font_atlas *atlas;
   /* Bytes per atlas coverage sample (1 for A8, 2 for A16) */
   size_t sample_size;

   __unsafe_unretained id<MTLTexture> texture;
   __unsafe_unretained id<MTLTexture> coverage_view;

   Uniforms uniforms;
   BufferRange range;
   unsigned vertices;
   bool xmb_plastic;
} metal_font_t;

/* The blended stock shader multiplies the sampled color by the tint.
 * Present R8/R16 coverage as white with alpha, sharing the original
 * storage. Plastic text still samples red from the original texture. */
static id<MTLTexture> metal_font_coverage_view(id<MTLTexture> texture)
{
#if (defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 101500) \
   || (defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 130000) \
   || (defined(__TV_OS_VERSION_MAX_ALLOWED) && __TV_OS_VERSION_MAX_ALLOWED >= 130000)
   if (@available(macOS 10.15, iOS 13.0, tvOS 13.0, *))
   {
      if ([texture.device supportsFamily:MTLGPUFamilyApple2]
            || [texture.device supportsFamily:MTLGPUFamilyMac2])
      {
         MTLTextureSwizzleChannels channels = MTLTextureSwizzleChannelsMake(
               MTLTextureSwizzleOne, MTLTextureSwizzleOne,
               MTLTextureSwizzleOne, MTLTextureSwizzleRed);
         return RARCH_AUTORELEASE_R([texture newTextureViewWithPixelFormat:texture.pixelFormat
               textureType:MTLTextureType2D levels:NSMakeRange(0, 1)
               slices:NSMakeRange(0, 1) swizzle:channels]);
      }
   }
#endif
   return nil;
}

/* A texture holding all of the atlas, at its size: on first draw, and when
 * the atlas has grown. Filled from the CPU while no command buffer
 * names it; a command buffer still drawing from the old one keeps that
 * alive. When the new one cannot be made the old one stays, and the
 * cells it holds keep being uploaded into it. */
static bool metal_font_make_texture(metal_font_t *font)
{
   id<MTLTexture> texture;
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
                                     (font->atlas->format == FONT_ATLAS_FORMAT_A16)
                                           ? MTLPixelFormatR16Unorm
                                           : MTLPixelFormatR8Unorm
                                                                                 width:font->atlas->width
                                                                                height:font->atlas->height
                                                                             mipmapped:NO];
   td.usage       = MTLTextureUsageShaderRead;
#ifdef HAVE_COCOATOUCH
   td.storageMode = MTLStorageModeShared;
#else
   td.storageMode = MTLStorageModeManaged;
#endif
   if (!(texture = RARCH_AUTORELEASE_R(
               [font->context->device newTextureWithDescriptor:td])))
      return false;
   font->sample_size = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
         ? sizeof(uint16_t) : sizeof(uint8_t);
   [texture replaceRegion:MTLRegionMake2D(0, 0, font->atlas->width, font->atlas->height)
              mipmapLevel:0
                withBytes:font->atlas->buffer
              bytesPerRow:(NSUInteger)font->atlas->width * font->sample_size];
   RARCH_STRUCT_ASSIGN(font->coverage_view, metal_font_coverage_view(texture));
   RARCH_STRUCT_ASSIGN(font->texture, texture);
   font->atlas->dirty = false;
   return true;
}

/* Only the render thread populates this cache. Font size and face affect
 * the texture and vertices, never the pipeline descriptor. */
static id<MTLRenderPipelineState> metal_font_pipeline(metal_context_t *context,
      enum metal_font_shader shader, bool hdr)
{
   NSError *err = nil;
   id<MTLRenderPipelineState> state = context->font_states[shader][hdr];
   if (state)
      return state;

   MTLRenderPipelineDescriptor *psd = metal_sprite_descriptor(context,
         @"sprite_vertex", shader == METAL_FONT_A16 ? @"sprite_fragment_a16" : @"sprite_fragment_a8");
   if (!psd.vertexFunction || !psd.fragmentFunction)
      return nil;

   state = hdr ? RARCH_AUTORELEASE_R(metal_context_twin_f16(context, psd))
               : RARCH_AUTORELEASE_R(metal_context_sdr_state(context, psd, &err));
   RARCH_STRUCT_ASSIGN(context->font_states[shader][hdr], state);
   return state;
}

/* Copies the atlas's dirty region into the buffer the texture is made
 * on. Whole cells go across, so no texel of a cell's earlier glyph is
 * left beside a smaller one for filtering to pick up. */
static void metal_font_update_dirty(metal_font_t *font)
{
   if (font->atlas->dirty)
   {
      unsigned i;
      unsigned n = font_atlas_dirty_rects(font->atlas);
      id<MTLBlitCommandEncoder> bce = nil;
      for (i = 0; i < n; i++)
      {
         unsigned row, xy0, xy1, x0, y0, x1, y1;
         BufferRange range;
         NSUInteger pitch;
         font_atlas_dirty_rect(font->atlas, i, &xy0, &xy1);
         x0 = VIDEO_SCALE_W(xy0);
         y0 = VIDEO_SCALE_H(xy0);
         x1 = VIDEO_SCALE_W(xy1);
         y1 = VIDEO_SCALE_H(xy1);
         if (     x1 <= x0 || y1 <= y0
               || x1 > font->atlas->width || y1 > font->atlas->height)
            continue;
         /* Within the texture as well: an atlas the texture could not
          * follow is larger than it */
         if (x1 > font->texture.width)
            x1 = (unsigned)font->texture.width;
         if (y1 > font->texture.height)
            y1 = (unsigned)font->texture.height;
         if (x1 <= x0 || y1 <= y0)
            continue;
         /* Staged in this frame's buffer ring and copied in by the blit
          * the frame commits ahead of its drawing: the copy is ordered
          * after the frames still in flight that sample the texture, so
          * a cell a frame in flight draws is never written under it */
         pitch = ((NSUInteger)(x1 - x0) * font->sample_size + 3) & ~(NSUInteger)3;
         if (!metal_context_alloc_range(font->context, &range,
               pitch * (y1 - y0)))
            break;
         for (row = y0; row < y1; row++)
            memcpy((uint8_t *)range.data + (size_t)(row - y0) * pitch,
                  font->atlas->buffer
                     + ((size_t)row * font->atlas->width + x0) * font->sample_size,
                  (size_t)(x1 - x0) * font->sample_size);
         if (!bce && !(bce = [metal_context_blit_command_buffer(font->context)
                     blitCommandEncoder]))
            break;
         [bce copyFromBuffer:range.buffer
                sourceOffset:range.offset
           sourceBytesPerRow:pitch
         sourceBytesPerImage:pitch * (y1 - y0)
                  sourceSize:MTLSizeMake(x1 - x0, y1 - y0, 1)
                   toTexture:font->texture
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(x0, y0, 0)];
      }
      [bce endEncoding];
      /* Kept dirty while the ring has no room: the cells go next time */
      if (i == n)
         font->atlas->dirty = false;
   }
}

static int metal_raster_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   metal_font_t *font = (metal_font_t *)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

static const struct font_glyph *metal_raster_font_get_glyph(
   void *data, uint32_t code)
{
   metal_font_t *font = (metal_font_t *)data;
   if (!font)
      return NULL;
   return font->font_driver->get_glyph(font->font_data, code);
}

static bool metal_get_line_metrics(void *data,
      struct font_line_metrics **metrics)
{
   metal_font_t *font = (metal_font_t *)data;
   if (!font)
      return false;
   font->font_driver->get_line_metrics(font->font_data, metrics);
   return true;
}

static INLINE void write_quad6(SpriteVertex *pv,
      float x, float y, float width, float height,
      float tex_x, float tex_y, float tex_width, float tex_height,
      uint64_t color)
{
   int i;
   static const float strip[2 * 6] = {
      0.0f, 0.0f,
      0.0f, 1.0f,
      1.0f, 0.0f,
      1.0f, 1.0f,
      1.0f, 0.0f,
      0.0f, 1.0f,
   };

   for (i = 0; i < 6; i++)
   {
      pv[i].position = simd_make_float2(
            x + strip[2 * i + 0] * width,
            y + strip[2 * i + 1] * height);
      pv[i].texCoord = simd_make_float2(
            tex_x + strip[2 * i + 0] * tex_width,
            tex_y + strip[2 * i + 1] * tex_height);
      pv[i].color    = color;
   }
}

static void metal_font_flush(metal_font_t *font)
{
   if (font->vertices == 0)
      return;

   metal_context_t *context = font->context;
   bool hdr = context->hdr_enabled;
   id<MTLRenderPipelineState> state = nil;
   id<MTLTexture> texture;
   /* The first upload includes both shadow and foreground glyphs. Later
    * messages stage all accumulated dirty cells in one blit encoder. */
   if (!font->texture)
   {
      if (!metal_font_make_texture(font))
         return;
   }
   else
      metal_font_update_dirty(font);

   texture = font->texture;
   if (font->xmb_plastic)
      state = metal_plastic_pipeline(context, true);
   if (!state && font->coverage_view)
   {
      state = hdr ? context->states_f16[VIDEO_SHADER_STOCK_BLEND][1]
                  : context->states[VIDEO_SHADER_STOCK_BLEND][1];
      if (state)
         texture = font->coverage_view;
   }
   if (!state)
   {
      enum metal_font_shader shader = font->atlas->format == FONT_ATLAS_FORMAT_A16
            ? METAL_FONT_A16 : METAL_FONT_A8;
      state = metal_font_pipeline(context, shader, hdr);
   }
   if (!state)
      return;

   id<MTLRenderCommandEncoder> rce = metal_context_rce(context);
   metal_context_reset_viewport(context, kFullscreenViewport);
   [rce setRenderPipelineState:state];
   [rce setVertexBytes:&font->uniforms length:sizeof(Uniforms) atIndex:BufferIndexUniforms];
   [rce setVertexBuffer:font->range.buffer offset:font->range.offset atIndex:BufferIndexPositions];
   [rce setFragmentTexture:texture atIndex:TextureIndexColor];
   [rce setFragmentSamplerState:context->samplers[TEXTURE_FILTER_LINEAR] atIndex:SamplerIndexDraw];
   [rce drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:font->vertices];

   font->vertices = 0;
}

/* Append glyph quads without touching the GPU during lookup. */
static void metal_font_lay_out(metal_font_t *font,
      const char *msg, size_t msg_len, unsigned width, unsigned height,
      float scale, float x_scale, const float *rgba,
      float posX, float posY, unsigned aligned)
{
   float line_height;
   float inv_tex_size_x;
   float inv_tex_size_y;
   float inv_win_width;
   float inv_win_height;
   uint64_t packed;
   float full_w;
   unsigned full_h;
   SpriteVertex *v;
   struct font_line_metrics *line_metrics = NULL;
   const struct font_glyph *glyph_q       = NULL;
   const struct font_glyph* (*get_glyph)(void*, uint32_t);
   void *font_data;
   int x                                  = 0;
   int y                                  = 0;

   get_glyph        = font->font_driver->get_glyph;
   font_data        = font->font_data;
   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height      = line_metrics->height * scale / height;

   packed           = rgba16_pack(rgba);
   full_w           = width / x_scale;
   full_h           = height;
   inv_tex_size_x   = 1.0f / (font->texture ? font->texture.width : font->atlas->width);
   inv_tex_size_y   = 1.0f / (font->texture ? font->texture.height : font->atlas->height);
   inv_win_width    = 1.0f / full_w;
   inv_win_height   = 1.0f / full_h;

   glyph_q          = get_glyph(font_data, '?');

   v                = (SpriteVertex *)font->range.data + font->vertices;

#define FONT_LAYOUT_ALIGNED (aligned == TEXT_ALIGN_RIGHT \
      || aligned == TEXT_ALIGN_CENTER)
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
   do \
   { \
      (void)(count); \
      x = (int)roundf(posX * full_w); \
      y = (int)roundf((1.0f - (posY - (float)(line) * line_height)) \
            * full_h); \
      if (aligned == TEXT_ALIGN_RIGHT) \
         x -= (int)((line_width) * scale); \
      else if (aligned == TEXT_ALIGN_CENTER) \
         x -= (int)((line_width) * scale) / 2; \
   } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
   do \
   { \
      int off_x  = (glyph)->draw_offset_x; \
      int off_y  = (glyph)->draw_offset_y; \
      int tex_x  = VIDEO_SCALE_W((glyph)->atlas_pos); \
      int tex_y  = VIDEO_SCALE_H((glyph)->atlas_pos); \
      int g_w    = VIDEO_SCALE_W((glyph)->dims); \
      int g_h    = VIDEO_SCALE_H((glyph)->dims); \
      write_quad6(v, \
            (x + (off_x + (pen_x)) * scale) * inv_win_width, \
            (y + (off_y + (pen_y)) * scale) * inv_win_height, \
            g_w * scale * inv_win_width, \
            g_h * scale * inv_win_height, \
            tex_x * inv_tex_size_x, \
            tex_y * inv_tex_size_y, \
            g_w * inv_tex_size_x, \
            g_h * inv_tex_size_y, \
            packed); \
      font->vertices += 6; \
      v         += 6; \
   } while (0)
#include "../font_layout.h"
}

static void metal_raster_font_render_msg(
      void *userdata,
      void *data, const char *msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   size_t max_glyphs;
   const float *color;
   metal_font_t *font = (metal_font_t *)data;
   unsigned dims      = ((__bridge MetalDriver *)userdata).viewport->full_dims;
   unsigned width     = VIDEO_SCALE_W(dims);
   unsigned height    = VIDEO_SCALE_H(dims);

   if (!font || !msg || !*msg)
      return;

   font_driver_resolve_params(params, &rp);
   color      = rp.color_hp ? rp.color_hp : rp.color;
   max_glyphs = strlen(msg);
   if (rp.drop_x || rp.drop_y)
      max_glyphs *= 2;

   @autoreleasepool
   {
      if (!metal_context_alloc_range(font->context, &font->range,
            max_glyphs * 6 * sizeof(SpriteVertex)))
         return;

      /* Fix the UV scale for both passes. If growth fails, keep using
       * the old texture and clip dirty uploads to its bounds. */
      font->atlas = font->font_driver->get_atlas(font->font_data);
      if (font->texture && (font->atlas->width != font->texture.width
               || font->atlas->height != font->texture.height))
         metal_font_make_texture(font);

      font->vertices = 0;

      if (rp.drop_x || rp.drop_y)
      {
         float dark[4];
         dark[0] = color[0] * rp.drop_mod;
         dark[1] = color[1] * rp.drop_mod;
         dark[2] = color[2] * rp.drop_mod;
         dark[3] = color[3] * rp.drop_alpha;
         metal_font_lay_out(font, msg, msg_len, width, height, rp.scale,
               rp.x_scale, dark,
               rp.x + rp.scale * rp.drop_x * rp.x_scale / width,
               rp.y + rp.scale * rp.drop_y / height, rp.text_align);
      }
      metal_font_lay_out(font, msg, msg_len, width, height, rp.scale,
            rp.x_scale, color, rp.x, rp.y, rp.text_align);
      metal_font_flush(font);
   }
}

static void metal_raster_font_free(void *data, bool is_threaded)
{
   metal_font_t *font = (metal_font_t *)data;
   if (!font)
      return;
   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);
   RARCH_STRUCT_ASSIGN(font->coverage_view, nil);
   RARCH_STRUCT_ASSIGN(font->texture, nil);
   free(font);
}

static void *metal_raster_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   MetalDriver *md    = (__bridge MetalDriver *)data;
   metal_font_t *font = md ? (metal_font_t *)calloc(1, sizeof(*font)) : NULL;

   if (!font)
      return NULL;
   @autoreleasepool
   {
      font->context                   = md.context;
      font->uniforms.projectionMatrix = metal_unit_projection();
      /* When outputting HDR (scRGB or HDR10), ask the font
       * renderer for a higher-precision coverage atlas; same
       * policy as the d3d12 and vulkan drivers. */
      if (font_renderer_create_with_preload(&font->font_driver, &font->font_data,
               font_path, (unsigned)font_size, font->context->hdr_enabled
               ? FONT_ATLAS_FORMAT_A16 : FONT_ATLAS_FORMAT_A8, false))
      {
         font->atlas = font->font_driver->get_atlas(font->font_data);
         font->atlas->max_dims = VIDEO_SCALE_PACK(8192, 8192);
         return font;
      }
   }
   metal_raster_font_free(font, is_threaded);
   return NULL;
}

static void metal_raster_font_bind_block(void *data, void *userdata)
{
   metal_font_t *font               = (metal_font_t *)data;
   video_font_raster_block_t *block = (video_font_raster_block_t*)userdata;
   if (font)
      font->xmb_plastic = block && block->xmb_plastic;
}

/*
 * VIDEO DRIVER
 */

@implementation MetalView

#if !defined(HAVE_COCOATOUCH)
- (void)keyDown:(NSEvent*)theEvent { }
#endif

/* Stop the annoying sound when pressing a key. */
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
@end

#pragma mark - private categories

#define MTLALIGN(x) __attribute__((aligned(x)))

typedef struct
{
   float x;
   float y;
   float z;
   float w;
} float4_t;

typedef struct texture
{
   __unsafe_unretained id<MTLTexture> view;
   float4_t size_data;
} texture_t;

typedef struct MTLALIGN(16)
{
   matrix_float4x4 mvp;
   matrix_float4x4 mvp_last_pass;
   gfx_media_history_ring_t *history_ring;
   bool media;

   struct
   {
      texture_t texture[GFX_MAX_FRAME_HISTORY + 1];
      MTLViewport viewport;
      float4_t output_size;
      bool valid;
   } frame;

   struct
   {
      __unsafe_unretained id<MTLBuffer> buffers[SLANG_CBUFFER_MAX];
      texture_t rt;
      texture_t feedback;
      uint32_t frame_count;
      int32_t frame_direction;
      int32_t frame_time_delta;
      float original_fps;
      uint32_t rotation;
      float_t core_aspect;
      float_t core_aspect_rot;
      uint32_t total_subframes;
      uint32_t current_subframe;
      uint32_t swap_count;
      uint32_t hdr_mode;
      uint32_t passthrough;
      float inverse_tonemap;
      float hdr10;
      float scanlines;
      unsigned subpixel_layout;
      float paper_white_nits;
      float peak_nits;
      float enable_hdr;
      unsigned expand_gamut;
      pass_semantics_t semantics;
      pass_semantics_t viewer_semantics;
      float viewer_colour_rows[12];
      MTLViewport viewport;
      __unsafe_unretained id<MTLRenderPipelineState> _state;
      __unsafe_unretained id<MTLRenderPipelineState> _viewerState;
   } pass[GFX_MAX_SHADERS];

   texture_t luts[GFX_MAX_TEXTURES];

   /* The preset the passes are from; for a lent one, what
    * slang_process_lent kept for it, and the filter of its passes that
    * set none: its view's */
   const struct video_shader *shader;
   slang_lent_t *lent;
   unsigned unspec;
} engine_t;

/* The core's frame, or a movie's: where it is kept, the preset it is drawn
 * with, and the frames before it that the preset asks for. The driver has
 * the one there is; what it holds it owns (RARCH_STRUCT_ASSIGN). */
struct metal_main_view
{
   RPixelFormat format;
   RTextureFilter filter;
   ViewDrawState draw_state;
   /* For the preset, from the frame info each render: the presents the
    * display has seen before this one (advanced per shader sub-frame), the
    * sub-frame count and the 1-based index of the one being drawn */
   uint64_t frame_count;
   uint64_t swap_count;
   uint32_t total_subframes;
   uint32_t current_subframe;
   float hdr_paper_white_nits;
   float hdr_peak_nits;
   unsigned hdr_expand_gamut;
   metal_context_t *context;
   __unsafe_unretained id<MTLTexture> texture; /* final render texture */
   Vertex v[4];
   VertexSlang vertex[4];
   CGSize size; /* size of view in pixels */
   NSUInteger bpp;

   /* The staging the movie's planes are copied to for their conversion */
   __unsafe_unretained Texture *movie_planes;
   /* A frame put off by metal_main_view_defer_frame, and where it lies in frame
    * memory (pending_mem, -1 for none, at pending_off) */
   void const *pending_src;
   NSUInteger  pending_pitch;
   int         pending_mem;
   NSUInteger  pending_off;
   bool        written_seen;
   /* The frame the front slot holds, for its redraws */
   video_frame_held_t frame_held;

   /* Frame memory: shared-storage buffers a frame pushed from is
    * blitted out of, with no host copy - the threaded wrapper's frame
    * buffers (frame_mem_alloc) and the framebuffers lent to the core.
    * mem_reader is the command buffer of the last blit out of each: the
    * buffer is written again once it has completed, never waited for. */
#define METAL_FRAME_MEM_MAX 12
   __unsafe_unretained id<MTLBuffer>        mem[METAL_FRAME_MEM_MAX];
   __unsafe_unretained id<MTLCommandBuffer> mem_reader[METAL_FRAME_MEM_MAX];
   /* The framebuffers lent to the core (GET_CURRENT_SOFTWARE_FRAMEBUFFER):
    * three of the frame memory's, by index plus one, at the frame's size
    * and tight pitch. loan_last is the index the last frame was pushed
    * from, which the cached frame names; -1 for none. */
#define METAL_LOAN_SLOTS 3
   int                  loan_mem[METAL_LOAN_SLOTS];
   int                  loan_last;
   unsigned             loan_next;
   NSUInteger           loan_stride;
   NSUInteger           loan_width;
   NSUInteger           loan_height;

   __unsafe_unretained id<MTLSamplerState> samplers[RARCH_FILTER_MAX][RARCH_WRAP_MAX][2];
   struct video_shader *shader;

   engine_t engine;
   unsigned sensor_readers;
   /* The HDR pictures' variants of the preset's passes: a load brings them
    * if the last preset drew one, else the first drawn asks for them */
   slang_lent_t *viewer_lent;    /* what the uniforms of some read */
   bool viewer_used;             /* drawn since the preset is on */
   bool viewer_wanted;           /* a load is to build them */
   bool viewer_tried;            /* those that can be had are there */
   texture_t movie_previous[GFX_MAX_FRAME_HISTORY + 1];

   bool resize_render_targets;
   bool init_history;
   BOOL movie_frame;
   BOOL movie_hdr;
   /* A hardware core's frames: the format of its texture, else
    * MTLPixelFormatInvalid, and whether the front slot is that texture,
    * which nothing here may write to */
   MTLPixelFormat core_format;
   BOOL front_lent;
   video_viewport_t *viewport;

   /* HDR state.
    *
    * hdr_enabled is the driver-level HDR on/off.  When true, the last
    * shader pass's RT is allocated as an HDR-capable texture (RGBA16F or
    * RGB10A2 depending on shader-emitted format).  The driver samples
    * that RT through metal_main_view_shader_output and hands it to
    * metal_context_hdr_composite() which encodes PQ / scales scRGB
    * into the drawable.
    *
    * shader_emits_hdr{10,16} are set by metal_load_finalize after slang
    * parsing determines the last pass's output format.  They feed back
    * into the context to suppress the composite's inverse-tonemap / PQ encode
    * when the shader preset has already emitted HDR content. */
   BOOL hdr_enabled;
   BOOL shader_emits_hdr10;
   BOOL shader_emits_hdr16;
};

static void metal_main_view_free(metal_main_view_t *view);
static metal_main_view_t *metal_main_view_new(const metal_view_desc_t *d,
      metal_context_t *context);
static id<MTLTexture> metal_main_view_shader_output(metal_main_view_t *view);
static void metal_main_view_set_hdr_enabled(metal_main_view_t *view,
      BOOL enabled);
static void metal_main_view_init_samplers(metal_main_view_t *view);
static void metal_main_view_set_filtering(metal_main_view_t *view, int index,
      bool smooth);
static void metal_main_view_set_size(metal_main_view_t *view, CGSize size);
static void metal_main_view_set_format(metal_main_view_t *view,
      RPixelFormat format);
static void metal_main_view_ensure_front(metal_main_view_t *view);
static void metal_main_view_update_texture(metal_main_view_t *view,
      id<MTLTexture> texture, CGSize size);
static void metal_main_view_clear_movie_frame(metal_main_view_t *view);
static void metal_main_view_sync_viewport(metal_main_view_t *view);
static bool metal_main_view_defer_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch);
static void metal_main_view_commit_frame(metal_main_view_t *view);
static void metal_main_view_drop_frame(metal_main_view_t *view);
static bool metal_main_view_holds_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch, const video_frame_info_t *info);
static void metal_main_view_update_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch, const video_frame_info_t *info);
static int metal_main_view_mem_find(metal_main_view_t *view, const void *src,
      NSUInteger pitch, NSUInteger *offset);
static void metal_main_view_init_texture(metal_main_view_t *view, texture_t *t,
      MTLTextureDescriptor *td);
static void metal_main_view_draw_with_encoder(metal_main_view_t *view,
      id<MTLRenderCommandEncoder> rce);
static void metal_main_view_prepare_frame(metal_main_view_t *view);
static void metal_main_view_draw(metal_main_view_t *view);
static void metal_engine_feedback_swap(engine_t *e);
static id<MTLTexture> metal_main_view_chain_render(metal_main_view_t *view,
      engine_t *e, BOOL toBackBuffer);
static void metal_main_view_update_render_targets(metal_main_view_t *view);
static void metal_main_view_chain_targets(metal_main_view_t *view, engine_t *e,
      NSUInteger width, NSUInteger height, unsigned vp_dims, BOOL hdr);
static metal_view_chain_t *metal_main_view_chain_new(metal_main_view_t *view);
static metal_view_chain_t *metal_main_view_chain_new_media(metal_main_view_t *view,
      BOOL media);
static metal_view_chain_t *metal_main_view_chain_new_of(metal_main_view_t *view,
      metal_view_chain_t *tpl);
static void metal_view_chain_free(metal_view_chain_t *c);
static void metal_main_view_chain_render_view(metal_main_view_t *view,
      metal_view_chain_t *c, const struct retro_video_view *v,
      unsigned vp_dims, bool fresh, bool nearest);
static void metal_main_view_chain_render_external(metal_main_view_t *view,
      metal_view_chain_t *c, id<MTLTexture> external,
      const struct retro_video_view *v, unsigned vp_dims, bool fresh);
static id<MTLTexture> metal_view_chain_final(metal_view_chain_t *c);
static BOOL metal_main_view_chain_bind_last(metal_main_view_t *view,
      metal_view_chain_t *c, unsigned vp_dims,
      id<MTLRenderCommandEncoder> rce);
static void metal_main_view_free_shader(metal_main_view_t *view,
      struct video_shader *shader);
static void metal_main_view_clear_shader(metal_main_view_t *view);
static unsigned metal_mip_levels(unsigned _width, unsigned _height);
static enum video_texture_update metal_main_view_convert_movie_planes(metal_main_view_t *view,
      const video_frame_import_t *frame, id<MTLTexture> texture);

/* Context for the cached_frame_read callback that pulls the last
 * cached core frame into the main view after a driver
 * (re-)init.  The callback runs inside the cached_frame_read
 * lifetime envelope, so the pixel pointer is safe for the
 * duration of the metal_main_view_update_frame call -- no need for
 * the conditional NULL-checks the previous direct-field-read
 * version had to do, and no UAF window if a concurrent core
 * close races the render thread. */
struct metal_pull_cached_ctx
{
   metal_main_view_t *view;
   bool      *uploaded_flag;
};

static void metal_pull_cached_frame_cb(void *userdata,
      const void *data,
      unsigned dims, size_t pitch)
{
   struct metal_pull_cached_ctx *ctx
      = (struct metal_pull_cached_ctx*)userdata;
   if (     !ctx || !data || !VIDEO_SCALE_W(dims)
         || !VIDEO_SCALE_H(dims) || !pitch)
      return;
   metal_main_view_set_size(ctx->view, CGSizeMake(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims)));
   metal_main_view_update_frame(ctx->view, data, pitch, NULL);
   *ctx->uploaded_flag = true;
}

/* A texture the views draw into, owned through RARCH_STRUCT_ASSIGN */
typedef struct metal_views_texture
{
   __unsafe_unretained id<MTLTexture> tex;
} metal_views_texture_t;

/* Views, drawn straight from the frame as the stock pipeline draws it,
 * or each through its copy of the preset's chain. A view's stock chain
 * is the views state itself. The canvas holds both eyes for anaglyph
 * and interlaced, the UI layer the UI drawn once for both eyes. The
 * objects the driver owns are referenced, the pipelines and textures
 * owned through RARCH_STRUCT_ASSIGN. */
typedef struct metal_views
{
   video_views_chains_t  chains;
   /* Screens' own chains */
   video_views_own_t     own;
   metal_view_chain_t *media_chain;
   bool media_shader_enabled, media_shader_attempted;
   __unsafe_unretained id<MTLRenderPipelineState> media_rect16;
   metal_views_texture_t canvas;
   metal_views_texture_t ui;
   video_views_target_t  canvas_target;
   video_views_target_t  ui_target;
   video_views_ui_dims_t saved;
   __unsafe_unretained id<MTLDevice>               device;
   metal_context_t                                *context;
   metal_main_view_t                              *frameView;
   __unsafe_unretained id<MTLSamplerState>         nearest;
   __unsafe_unretained id<MTLSamplerState>         linear;
   __unsafe_unretained id<MTLRenderPipelineState>  rect;
   __unsafe_unretained id<MTLRenderPipelineState>  rect_blend;
   __unsafe_unretained id<MTLRenderPipelineState>  fill;
   __unsafe_unretained id<MTLRenderPipelineState>  layer;
   __unsafe_unretained id<MTLRenderPipelineState>  anaglyph;
   __unsafe_unretained id<MTLRenderPipelineState>  interlaced;
   /* For get_flags on the main thread: whether views may be drawn,
    * and whether a map is drawn whole: the last frame's, or with none
    * whether one would be. */
   retro_atomic_int_t    allowed;
   retro_atomic_int_t    fallback;
   /* VV_ALPHA's alpha below 255, which rects are drawn at; 0 solid */
   unsigned              alpha;
   bool                  tried;
   bool                  failed;
   bool                  active;
   bool                  direct_seen;
} metal_views_t;

/* The views shaders' constants */
typedef struct
{
   matrix_float4x4 mvp;
   simd_float4     rect;
   simd_float4     clamp;
} metal_views_ubo_t;

/* What a frame's placement draws read: the frame, the encoder the
 * placements go into and the sampler the chains' outputs are read with */
struct metal_views_draw
{
   const video_frame_info_t *video_info;
   __unsafe_unretained id<MTLRenderCommandEncoder> rce;
   __unsafe_unretained id<MTLSamplerState>         sampler;
   unsigned src_dims;
};

static void metal_views_draw_direct(metal_views_t *vs,
      const struct metal_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void metal_views_draw_pass(metal_views_t *vs,
      const struct metal_views_draw *d, metal_view_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static id<MTLSamplerState> metal_views_final_sampler(metal_views_t *vs,
      const struct metal_views_draw *d, const metal_view_chain_t *c);
static void metal_views_alpha(metal_views_t *vs,
      const struct metal_views_draw *d, unsigned alpha);
static void metal_views_fill(metal_views_t *vs,
      const struct metal_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha);
static bool metal_views_make(metal_views_t *vs, metal_views_texture_t *t,
      unsigned dims);
static bool metal_views_retire(metal_views_t *vs, metal_views_texture_t *t);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static void metal_own_unref(metal_views_t *vs, metal_view_chain_t *c);
static metal_view_chain_t *metal_own_clone(metal_views_t *vs,
      metal_view_chain_t *tpl);
#endif

/* The views compositor, with these calls bound in. The stock chain's
 * views are drawn straight from the frame, so their chain is the views
 * state, never drawn; a preset's are copies of the main chain's, which
 * read its parameters; a screen's own file's are copies of its slot's
 * template. */
#define VV_FN(name)                     metal_vv_##name
#define VV_DRV                          metal_views_t
#define VV_CHAIN                        metal_view_chain_t
#define VV_PER_SCREEN
#define VV_STOCK_FILTER_AT_DRAW
#define VV_CREATE_STOCK(drv, n)         ((void*)(drv))
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct metal_views_draw
#define VV_DIRECT(p, d, v, r, c, n) \
   metal_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       metal_views_draw_pass(p, d, f, r, c)
#define VV_ALPHA(p, d, a)               metal_views_alpha(p, d, a)
#define VV_FILL(p, d, c, a)             metal_views_fill(p, d, c, a)
#define VV_TARGET                       metal_views_texture_t
#define VV_TARGET_MAKE(drv, t, dims)    metal_views_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        metal_views_retire(drv, t)
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
#define VV_OWN_RETIRE(p, c, s, g)       (metal_own_unref(p, c), true)
#define VV_OWN_FREE(p, c)               metal_own_unref(p, c)
#define VV_OWN_CLONE(p, t)              metal_own_clone(p, t)
#endif
#include "../video_views_draw.h"

/* Views: not with HDR output, or without their shaders */
static bool metal_views_allowed(const metal_views_t *vs)
{
   return !vs->failed && !vs->context->hdr_enabled;
}

static void metal_views_release(metal_views_t *vs)
{
   RARCH_STRUCT_ASSIGN(vs->media_rect16, nil);
   RARCH_STRUCT_ASSIGN(vs->rect,       nil);
   RARCH_STRUCT_ASSIGN(vs->rect_blend, nil);
   RARCH_STRUCT_ASSIGN(vs->fill,       nil);
   RARCH_STRUCT_ASSIGN(vs->layer,      nil);
   RARCH_STRUCT_ASSIGN(vs->anaglyph,   nil);
   RARCH_STRUCT_ASSIGN(vs->interlaced, nil);
   RARCH_STRUCT_ASSIGN(vs->canvas.tex, nil);
   RARCH_STRUCT_ASSIGN(vs->ui.tex,     nil);
}

/* @fn's pipeline into @format, blended by @src and @dst unless they are
 * One and Zero */
static id<MTLRenderPipelineState> metal_views_pipeline_format(id<MTLDevice> device,
      id<MTLLibrary> lib, NSString *fn, MTLBlendFactor src,
      MTLBlendFactor dst, MTLPixelFormat format)
{
   NSError *err = nil;
   MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R(
         [MTLRenderPipelineDescriptor new]);
   MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];
   psd.label                      = fn;
   psd.vertexFunction             = RARCH_AUTORELEASE_R([lib
         newFunctionWithName:@"views_vertex"]);
   psd.fragmentFunction           = RARCH_AUTORELEASE_R([lib
         newFunctionWithName:fn]);
   ca.pixelFormat                 = format;
   ca.blendingEnabled             = (   src != MTLBlendFactorOne
                                     || dst != MTLBlendFactorZero) ? YES : NO;
   ca.sourceRGBBlendFactor        = src;
   ca.destinationRGBBlendFactor   = dst;
   ca.sourceAlphaBlendFactor      = src;
   ca.destinationAlphaBlendFactor = dst;
   if (!psd.vertexFunction || !psd.fragmentFunction)
      return nil;
   return RARCH_AUTORELEASE_R([device
         newRenderPipelineStateWithDescriptor:psd error:&err]);
}

static id<MTLRenderPipelineState> metal_views_pipeline(id<MTLDevice> device,
      id<MTLLibrary> lib, NSString *fn, MTLBlendFactor src,
      MTLBlendFactor dst)
{
   return metal_views_pipeline_format(device, lib, fn, src, dst,
         MTLPixelFormatBGRA8Unorm);
}

/* The pipelines views draw with, made on first use: most sessions never
 * draw views. */
static void metal_views_init(metal_views_t *vs)
{
   id<MTLLibrary> lib = vs->context->library;

   vs->tried = true;
   if (lib)
   {
      RARCH_STRUCT_ASSIGN(vs->rect, metal_views_pipeline(vs->device, lib,
               @"views_rect", MTLBlendFactorOne, MTLBlendFactorZero));
      RARCH_STRUCT_ASSIGN(vs->media_rect16, metal_views_pipeline_format(vs->device, lib,
               @"views_media", MTLBlendFactorOne, MTLBlendFactorZero,
               MTLPixelFormatRGBA16Float));
      RARCH_STRUCT_ASSIGN(vs->anaglyph, metal_views_pipeline(vs->device, lib,
               @"views_anaglyph", MTLBlendFactorOne, MTLBlendFactorZero));
      RARCH_STRUCT_ASSIGN(vs->interlaced, metal_views_pipeline(vs->device,
               lib, @"views_interlaced", MTLBlendFactorOne,
               MTLBlendFactorZero));
      RARCH_STRUCT_ASSIGN(vs->layer, metal_views_pipeline(vs->device, lib,
               @"views_layer", MTLBlendFactorOne,
               MTLBlendFactorOneMinusSourceAlpha));
      /* A rect at the blend colour's alpha, and a blank inset's black:
       * a rect whose colour the blend takes none of */
      RARCH_STRUCT_ASSIGN(vs->rect_blend, metal_views_pipeline(vs->device,
               lib, @"views_rect", MTLBlendFactorBlendAlpha,
               MTLBlendFactorOneMinusBlendAlpha));
      RARCH_STRUCT_ASSIGN(vs->fill, metal_views_pipeline(vs->device, lib,
               @"views_rect", MTLBlendFactorZero,
               MTLBlendFactorOneMinusBlendAlpha));
   }
   if (     vs->rect && vs->rect_blend && vs->fill && vs->anaglyph
         && vs->interlaced && vs->layer)
      return;
   RARCH_WARN("[Metal] Views can't be drawn: their shaders failed.\n");
   metal_views_release(vs);
   vs->failed = true;
}

static bool metal_views_retire(metal_views_t *vs, metal_views_texture_t *t)
{
   (void)vs;
   RARCH_STRUCT_ASSIGN(t->tex, nil);
   return true;
}

/* A render target of BGRA8 sized @dims, which the preset's last pass
 * can draw into */
static bool metal_views_make(metal_views_t *vs, metal_views_texture_t *t,
      unsigned dims)
{
   MTLTextureDescriptor *td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
      width:VIDEO_SCALE_W(dims) height:VIDEO_SCALE_H(dims) mipmapped:NO];
   td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
   td.storageMode = MTLStorageModePrivate;
   RARCH_STRUCT_ASSIGN(t->tex, RARCH_AUTORELEASE_R([vs->device
            newTextureWithDescriptor:td]));
   if (t->tex)
      return true;
   RARCH_WARN("[Metal] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   return false;
}

/* A top-left rectangle as a viewport, and as a scissor rectangle */
static MTLViewport metal_views_vp(const video_views_rect_t *r)
{
   MTLViewport vp;
   vp.originX = (double)VIDEO_POS_X(r->pos);
   vp.originY = (double)VIDEO_POS_Y(r->pos);
   vp.width   = (double)VIDEO_SCALE_W(r->dims);
   vp.height  = (double)VIDEO_SCALE_H(r->dims);
   vp.znear   = 0.0;
   vp.zfar    = 1.0;
   return vp;
}

static MTLScissorRect metal_views_sc(const video_views_rect_t *r)
{
   MTLScissorRect sc;
   sc.x      = (NSUInteger)VIDEO_POS_X(r->pos);
   sc.y      = (NSUInteger)VIDEO_POS_Y(r->pos);
   sc.width  = VIDEO_SCALE_W(r->dims);
   sc.height = VIDEO_SCALE_H(r->dims);
   return sc;
}

/* The constants: @mvp, the part of the texture drawn and where its
 * filtering stops */
static void metal_views_ubo(id<MTLRenderCommandEncoder> rce,
      const matrix_float4x4 *mvp, simd_float4 rect, simd_float4 clamp)
{
   metal_views_ubo_t u;
   u.mvp   = *mvp;
   u.rect  = rect;
   u.clamp = clamp;
   [rce setVertexBytes:&u length:sizeof(u) atIndex:0];
   [rce setFragmentBytes:&u length:sizeof(u) atIndex:0];
}

/* View @view of the frame over @dst, cut to @cut, as the stock pipeline
 * draws the frame: the same texels, sampled nearest when @nearest,
 * stopping at the view's edge as at a texture's. Its state is bound
 * here: a preset view's last pass may have bound its own. */
static void metal_views_draw_direct(metal_views_t *vs,
      const struct metal_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   simd_float4 rect, clamp;
   const struct retro_video_view *v = &d->video_info->views.views[view];
   float tw = (float)VIDEO_SCALE_W(d->src_dims);
   float th = (float)VIDEO_SCALE_H(d->src_dims);

   rect  = simd_make_float4((float)v->x / tw, (float)v->y / th,
         (float)(v->x + v->width) / tw, (float)(v->y + v->height) / th);
   clamp = simd_make_float4(rect.x + 0.5f / tw, rect.y + 0.5f / th,
         rect.z - 0.5f / tw, rect.w - 0.5f / th);
   [d->rce setRenderPipelineState:vs->alpha ? vs->rect_blend : vs->rect];
   [d->rce setFragmentTexture:vs->frameView->engine.frame.texture[0].view atIndex:0];
   [d->rce setFragmentSamplerState:nearest ? vs->nearest : vs->linear
                           atIndex:0];
   metal_views_ubo(d->rce, &vs->context->uniforms.projectionMatrix,
         rect, clamp);
   [d->rce setViewport:metal_views_vp(dst)];
   [d->rce setScissorRect:metal_views_sc(cut)];
   [d->rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
              vertexCount:4];
}

/* A placement through its view's chain: its last pass drawn into the
 * placement, or the render target it drew into placed there */
static void metal_views_draw_pass(metal_views_t *vs,
      const struct metal_views_draw *d, metal_view_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   id<MTLTexture> final = metal_view_chain_final(c);

   if (final)
   {
      float tw = (float)final.width;
      float th = (float)final.height;
      [d->rce setRenderPipelineState:vs->alpha ? vs->rect_blend : vs->rect];
      [d->rce setFragmentTexture:final atIndex:0];
      [d->rce setFragmentSamplerState:metal_views_final_sampler(vs, d, c)
                              atIndex:0];
      metal_views_ubo(d->rce, &vs->context->uniforms.projectionMatrix,
            simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f),
            simd_make_float4(0.5f / tw, 0.5f / th,
               1.0f - 0.5f / tw, 1.0f - 0.5f / th));
   }
   else if (!metal_main_view_chain_bind_last(vs->frameView, c, dst->dims,
            d->rce))
      return;
   [d->rce setViewport:metal_views_vp(dst)];
   [d->rce setScissorRect:metal_views_sc(cut)];
   [d->rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
              vertexCount:4];
}

/* The rects that follow at @alpha, by the blend colour's; at 255 not
 * blended */
static void metal_views_alpha(metal_views_t *vs,
      const struct metal_views_draw *d, unsigned alpha)
{
   vs->alpha = (alpha < 255) ? alpha : 0;
   if (vs->alpha)
      [d->rce setBlendColorRed:0.0f green:0.0f blue:0.0f
                         alpha:(float)alpha / 255.0f];
   [d->rce setRenderPipelineState:vs->alpha ? vs->rect_blend : vs->rect];
}

/* @cut black at @alpha, for a blank inset: the fill pipeline darkens
 * what is under it by the blend colour's alpha. It reads the frame's
 * texture, whose colour the blend takes none of. */
static void metal_views_fill(metal_views_t *vs,
      const struct metal_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha)
{
   simd_float4 unit = simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f);
   [d->rce setRenderPipelineState:vs->fill];
   [d->rce setBlendColorRed:0.0f green:0.0f blue:0.0f
                      alpha:(float)alpha / 255.0f];
   [d->rce setFragmentTexture:vs->frameView->engine.frame.texture[0].view atIndex:0];
   [d->rce setFragmentSamplerState:d->sampler atIndex:0];
   metal_views_ubo(d->rce, &vs->context->uniforms.projectionMatrix,
         unit, unit);
   [d->rce setViewport:metal_views_vp(cut)];
   [d->rce setScissorRect:metal_views_sc(cut)];
   [d->rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
              vertexCount:4];
   [d->rce setRenderPipelineState:vs->alpha ? vs->rect_blend : vs->rect];
}

/* The media viewer's chain, which its next draw makes again */
static void metal_media_chain_free(metal_views_t *vs)
{
   metal_view_chain_free(vs->media_chain);
   vs->media_chain            = NULL;
   vs->media_shader_attempted = false;
}

/* @set's preset chains from index @first on freed */
static void metal_views_free_chains(metal_views_t *vs, unsigned first)
{
   unsigned i;
   if (!first)
      metal_media_chain_free(vs);
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (vs->chains.preset[i])
         metal_view_chain_free((metal_view_chain_t *)vs->chains.preset[i]);
      vs->chains.preset[i] = NULL;
   }
}

/* A preset chain for each of views [0, count) that has none, copied
 * from the main chain: nothing is compiled or read again. */
static void metal_views_build_chains(metal_views_t *vs)
{
   unsigned i;
   for (i = 0; i < vs->chains.count; i++)
      if (     !vs->chains.preset[i]
            && !(vs->chains.preset[i] = metal_main_view_chain_new(vs->frameView)))
         break;
   vs->chains.preset_failed = i < vs->chains.count;
}

static void metal_views_set_count(metal_views_t *vs, unsigned count)
{
   unsigned i;
   vs->chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = vs->chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      vs->chains.stock[i] = NULL;
   metal_views_free_chains(vs, vs->chains.count);
}

static bool metal_views_stock(const metal_views_t *vs,
      const video_frame_info_t *video_info)
{
   struct video_shader *shader = vs->frameView->shader;
   return !video_info->shader_active || !shader || !shader->passes;
}

/* Without a map, whether one would be drawn whole: views not allowed,
 * or the chains its views would take could not be made */
static bool metal_views_whole(const metal_views_t *vs,
      const video_frame_info_t *video_info)
{
   return !metal_views_allowed(vs)
      || vs->chains.stock_failed
      || (   !metal_views_stock(vs, video_info)
          && vs->chains.preset_failed && vs->chains.drew_preset);
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes; in *blend whether
 * they draw into the canvas, in *direct the views drawn straight from
 * the frame (the stock pipeline). @frame_dims is the frame's size. */
static bool metal_views_setup(metal_views_t *vs,
      const video_frame_info_t *video_info, const void *frame,
      unsigned frame_dims, bool *blend, unsigned *direct,
      metal_view_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   bool views;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool stock     = metal_views_stock(vs, video_info);

   if (video_info->views.num_views && !vs->tried)
      metal_views_init(vs);
   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. */
   *blend = offscreen && !vs->failed
      && metal_vv_target_ensure(vs, &vs->canvas_target, &vs->canvas,
            layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. */
   if (frame && !offscreen)
      metal_vv_target_drop(vs, &vs->canvas_target, &vs->canvas);
   views = video_info->views.num_views
      && metal_views_allowed(vs)
      && video_views_fit_frame(&video_info->views, frame_dims);
   if (views && !stock)
      metal_views_build_chains(vs);
   views = views
      && metal_vv_pick_chains(vs, &vs->chains, &video_info->views, layout,
            stock, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend  = views && *blend;
   *direct = views ? picks->stocked : 0;
   if (*direct && !vs->direct_seen)
   {
      vs->direct_seen = true;
      RARCH_LOG("[Metal] Views drawn straight from the frame.\n");
   }
   return views;
}

/* Draws the views of the frame into the drawable, or with @blend into
 * the canvas, whose halves one pass then blends into the drawable: the
 * views in @direct straight from the frame, the others each through its
 * chain, whose passes are drawn first, for a @fresh frame from a new
 * copy of its view. The canvas and the chains' passes go on the blit
 * command buffer, which runs before the frame's. */
static void metal_views_render(metal_views_t *vs,
      const video_frame_info_t *video_info, metal_view_chain_t **chains,
      const video_views_picks_t *picks, const video_views_rect_t *rects,
      bool blend, unsigned direct, bool fresh, bool smooth)
{
   unsigned i;
   unsigned dims;
   struct metal_views_draw d;
   id<MTLRenderCommandEncoder> rce;
   const video_views_layout_t *layout = &video_info->views_layout;
   metal_context_t *ctx                       = vs->context;
   id<MTLTexture> src                 = vs->frameView->engine.frame.texture[0].view;
   CGSize size                        = vs->frameView->size;

   if (!src)
      return;
   for (i = 0; i < video_info->views.num_views; i++)
      if (chains[i] && !(direct & (1u << i)))
         metal_main_view_chain_render_view(vs->frameView, chains[i],
               &video_info->views.views[i], rects[i].dims, fresh,
               (picks->nearest & (1u << i)) != 0);

   if (blend)
   {
      rce = metal_context_pass_into(ctx, vs->canvas.tex, MTLLoadActionClear,
            MTLClearColorMake(0, 0, 0, 0),
            metal_context_blit_command_buffer(ctx));
      rce.label = @"Views canvas";
      dims      = layout->canvas_dims;
   }
   else
   {
      /* The drawable's own size: a threaded frame can carry a layout
       * for a larger window, and a scissor rect must lie inside it. */
      id<MTLTexture> t = metal_context_next_drawable(ctx).texture;
      rce  = metal_context_rce(ctx);
      dims = t ? VIDEO_SCALE_PACK((unsigned)t.width, (unsigned)t.height)
         : video_info->dims;
   }
   if (!rce)
      return;

   d.video_info = video_info;
   d.rce        = rce;
   d.sampler    = smooth ? vs->linear : vs->nearest;
   d.src_dims   = VIDEO_SCALE_PACK((unsigned)size.width,
         (unsigned)size.height);
   metal_vv_draw_placements(vs, &d, layout, chains,
         blend || !layout->offscreen, dims, picks, direct);

   if (blend)
   {
      MTLViewport vp;
      [rce endEncoding];
      if (!(rce = metal_context_rce(ctx)))
         return;
      vp.originX = 0.0;
      vp.originY = 0.0;
      vp.width   = (double)VIDEO_SCALE_W(video_info->dims);
      vp.height  = (double)VIDEO_SCALE_H(video_info->dims);
      vp.znear   = 0.0;
      vp.zfar    = 1.0;
      [rce setRenderPipelineState:
         (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
         ? vs->interlaced : vs->anaglyph];
      [rce setFragmentTexture:vs->canvas.tex atIndex:0];
      [rce setFragmentSamplerState:vs->nearest atIndex:0];
      metal_views_ubo(rce, &ctx->uniforms_no_rotate.projectionMatrix,
            simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f),
            simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f));
      [rce setViewport:vp];
      [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
                vertexCount:4];
   }
   else
      metal_context_reset_scissor(ctx);
}

/* The sync indices an unthreaded hardware core gets: the texture drawn
 * last, which a repeated frame reads, and two more */
#define METAL_HW_SYNC_INDICES 3

@interface MetalDriver()
- (metal_views_t *)views;
- (const struct retro_hw_render_interface *)hwInterface;
/* The core's texture for its next frame, by the core itself or by the
 * threaded wrapper for the frame it is about to draw */
- (void)setCoreTexture:(id<MTLTexture>)texture;
- (void)installCoreTexture:(id<MTLTexture>)texture;
- (unsigned)coreSyncIndex;
- (void)startUpscaler;
- (void)stopUpscaler;
@end

/* METAL_HW_CORE_BEGIN */
/* What a hardware core is handed. A core that asked to keep its context
 * (cache_context) is not told when the driver restarts, and goes on with
 * the interface, the handle in it, the device and the queue: they are here
 * and not the driver's, with a reference to the last two. The handle points
 * at the driver in front, NULL between one and the next, when what the core
 * calls does nothing.
 *
 * There are two, as the driver can come back on another GPU. The core is
 * then handed the other one, which is how the frontend knows that it has to
 * be reset after all (video_driver_hw_render_interface_kept()); the objects
 * it destroys first are still on the device in the one it had. */
static struct retro_hw_render_interface_metal metal_hw_iface[2];
static unsigned metal_hw_iface_front;
static void *metal_hw_driver;

static void metal_hw_iface_release(struct retro_hw_render_interface_metal *iface)
{
   if (iface->command_queue)
      CFRelease(iface->command_queue);
   if (iface->device)
      CFRelease(iface->device);
   iface->command_queue = NULL;
   iface->device        = NULL;
}

/* The queue a core has kept, for a driver on the same device */
static void *metal_hw_kept_queue(void *device)
{
   const struct retro_hw_render_interface_metal *iface =
      &metal_hw_iface[metal_hw_iface_front];
   return (iface->device == device) ? iface->command_queue : NULL;
}

static MetalDriver *metal_hw_handle(void *handle)
{
   return (__bridge MetalDriver *)*(void **)handle;
}

/* All of these do nothing, and return 0, without a driver */
static void metal_hw_set_texture(void *handle, void *texture)
{
   [metal_hw_handle(handle) setCoreTexture:(__bridge id<MTLTexture>)texture];
}

static unsigned metal_hw_get_sync_index(void *handle)
{
   return [metal_hw_handle(handle) coreSyncIndex];
}

static unsigned metal_hw_get_sync_index_mask(void *handle)
{
   (void)handle;
   return (1u << METAL_HW_SYNC_INDICES) - 1;
}

/* A frame is committed when video_refresh returns */
static void metal_hw_wait_sync_index(void *handle) { (void)handle; }

static const struct retro_hw_render_interface *metal_hw_interface(
      void *device, void *queue)
{
   struct retro_hw_render_interface_metal *iface =
      &metal_hw_iface[metal_hw_iface_front];

   if (iface->device != device || iface->command_queue != queue)
   {
      /* Another device than the core kept: see metal_hw_iface */
      if (iface->device)
      {
         metal_hw_iface_front ^= 1;
         iface                 = &metal_hw_iface[metal_hw_iface_front];
         metal_hw_iface_release(iface);
      }
      iface->device        = (void *)CFRetain(device);
      iface->command_queue = (void *)CFRetain(queue);
   }
   iface->interface_type      = RETRO_HW_RENDER_INTERFACE_METAL;
   iface->interface_version   = RETRO_HW_RENDER_INTERFACE_METAL_VERSION;
   iface->handle              = &metal_hw_driver;
   iface->set_texture         = metal_hw_set_texture;
   iface->get_sync_index      = metal_hw_get_sync_index;
   iface->get_sync_index_mask = metal_hw_get_sync_index_mask;
   iface->wait_sync_index     = metal_hw_wait_sync_index;
   return (const struct retro_hw_render_interface *)iface;
}

/* A driver is up. True if a core has kept its context for it. */
static bool metal_hw_driver_up(void *driver)
{
   metal_hw_driver = driver;
   return metal_hw_iface[metal_hw_iface_front].device != NULL;
}

/* It is about to go, with the core keeping its context or not */
static void metal_hw_driver_down(bool keep)
{
   metal_hw_driver = NULL;
   if (!keep)
      metal_hw_iface_release(&metal_hw_iface[metal_hw_iface_front]);
   metal_hw_iface_release(&metal_hw_iface[metal_hw_iface_front ^ 1]);
}
/* METAL_HW_CORE_END */

/* METAL_FX_BEGIN */
#ifdef HAVE_TEMPORAL_UPSCALER
#pragma mark - the temporal upscaler

/* MetalFX's temporal scaler (macOS 13, iOS 16). Declared here rather than
 * taken from the SDK, and the framework opened at run time, so the driver
 * builds against any SDK and runs where there is none. */
@protocol MetalFXTemporalDescriptor <NSObject>
+ (BOOL)supportsDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMinScaleForDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMaxScaleForDevice:(id<MTLDevice>)device;
- (id)newTemporalScalerWithDevice:(id<MTLDevice>)device;
- (void)setColorTextureFormat:(MTLPixelFormat)format;
- (void)setDepthTextureFormat:(MTLPixelFormat)format;
- (void)setMotionTextureFormat:(MTLPixelFormat)format;
- (void)setOutputTextureFormat:(MTLPixelFormat)format;
- (void)setInputWidth:(NSUInteger)width;
- (void)setInputHeight:(NSUInteger)height;
- (void)setOutputWidth:(NSUInteger)width;
- (void)setOutputHeight:(NSUInteger)height;
- (void)setAutoExposureEnabled:(BOOL)enabled;
/* later than the rest: asked for before they are called */
- (void)setJitteredMotionVectorsEnabled:(BOOL)enabled;
- (void)setOutputResolutionMotionVectorsEnabled:(BOOL)enabled;
- (void)setReactiveMaskTextureEnabled:(BOOL)enabled;
- (void)setReactiveMaskTextureFormat:(MTLPixelFormat)format;
@end

@protocol MetalFXTemporalScaler <NSObject>
- (MTLTextureUsage)colorTextureUsage;
- (MTLTextureUsage)depthTextureUsage;
- (MTLTextureUsage)motionTextureUsage;
- (MTLTextureUsage)outputTextureUsage;
- (void)setColorTexture:(id<MTLTexture>)texture;
- (void)setDepthTexture:(id<MTLTexture>)texture;
- (void)setMotionTexture:(id<MTLTexture>)texture;
- (void)setExposureTexture:(id<MTLTexture>)texture;
- (void)setOutputTexture:(id<MTLTexture>)texture;
- (void)setInputContentWidth:(NSUInteger)width;
- (void)setInputContentHeight:(NSUInteger)height;
- (void)setJitterOffsetX:(float)x;
- (void)setJitterOffsetY:(float)y;
- (void)setMotionVectorScaleX:(float)x;
- (void)setMotionVectorScaleY:(float)y;
- (void)setReset:(BOOL)reset;
- (void)setDepthReversed:(BOOL)reversed;
- (void)encodeToCommandBuffer:(id<MTLCommandBuffer>)buffer;
/* later than the rest */
- (void)setPreExposure:(float)exposure;
- (MTLTextureUsage)reactiveTextureUsage;
- (void)setReactiveMaskTexture:(id<MTLTexture>)texture;
@end

/* What a scaler is made for: another one is made where any of it differs */
typedef struct
{
   MTLPixelFormat color;
   MTLPixelFormat depth;
   MTLPixelFormat motion;
   MTLPixelFormat mask;       /* MTLPixelFormatInvalid for none */
   unsigned       in_dims;    /* VIDEO_SCALE_PACK, as the next */
   unsigned       out_dims;
   unsigned       flags;      /* METAL_FX_* */
} metal_fx_key_t;

#define METAL_FX_AUTO_EXPOSURE (1u << 0)
#define METAL_FX_MV_JITTERED   (1u << 1)
#define METAL_FX_MV_OUTPUT_RES (1u << 2)

/* An input whose texture is not the size the scaler takes goes through a
 * texture that is */
enum metal_fx_input
{
   METAL_FX_COLOR = 0,
   METAL_FX_DEPTH,
   METAL_FX_MOTION,
   METAL_FX_MASK,
   METAL_FX_INPUTS
};

typedef struct
{
   __unsafe_unretained id<MTLDevice>  device;
   __unsafe_unretained id             scaler;
   __unsafe_unretained id<MTLTexture> output;
   __unsafe_unretained id<MTLTexture> fitted[METAL_FX_INPUTS];
   metal_fx_key_t key;
   /* The core's texture that output was made of, NULL for none: drawn
    * again without inputs, the output is what is shown. Compared only. */
   const void *source;
   unsigned    in_dims;
   float       min_scale;
   float       max_scale;
   bool        up;
   bool        failed;     /* there is none for key */
} metal_fx_t;

static Class metal_fx_descriptor(void)
{
   static Class cls;
   static bool  asked;
   if (!asked)
   {
      asked = true;
      dlopen("/System/Library/Frameworks/MetalFX.framework/MetalFX",
            RTLD_LAZY | RTLD_LOCAL);
      cls   = NSClassFromString(@"MTLFXTemporalScalerDescriptor");
   }
   return cls;
}

bool video_upscaler_metalfx_present(void)
{
   return metal_fx_descriptor() != Nil;
}

static bool metal_fx_init(metal_fx_t *fx, id<MTLDevice> device)
{
   Class<MetalFXTemporalDescriptor> cls =
      (Class<MetalFXTemporalDescriptor>)metal_fx_descriptor();
   memset(fx, 0, sizeof(*fx));
   if (!cls)
   {
      RARCH_WARN("[Metal] Temporal Upscaler: MetalFX is not on this system.\n");
      return false;
   }
   if (![cls supportsDevice:device])
   {
      RARCH_WARN("[Metal] Temporal Upscaler: MetalFX does not support this GPU.\n");
      return false;
   }
   /* What a system that cannot say has at least */
   fx->min_scale = 1.0f;
   fx->max_scale = 2.0f;
   if ([(id)cls respondsToSelector:@selector(supportedInputContentMinScaleForDevice:)])
      fx->min_scale = [cls supportedInputContentMinScaleForDevice:device];
   if ([(id)cls respondsToSelector:@selector(supportedInputContentMaxScaleForDevice:)])
      fx->max_scale = [cls supportedInputContentMaxScaleForDevice:device];
   if (fx->min_scale < 1.0f)
      fx->min_scale = 1.0f;
   if (fx->max_scale < fx->min_scale)
      fx->max_scale = fx->min_scale;
   RARCH_STRUCT_ASSIGN(fx->device, device);
   fx->up = true;
   RARCH_LOG("[Metal] Temporal Upscaler: MetalFX, up to %.1fx.\n", fx->max_scale);
   return true;
}

static void metal_fx_drop_scaler(metal_fx_t *fx)
{
   unsigned i;
   /* The command buffers they were used in hold them until they are done */
   RARCH_STRUCT_ASSIGN(fx->scaler, nil);
   RARCH_STRUCT_ASSIGN(fx->output, nil);
   for (i = 0; i < METAL_FX_INPUTS; i++)
      RARCH_STRUCT_ASSIGN(fx->fitted[i], nil);
   fx->source = NULL;
}

static void metal_fx_free(metal_fx_t *fx)
{
   metal_fx_drop_scaler(fx);
   RARCH_STRUCT_ASSIGN(fx->device, nil);
   fx->up = false;
}

/* The render size of @mode for @out_dims, and the range around it. The
 * core's thread: reads only what init set. */
static bool metal_fx_optimal(const metal_fx_t *fx, unsigned mode, unsigned out_dims,
      unsigned *render_dims, unsigned *min_dims, unsigned *max_dims)
{
   float w     = (float)VIDEO_SCALE_W(out_dims);
   float h     = (float)VIDEO_SCALE_H(out_dims);
   float scale = 1.5f;
   if (!fx->up || w < 1.0f || h < 1.0f)
      return false;
   switch (VIDEO_UPSCALER_MODE_QUALITY(mode))
   {
      case VIDEO_TEMPORAL_UPSCALER_QUALITY_NATIVE:
         scale = 1.0f;
         break;
      case VIDEO_TEMPORAL_UPSCALER_QUALITY_BALANCED:
         scale = 1.7f;
         break;
      case VIDEO_TEMPORAL_UPSCALER_QUALITY_PERFORMANCE:
         scale = 2.0f;
         break;
      case VIDEO_TEMPORAL_UPSCALER_QUALITY_ULTRA_PERFORMANCE:
         scale = 3.0f;
         break;
      default:
         break;
   }
   if (scale < fx->min_scale)
      scale = fx->min_scale;
   if (scale > fx->max_scale)
      scale = fx->max_scale;
   *render_dims = VIDEO_SCALE_PACK((unsigned)ceilf(w / scale), (unsigned)ceilf(h / scale));
   *min_dims    = VIDEO_SCALE_PACK((unsigned)ceilf(w / fx->max_scale),
         (unsigned)ceilf(h / fx->max_scale));
   *max_dims    = VIDEO_SCALE_PACK((unsigned)(w / fx->min_scale),
         (unsigned)(h / fx->min_scale));
   return true;
}

static bool metal_fx_takes(const metal_fx_t *fx, unsigned in, unsigned out)
{
   return in && (float)in * fx->min_scale <= (float)out
      && (float)in * fx->max_scale >= (float)out;
}

/* A scaler for @key and the texture it writes. A size or format it has
 * none for is asked for once. */
static bool metal_fx_ensure(metal_fx_t *fx, const metal_fx_key_t *key)
{
   id<MetalFXTemporalDescriptor> desc;
   id<MetalFXTemporalScaler> scaler;
   MTLTextureDescriptor *td;

   if (!memcmp(&fx->key, key, sizeof(*key)) && (fx->scaler || fx->failed))
      return !fx->failed;
   metal_fx_drop_scaler(fx);
   fx->key    = *key;
   fx->failed = true;

   desc = RARCH_AUTORELEASE_R([metal_fx_descriptor() new]);
   if (key->flags & METAL_FX_MV_JITTERED)
   {
      if (![desc respondsToSelector:@selector(setJitteredMotionVectorsEnabled:)])
         return false;
      [desc setJitteredMotionVectorsEnabled:YES];
   }
   if (key->flags & METAL_FX_MV_OUTPUT_RES)
   {
      if (![desc respondsToSelector:@selector(setOutputResolutionMotionVectorsEnabled:)])
         return false;
      [desc setOutputResolutionMotionVectorsEnabled:YES];
   }
   if (key->mask != MTLPixelFormatInvalid)
   {
      [desc setReactiveMaskTextureEnabled:YES];
      [desc setReactiveMaskTextureFormat:key->mask];
   }
   [desc setColorTextureFormat:key->color];
   [desc setDepthTextureFormat:key->depth];
   [desc setMotionTextureFormat:key->motion];
   [desc setOutputTextureFormat:key->color];
   [desc setInputWidth:VIDEO_SCALE_W(key->in_dims)];
   [desc setInputHeight:VIDEO_SCALE_H(key->in_dims)];
   [desc setOutputWidth:VIDEO_SCALE_W(key->out_dims)];
   [desc setOutputHeight:VIDEO_SCALE_H(key->out_dims)];
   [desc setAutoExposureEnabled:(key->flags & METAL_FX_AUTO_EXPOSURE) ? YES : NO];

   scaler = RARCH_AUTORELEASE_R([desc newTemporalScalerWithDevice:fx->device]);
   if (scaler)
   {
      td             = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:key->color
               width:VIDEO_SCALE_W(key->out_dims)
               height:VIDEO_SCALE_H(key->out_dims)
               mipmapped:NO];
      td.storageMode = MTLStorageModePrivate;
      td.usage       = [scaler outputTextureUsage] | MTLTextureUsageShaderRead;
      RARCH_STRUCT_ASSIGN(fx->output,
            RARCH_AUTORELEASE_R([fx->device newTextureWithDescriptor:td]));
   }
   if (!scaler || !fx->output)
   {
      RARCH_WARN("[Metal] Temporal Upscaler: no scaler from %ux%u to %ux%u"
            " (formats %u, %u, %u).\n",
            VIDEO_SCALE_W(key->in_dims), VIDEO_SCALE_H(key->in_dims),
            VIDEO_SCALE_W(key->out_dims), VIDEO_SCALE_H(key->out_dims),
            (unsigned)key->color, (unsigned)key->depth, (unsigned)key->motion);
      return false;
   }
   RARCH_STRUCT_ASSIGN(fx->scaler, scaler);
   fx->failed = false;
   RARCH_LOG("[Metal] Temporal Upscaler: %ux%u to %ux%u.\n",
         VIDEO_SCALE_W(key->in_dims), VIDEO_SCALE_H(key->in_dims),
         VIDEO_SCALE_W(key->out_dims), VIDEO_SCALE_H(key->out_dims));
   return true;
}

/* @texture where it is, if it is @dims and has what the scaler wants of
 * it, else its top left corner copied to one that is and does */
static id<MTLTexture> metal_fx_fit(metal_fx_t *fx, id<MTLCommandBuffer> cb,
      enum metal_fx_input input, id<MTLTexture> texture, unsigned dims,
      MTLTextureUsage usage)
{
   id<MTLBlitCommandEncoder> bce;
   id<MTLTexture> fitted = fx->fitted[input];
   if (     texture.width  == VIDEO_SCALE_W(dims)
         && texture.height == VIDEO_SCALE_H(dims)
         && (texture.usage & usage) == usage)
      return texture;
   if (!fitted)
   {
      MTLTextureDescriptor *td = [MTLTextureDescriptor
         texture2DDescriptorWithPixelFormat:texture.pixelFormat
               width:VIDEO_SCALE_W(dims)
               height:VIDEO_SCALE_H(dims)
               mipmapped:NO];
      td.storageMode = MTLStorageModePrivate;
      td.usage       = usage | MTLTextureUsageShaderRead;
      RARCH_STRUCT_ASSIGN(fx->fitted[input],
            RARCH_AUTORELEASE_R([fx->device newTextureWithDescriptor:td]));
      fitted = fx->fitted[input];
      if (!fitted)
         return nil;
   }
   bce = [cb blitCommandEncoder];
   [bce copyFromTexture:texture
            sourceSlice:0
            sourceLevel:0
           sourceOrigin:MTLOriginMake(0, 0, 0)
             sourceSize:MTLSizeMake(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), 1)
              toTexture:fitted
       destinationSlice:0
       destinationLevel:0
      destinationOrigin:MTLOriginMake(0, 0, 0)];
   [bce endEncoding];
   return fitted;
}

static bool metal_fx_holds(id<MTLTexture> texture, unsigned dims)
{
   return texture && texture.textureType == MTLTextureType2D
      && texture.width  >= VIDEO_SCALE_W(dims)
      && texture.height >= VIDEO_SCALE_H(dims);
}

#define METAL_FX_TEXTURE(img) ((__bridge id<MTLTexture>)(void *)(uintptr_t)(img).image)

/* Puts the upscale of the @in_dims of @color with @inputs on @cb, into
 * fx->output of @out_dims. False, with nothing on it, where the frame
 * cannot be taken. */
static bool metal_fx_upscale(metal_fx_t *fx, id<MTLCommandBuffer> cb,
      id<MTLTexture> color, unsigned in_dims,
      const struct retro_hw_upscaler_inputs *inputs, unsigned out_dims)
{
   metal_fx_key_t key;
   id<MetalFXTemporalScaler> scaler;
   id<MTLTexture> in[METAL_FX_INPUTS];
   bool fresh;
   id<MTLTexture> depth    = METAL_FX_TEXTURE(inputs->depth);
   id<MTLTexture> motion   = METAL_FX_TEXTURE(inputs->motion_vectors);
   id<MTLTexture> exposure = METAL_FX_TEXTURE(inputs->exposure);
   id<MTLTexture> mask     = METAL_FX_TEXTURE(inputs->transparency_mask);
   unsigned mv_dims        = (inputs->flags & RETRO_HW_UPSCALER_MV_OUTPUT_RES)
      ? out_dims : in_dims;

   if (     !fx->up
         || !metal_fx_takes(fx, VIDEO_SCALE_W(in_dims), VIDEO_SCALE_W(out_dims))
         || !metal_fx_takes(fx, VIDEO_SCALE_H(in_dims), VIDEO_SCALE_H(out_dims))
         || !metal_fx_holds(color, in_dims)
         || !metal_fx_holds(depth, in_dims)
         || !metal_fx_holds(motion, mv_dims))
      return false;
   if (     mask
         && (  !metal_fx_holds(mask, in_dims)
            || ![(id)metal_fx_descriptor() instancesRespondToSelector:
                  @selector(setReactiveMaskTextureEnabled:)]))
      mask = nil;

   memset(&key, 0, sizeof(key));
   key.color    = color.pixelFormat;
   key.depth    = depth.pixelFormat;
   key.motion   = motion.pixelFormat;
   key.mask     = mask ? mask.pixelFormat : MTLPixelFormatInvalid;
   key.in_dims  = in_dims;
   key.out_dims = out_dims;
   /* A picture that is shown as it is has an exposure of 1 */
   if ((inputs->flags & RETRO_HW_UPSCALER_HDR) && !exposure)
      key.flags |= METAL_FX_AUTO_EXPOSURE;
   if (inputs->flags & RETRO_HW_UPSCALER_MV_JITTERED)
      key.flags |= METAL_FX_MV_JITTERED;
   if (inputs->flags & RETRO_HW_UPSCALER_MV_OUTPUT_RES)
      key.flags |= METAL_FX_MV_OUTPUT_RES;

   /* Nothing shown before goes into this one either where the frame
    * before it was not upscaled */
   fresh  = !fx->source;
   if (!metal_fx_ensure(fx, &key))
      return false;
   scaler = fx->scaler;

   in[METAL_FX_COLOR]  = metal_fx_fit(fx, cb, METAL_FX_COLOR, color, in_dims,
         [scaler colorTextureUsage]);
   in[METAL_FX_DEPTH]  = metal_fx_fit(fx, cb, METAL_FX_DEPTH, depth, in_dims,
         [scaler depthTextureUsage]);
   in[METAL_FX_MOTION] = metal_fx_fit(fx, cb, METAL_FX_MOTION, motion, mv_dims,
         [scaler motionTextureUsage]);
   in[METAL_FX_MASK]   = !mask ? nil : metal_fx_fit(fx, cb, METAL_FX_MASK, mask, in_dims,
         [scaler respondsToSelector:@selector(reactiveTextureUsage)]
         ? [scaler reactiveTextureUsage] : MTLTextureUsageShaderRead);
   if (     !in[METAL_FX_COLOR] || !in[METAL_FX_DEPTH] || !in[METAL_FX_MOTION]
         || (mask && !in[METAL_FX_MASK]))
      return false;

   [scaler setColorTexture:in[METAL_FX_COLOR]];
   [scaler setDepthTexture:in[METAL_FX_DEPTH]];
   [scaler setMotionTexture:in[METAL_FX_MOTION]];
   if (mask)
      [scaler setReactiveMaskTexture:in[METAL_FX_MASK]];
   [scaler setExposureTexture:exposure];
   [scaler setOutputTexture:fx->output];
   [scaler setInputContentWidth:VIDEO_SCALE_W(in_dims)];
   [scaler setInputContentHeight:VIDEO_SCALE_H(in_dims)];
   /* MetalFX has the pixel's centre less where it was sampled, which is
    * how far the projection was moved, and motion from where a surface is
    * to where it was: both as they come */
   [scaler setJitterOffsetX:inputs->jitter_x];
   [scaler setJitterOffsetY:inputs->jitter_y];
   [scaler setMotionVectorScaleX:inputs->mv_scale_x == 0.0f ? 1.0f : inputs->mv_scale_x];
   [scaler setMotionVectorScaleY:inputs->mv_scale_y == 0.0f ? 1.0f : inputs->mv_scale_y];
   if ([scaler respondsToSelector:@selector(setPreExposure:)])
      [scaler setPreExposure:inputs->pre_exposure == 0.0f ? 1.0f : inputs->pre_exposure];
   [scaler setReset:(fresh || (inputs->flags & RETRO_HW_UPSCALER_RESET)) ? YES : NO];
   [scaler setDepthReversed:(inputs->flags & RETRO_HW_UPSCALER_DEPTH_INVERTED) ? YES : NO];
   [scaler encodeToCommandBuffer:cb];
   /* The command buffer holds them; the scaler would for a frame more */
   [scaler setColorTexture:nil];
   [scaler setDepthTexture:nil];
   [scaler setMotionTexture:nil];
   [scaler setExposureTexture:nil];
   if (mask)
      [scaler setReactiveMaskTexture:nil];
   return true;
}

/* The texture to show for the core's @color of *@dims: the upscaler's
 * output with its size in *@dims, or @color. A frame drawn again comes
 * without inputs and shows the output there is. */
static id<MTLTexture> metal_fx_frame(metal_fx_t *fx, metal_context_t *context,
      id<MTLTexture> color, unsigned *dims, unsigned out_dims)
{
   const struct retro_hw_upscaler_inputs *inputs = video_upscaler_take_inputs();
   const void *source = (__bridge const void *)color;
   video_upscaler_set_output(out_dims);
   if (!fx->up)
      return color;
   if (inputs)
   {
      if (!metal_fx_upscale(fx, metal_context_blit_command_buffer(context),
               color, *dims, inputs, out_dims))
         source = NULL;
      fx->source  = source;
   }
   else if (fx->source != source)
      fx->source = NULL;
   video_upscaler_note_output(fx->source != NULL);
   if (!fx->source || video_upscaler_show_original())
   {
      fx->in_dims = 0;
      return color;
   }
   fx->in_dims = *dims;
   *dims = fx->key.out_dims;
   return fx->output;
}

static bool metal_fx_optimal_cb(void *data, unsigned mode, unsigned out_dims,
      unsigned *render_dims, unsigned *min_dims, unsigned *max_dims)
{
   return metal_fx_optimal((const metal_fx_t *)data, mode, out_dims,
         render_dims, min_dims, max_dims);
}

/* The one driver that is up has it */
static video_upscaler_backend_t metal_fx_backend = { NULL, metal_fx_optimal_cb };
#endif
/* METAL_FX_END */

@implementation MetalDriver
{
   metal_main_view_t *_frameView;
   metal_views_t _views;

   video_info_t _video;

   id<MTLDevice> _device;
   id<MTLLibrary> _library;
   metal_context_t *_context;

   /* The texture of a hardware core's last frame, and the sync index it
    * renders with, which moves on once a texture it set has been drawn */
   id<MTLTexture> _hwTexture;
   unsigned _hwIndex;
   bool _hwFresh;
#ifdef HAVE_TEMPORAL_UPSCALER
   metal_fx_t _fx;
#endif

   CAMetalLayer *_layer;

   /* Render target layer state */
   id<MTLRenderPipelineState> _t_pipelineState;
   id<MTLRenderPipelineState> _t_pipelineStateNoAlpha;
   /* The HDR UI overlay's */
   id<MTLRenderPipelineState> _t_pipelineStateF16;
   id<MTLRenderPipelineState> _t_pipelineStateNoAlphaF16;

   id<MTLSamplerState> _samplerStateLinear;
   id<MTLSamplerState> _samplerStateNearest;

   /* other state */
   Uniforms _viewportMVP;

   /* HDR output mode locked in at initWithVideo time.  Runtime toggling
    * would require rebuilding every pipeline whose colour attachment was
    * baked against _layer.pixelFormat (stock blit, menu, font, slang
    * shader passes) — out of scope for this implementation.  Matching
    * Vulkan's behaviour: HDR is effectively an init-time choice that
    * takes effect on the next driver reinit. */
   unsigned _initial_hdr_mode;

   /* Tracks whether _frameView has received any real frame since this
    * driver instance came up.  When the HDR mode is toggled mid-session
    * the frontend fires CMD_EVENT_REINIT, destroying and recreating the
    * driver.  If the user was in the menu with a core paused in the
    * background, the new driver's frame texture is empty and subsequent
    * menu-loop frames arrive with frame==NULL, leaving metal_context_hdr_composite
    * nothing to sample — the paused core background disappears until
    * the user F1-cycles.  On the first frame==NULL after reinit we fall
    * back to the frontend's frame_cache_data to repopulate the texture
    * ourselves. */
   bool _frameEverUploaded;

   /* List of selectable Metal devices reported to the frontend so the
    * "GPU Index" menu entry can enumerate them.  Owned by this driver
    * instance: created in init, published via
    * video_driver_set_gpu_api_devices(), freed in dealloc (where we
    * also clear the frontend pointer).  On iOS/tvOS this is always a
    * 1-element list containing the system default device, since
    * MTLCopyAllDevices() is macOS-only. */
   struct gfx_gpu_names *_gpu_list;
}

- (instancetype)initWithVideo:(const video_info_t *)video
{
   if (self = [super init])
   {
      /* Build the list of selectable Metal devices and pick one per the
       * user-configured metal_gpu_index.
       *
       * iOS/tvOS: MTLCopyAllDevices() is macOS-only (explicitly marked
       * API_UNAVAILABLE(ios) in <Metal/MTLDevice.h>), and these platforms
       * only ever expose a single integrated GPU.  We publish a
       * one-element list containing the system default device so the
       * frontend's GPU-index menu entry shows something sensible, and
       * the setting is effectively a no-op.
       *
       * macOS: enumerate every adapter via MTLCopyAllDevices(), honour
       * settings->ints.metal_gpu_index if it's in range, and fall back
       * to MTLCreateSystemDefaultDevice() otherwise (matches the
       * behaviour of every other RetroArch driver that exposes this
       * setting — see d3d10.c:2725 for the reference pattern).
       *
       * The list is stored as a plain C struct gfx_gpu_names, so it's
       * safe to cross the ARC/MRC TU boundary; ownership is tracked
       * explicitly and cleared in dealloc. */
      {

         _gpu_list                        = gfx_gpu_names_new();

#if defined(HAVE_COCOATOUCH)
         _device                          = MTLCreateSystemDefaultDevice();

         if (_gpu_list && _device)
         {
            const char *name              = [[_device name] UTF8String];
            gfx_gpu_names_append(&_gpu_list, name ? name : "Default");
         }
#else
         {
            settings_t               *settings_ptr = config_get_ptr();
            int                       gpu_index    = settings_ptr
               ? settings_ptr->ints.metal_gpu_index : 0;
            NSArray<id<MTLDevice>> *devices        = RARCH_AUTORELEASE_R(MTLCopyAllDevices());
            NSUInteger                count        = devices ? [devices count] : 0;
            NSUInteger                i;

            if (_gpu_list)
            {
               for (i = 0; i < count; i++)
               {
                  id<MTLDevice> d            = [devices objectAtIndex:i];
                  const char   *name         = [[d name] UTF8String];
                  RARCH_LOG("[Metal] Found GPU #%u: \"%s\".\n",
                        (unsigned)i, name ? name : "Unknown");
                  gfx_gpu_names_append(&_gpu_list,
                        name ? name : "Unknown");
               }
            }

            /* The device the index was chosen as, wherever the list
             * now puts it */
            gpu_index = video_driver_gpu_index_resolve(GFX_CTX_METAL_API,
                  gpu_index, _gpu_list);

            if (count > 0 && gpu_index >= 0 && gpu_index < (int)count)
            {
               const char *picked_name;
               _device     = RARCH_RETAIN([devices objectAtIndex:gpu_index]);
               picked_name = [[_device name] UTF8String];
               RARCH_LOG("[Metal] Using GPU #%d: \"%s\".\n",
                     gpu_index, picked_name ? picked_name : "Unknown");
            }
            else
            {
               if (gpu_index != 0)
                  RARCH_WARN("[Metal] metal_gpu_index %d out of range (%u device(s) found), "
                        "falling back to system default device.\n",
                        gpu_index, (unsigned)count);
               _device = MTLCreateSystemDefaultDevice();
            }
         }
#endif

         video_driver_set_gpu_api_devices(GFX_CTX_METAL_API, _gpu_list);
      }

      MetalView *view               = (MetalView *)apple_platform.renderView;
      view.device                   = _device;
      _layer                        = RARCH_RETAIN((CAMetalLayer *)view.layer);

      /* Configure the layer for HDR (or SDR) BEFORE building any pipelines.
       * Pipelines compiled inside _initMetal / metal_context_new: bake
       * the layer's pixelFormat into their state, so flipping the format
       * after the fact would leave them invalid.  All downstream pipeline
       * creation sees whatever metal_apply_hdr_layer_config picked.
       *
       * We read the main window's HDR mode at init time and treat it as
       * fixed for the lifetime of this driver instance — see comment on
       * metal_apply_hdr_layer_config. */
#if METAL_HDR_AVAILABLE
      {
         unsigned initial_hdr_mode = video_driver_hdr_main()->mode;
         /* Clamp the request to the display before it configures the
          * layer, which would otherwise be an EDR layer the display
          * clamps, and latch the display SDR for the core-facing HDR
          * gates, as dxgi_check_display_hdr_support does. */
         if (     initial_hdr_mode != METAL_HDR_MODE_OFF
               && !metal_display_supports_edr())
         {
            RARCH_WARN("[Metal] HDR requested but the display reports no EDR headroom; forcing HDR off.\n");
            initial_hdr_mode = METAL_HDR_MODE_OFF;
            video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
         }
         metal_apply_hdr_layer_config(_layer, initial_hdr_mode);
         _initial_hdr_mode           = initial_hdr_mode;
      }
#else
      _initial_hdr_mode              = METAL_HDR_MODE_OFF;
#endif

      if (![self _initMetal])
         RARCH_RETURN_INIT_FAILURE();

      _video                        = *video;
      _viewport                     = (video_viewport_t *)calloc(1, sizeof(video_viewport_t));
      /* The context's viewport is copied from it, unchecked */
      if (!_viewport)
         RARCH_RETURN_INIT_FAILURE();
      _viewportMVP.projectionMatrix = metal_unit_projection();

      _keepAspect                   = _video.force_aspect;
      /* Resize callbacks require the context and viewport to be ready. */
      view.delegate                 = self;

#if METAL_HDR_AVAILABLE
      unsigned mode_dims =
#endif
      [self applyVideoMode:_video.dims
                fullscreen:_video.fullscreen];

      /* graphics display driver */
      metal_display_init(&_display, _context);
      /* menu view */
      _menu.context  = _context;

      /* Framebuffer view */
      {
         metal_view_desc_t vd;
         vd.format           = (_video.source_10bit && metal_has_bgr10a2())
               ? RPixelFormatBGR10A2Unorm
               : (_video.rgb32 ? RPixelFormatBGRX8Unorm : RPixelFormatB5G6R5Unorm);
         vd.size             = CGSizeMake(VIDEO_SCALE_W(video->dims), VIDEO_SCALE_H(video->dims));
         vd.filter           = _video.smooth ? RTextureFilterLinear : RTextureFilterNearest;
         _frameView          = metal_main_view_new(&vd, _context);
         if (!_frameView)
            RARCH_RETURN_INIT_FAILURE();
         _frameView->viewport = _viewport;
         metal_main_view_set_filtering(_frameView, 0, video->smooth);
         metal_main_view_set_hdr_enabled(_frameView, (_initial_hdr_mode != METAL_HDR_MODE_OFF));
      }

      /* Overlay view */
      _overlay.context = _context;

      _views.device    = _device;
      _views.context   = _context;
      _views.frameView = _frameView;
      _views.nearest   = _samplerStateNearest;
      _views.linear    = _samplerStateLinear;


      /* Tell the context to allocate HDR offscreen + readback textures and
       * compile its composite/tonemap pipelines.  By this point the CAMetalLayer's
       * pixelFormat has already been set (above), _initMetal's downstream
       * pipelines are compiled against that format, and the framebuffer
       * view / overlays are live.  Deferring until after font_driver init
       * keeps all HDR-specific resource creation in one easy-to-find block. */
#if METAL_HDR_AVAILABLE
      /* Announce HDR capability to the wider driver layer.  RetroArch
       * uses these flags to gate the HDR menu options and to clamp the
       * user's selected mode to what the driver can actually do. */
      {
         uint32_t hdr_flags  = 0;
         bool edr_supported  = metal_display_supports_edr();
         video_driver_set_hdr_display(edr_supported
               ? VIDEO_HDR_DISPLAY_HDR : VIDEO_HDR_DISPLAY_SDR);
         if (edr_supported)
         {
            /* Both modes map to the same Metal surface path (swap the
             * CAMetalLayer pixel format + colour space), so whenever
             * EDR is available we advertise both. */
            hdr_flags |= VIDEO_FLAG_HDR10_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT;
            hdr_flags |= VIDEO_FLAG_HDR_SUPPORT;
         }
         video_driver_modify_disp_flags(hdr_flags,
                 VIDEO_FLAG_HDR_SUPPORT
               | VIDEO_FLAG_HDR10_SUPPORT
               | VIDEO_FLAG_SCRGB_SUPPORT);
         RARCH_LOG("[Metal] HDR capability: display EDR %s, advertising HDR support %s.\n",
               edr_supported ? "detected" : "not detected",
               edr_supported ? "YES (HDR10 + scRGB)" : "NO");
         /* An HDR ask publishes from metal_context_set_hdr_output_mode below */
         if (_initial_hdr_mode == METAL_HDR_MODE_OFF)
            metal_hdr_outcome_publish(0, video_driver_hdr_main_mode(),
                  video_hdr_outcome_why(edr_supported,
                     video_driver_hdr_display()));
      }
#else
      RARCH_LOG("[Metal] HDR support: compiled out (SDK too old for EDR APIs).\n");
#endif

#if METAL_HDR_AVAILABLE

      if (_initial_hdr_mode != METAL_HDR_MODE_OFF)
      {
         /* Viewport isn't finalised yet (no frame has run).  Start with
          * drawable size as a sensible initial value; the first renderFrame
          * will re-size if the viewport changes. */
         CGSize size = view.drawableSize;
         if (size.width == 0 || size.height == 0)
            size = CGSizeMake(VIDEO_SCALE_W(mode_dims),
                  VIDEO_SCALE_H(mode_dims));
         metal_context_set_hdr_output_mode(_context, _initial_hdr_mode,
               (unsigned)size.width, (unsigned)size.height);
         /* Push initial paper-white, expand-gamut, scanlines, subpixel
          * layout from settings so the first composite frame uses the
          * user-configured values instead of the context's defaults. */
         settings_t *settings = config_get_ptr();
         if (settings)
         {
            metal_context_set_hdr_paper_white_nits(_context,
                  video_driver_hdr_main()->paper_white_nits);
            metal_context_set_hdr_menu_nits(_context,
                  video_driver_hdr_main()->menu_nits);
            metal_context_set_hdr_expand_gamut(_context,
                  settings->uints.video_hdr_expand_gamut);
            metal_context_set_hdr_scanlines(_context,
                  settings->bools.video_hdr_scanlines);
            metal_context_set_hdr_subpixel_layout(_context,
                  settings->uints.video_hdr_subpixel_layout);
         }
      }
#endif
      /* After HDR is set up: views are not drawn with it. */
      retro_atomic_store_release_int(&_views.allowed,
            metal_views_allowed(&_views) ? 1 : 0);
   }
   return self;
}

/* For a core that renders here and asked for it */
- (void)startUpscaler
{
#ifdef HAVE_TEMPORAL_UPSCALER
   if (     config_get_ptr()->uints.video_temporal_upscaler
            != VIDEO_TEMPORAL_UPSCALER_METALFX
         || !video_upscaler_wanted()
         || video_driver_get_hw_context()->context_type != RETRO_HW_CONTEXT_METAL
         || !metal_fx_init(&_fx, _device))
      return;
   metal_fx_backend.data = &_fx;
   video_upscaler_attach(&metal_fx_backend);
   video_upscaler_set_output(_viewport->dims);
#endif
}

- (void)stopUpscaler
{
#ifdef HAVE_TEMPORAL_UPSCALER
   if (!_fx.up)
      return;
   video_upscaler_detach();
   metal_fx_backend.data = NULL;
   metal_fx_free(&_fx);
#endif
}

- (void)dealloc
{
   [self stopUpscaler];
   metal_views_free_chains(&_views, 0);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   metal_vv_own_clear(&_views, &_views.own, &_views.chains);
#endif
   metal_views_release(&_views);
   metal_menu_free(&_menu);
   metal_display_free(&_display);
#ifdef HAVE_OVERLAY
   metal_overlay_free(&_overlay);
#endif

   if (_viewport)
   {
      free(_viewport);
      _viewport = nil;
   }

   /* Tear down the GPU list we published to the frontend.  We clear
    * the slot first so any later code paths (e.g. the menu cbs) that
    * look up the list for GFX_CTX_METAL_API see NULL instead of a
    * pointer to freed memory before the next driver instance comes
    * up and repopulates it. */
   if (_gpu_list)
   {
      video_driver_set_gpu_api_devices(GFX_CTX_METAL_API, NULL);
      free(_gpu_list);
      _gpu_list = NULL;
   }

#if METAL_HDR_AVAILABLE
   /* Withdraw the HDR-capability flags so a subsequent driver init (e.g.
    * after the user switches to Vulkan and back) doesn't see stale bits. */
   video_driver_modify_disp_flags(0,
           VIDEO_FLAG_HDR_SUPPORT
         | VIDEO_FLAG_HDR10_SUPPORT
         | VIDEO_FLAG_SCRGB_SUPPORT);
#endif

   /* It draws with the context to the last */
   metal_main_view_free(_frameView);
   _frameView = NULL;
   metal_context_free(_context);
   _context = NULL;

#if !__has_feature(objc_arc)
   [(id)_t_pipelineState release];
   [(id)_t_pipelineStateNoAlpha release];
   [(id)_t_pipelineStateF16 release];
   [(id)_t_pipelineStateNoAlphaF16 release];
   [(id)_samplerStateLinear release];
   [(id)_samplerStateNearest release];
   [(id)_layer release];
   [(id)_hwTexture release];
   [(id)_library release];
   [(id)_device release];
   RARCH_SUPER_DEALLOC();
#endif
}

- (bool)_initMetal
{
   _library = [_device newDefaultLibrary];
   if (!_library)
   {
      /* newDefaultLibrary only resolves the metallib from inside a .app
       * bundle's resources.  For a bare executable (CLI builds, non-.app
       * installs, a dev build run in place) it returns nil, so fall back
       * to loading default.metallib explicitly from the executable's own
       * directory (where `make install` places it). */
      NSString *exe = [[NSBundle mainBundle] executablePath];
      if (exe)
      {
         NSString *path = [[exe stringByDeletingLastPathComponent]
               stringByAppendingPathComponent:@"default.metallib"];
         NSError  *lerr = nil;
         _library       = [_device newLibraryWithURL:[NSURL fileURLWithPath:path]
                                               error:&lerr];
         if (_library)
            RARCH_LOG("[Metal] Loaded shader library from \"%s\".\n",
                  path.UTF8String);
         else
            RARCH_ERR("[Metal] Could not load \"%s\": %s.\n", path.UTF8String,
                  lerr ? lerr.localizedDescription.UTF8String : "unknown error");
      }
   }
   if (!(_context = metal_context_new(_device,
         (__bridge id<MTLCommandQueue>)
         metal_hw_kept_queue((__bridge void *)_device), _layer, _library)))
      return NO;

   {
      NSError *err = nil;
      MTLRenderPipelineDescriptor *psd;
      MTLRenderPipelineColorAttachmentDescriptor *ca;
      MTLVertexDescriptor *vd        = RARCH_AUTORELEASE_R([MTLVertexDescriptor new]);
      vd.attributes[0].offset        = 0;
      vd.attributes[0].format        = MTLVertexFormatFloat3;
      vd.attributes[1].offset        = offsetof(Vertex, texCoord);
      vd.attributes[1].format        = MTLVertexFormatFloat2;
      vd.layouts[0].stride           = sizeof(Vertex);

      psd                            = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      psd.label                      = @"Pipeline+Alpha";

      ca                             = psd.colorAttachments[0];
      /* Always compile against BGRA8Unorm.  In SDR mode that's the drawable
       * format too; in HDR mode these pipelines render into a BGRA8 SDR
       * overlay offscreen that the HDR composite pass alpha-blends on top
       * of the encoded core video.  This way the menu / overlay / OSD
       * render in native SDR colour space regardless of output mode,
       * which avoids the "menu looks wrong on HDR" class of bugs. */
      ca.pixelFormat                 = MTLPixelFormatBGRA8Unorm;
      ca.blendingEnabled             = YES;
      ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
      ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
      ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;

      psd.sampleCount                = 1;
      psd.vertexDescriptor           = vd;
      psd.vertexFunction             = RARCH_AUTORELEASE_R([_library newFunctionWithName:@"basic_vertex_proj_tex"]);
      psd.fragmentFunction           = RARCH_AUTORELEASE_R([_library newFunctionWithName:@"basic_fragment_proj_tex"]);

      if (!psd.vertexFunction || !psd.fragmentFunction)
      {
         RARCH_ERR("[Metal] Failed to load main pipeline shader functions.\n");
         return NO;
      }

      _t_pipelineState = metal_context_sdr_state(_context, psd, &err);
      _t_pipelineStateF16 = metal_context_twin_f16(_context, psd);
      if (err != nil)
      {
         RARCH_ERR("[Metal] Error creating pipeline state %s.\n", err.localizedDescription.UTF8String);
         return NO;
      }

      psd.label               = @"Pipeline+No Alpha";
      ca.blendingEnabled      = NO;
      _t_pipelineStateNoAlpha = [_device newRenderPipelineStateWithDescriptor:psd error:&err];
      _t_pipelineStateNoAlphaF16 = metal_context_twin_f16(_context, psd);
      if (err != nil)
      {
         RARCH_ERR("[Metal] Error creating pipeline state (no alpha) %s.\n", err.localizedDescription.UTF8String);
         return NO;
      }
   }

   {
      MTLSamplerDescriptor *sd = RARCH_AUTORELEASE_R([MTLSamplerDescriptor new]);
      _samplerStateNearest     = [_device newSamplerStateWithDescriptor:sd];

      sd.minFilter             = MTLSamplerMinMagFilterLinear;
      sd.magFilter             = MTLSamplerMinMagFilterLinear;
      _samplerStateLinear      = [_device newSamplerStateWithDescriptor:sd];
   }

   return YES;
}

- (void)setViewportDims:(unsigned)dims forceFull:(BOOL)forceFull allowRotate:(BOOL)allowRotate
{
   _viewport->full_dims    = dims;
   video_driver_set_output_dims(_viewport->full_dims);
   _layer.drawableSize     = CGSizeMake(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   video_driver_update_viewport(_viewport, forceFull, _keepAspect, YES);
   metal_context_set_viewport(_context, _viewport); /* Update matrix */
   _viewportMVP.outputSize = simd_make_float2(VIDEO_SCALE_W(_viewport->full_dims), VIDEO_SCALE_H(_viewport->full_dims));

#if METAL_HDR_AVAILABLE
   /* Keep the HDR offscreens matched to the drawable size on resize.
    * Cheap no-op when already the right size. */
   if (_context->hdr_enabled)
      metal_context_resize_hdr(_context, VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims));
#endif
}

#pragma mark - video

- (void)setVideo:(const video_info_t *)video { }

- (metal_views_t *)views { return &_views; }

/* Moves UI drawing into the UI layer, laid out at one eye's size */
- (void)_viewsUIBegin:(video_frame_info_t *)video_info
{
   id<MTLRenderCommandEncoder> rce;
   metal_context_begin_layer(_context, _views.ui.tex);
   /* Menus and widgets size from video_info->dims, fonts and the
    * display from the viewport's full_dims. */
   video_views_ui_enter(&_views.saved, &video_info->dims,
         &_viewport->full_dims, video_info->views_layout.ui_dims);
   metal_context_set_viewport(_context, _viewport);
   if ((rce = metal_context_rce(_context)))
      [rce setVertexBytes:&_context->uniforms length:sizeof(_context->uniforms)
                  atIndex:BufferIndexUniforms];
}

/* Back onto the drawable, and the UI layer into each eye's area. It was
 * drawn over transparent black, so its colour is premultiplied. */
- (void)_viewsUIEnd:(video_frame_info_t *)video_info
{
   unsigned a;
   id<MTLRenderCommandEncoder> rce;
   const video_views_layout_t *layout = &video_info->views_layout;

   metal_context_end_layer(_context);
   video_views_ui_leave(&_views.saved, &video_info->dims,
         &_viewport->full_dims);
   metal_context_set_viewport(_context, _viewport);
   if (!(rce = metal_context_rce(_context)))
      return;
   [rce setRenderPipelineState:_views.layer];
   [rce setFragmentTexture:_views.ui.tex atIndex:0];
   /* Only full side by side places it unscaled. */
   [rce setFragmentSamplerState:
      (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? _samplerStateNearest : _samplerStateLinear atIndex:0];
   metal_views_ubo(rce, &_context->uniforms_no_rotate.projectionMatrix,
         simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f),
         simd_make_float4(0.0f, 0.0f, 1.0f, 1.0f));
   for (a = 0; a < layout->num_areas; a++)
   {
      [rce setViewport:metal_views_vp(&layout->areas[a])];
      [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0
                vertexCount:4];
   }
}

- (const struct retro_hw_render_interface *)hwInterface
{
   return metal_hw_interface((__bridge void *)_device,
         (__bridge void *)_context->command_queue);
}

- (void)setCoreTexture:(id<MTLTexture>)texture
{
   RARCH_ASSIGN(_hwTexture, texture);
   _hwFresh = texture != nil;
}

- (void)installCoreTexture:(id<MTLTexture>)texture
{
   RARCH_ASSIGN(_hwTexture, texture);
}

- (unsigned)coreSyncIndex { return _hwIndex; }

- (bool)renderFrame:(const void *)frame
               data:(void*)data
              width:(unsigned)width
             height:(unsigned)height
         frameCount:(uint64_t)frameCount
              pitch:(unsigned)pitch
                msg:(const char *)msg
               info:(video_frame_info_t *)video_info
{
   /* Travels with the frame, for set_texture_frame() to read rather
    * than the setting the menu writes */
   self.frameMenuLinearFilter = video_info->menu_linear_filter;
   _views.media_shader_enabled = video_info->shader_active;

   @autoreleasepool
   {
      bool statistics_show = video_info->statistics_show;
      bool menu_is_alive   = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
      id<MTLRenderCommandEncoder> rce;
      bool hdrOn           = _context->hdr_enabled;
      metal_view_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
      video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
      video_views_picks_t view_picks;
      bool views;
      bool views_blend     = false;
      unsigned views_direct = 0;
      bool views_per_eye;
      bool views_ui;
      bool statistics;
#ifdef HAVE_TEMPORAL_UPSCALER
      video_views_map_t core_views;
      bool views_scaled    = false;
#endif

      /* Begin frame: re-evaluate viewport, push to context if it changed,
       * then begin the command buffer / render pass. */
      {
         video_viewport_t vp = *_viewport;
         video_driver_update_viewport(_viewport, _views.active,
               _keepAspect, YES);
         if (memcmp(&vp, _viewport, sizeof(vp)) != 0)
            metal_context_set_viewport(_context, _viewport);
         metal_context_begin(_context);
#ifdef HAVE_SHADERPIPELINE
         /* Before the frame's encoder: the glow splits no pass */
         gfx_display_bloom_prepass((__bridge void*)self, video_info->frame_time);
#endif
      }

      _frameView->frame_count = frameCount;
      /* The sub-frame index is 0 on the core frame and j on the j-th
       * re-render below; the shader sees it 1-based, and each
       * sub-frame is one more present on the display */
      _frameView->swap_count       = video_info->swap_count
                                 + video_info->current_subframe;
      _frameView->total_subframes  = video_info->shader_subframes > 1
                                 ? video_info->shader_subframes : 1;
      _frameView->current_subframe     = video_info->current_subframe + 1;
      _frameView->hdr_paper_white_nits = video_info->hdr_paper_white_nits;
      _frameView->hdr_peak_nits        = video_info->hdr_max_nits;
      _frameView->hdr_expand_gamut     = video_info->hdr_expand_gamut;
      if (frame && frame != RETRO_HW_FRAME_BUFFER_VALID && width && height)
      {
         struct video_shader *shader = _frameView->shader;
#ifdef HAVE_TEMPORAL_UPSCALER
         _fx.source = NULL;
#endif
         metal_main_view_set_size(_frameView, CGSizeMake(width, height));
         /* Views through the preset have each view written straight
          * in: the frame waits until they are known */
         if (!(   video_info->views.num_views && video_info->shader_active
               && shader && shader->passes
               && metal_main_view_defer_frame(_frameView, frame, pitch)))
         {
            if (metal_main_view_holds_frame(_frameView, frame, pitch,
                     video_info))
               metal_main_view_sync_viewport(_frameView);
            else
               metal_main_view_update_frame(_frameView, frame, pitch,
                     video_info);
         }
         _frameEverUploaded   = true;
      }
      else if (frame && _hwTexture && width && height)
      {
         id<MTLTexture> texture = _hwTexture;
         unsigned dims          = VIDEO_SCALE_PACK(width, height);
#ifdef HAVE_TEMPORAL_UPSCALER
         texture = metal_fx_frame(&_fx, _context, texture, &dims, _viewport->dims);
#endif
         _frameView->frame_held.held_src = NULL;
         metal_main_view_update_texture(_frameView, texture,
               CGSizeMake(VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims)));
         _frameEverUploaded = true;
         if (_hwFresh)
         {
            _hwFresh = false;
            _hwIndex = (_hwIndex + 1) % METAL_HW_SYNC_INDICES;
         }
      }
      else if (_frameView->movie_frame)
         _frameEverUploaded = true;
      else if (!_frameEverUploaded)
      {
         /* Driver just came up (init or post-reinit).  The frontend
          * hasn't delivered a real frame yet and — on CMD_EVENT_REINIT
          * from inside the menu — likely won't until the user leaves
          * the menu.  Pull the cached frame so the core image reappears
          * under the menu immediately instead of waiting for an F1
          * cycle.  Safe to do every frame while the flag is clear; we
          * latch it after the first successful upload.
          *
          * Routes through video_driver_cached_frame_read so the read
          * is lifetime-safe: the callback runs inside the cached
          * frame's lock, so a concurrent core-close / driver-reinit
          * can't free the source buffer while we're uploading.  HW-
          * render frames are skipped automatically -- the API hands
          * the callback a NULL data pointer for those, which the
          * callback's guard short-circuits. */
         struct metal_pull_cached_ctx ctx;
         ctx.view          = _frameView;
         ctx.uploaded_flag = &_frameEverUploaded;
         video_driver_cached_frame_read(&ctx, metal_pull_cached_frame_cb);
      }

#ifdef HAVE_TEMPORAL_UPSCALER
      /* The core's screens are where they are in the frame it drew */
      if (     video_info->views.num_views && _fx.source && _fx.in_dims
            && _fx.in_dims != _fx.key.out_dims)
      {
         core_views   = video_info->views;
         views_scaled = true;
         video_views_snapshot(&core_views, _fx.in_dims, _fx.key.out_dims,
               &video_info->views);
      }
#endif

      {
         CGSize size = _frameView->size;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
         unsigned views_placed = metal_vv_own_placed(
               &video_info->views_layout, false);
         metal_vv_own_take(&_views, &_views.own, &_views.chains,
               &video_info->views, views_placed, 0);
#endif
         views = metal_views_setup(&_views, video_info, frame,
               VIDEO_SCALE_PACK((unsigned)size.width, (unsigned)size.height),
               &views_blend, &views_direct, view_chains, view_rects,
               &view_picks);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
         metal_vv_own_settle_templates(&_views, &_views.own, &_views.chains,
               &video_info->views, views ? view_picks.wanted : 0,
               views_placed, 0, 0);
#endif
      }
      /* Drawn any other way, or with a view drawn straight from it, the
       * frame is written now; the chains then copy their views out of it */
      if (!views || views_direct)
         metal_main_view_commit_frame(_frameView);
      /* The viewport is the whole window while views draw. */
      if (views != _views.active)
      {
         _views.active = views;
         video_driver_update_viewport(_viewport, views, _keepAspect, YES);
         metal_context_set_viewport(_context, _viewport);
         metal_main_view_sync_viewport(_frameView);
      }
      /* With no map: whether one would be drawn whole */
      if (!video_views_chains_behind(&_views.chains, &video_info->views))
         retro_atomic_store_release_int(&_views.fallback,
               (video_info->views.num_views ? !views
                : metal_views_whole(&_views, video_info)) ? 1 : 0);
      retro_atomic_store_release_int(&_views.allowed,
            metal_views_allowed(&_views) ? 1 : 0);

      /* In SDR mode the frame's encoder draws into the drawable, which it
       * clears, and is begun whatever the frame has in it. In HDR mode it
       * draws into the UI's texture, the size of the screen, which the
       * composite at the end of the frame blends over the core. Whatever
       * is drawn there begins it (metal_context_rce): with nothing on the
       * screen but the core, that texture is neither cleared, stored nor
       * blended. */
      if (!hdrOn)
         rce = metal_context_rce(_context);

      /* Draw core: back buffer + optional encoder pass. */
      if (views)
      {
         metal_main_view_prepare_frame(_frameView);
         metal_views_render(&_views, video_info, view_chains, &view_picks,
               view_rects, views_blend, views_direct, frame && width && height,
               _frameView->filter != RTextureFilterNearest);
         metal_main_view_drop_frame(_frameView);
      }
      else
         metal_main_view_draw(_frameView);

      /* SDR no-shader blit into drawable.  In HDR mode the composite
       * pass at end-of-frame reads the core frame texture directly, so
       * we skip the blit here; the core never writes into the SDR
       * overlay. */
      if (!hdrOn && !views && (_frameView->draw_state & ViewDrawStateEncoder) != 0)
      {
         rce = [self _drawEncoder];
         [rce setRenderPipelineState:(_context->hdr_enabled
               && _t_pipelineStateNoAlphaF16)
            ? _t_pipelineStateNoAlphaF16 : _t_pipelineStateNoAlpha];
         if (_frameView->filter == RTextureFilterNearest)
            [rce setFragmentSamplerState:_samplerStateNearest atIndex:SamplerIndexDraw];
         else
            [rce setFragmentSamplerState:_samplerStateLinear atIndex:SamplerIndexDraw];
         metal_main_view_draw_with_encoder(_frameView, rce);
      }

      /* Record Game Only: the frame as it is, and what draws next goes on
       * with it in a pass of its own. With HDR on nothing is in the
       * drawable yet, and the composite sees to it. */
      if (!hdrOn && _context->record_frame && _context->record_game_only)
      {
         if (!_context->drawable_begun) /* nothing was drawn: cleared, then */
            metal_context_rce(_context);
         metal_context_end_drawing(_context);
         metal_context_record_take(_context);
      }

      statistics = statistics_show && frame && width && height
         && !menu_is_alive;

      /* As the main thread laid the UI out, also in a frame drawn whole:
       * it lays out later frames whole once it reads the fallback. */
      views_per_eye = video_views_ui_per_eye(&video_info->views,
            &video_info->views_layout, metal_views_allowed(&_views));
      /* A real frame without it frees the UI layer. */
      if (frame && !views_per_eye)
         metal_vv_target_drop(&_views, &_views.ui_target, &_views.ui);
      /* Drawn and composited only when there is UI; overlays are hidden. */
      views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye, _menu.enabled, msg,
            statistics,
            video_info->widgets_visible)
         && metal_vv_target_ensure(&_views, &_views.ui_target, &_views.ui,
               video_info->views_layout.ui_dims);
      if (views_ui)
         [self _viewsUIBegin:video_info];

      /* Draw menu: textured menu frame if present, otherwise delegate to
       * the menu driver for widget-based menus. */
      if (_menu.enabled)
      {
         if (_menu.has_frame)
         {
            rce = [self _drawEncoder];
            [rce setRenderPipelineState:(_context->hdr_enabled
                  && _t_pipelineStateF16)
               ? _t_pipelineStateF16 : _t_pipelineState];
            if (_menu.filter == RTextureFilterNearest)
               [rce setFragmentSamplerState:_samplerStateNearest atIndex:SamplerIndexDraw];
            else
               [rce setFragmentSamplerState:_samplerStateLinear atIndex:SamplerIndexDraw];
            if (_views.active || views_ui)
            {
               /* The viewport is the whole window while views draw, so
                * fit the menu to this pass's target here. */
               video_viewport_t vp;
               MTLViewport      menu_vp;
               vp.full_dims     = _viewport->full_dims;
               video_driver_update_viewport(&vp, false, _keepAspect, false);
               menu_vp.originX  = (double)VIDEO_POS_X(vp.pos);
               menu_vp.originY  = (double)VIDEO_POS_Y(vp.pos);
               menu_vp.width    = (double)VIDEO_SCALE_W(vp.dims);
               menu_vp.height   = (double)VIDEO_SCALE_H(vp.dims);
               menu_vp.znear    = 0.0;
               menu_vp.zfar     = 1.0;
               [rce setViewport:menu_vp];
            }
            else /* the encoder may have been begun for it, as in HDR */
               metal_context_reset_viewport(_context, kVideoViewport);
            metal_menu_draw(&_menu, rce);
         }
#if defined(HAVE_MENU)
         else
         {
            metal_context_reset_viewport(_context, kFullscreenViewport);
            menu_driver_frame(menu_is_alive, video_info);
         }
#endif
      }

#ifdef HAVE_OVERLAY
      /* Touch overlays would straddle both eyes. */
      if (_overlay.enabled && !views_per_eye)
      {
         metal_context_reset_viewport(_context,
               _overlay.fullscreen ? kFullscreenViewport : kVideoViewport);
         /* The one there is now: a menu's glow and blur begin others */
         rce = [self _drawEncoder];
         [rce setRenderPipelineState:metal_context_stock_shader(_context,
      VIDEO_SHADER_STOCK_BLEND, YES)];
         [rce setFragmentSamplerState:_samplerStateLinear atIndex:SamplerIndexDraw];
         metal_overlay_draw(&_overlay, rce);
      }
#endif

      /* Only show statistics when menu is not visible and content is running */
      if (statistics)
      {
         struct font_params *osd_params = (struct font_params *)&video_info->osd_stat_params;
         if (osd_params)
            font_driver_render_msg(data, video_info->stat_text, video_info->stat_text_len, osd_params, NULL);
      }

#ifdef HAVE_GFX_WIDGETS
      if (video_info->widgets_active)
         gfx_widgets_frame(video_info);
#endif

      /* Render on-screen message */
      if (msg && *msg)
         font_driver_render_msg(data, msg, strlen(msg), NULL, NULL);

      if (views_ui)
         [self _viewsUIEnd:video_info];

      /* End-of-frame HDR composite.  Menu / overlay / OSD / widgets have
       * rendered into the BGRA8 SDR overlay offscreen (_sdrOverlayTex);
       * the core source is either metal_main_view_shader_output (shader chain
       * active) or frameTexture (no-shader path), or nil (no core frame
       * yet).  Composite touches the drawable unconditionally to avoid
       * presenting uninitialised swapchain memory — when src is nil, a
       * clear-only pass runs in place of the core encode. */
#if METAL_HDR_AVAILABLE
      if (hdrOn)
      {
         const HDRUniforms *u  = &_context->hdr_uniforms;
         /* Both sources hold unrotated content, so the composite rotates
          * the sampling.  Under HDR the last slang pass always owns an RT
          * (it is the composite's input), and a pass that owns an RT
          * renders with the unrotated mvp_last_pass. */
         unsigned          rot = retroarch_get_rotation() & 3;
         id<MTLTexture>    src = metal_main_view_shader_output(_frameView);
         if (!src)
            src = _frameView->engine.frame.texture[0].view;
         metal_context_hdr_composite(_context, u, src, rot,
               (_frameView->movie_frame && _frameView->movie_hdr && !metal_main_view_shader_output(_frameView)));
      }
#endif

      [self _endFrame:video_info];
#ifdef HAVE_TEMPORAL_UPSCALER
      /* The same frame may be drawn again from it */
      if (views_scaled)
         video_info->views = core_views;
#endif
   }

   return YES;
}

/* The frame's encoder, with the driver's own matrix in place: a preset's
 * last pass and what gfx_display draws put others there */
- (id<MTLRenderCommandEncoder>)_drawEncoder
{
   id<MTLRenderCommandEncoder> rce = metal_context_rce(_context);
   [rce setVertexBytes:&_context->uniforms length:sizeof(_context->uniforms)
               atIndex:BufferIndexUniforms];
   return rce;
}

- (void)_endFrame:(video_frame_info_t *)video_info { metal_context_end_recording(_context,
      video_info); }
/* TODO/FIXME (sgc): resize*/
- (void)setNeedsResize { }
- (void)setRotation:(unsigned)rotation { metal_context_set_rotation(_context,
      rotation); }
- (Uniforms *)viewportMVP { return &_viewportMVP; }

#pragma mark - MTKViewDelegate

- (unsigned)applyVideoMode:(unsigned)dims fullscreen:(bool)fullscreen
{
   gfx_ctx_mode_t mode;
   MetalView *view = (MetalView *)apple_platform.renderView;

   /* A zero axis asks for full screen, which the view already covers */
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
   {
      CGSize size  = view.frame.size;
      dims         = VIDEO_SCALE_PACK(size.width, size.height);
   }

   mode.dims       = dims;
   mode.fullscreen = fullscreen;
   [apple_platform setVideoMode:mode];

#ifdef HAVE_COCOATOUCH
   [self mtkView:view drawableSizeWillChange:CGSizeMake(
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims))];
#else
   /* Restored windows need not resize when the video mode is applied. */
   [self mtkView:view drawableSizeWillChange:view.drawableSize];
#endif

   return dims;
}

- (void)mtkView:(MTKView *)view drawableSizeWillChange:(CGSize)size
{
#ifdef HAVE_COCOATOUCH
    CGFloat scale = [[UIScreen mainScreen] scale];
    [self setViewportDims:VIDEO_SCALE_PACK(
          (unsigned)((unsigned int)view.bounds.size.width  * scale),
          (unsigned)((unsigned int)view.bounds.size.height * scale))
                forceFull:NO allowRotate:YES];
#else
   [self setViewportDims:VIDEO_SCALE_PACK((unsigned int)size.width,
         (unsigned int)size.height) forceFull:NO allowRotate:YES];
#endif
}

- (void)drawInMTKView:(MTKView *)view { }
@end

#pragma mark - the main view


/* @e's passes reading sensors, counted as readers in *@counted */
static void metal_sensor_readers_sync(const engine_t *e, unsigned *counted)
{
   unsigned i, n = 0;
   for (i = 0; i < GFX_MAX_SHADERS; i++)
      if (e->pass[i].semantics.reads_sensors)
         n++;
   input_driver_shader_sensors_sync(counted, n);
}

static const void *metal_history_data(engine_t *e, const void *data)
{
   return gfx_media_history_ring_data(e->history_ring, e->frame.texture,
         sizeof(*e->frame.texture), data);
}

static texture_t *metal_history_texture(engine_t *e, unsigned index)
{
   return (texture_t*)metal_history_data(e, &e->frame.texture[index]);
}

/* @e's history frames, and whether its pass @i reads its feedback: a
 * lent preset's are in its lent state */
static unsigned metal_engine_history(const engine_t *e)
{
   return e->lent ? (unsigned)e->lent->history_size
      : e->shader->history_size;
}

static bool metal_engine_feedback(const engine_t *e, unsigned i)
{
   return e->lent ? e->lent->feedback[i] : e->shader->pass[i].feedback;
}

/* Capture constants before CPU staging is reused by another draw. */
static bool metal_bind_slang_constants(
      id<MTLRenderCommandEncoder> rce, metal_context_t *context,
      const cbuffer_sem_t *buffer_sem, id<MTLBuffer> buffer)
{
   const void *data;
   BufferRange range;
   NSUInteger size = buffer_sem->size;

   if (!buffer_sem->stage_mask || !size)
      return true;
   if (!rce || !buffer || buffer.length < size || !(data = buffer.contents))
      return false;
   if (size < 4096)
   {
      if (buffer_sem->stage_mask & SLANG_STAGE_VERTEX_MASK)
         [rce setVertexBytes:data length:size atIndex:buffer_sem->binding];
      if (buffer_sem->stage_mask & SLANG_STAGE_FRAGMENT_MASK)
         [rce setFragmentBytes:data length:size atIndex:buffer_sem->binding];
      return true;
   }

   if (!metal_context_alloc_range(context, &range, size))
      return false;
   memcpy(range.data, data, size);
   if (buffer_sem->stage_mask & SLANG_STAGE_VERTEX_MASK)
      [rce setVertexBuffer:range.buffer offset:range.offset atIndex:buffer_sem->binding];
   if (buffer_sem->stage_mask & SLANG_STAGE_FRAGMENT_MASK)
      [rce setFragmentBuffer:range.buffer offset:range.offset atIndex:buffer_sem->binding];
   return true;
}

struct metal_view_chain
{
   engine_t engine;
   unsigned rt_frame_dims;
   unsigned rt_vp_dims;
   /* Borrowed only while metal_main_view_chain_render_external encodes this image. */
   gfx_media_history_t *media_history;
   __unsafe_unretained Texture *media_owner;
   bool history_borrowed;
   uintptr_t media_source;
   gfx_media_history_ring_t history_ring;
   bool history_made;
   /* An own chain's template, which it holds; a template's holders are
    * its slot and its clones, which read its lent state */
   struct metal_view_chain *tpl;
   unsigned refs;
   /* An own chain's clone's passes reading sensors, counted as readers */
   unsigned sensor_readers;
};

/* The sampler chain @c's last render target is placed with: an own
 * chain's in its view's filter, the others in @d's */
static id<MTLSamplerState> metal_views_final_sampler(metal_views_t *vs,
      const struct metal_views_draw *d, const metal_view_chain_t *c)
{
   if (!c->engine.lent)
      return d->sampler;
   return c->engine.unspec == RARCH_FILTER_NEAREST ? vs->nearest : vs->linear;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Own chain or template @c let go by a holder: freed with the last, then
 * a clone's template let go too. The command buffers it was drawn in
 * retain what they read. */
static void metal_own_unref(metal_views_t *vs, metal_view_chain_t *c)
{
   metal_view_chain_t *tpl;
   if (!c || --c->refs)
      return;
   tpl = c->tpl;
   if (!tpl)
      slang_lent_free(c->engine.lent);
   metal_view_chain_free(c);
   metal_own_unref(vs, tpl);
}

/* A view's chain cloned from template @tpl, which it holds, counting
 * its passes reading sensors */
static metal_view_chain_t *metal_own_clone(metal_views_t *vs,
      metal_view_chain_t *tpl)
{
   metal_view_chain_t *c = metal_main_view_chain_new_of(vs->frameView, tpl);
   if (c)
   {
      c->refs = 1;
      c->tpl  = tpl;
      tpl->refs++;
      metal_sensor_readers_sync(&c->engine, &c->sensor_readers);
   }
   return c;
}

/* Whether template @c's last pass writes HDR, which views, drawn SDR,
 * can't show */
static bool metal_own_writes_hdr(const metal_view_chain_t *c)
{
   const engine_t *e           = &c->engine;
   const pass_semantics_t *sem = &e->pass[e->shader->passes - 1].semantics;
   enum glslang_format format  = glslang_hdr_output_encoding(e->shader,
         sem->explicit_format ? sem->format : SLANG_FORMAT_UNKNOWN);
   return format == SLANG_FORMAT_R16G16B16A16_SFLOAT
      || format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
}
#endif


static id<MTLTexture> metal_main_view_shader_output(metal_main_view_t *view)
{
   if (!view->shader || view->shader->passes == 0)
      return nil;
   return view->engine.pass[view->shader->passes - 1].rt.view;
}

static void metal_main_view_set_hdr_enabled(metal_main_view_t *view,
      BOOL enabled)
{
   if (view->hdr_enabled == enabled)
      return;
   view->hdr_enabled = enabled;
   /* Pipelines for the final shader pass are compiled against a specific
    * color-attachment pixel format.  A flip between HDR and SDR changes
    * that format (BGRA8 vs RGBA16Float) so the pipelines need rebuilding.
    * Forcing view->resize_render_targets only re-allocates RTs; we also need
    * a full shader re-process.  Simplest correct thing: signal that we
    * need RT rebuild and let the driver re-run metal_main_view_set_shader on the
    * next frame if necessary.  A shader re-process on toggle is a known
    * cost — Vulkan rebuilds its swapchain too. */
   view->resize_render_targets = YES;
}

static void metal_main_view_free(metal_main_view_t *view)
{
   int i, w;

   if (!view)
      return;

   /* The cached frame may point into frame memory, which goes with
    * this view: retire it before the buffers do. (The GPU's own reads
    * hold a buffer through their command buffer.) */
   video_driver_cached_frame_retire();

   /* The render targets, pipelines and lookup textures with it */
   metal_main_view_free_shader(view, view->shader);
   for (i = 0; i < GFX_MAX_FRAME_HISTORY + 1; i++)
   {
      RARCH_STRUCT_ASSIGN(view->engine.frame.texture[i].view, nil);
      RARCH_STRUCT_ASSIGN(view->movie_previous[i].view, nil);
   }
   /* The RARCH_FILTER_UNSPEC row is one of the two others again (see
    * metal_main_view_set_filtering) and owns nothing */
   for (w = 0; w < RARCH_WRAP_MAX; w++)
   {
      for (i = 0; i < 2; i++)
      {
         RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_LINEAR][w][i], nil);
         RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_NEAREST][w][i], nil);
      }
   }
   for (i = 0; i < METAL_FRAME_MEM_MAX; i++)
   {
      RARCH_STRUCT_ASSIGN(view->mem[i], nil);
      RARCH_STRUCT_ASSIGN(view->mem_reader[i], nil);
   }
   RARCH_STRUCT_ASSIGN(view->texture, nil);
   RARCH_STRUCT_ASSIGN(view->movie_planes, nil);
   free(view);
}

/* NULL without the memory. @context is borrowed, for as long. */
static metal_main_view_t *metal_main_view_new(const metal_view_desc_t *d,
      metal_context_t *context)
{
   static const Vertex v[4] = {
      {{0, 1, 0}, {0, 1}},
      {{1, 1, 0}, {1, 1}},
      {{0, 0, 0}, {0, 0}},
      {{1, 0, 0}, {1, 0}},
   };
   static const VertexSlang vertex[4] = {
      {{0, 1, 0, 1}, {0, 1}},
      {{1, 1, 0, 1}, {1, 1}},
      {{0, 0, 0, 1}, {0, 0}},
      {{1, 0, 0, 1}, {1, 0}},
   };
   metal_main_view_t *view = (metal_main_view_t *)calloc(1, sizeof(*view));

   if (!view)
      return NULL;

   view->context = context;
   view->filter  = d->filter;
   view->draw_state            = metal_format_direct(d->format)
      ? ViewDrawStateEncoder : ViewDrawStateAll;
   view->engine.mvp            = metal_unit_projection();
   view->size                  = d->size;
   view->resize_render_targets = true;
   view->loan_last             = -1;
   memcpy(view->v, v, sizeof(v));
   memcpy(view->vertex, vertex, sizeof(vertex));
   metal_main_view_set_format(view, d->format);
   metal_main_view_init_samplers(view);
   return view;
}


static void metal_main_view_init_samplers(metal_main_view_t *view)
{
   int i;
   MTLSamplerDescriptor *sd = RARCH_AUTORELEASE_R([MTLSamplerDescriptor new]);

   /* Initialize samplers */
   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      switch (i)
      {
         case RARCH_WRAP_BORDER:
#if defined(HAVE_COCOATOUCH)
            sd.sAddressMode = MTLSamplerAddressModeClampToZero;
#else
            /* The border is transparent black; before macOS 10.12 there
             * is the mode that says so */
            sd.sAddressMode = apple_runtime_available(APPLE_RUNTIME_VER(10, 12, 0), 0, 0)
                  ? MTLSamplerAddressModeClampToBorderColor
                  : MTLSamplerAddressModeClampToZero;
#endif
            break;

         case RARCH_WRAP_EDGE:
            sd.sAddressMode = MTLSamplerAddressModeClampToEdge;
            break;

         case RARCH_WRAP_REPEAT:
            sd.sAddressMode = MTLSamplerAddressModeRepeat;
            break;

         case RARCH_WRAP_MIRRORED_REPEAT:
            sd.sAddressMode = MTLSamplerAddressModeMirrorRepeat;
            break;

         default:
            continue;
      }
      sd.tAddressMode        = sd.sAddressMode;
      sd.rAddressMode        = sd.sAddressMode;
      sd.minFilter           = MTLSamplerMinMagFilterLinear;
      sd.magFilter           = MTLSamplerMinMagFilterLinear;
      sd.mipFilter           = MTLSamplerMipFilterNotMipmapped;

      RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_LINEAR][i][0],
            RARCH_AUTORELEASE_R([view->context->device
                  newSamplerStateWithDescriptor:sd]));

      sd.mipFilter           = MTLSamplerMipFilterLinear;
      RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_LINEAR][i][1],
            RARCH_AUTORELEASE_R([view->context->device
                  newSamplerStateWithDescriptor:sd]));

      sd.minFilter           = MTLSamplerMinMagFilterNearest;
      sd.magFilter           = MTLSamplerMinMagFilterNearest;
      sd.mipFilter           = MTLSamplerMipFilterNotMipmapped;

      RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_NEAREST][i][0],
            RARCH_AUTORELEASE_R([view->context->device
                  newSamplerStateWithDescriptor:sd]));

      sd.mipFilter           = MTLSamplerMipFilterNearest;
      RARCH_STRUCT_ASSIGN(view->samplers[RARCH_FILTER_NEAREST][i][1],
            RARCH_AUTORELEASE_R([view->context->device
                  newSamplerStateWithDescriptor:sd]));
   }
}

static void metal_main_view_set_filtering(metal_main_view_t *view, int index,
      bool smooth)
{
   int i;
   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      if (smooth)
      {
         view->samplers[RARCH_FILTER_UNSPEC][i][0] = view->samplers[RARCH_FILTER_LINEAR][i][0];
         view->samplers[RARCH_FILTER_UNSPEC][i][1] = view->samplers[RARCH_FILTER_LINEAR][i][1];
      }
      else
      {
         view->samplers[RARCH_FILTER_UNSPEC][i][0] = view->samplers[RARCH_FILTER_NEAREST][i][0];
         view->samplers[RARCH_FILTER_UNSPEC][i][1] = view->samplers[RARCH_FILTER_NEAREST][i][1];
      }
   }
}

static void metal_main_view_set_size(metal_main_view_t *view, CGSize size)
{
   if (CGSizeEqualToSize(view->size, size))
      return;

   view->size                  = size;
   view->resize_render_targets = YES;
}

/* The frames from now on are in @format (a software filter changed
 * it): the 16-bit staging texture is made again or dropped */
static void metal_main_view_set_format(metal_main_view_t *view,
      RPixelFormat format)
{
   view->format = format;
   view->bpp    = RPixelFormatToBPP(view->format);
   view->frame_held.held_src = NULL;
}

/* METAL_FRAME_HISTORY_BEGIN */
static void metal_main_view_update_history(metal_main_view_t *view)
{
   if (view->shader)
   {
      if (view->shader->history_size)
      {
         if (view->init_history)
         {
            int i;
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:
                     view->movie_frame ? (view->movie_hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm)
                     : view->core_format != MTLPixelFormatInvalid ? view->core_format : MTLPixelFormatBGRA8Unorm
                     width:(NSUInteger)view->size.width
                     height:(NSUInteger)view->size.height
                     mipmapped:false];
            /* A core's texture is only ever blitted in, and its format
             * may be one no shader can write */
            td.usage = (!view->movie_frame && view->core_format != MTLPixelFormatInvalid)
                     ? MTLTextureUsageShaderRead
                     : (  MTLTextureUsageShaderRead
                        | MTLTextureUsageShaderWrite
                        | MTLTextureUsageRenderTarget);

            td.storageMode = MTLStorageModePrivate;
            for (i = 0; i < view->shader->history_size + 1; i++)
               metal_main_view_init_texture(view, &view->engine.frame.texture[i], td);
            view->init_history = NO;
            view->front_lent   = NO;
         }
         else
         {
            int k;
            /* TODO/FIXME: what about frame-duping ?
             * maybe clone d3d10_texture_t with AddRef */
            texture_t tmp = view->engine.frame.texture[view->shader->history_size];
            for (k = view->shader->history_size; k > 0; k--)
               view->engine.frame.texture[k] = view->engine.frame.texture[k - 1];
            view->engine.frame.texture[0] = tmp;
         }
      }
   }

   metal_main_view_ensure_front(view);
}
/* METAL_FRAME_HISTORY_END */

/* The front slot at the frame's size: no history, or one of another
 * size moved there */
/* METAL_FRAME_FRONT_BEGIN */
static void metal_main_view_ensure_front(metal_main_view_t *view)
{
   bool core             = !view->movie_frame && view->core_format != MTLPixelFormatInvalid;
   MTLPixelFormat wanted = view->movie_frame ? (view->movie_hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm)
      : core ? view->core_format
      : view->format == RPixelFormatBGR10A2Unorm ? MTLPixelFormatBGR10A2Unorm : MTLPixelFormatBGRA8Unorm;
   /* A frame of pixels the GPU can sample is copied in, any other is
    * written by a kernel */
   bool written          = view->movie_frame
      || (!core && !metal_format_direct(view->format));
   if (   view->front_lent
       || (written && !(view->engine.frame.texture[0].view.usage
             & MTLTextureUsageShaderWrite))
       || view->engine.frame.texture[0].size_data.x != view->size.width
       || view->engine.frame.texture[0].size_data.y != view->size.height
       || view->engine.frame.texture[0].view.pixelFormat != wanted)
   {
      /* The front slot receives the uploaded source frame directly, so for a
       * native 10-bit source it must be BGR10A2 (which matches the ABI's
       * XRGB2101010 packing with no swizzle); all other formats upload into
       * or convert to BGRA8. */
      MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:wanted
               width:(NSUInteger)view->size.width
               height:(NSUInteger)view->size.height
               mipmapped:false];
      td.usage       = written
         ? (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite)
         : MTLTextureUsageShaderRead;
      td.storageMode = MTLStorageModePrivate;
      metal_main_view_init_texture(view, &view->engine.frame.texture[0], td);
      view->front_lent = NO;
   }
}
/* METAL_FRAME_FRONT_END */

/* METAL_FRAME_CORE_BEGIN */
static void metal_main_view_update_texture(metal_main_view_t *view,
      id<MTLTexture> texture, CGSize size)
{
   NSUInteger width  = (NSUInteger)size.width;
   NSUInteger height = (NSUInteger)size.height;
   if (width > texture.width)
      width  = texture.width;
   if (height > texture.height)
      height = texture.height;

   metal_main_view_clear_movie_frame(view);
   view->core_format = texture.pixelFormat;
   metal_main_view_set_size(view, CGSizeMake(width, height));
   metal_main_view_sync_viewport(view);
   view->pending_src = NULL;
   view->loan_last   = -1;

   if (     (!view->shader || !view->shader->history_size)
         && width  == texture.width
         && height == texture.height
         && texture.mipmapLevelCount == 1)
   {
      texture_t *front   = &view->engine.frame.texture[0];
      RARCH_STRUCT_ASSIGN(front->view, texture);
      front->size_data.x = width;
      front->size_data.y = height;
      front->size_data.z = 1.0f / width;
      front->size_data.w = 1.0f / height;
      view->front_lent = YES;
      return;
   }

   metal_main_view_update_history(view);
   {
      id<MTLBlitCommandEncoder> bce = [metal_context_blit_command_buffer(view->context) blitCommandEncoder];
      [bce copyFromTexture:texture
               sourceSlice:0
               sourceLevel:0
              sourceOrigin:MTLOriginMake(0, 0, 0)
                sourceSize:MTLSizeMake(width, height, 1)
                 toTexture:view->engine.frame.texture[0].view
          destinationSlice:0
          destinationLevel:0
         destinationOrigin:MTLOriginMake(0, 0, 0)];
      [bce endEncoding];
   }
}

/* The frames come from elsewhere from now on */
static void metal_main_view_clear_core_frame(metal_main_view_t *view)
{
   if (view->core_format == MTLPixelFormatInvalid)
      return;
   view->core_format = MTLPixelFormatInvalid;
}
/* METAL_FRAME_CORE_END */

/* METAL_MOVIE_CLEAR_BEGIN */
static void metal_main_view_clear_movie_frame(metal_main_view_t *view)
{
   if (view->movie_hdr) view->init_history = YES;
   view->movie_frame = NO;
   view->movie_hdr   = NO;
}
/* METAL_MOVIE_CLEAR_END */


static bool metal_main_view_read_viewport(metal_main_view_t *view,
      uint8_t *buffer)
{
   bool res;
   unsigned dims = view->viewport->dims;
   bool enabled = view->context->capture_enabled;
   if (!enabled)
      metal_context_set_capture_enabled(view->context, YES);

   video_driver_cached_frame();

   res = view->context->viewport.dims == dims
      && metal_context_read_back_buffer(view->context, buffer);

   if (!enabled)
      metal_context_set_capture_enabled(view->context, NO);

   return res;
}

static bool metal_main_view_read_viewport_begin(metal_main_view_t *view,
      video_readback_t *rb, bool hdr)
{
   bool res;
   bool enabled = view->context->capture_enabled;
   if (!enabled)
      metal_context_set_capture_enabled(view->context, YES);

   video_driver_cached_frame();

   res = metal_context_read_begin(view->context, rb, hdr);

   if (!enabled)
      metal_context_set_capture_enabled(view->context, NO);

   return res;
}

static bool metal_main_view_read_viewport_hdr(metal_main_view_t *view,
      uint16_t *buffer, struct rpng_hdr_metadata *meta)
{
#if METAL_HDR_AVAILABLE
   bool res;
   bool enabled  = view->context->capture_enabled;
   if (!buffer)
      return view->context->hdr_enabled;
   if (!enabled)
      metal_context_set_capture_enabled(view->context, YES);

   video_driver_cached_frame();

   res = metal_context_read_viewport_hdr(view->context, buffer, meta);

   if (!enabled)
      metal_context_set_capture_enabled(view->context, NO);

   return res;
#else
   return NO;
#endif
}

/* Where the frame is drawn, from the viewport */
static void metal_main_view_sync_viewport(metal_main_view_t *view)
{
   if (view->shader && (view->engine.frame.output_size.x != VIDEO_SCALE_W(view->viewport->dims)
               ||  view->engine.frame.output_size.y != VIDEO_SCALE_H(view->viewport->dims)))
      view->resize_render_targets = YES;

   view->engine.frame.viewport.originX = VIDEO_POS_X(view->viewport->pos);
   view->engine.frame.viewport.originY = VIDEO_POS_Y(view->viewport->pos);
   view->engine.frame.viewport.width   = VIDEO_SCALE_W(view->viewport->dims);
   view->engine.frame.viewport.height  = VIDEO_SCALE_H(view->viewport->dims);
   view->engine.frame.viewport.znear   = 0.0f;
   view->engine.frame.viewport.zfar    = 1.0f;
   view->engine.frame.output_size.x    = VIDEO_SCALE_W(view->viewport->dims);
   view->engine.frame.output_size.y    = VIDEO_SCALE_H(view->viewport->dims);
   view->engine.frame.output_size.z    = 1.0f / VIDEO_SCALE_W(view->viewport->dims);
   view->engine.frame.output_size.w    = 1.0f / VIDEO_SCALE_H(view->viewport->dims);

   if (view->resize_render_targets)
      metal_main_view_update_render_targets(view);
}

/* A frame the preset may draw as views, put off until they are known.
 * metal_main_view_commit_frame writes it as _update_frame would; the views' chains
 * instead write each view straight in (_chain_render_view), and _drop_frame
 * lets it go. */
static bool metal_main_view_defer_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch)
{
   metal_main_view_clear_movie_frame(view);
   metal_main_view_clear_core_frame(view);
   metal_main_view_sync_viewport(view);
   metal_main_view_ensure_front(view);
   view->pending_src   = src;
   view->pending_pitch = pitch;
   view->pending_mem   = metal_main_view_mem_find(view, src, pitch, &view->pending_off);
   view->loan_last     = view->pending_mem;
   view->frame_held.held_src = NULL;
   return true;
}

static void metal_main_view_commit_frame(metal_main_view_t *view)
{
   void const *src = view->pending_src;
   if (!src)
      return;
   view->pending_src = NULL;
   metal_main_view_update_frame(view, src, view->pending_pitch, NULL);
}

static void metal_main_view_drop_frame(metal_main_view_t *view)
{
   view->pending_src = NULL;
}

/* Pixels of a frame into @dst, which frames before this one may still be
 * drawn from: by the GPU, in the queue's order. Out of frame memory (@mem,
 * at @offset; see metal_main_view_mem_find) - a loan, a window into one, or a frame
 * the threaded wrapper put there - they are read where they lie, and else
 * copied into the frame's own memory once. */
static bool metal_main_view_write(metal_main_view_t *view, const void *src,
      NSUInteger pitch, unsigned dims, int mem, NSUInteger offset,
      id<MTLTexture> dst)
{
   if (mem >= 0)
   {
      GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
      if (!metal_context_write_buffer(view->context, dst, dims, view->mem[mem], offset,
            pitch, view->format))
         return false;
      RARCH_STRUCT_ASSIGN(view->mem_reader[mem], metal_context_blit_command_buffer(view->context));
      return true;
   }
   GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
   return metal_context_write_pixels(view->context, dst, dims, src, pitch, view->format);
}

/* Whether the front slot holds frame @src, being drawn again. With a
 * preset's history the frame goes in again, as each one moves it on. */
static bool metal_main_view_holds_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch, const video_frame_info_t *info)
{
   if (     (view->shader && view->shader->history_size)
         || view->movie_frame || view->front_lent
         || view->core_format != MTLPixelFormatInvalid)
      return false;
   return video_frame_held_is(&view->frame_held, src,
         VIDEO_SCALE_PACK((unsigned)view->size.width,
            (unsigned)view->size.height), (unsigned)pitch, info);
}

/* @info is the frame's, NULL when it is not to be kept */
static void metal_main_view_update_frame(metal_main_view_t *view,
      void const *src, NSUInteger pitch, const video_frame_info_t *info)
{
   NSUInteger offset = 0;
   unsigned dims     = VIDEO_SCALE_PACK((unsigned)view->size.width,
         (unsigned)view->size.height);
   bool written;
   int mem;

   metal_main_view_clear_movie_frame(view);
   metal_main_view_clear_core_frame(view);
   metal_main_view_sync_viewport(view);

   metal_main_view_update_history(view);

   mem       = metal_main_view_mem_find(view, src, pitch, &offset);
   view->loan_last = mem;
   written   = metal_main_view_write(view, src, pitch, dims, mem, offset,
         view->engine.frame.texture[0].view);
   if (info)
      video_frame_held_set(&view->frame_held, written ? src : NULL, dims,
            (unsigned)pitch, info);
   else
      view->frame_held.held_src = NULL;
}

/* METAL_MOVIE_FRAME_BEGIN */
static enum video_texture_update metal_main_view_import_movie_frame(metal_main_view_t *view,
      const video_frame_import_t *frame)
{
   @autoreleasepool
   {
      metal_frame_sdr_params_t params;
      RArchMetalFrameLease *lease = NULL;
      id<MTLCommandBuffer> buffer = nil;
      BOOL previous_movie = view->movie_frame, previous_hdr = view->movie_hdr;
      bool hdr = false, previous_init = view->init_history, previous_resize = view->resize_render_targets;
      bool cpu;
      CGSize previous_size = view->size;
      unsigned history_count, i, width, height;
      enum video_texture_update result;
      if (!frame)
      {
         metal_main_view_clear_movie_frame(view);
         return VIDEO_TEXTURE_UPDATE_DONE;
      }
      /* Planes in memory are converted by the planar kernel: SDR, RGBA8 */
      if ((cpu = VIDEO_FRAME_IMPORT_IS_CPU(frame)))
      {
         width  = VIDEO_SCALE_W(frame->dims);
         height = VIDEO_SCALE_H(frame->dims);
         if (!width || !height || !metal_context_planar_available(view->context)
               || (frame->output_pixfmt && frame->output_pixfmt != IMAGE_PIXFMT_8888))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
      }
      else
      {
         buffer = metal_context_blit_command_buffer(view->context);
         lease = metal_frame_validate(frame, (__bridge void*)view->context->device, (__bridge void*)buffer);
         if (!lease || !view->context->frame_sdr_pipeline)
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         hdr = metal_frame_hdr_params(&lease->view, &params);
         if ((hdr ? !metal_context_movie_hdr_supported(view->context) : !metal_frame_sdr_params(&lease->view, &params))
               || (frame->output_pixfmt && frame->output_pixfmt != (hdr ? IMAGE_PIXFMT_FP16 : IMAGE_PIXFMT_8888)))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         width  = lease->view.width;
         height = lease->view.height;
      }
      history_count = view->shader && view->shader->history_size > 0 ? (unsigned)view->shader->history_size + 1u : 1u;
      if (history_count > sizeof(view->movie_previous) / sizeof(view->movie_previous[0]))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      metal_main_view_clear_core_frame(view);
      /* Persistent scratch avoids a history-sized frame allocation. Retain the
       * old slots until all fallible destination/encoder setup has succeeded. */
      for (i = 0; i < history_count; i++)
      {
         view->movie_previous[i].size_data = view->engine.frame.texture[i].size_data;
         RARCH_STRUCT_ASSIGN(view->movie_previous[i].view, view->engine.frame.texture[i].view);
      }
      if (!view->movie_frame || view->movie_hdr != hdr) view->init_history = YES;
      view->movie_frame = YES; view->movie_hdr = hdr;
      metal_main_view_set_size(view, CGSizeMake(width, height));
      metal_main_view_sync_viewport(view);
      metal_main_view_update_history(view);
      if (cpu)
         result = metal_main_view_convert_movie_planes(view, frame,
               view->engine.frame.texture[0].view);
      else
         result = (hdr ? metal_frame_convert_hdr(frame, (__bridge void*)view->context->device,
                  (__bridge void*)buffer, view->context->frame_sdr_pipeline,
                  (__bridge void*)view->engine.frame.texture[0].view)
               : metal_frame_convert_sdr(frame, (__bridge void*)view->context->device,
                  (__bridge void*)buffer, view->context->frame_sdr_pipeline,
                  (__bridge void*)view->engine.frame.texture[0].view))
            ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
      if (result != VIDEO_TEXTURE_UPDATE_DONE)
      {
         view->movie_frame = previous_movie; view->movie_hdr = previous_hdr;
         metal_main_view_set_size(view, previous_size); view->init_history = previous_init;
         view->resize_render_targets = previous_resize;
         for (i = 0; i < history_count; i++)
         {
            RARCH_STRUCT_ASSIGN(view->engine.frame.texture[i].view, view->movie_previous[i].view);
            view->engine.frame.texture[i].size_data = view->movie_previous[i].size_data;
            RARCH_STRUCT_ASSIGN(view->movie_previous[i].view, nil);
         }
         metal_main_view_sync_viewport(view);
         return result;
      }
      for (i = 0; i < history_count; i++)
         RARCH_STRUCT_ASSIGN(view->movie_previous[i].view, nil);
      view->pending_src = NULL;
      view->loan_last   = -1;
      /* The conversion copied the planes: the producer has them back */
      if (cpu && frame->abandon)
         frame->abandon(frame->owner, frame->done, frame->done_value);
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
}
/* METAL_MOVIE_FRAME_END */

/* Where a pushed frame lies in frame memory: the index of the buffer,
 * with the frame's byte offset in it, when @src at @pitch with the
 * view's size is inside one, on a texel and whole - the whole loan, a
 * window into it at its pitch (an overscan crop by offset; beetle-psx
 * does this), or a frame the threaded wrapper put there. -1 otherwise. */
static int metal_main_view_mem_find(metal_main_view_t *view, const void *src,
      NSUInteger pitch, NSUInteger *offset)
{
   int        i;
   uintptr_t  p   = (uintptr_t)src;
   NSUInteger bpp = RPixelFormatToBPP(view->format);
   NSUInteger w   = (NSUInteger)view->size.width;
   NSUInteger h   = (NSUInteger)view->size.height;

   if (!p || !bpp || !w || !h || (pitch % bpp) || pitch < w * bpp)
      return -1;
   for (i = 0; i < METAL_FRAME_MEM_MAX; i++)
   {
      uintptr_t  base;
      NSUInteger len, off;
      if (!view->mem[i])
         continue;
      base = (uintptr_t)view->mem[i].contents;
      len  = view->mem[i].length;
      if (p < base || p - base >= len)
         continue;
      off  = (NSUInteger)(p - base);
      if (     (off % bpp)
            || len - off < w * bpp
            || (len - off - w * bpp) / pitch < h - 1)
         return -1;
      *offset = off;
      return i;
   }
   return -1;
}

/* The threaded wrapper's frame buffers (frame_mem_alloc): shared
 * storage a frame is blitted out of where it lies */
static void *metal_main_view_mem_alloc(metal_main_view_t *view, size_t size,
      uintptr_t *ident)
{
   int i;
   if (!size)
      return NULL;
   for (i = 0; i < METAL_FRAME_MEM_MAX; i++)
      if (!view->mem[i])
         break;
   if (i == METAL_FRAME_MEM_MAX)
      return NULL;
   RARCH_STRUCT_ASSIGN(view->mem[i], RARCH_AUTORELEASE_R([view->context->device
         newBufferWithLength:size
                     options:MTLResourceStorageModeShared]));
   if (!view->mem[i])
      return NULL;
   RARCH_STRUCT_ASSIGN(view->mem_reader[i], nil);
   *ident = (uintptr_t)i + 1;
   return view->mem[i].contents;
}

/* Never waits: the last blit out of the buffer has completed */
static bool metal_main_view_mem_ready(metal_main_view_t *view, uintptr_t ident)
{
   NSUInteger i;
   if (!ident || ident > METAL_FRAME_MEM_MAX)
      return true;
   i = (NSUInteger)ident - 1;
   if (!view->mem_reader[i])
      return true;
   if (view->mem_reader[i].status < MTLCommandBufferStatusCompleted)
      return false;
   RARCH_STRUCT_ASSIGN(view->mem_reader[i], nil);
   return true;
}

/* A blit still queued holds the buffer through its command buffer */
static void metal_main_view_mem_free(metal_main_view_t *view, uintptr_t ident)
{
   NSUInteger i;
   if (!ident || ident > METAL_FRAME_MEM_MAX)
      return;
   i = (NSUInteger)ident - 1;
   RARCH_STRUCT_ASSIGN(view->mem_reader[i], nil);
   RARCH_STRUCT_ASSIGN(view->mem[i], nil);
   if (view->loan_last == (int)i)
      view->loan_last = -1;
}

/* Lend the core a framebuffer of the size it asks for, in the frame's
 * pixel format, at the tight pitch: three buffers of frame memory,
 * shared storage, so on Apple silicon the core writes the memory the
 * GPU reads, and a frame pushed from one needs one blit and no host
 * copy (metal_main_view_update_frame). Never the buffer the last frame was pushed
 * from, which the cached frame names, nor one a blit still reads; none
 * is waited for, and the core keeps its own buffer meanwhile. Declined
 * for a 10-bit source. A resize retires the cached frame first, as the
 * pointer it holds is into a buffer about to go. */
static bool metal_main_view_lend_framebuffer(metal_main_view_t *view,
      struct retro_framebuffer *fb)
{
   NSUInteger bpp, stride;
   unsigned   k;

   if (!fb->width || !fb->height)
      return false;
   switch (view->format)
   {
      case RPixelFormatBGRA8Unorm:
      case RPixelFormatBGRX8Unorm:
      case RPixelFormatB5G6R5Unorm:
         break;
      default:
         return false;
   }
   bpp    = RPixelFormatToBPP(view->format);
   stride = (NSUInteger)fb->width * bpp;

   if (     !view->loan_mem[0]
         || view->loan_width  != fb->width
         || view->loan_height != fb->height
         || view->loan_stride != stride)
   {
      uintptr_t ident;
      /* The cached frame may point into a buffer about to go */
      video_driver_cached_frame_retire();
      for (k = 0; k < METAL_LOAN_SLOTS; k++)
      {
         metal_main_view_mem_free(view, (uintptr_t)view->loan_mem[k]);
         view->loan_mem[k] = 0;
      }
      view->loan_width = view->loan_height = view->loan_stride = 0;
      for (k = 0; k < METAL_LOAN_SLOTS; k++)
      {
         ident = 0;
         if (!metal_main_view_mem_alloc(view, stride * fb->height, &ident))
         {
            unsigned j;
            for (j = 0; j < k; j++)
            {
               metal_main_view_mem_free(view, (uintptr_t)view->loan_mem[j]);
               view->loan_mem[j] = 0;
            }
            return false;
         }
         view->loan_mem[k] = (int)ident;
      }
      GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
      view->loan_width  = fb->width;
      view->loan_height = fb->height;
      view->loan_stride = stride;
   }

   for (k = 0; k < METAL_LOAN_SLOTS; k++)
   {
      unsigned s = (view->loan_next + k) % METAL_LOAN_SLOTS;
      int      i = view->loan_mem[s] - 1;
      if (     i != view->loan_last
            && metal_main_view_mem_ready(view, (uintptr_t)view->loan_mem[s]))
      {
         view->loan_next = (s + 1) % METAL_LOAN_SLOTS;
         fb->data         = view->mem[i].contents;
         fb->pitch        = stride;
         fb->format       = (view->format == RPixelFormatB5G6R5Unorm)
            ? RETRO_PIXEL_FORMAT_RGB565 : RETRO_PIXEL_FORMAT_XRGB8888;
         /* Shared storage is host-cached memory: the core may read it
          * back. */
         fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
         return true;
      }
   }
   return false;
}

/* METAL_FRAME_TEXTURE_BEGIN */
static void metal_main_view_init_texture(metal_main_view_t *view, texture_t *t,
      MTLTextureDescriptor *td)
{
   RARCH_STRUCT_ASSIGN(t->view, RARCH_AUTORELEASE_R([view->context->device newTextureWithDescriptor:td]));
   t->size_data.x = td.width;
   t->size_data.y = td.height;
   t->size_data.z = 1.0f / td.width;
   t->size_data.w = 1.0f / td.height;
}
/* METAL_FRAME_TEXTURE_END */

static void metal_main_view_draw_with_encoder(metal_main_view_t *view,
      id<MTLRenderCommandEncoder> rce)
{
   if (view->texture)
   {
      [rce setViewport:view->engine.frame.viewport];
      [rce setVertexBytes:&view->v length:sizeof(view->v) atIndex:BufferIndexPositions];
      [rce setFragmentTexture:view->texture atIndex:TextureIndexColor];
      [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
   }
}

/* The frame made ready to be drawn from, without the preset */
static void metal_main_view_prepare_frame(metal_main_view_t *view)
{
   RARCH_STRUCT_ASSIGN(view->texture, view->engine.frame.texture[0].view);
}

static void metal_main_view_draw(metal_main_view_t *view)
{
   metal_main_view_prepare_frame(view);

   if (!view->shader || view->shader->passes == 0)
      return;

   metal_engine_feedback_swap(&view->engine);
   RARCH_STRUCT_ASSIGN(view->texture, metal_main_view_chain_render(view, &view->engine,
         YES));

   if (view->texture)
      view->draw_state = ViewDrawStateAll;
   else
      view->draw_state = ViewDrawStateContext;
}

static void metal_engine_feedback_swap(engine_t *e)
{
   size_t i;
   for (i = 0; i < e->shader->passes; i++)
   {
      if (metal_engine_feedback(e, (unsigned)i))
      {
         texture_t tmp      = e->pass[i].feedback;
         e->pass[i].feedback = e->pass[i].rt;
         e->pass[i].rt       = tmp;
      }
   }
}

/* Pass @i of @e on @rce: its pipeline, constants, textures and quad */
static BOOL metal_main_view_chain_bind(metal_main_view_t *view, engine_t *e,
      size_t i, id<MTLRenderCommandEncoder> rce)
{
   int j;
   const HDRUniforms *hdr = &view->context->hdr_uniforms;
   __unsafe_unretained id<MTLTexture> textures[SLANG_NUM_BINDINGS] = {NULL};
   id<MTLSamplerState> samplers[SLANG_NUM_BINDINGS] = {NULL};

   if (!rce)
      return NO;
   [rce setRenderPipelineState:e->pass[i]._state];

   rce.label = e->pass[i]._state.label;

   e->pass[i].frame_count = (uint32_t)view->frame_count;
   if (e->shader->pass[i].frame_count_mod)
      e->pass[i].frame_count %= e->shader->pass[i].frame_count_mod;
   /* Not modulo'd: SwapCount counts what the display was shown */
   e->pass[i].swap_count       = (uint32_t)view->swap_count;
   e->pass[i].total_subframes  = view->total_subframes;
   e->pass[i].current_subframe = view->current_subframe;
   e->pass[i].hdr_mode = view->context->hdr_active_output_mode;
   e->pass[i].passthrough = e->pass[i].hdr_mode
      && (view->shader_emits_hdr10 || view->shader_emits_hdr16) ? 1 : 0;
   e->pass[i].enable_hdr = e->pass[i].hdr_mode ? 1.0f : 0.0f;
   e->pass[i].paper_white_nits = e->pass[i].hdr_mode
      ? view->hdr_paper_white_nits : 0.0f;
   e->pass[i].peak_nits = e->pass[i].hdr_mode
      ? view->hdr_peak_nits : 0.0f;
   e->pass[i].inverse_tonemap = e->pass[i].hdr_mode && hdr
      ? hdr->InverseTonemap : 0.0f;
   e->pass[i].hdr10 = e->pass[i].hdr_mode && hdr
      ? hdr->HDR10 : 0.0f;
   e->pass[i].scanlines = e->pass[i].hdr_mode && hdr
      ? hdr->Scanlines : 0.0f;
   e->pass[i].subpixel_layout = e->pass[i].hdr_mode && hdr
      ? hdr->SubpixelLayout : 0;
   e->pass[i].expand_gamut = e->pass[i].hdr_mode
      ? view->hdr_expand_gamut : 0;

#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed())
      e->pass[i].frame_direction = -1;
   else
#else
   e->pass[i].frame_direction    = 1;
#endif
   e->pass[i].frame_time_delta   = (uint32_t)video_driver_get_frame_time_delta_usec();
   e->pass[i].original_fps       = video_driver_get_original_fps();
   e->pass[i].rotation           = retroarch_get_rotation();
   e->pass[i].core_aspect        = video_driver_get_core_aspect();

   /* OriginalAspectRotated: return 1 / aspect for 90 and 270 rotated content */
   int rot                       = retroarch_get_rotation();
   float core_aspect_rot         = video_driver_get_core_aspect();
   if (rot == 1 || rot == 3)
      core_aspect_rot            = 1 / core_aspect_rot;
   e->pass[i].core_aspect_rot    = core_aspect_rot;
   if (e->media)
   {
      const texture_t *original = metal_history_texture(e, 0);
      e->pass[i].rotation = 0;
      e->pass[i].frame_direction = 1;
      e->pass[i].total_subframes = e->pass[i].current_subframe = 1;
      e->pass[i].core_aspect = original->size_data.x
         / original->size_data.y;
      e->pass[i].core_aspect_rot = e->pass[i].core_aspect;
   }

   const float *sensors = e->pass[i].semantics.reads_sensors
      ? input_driver_sensor_snapshot_borrow(view->frame_count) : NULL;
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      id<MTLBuffer> buffer      = e->pass[i].buffers[j];
      cbuffer_sem_t *buffer_sem = &e->pass[i].semantics.cbuffers[j];

      if (buffer_sem->size && buffer_sem->stage_mask && buffer_sem->uniforms)
      {
         void             *data = buffer.contents;
         uniform_sem_t *uniform = buffer_sem->uniforms;

         if (!data || buffer.length < buffer_sem->size)
            return NO;
         while (uniform->size)
         {
            if (uniform->param)
            {
               float v = video_shader_param_get(uniform->param);
               memcpy((uint8_t *)data + uniform->offset, &v, sizeof(v));
            }
            else if (uniform->sensor)
               memcpy((uint8_t *)data + uniform->offset,
                     sensors + uniform->sensor - 1, uniform->size);
            else if (uniform->data)
               memcpy((uint8_t *)data + uniform->offset, metal_history_data(e, uniform->data), uniform->size);
            uniform++;
         }

         if (!metal_bind_slang_constants(rce, view->context,
                  buffer_sem, buffer))
            return NO;
      }
   }

   texture_sem_t *texture_sem = e->pass[i].semantics.textures;
   while (texture_sem->stage_mask)
   {
      int binding        = texture_sem->binding;
      id<MTLTexture> tex = (__bridge id<MTLTexture>)*(void **)metal_history_data(e, texture_sem->texture_data);
      textures[binding]  = tex;

      /* an own chain's passes that set no filter take its view's */
      samplers[binding]  = view->samplers[
         e->lent && texture_sem->filter == RARCH_FILTER_UNSPEC
         ? e->unspec : texture_sem->filter][texture_sem->wrap][tex.mipmapLevelCount > 1 ? 1 : 0];
      texture_sem++;
   }

   [rce setFragmentTextures:textures withRange:NSMakeRange(0, SLANG_NUM_BINDINGS)];
   [rce setFragmentSamplerStates:samplers withRange:NSMakeRange(0, SLANG_NUM_BINDINGS)];
   [rce setVertexBytes:view->vertex length:sizeof(view->vertex) atIndex:4];
   return YES;
}

/* @e's passes drawn, each into its render target; a last pass that has
 * none into the frame's encoder with @toBackBuffer, else left to the
 * caller. Returns the last pass's render target, nil for none. */
static id<MTLTexture> metal_main_view_chain_render(metal_main_view_t *view,
      engine_t *e, BOOL toBackBuffer)
{
   size_t i;
   id<MTLCommandBuffer> cb = metal_context_blit_command_buffer(view->context);

   e->frame.valid = false;
   for (i = 0; i < e->shader->passes; i++)
   {
      id<MTLRenderCommandEncoder> rce = nil;
      BOOL backBuffer                 = (e->pass[i].rt.view == nil);

      if (backBuffer)
      {
         if (!toBackBuffer)
            break;
         rce = metal_context_rce(view->context);
      }
      else
         rce = metal_context_pass_into(view->context, e->pass[i].rt.view,
               MTLLoadActionDontCare, view->context->clear_color, cb);

      if (!metal_main_view_chain_bind(view, e, i, rce))
      {
         if (!backBuffer)
            [rce endEncoding];
         return nil;
      }

      if (backBuffer)
         [rce setViewport:e->frame.viewport];
      else
         [rce setViewport:e->pass[i].viewport];

      [rce drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];

      if (!backBuffer)
      {
         [rce endEncoding];

         if (e->pass[i].rt.view.mipmapLevelCount > 1)
         {
            id<MTLBlitCommandEncoder> bce = [cb blitCommandEncoder];
            [bce generateMipmapsForTexture:(e->pass[i].rt.view)];
            [bce endEncoding];
            bce = nil;
         }
      }
   }

   e->frame.valid = true;
   return e->pass[e->shader->passes - 1].rt.view;
}

static void metal_main_view_update_render_targets(metal_main_view_t *view)
{
   if (!view->shader || !view->resize_render_targets)
      return;

   metal_main_view_chain_targets(view, &view->engine, (NSUInteger)view->size.width,
         (NSUInteger)view->size.height, view->viewport->dims, view->hdr_enabled);

   view->resize_render_targets = NO;
}

/* @e's render targets for a frame of @width x @height drawn at
 * @vp_dims, the last pass's for HDR output with @hdr */
static void metal_main_view_chain_targets(metal_main_view_t *view, engine_t *e,
      NSUInteger width, NSUInteger height, unsigned vp_dims, BOOL hdr)
{
   size_t i;
   NSUInteger src_w = width;
   NSUInteger src_h = height;

   /* Release existing targets */
   for (i = 0; i < e->shader->passes; i++)
   {
      RARCH_STRUCT_ASSIGN(e->pass[i].rt.view, nil);
      RARCH_STRUCT_ASSIGN(e->pass[i].feedback.view, nil);
      memset(&e->pass[i].rt, 0, sizeof(e->pass[i].rt));
      memset(&e->pass[i].feedback, 0, sizeof(e->pass[i].feedback));
   }

   e->mvp_last_pass = view->context->uniforms_no_rotate.projectionMatrix;
   int rot = e->media ? 0 : retroarch_get_rotation();

   width  = src_w;
   height = src_h;

   for (i = 0; i < e->shader->passes; i++)
   {
      const struct video_shader_pass *shader_pass = &e->shader->pass[i];

      if (shader_pass->fbo.flags & FBO_SCALE_FLAG_VALID)
      {
         switch (shader_pass->fbo.type_x)
         {
            case RARCH_SCALE_INPUT:
               width *= shader_pass->fbo.scale_x;
               break;

            case RARCH_SCALE_VIEWPORT:
               width = (NSUInteger)((rot % 2 ? VIDEO_SCALE_H(vp_dims) : VIDEO_SCALE_W(vp_dims)) * shader_pass->fbo.scale_x);
               break;

            case RARCH_SCALE_ABSOLUTE:
               width = shader_pass->fbo.abs_x;
               break;

            case RARCH_SCALE_ORIGINAL:
               width = (NSUInteger)(src_w * shader_pass->fbo.scale_x);
               break;

            default:
               break;
         }

         if (!width)
            width = VIDEO_SCALE_W(vp_dims);

         switch (shader_pass->fbo.type_y)
         {
            case RARCH_SCALE_INPUT:
               height *= shader_pass->fbo.scale_y;
               break;

            case RARCH_SCALE_VIEWPORT:
               height = (NSUInteger)((rot % 2 ? VIDEO_SCALE_W(vp_dims) : VIDEO_SCALE_H(vp_dims)) * shader_pass->fbo.scale_y);
               break;

            case RARCH_SCALE_ABSOLUTE:
               height = shader_pass->fbo.abs_y;
               break;

            case RARCH_SCALE_ORIGINAL:
               height = (NSUInteger)(src_h * shader_pass->fbo.scale_y);
               break;

            default:
               break;
         }

         if (!height)
            height = VIDEO_SCALE_H(vp_dims);
      }
      else if (i == (e->shader->passes - 1))
      {
         width  = rot % 2 ? VIDEO_SCALE_H(vp_dims) : VIDEO_SCALE_W(vp_dims);
         height = rot % 2 ? VIDEO_SCALE_W(vp_dims) : VIDEO_SCALE_H(vp_dims);
      }

      /* Updating framebuffer size */

      MTLPixelFormat fmt = SelectOptimalPixelFormat(glslang_format_to_metal(e->pass[i].semantics.format));
      /* When HDR is on, the last pass needs an explicit RT (the HDR
       * composite pass will later sample from it).  Force allocation
       * regardless of dimension/format match to the viewport.
       * We still honour the shader's semantics.format for LAST pass if
       * it's an explicit HDR format (RGBA16F or RGB10A2 == HDR10 PQ),
       * otherwise RGBA16F gives comfortable precision for the composite. */
      BOOL lastPass = (i == (e->shader->passes - 1));
      BOOL forceAllocForHDR = NO;
      if (lastPass && hdr)
      {
         forceAllocForHDR = YES;
         /* Must match the attachment format metal_load_process_pass picks, which
          * only honours an HDR format the shader declared itself.  A
          * format derived from preset FBO flags is not an HDR encode, so
          * the composite input stays RGBA16F for it. */
         if (!(   e->pass[i].semantics.explicit_format
               && (   fmt == MTLPixelFormatRGBA16Float
                   || fmt == MTLPixelFormatRGB10A2Unorm)))
            fmt = MTLPixelFormatRGBA16Float;
      }

      if (   (!lastPass)
          || forceAllocForHDR
          || metal_engine_feedback(e, (unsigned)i)
          || (width  != VIDEO_SCALE_W(vp_dims))
          || (height != VIDEO_SCALE_H(vp_dims))
          || fmt != MTLPixelFormatBGRA8Unorm)
      {
         e->pass[i].viewport.width  = width;
         e->pass[i].viewport.height = height;
         e->pass[i].viewport.znear  = 0.0;
         e->pass[i].viewport.zfar   = 1.0;

         bool useMipMap = false;
         if (!lastPass)
         {
           /* mipmap refers to the input of the pass */
            const struct video_shader_pass *nextPass = &e->shader->pass[i + 1];
            if (nextPass && nextPass->mipmap)
               useMipMap = true;
         }

         MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:fmt width:width height:height mipmapped:(useMipMap ? YES : NO)];
         td.storageMode = MTLStorageModePrivate;
         td.usage       = MTLTextureUsageShaderRead
                        | MTLTextureUsageRenderTarget;

         if (useMipMap)
            td.mipmapLevelCount = metal_mip_levels((unsigned)width, (unsigned)height);

         metal_main_view_init_texture(view, &e->pass[i].rt, td);

         if (metal_engine_feedback(e, (unsigned)i))
            metal_main_view_init_texture(view, &e->pass[i].feedback, td);
      }
      else
      {
         if (rot % 2)
         {
             NSUInteger tmp = width;
             width = height;
             height = tmp;
         }

         e->mvp_last_pass = view->context->uniforms.projectionMatrix;
         e->pass[i].rt.size_data.x = width;
         e->pass[i].rt.size_data.y = height;
         e->pass[i].rt.size_data.z = 1.0f / width;
         e->pass[i].rt.size_data.w = 1.0f / height;
      }
   }
}


static unsigned metal_main_view_viewer_output_mode(metal_main_view_t *view)
{
   enum glslang_format format = SLANG_FORMAT_UNKNOWN;
   if (!view->shader || !view->shader->passes) return 0;
   const pass_semantics_t *last = &view->engine.pass[view->shader->passes - 1].semantics;
   if (last->explicit_format) format = last->format;
   format = glslang_hdr_output_encoding(view->shader, format);
   return format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32 ? 1
      : format == SLANG_FORMAT_R16G16B16A16_SFLOAT ? 2 : 0;
}

/* Whether each pass that reads the frame has its viewer's pipeline; one
 * that does not draws with its own */
static BOOL metal_main_view_has_viewer_shader(metal_main_view_t *view)
{
   unsigned i;
   if (!view->shader || !view->shader->passes)
      return NO;
   for (i = 0; i < view->shader->passes; i++)
      if (     view->engine.pass[i]._viewerState == nil
            && view->engine.pass[i].semantics.reads_frame)
         return NO;
   return YES;
}

/* A view's chain: the main chain's pipelines and lookup textures,
 * referenced, with semantics that read this chain's own values and
 * textures - where the main chain's point into it, these point at the
 * same place in the copy - and constant buffers, render targets and
 * history of its own. The preset is the main chain's, so its parameters
 * are the ones edited. NULL when it can't be made. */
static metal_view_chain_t *metal_main_view_chain_new(metal_main_view_t *view)
{
   return metal_main_view_chain_new_media(view, NO);
}

/* Such a chain of @from's: a template's, of a screen's own preset, read
 * that preset and the template's lent state */
static metal_view_chain_t *metal_main_view_chain_from(metal_main_view_t *view,
      engine_t *from, BOOL media)
{
   size_t i;
   int j;
   const char *lo = (const char *)from;
   const char *hi = lo + sizeof(*from);
   metal_view_chain_t *c;
   unsigned history = media && from->shader && metal_engine_history(from)
      ? metal_engine_history(from) + 1 : 0;
   if (!from->shader || !from->shader->passes)
      return NULL;
   if (!(c = (metal_view_chain_t *)calloc(1, sizeof(*c) + history * 2 * sizeof(unsigned))))
      return NULL;
   gfx_media_history_ring_init(&c->history_ring, (unsigned*)(c + 1), history);
   if (history) c->engine.history_ring = &c->history_ring;
#define METAL_REBASE(ptr) (((const char *)(ptr) >= lo && (const char *)(ptr) < hi) \
      ? (void *)((char *)&c->engine + ((const char *)(ptr) - lo)) : (void *)(ptr))

   c->engine.mvp    = from->mvp;
   c->engine.shader = from->shader;
   c->engine.lent   = from->lent;
   for (i = 0; i < from->shader->luts; i++)
   {
      RARCH_STRUCT_ASSIGN(c->engine.luts[i].view, from->luts[i].view);
      c->engine.luts[i].size_data = from->luts[i].size_data;
   }
   for (i = 0; i < from->shader->passes; i++)
   {
      const pass_semantics_t *sp = media && from->pass[i]._viewerState
         ? &from->pass[i].viewer_semantics : &from->pass[i].semantics;
      pass_semantics_t       *dp = &c->engine.pass[i].semantics;
      RARCH_STRUCT_ASSIGN(c->engine.pass[i]._state, media && from->pass[i]._viewerState
            ? from->pass[i]._viewerState : from->pass[i]._state);
      *dp          = *sp;
      dp->textures = NULL;
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         dp->cbuffers[j].uniforms = NULL;
      if (sp->textures)
      {
         int k;
         int n = sp->texture_count + 1;
         if (!(dp->textures = (texture_sem_t *)malloc(n * sizeof(*dp->textures))))
            goto error;
         memcpy(dp->textures, sp->textures, n * sizeof(*dp->textures));
         for (k = 0; k < n; k++)
            dp->textures[k].texture_data = METAL_REBASE(dp->textures[k].texture_data);
      }
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         const cbuffer_sem_t *sb = &sp->cbuffers[j];
         if (sb->uniforms)
         {
            int k;
            int n            = sb->uniform_count + 1;
            uniform_sem_t *u = (uniform_sem_t *)malloc(n * sizeof(*u));
            if (!u)
               goto error;
            memcpy(u, sb->uniforms, n * sizeof(*u));
            for (k = 0; k < n; k++)
               u[k].data = METAL_REBASE(u[k].data);
            dp->cbuffers[j].uniforms = u;
         }
         if (sb->size)
         {
            id<MTLBuffer> buf = RARCH_AUTORELEASE_R([view->context->device
                  newBufferWithLength:sb->size
                  options:PLATFORM_METAL_RESOURCE_STORAGE_MODE]);
            if (!buf)
               goto error;
            RARCH_STRUCT_ASSIGN(c->engine.pass[i].buffers[j], buf);
         }
      }
   }
#undef METAL_REBASE
   return c;

error:
   metal_view_chain_free(c);
   return NULL;
}

static metal_view_chain_t *metal_main_view_chain_new_media(metal_main_view_t *view,
      BOOL media)
{
   return metal_main_view_chain_from(view, &view->engine, media);
}

/* A view's chain of template @tpl's, as metal_main_view_chain_new's is of the main
 * chain's */
static metal_view_chain_t *metal_main_view_chain_new_of(metal_main_view_t *view,
      metal_view_chain_t *tpl)
{
   return metal_main_view_chain_from(view, &tpl->engine, NO);
}

static void metal_view_chain_free(metal_view_chain_t *c)
{
   int i, j;
   if (!c)
      return;
   input_driver_shader_sensors_sync(&c->sensor_readers, 0);
   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      RARCH_STRUCT_ASSIGN(c->engine.pass[i].rt.view, nil);
      RARCH_STRUCT_ASSIGN(c->engine.pass[i].feedback.view, nil);
      RARCH_STRUCT_ASSIGN(c->engine.pass[i]._state, nil);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         RARCH_STRUCT_ASSIGN(c->engine.pass[i].buffers[j], nil);
         free(c->engine.pass[i].semantics.cbuffers[j].uniforms);
      }
      free(c->engine.pass[i].semantics.textures);
   }
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      RARCH_STRUCT_ASSIGN(c->engine.luts[i].view, nil);
   for (i = 0; i < GFX_MAX_FRAME_HISTORY + 1; i++)
      RARCH_STRUCT_ASSIGN(c->engine.frame.texture[i].view, nil);
   free(c);
}

/* View @v's chain made ready and its passes drawn into their render
 * targets, but for a last pass that draws into each placement: the view
 * put into the chain's history, behind the history the preset keeps for
 * a @fresh frame - written straight out of a frame metal_main_view_defer_frame put
 * off, else copied out of the frame. @vp_dims is the size its first
 * placement is drawn at; an own chain's passes that set no filter
 * sample nearest with @nearest. */
static void metal_main_view_chain_render_view(metal_main_view_t *view,
      metal_view_chain_t *c, const struct retro_video_view *v,
      unsigned vp_dims, bool fresh, bool nearest)
{
   c->engine.unspec = nearest ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR;
   metal_main_view_chain_render_external(view, c, nil, v, vp_dims, fresh);
}

static void metal_main_view_chain_render_external(metal_main_view_t *view,
      metal_view_chain_t *c, id<MTLTexture> external,
      const struct retro_video_view *v, unsigned vp_dims, bool fresh)
{
   unsigned dims      = VIDEO_SCALE_PACK(v->width, v->height);
   id<MTLTexture> src = external ? external : view->engine.frame.texture[0].view;
   gfx_media_history_ring_t *history = external && metal_engine_history(&c->engine)
         && c->history_ring.count == metal_engine_history(&c->engine) + 1
      ? &c->history_ring : NULL;
   bool borrow;
   if (history && c->engine.history_ring != history)
      c->history_made = false;
   if (!history) c->history_ring.valid = false;
   c->engine.history_ring = history;
   c->engine.media = external != nil;
   borrow = history && c->media_owner && c->media_owner->_mediaBorrowable;
   if (borrow && !c->media_owner->_mediaTextureCount)
   {
      if (!c->media_owner->_mediaTextures)
         c->media_owner->_mediaTextures = (__typeof__(c->media_owner->_mediaTextures))calloc(GFX_MAX_FRAME_HISTORY + 2,
               sizeof(*c->media_owner->_mediaTextures));
      if (!c->media_owner->_mediaTextures) borrow = false;
      else
      {
         RARCH_STRUCT_ASSIGN(c->media_owner->_mediaTextures[0], src);
         c->media_owner->_mediaTextureCount = 1;
      }
   }
   if (c->history_borrowed != borrow) c->history_made = false;
   c->history_borrowed = borrow;
   if (external)
      for (unsigned i = 0; i < c->engine.shader->passes; i++)
         hdr_viewer_colour_rows(c->engine.pass[i].viewer_colour_rows,
               view->context->hdr_enabled && external.pixelFormat == MTLPixelFormatRGBA16Float,
               view->shader_emits_hdr10 || view->shader_emits_hdr16 ? view->hdr_paper_white_nits : metal_context_hdr_menu_nits(view->context),
               view->hdr_expand_gamut);

   c->engine.frame.valid = false;
   if (external && !metal_engine_history(&c->engine))
   {
      RARCH_STRUCT_ASSIGN(c->engine.frame.texture[0].view, external);
      c->engine.frame.texture[0].size_data.x = v->width;
      c->engine.frame.texture[0].size_data.y = v->height;
      c->engine.frame.texture[0].size_data.z = 1.0f / v->width;
      c->engine.frame.texture[0].size_data.w = 1.0f / v->height;
      c->history_made = true;
   }
   else if (src && (fresh || !c->history_made))
   {
      unsigned k;
      unsigned n                     = metal_engine_history(&c->engine) + 1;
      id<MTLTexture> front           = c->engine.frame.texture[0].view;
      id<MTLBlitCommandEncoder> bce;
      texture_t *destination = &c->engine.frame.texture[0];
      unsigned slot = 0;
      bool repeated = false;
      if (     !c->history_made
            || !front
            || front.width       != v->width
            || front.height      != v->height
            || front.pixelFormat != src.pixelFormat)
      {
         MTLTextureDescriptor *td = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:src.pixelFormat
            width:v->width height:v->height mipmapped:NO];
         /* Written by a 16-bit format's conversion too */
         td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
         td.storageMode = MTLStorageModePrivate;
         for (k = 0; k < n; k++)
            metal_main_view_init_texture(view, &c->engine.frame.texture[k], td);
         if (history)
            gfx_media_history_ring_init(history, history->order, n);
         c->history_made = true;
         if (c->media_history) c->media_history->copies = 0;
      }
      else if (fresh && n > 1 && !history)
      {
         texture_t tmp = c->engine.frame.texture[n - 1];
         for (k = n - 1; k > 0; k--)
            c->engine.frame.texture[k] = c->engine.frame.texture[k - 1];
         c->engine.frame.texture[0] = tmp;
      }
      if (history)
      {
         repeated = history->valid && !gfx_media_history_needed(c->media_history, 1);
         slot = gfx_media_history_ring_target(history, repeated);
         destination = &c->engine.frame.texture[slot];
         if (!destination->view)
         {
            c->history_made = false;
            if (c->media_history) c->media_history->copies = 0;
         }
      }
      if (destination->view && fresh && !external && view->pending_src)
      {
         NSUInteger at = (NSUInteger)v->y * view->pending_pitch
            + (NSUInteger)v->x * view->bpp;
         metal_main_view_write(view, (const uint8_t*)view->pending_src + at,
               view->pending_pitch, dims, view->pending_mem, view->pending_off + at,
               destination->view);
         if (!view->written_seen)
         {
            view->written_seen = true;
            RARCH_LOG("[Metal] Views' presets have each view of a software "
                  "frame written straight in.\n");
         }
      }
      else if (borrow && destination->view && !repeated)
      {
         /* The pool refuses writes to every texture still held here.
          * Logical aliases share this slot until the ring evicts them. */
         RARCH_STRUCT_ASSIGN(destination->view, src);
         destination->size_data.x = v->width;
         destination->size_data.y = v->height;
         destination->size_data.z = 1.0f / v->width;
         destination->size_data.w = 1.0f / v->height;
         gfx_media_history_written(c->media_history);
         gfx_media_history_ring_advance(history, slot);
      }
      else if (destination->view && !repeated
            && gfx_media_history_needed(c->media_history, history ? 1 : n))
      {
         bce = [metal_context_blit_command_buffer(view->context) blitCommandEncoder];
         [bce copyFromTexture:src
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(v->x, v->y, 0)
                   sourceSize:MTLSizeMake(v->width, v->height, 1)
                    toTexture:destination->view
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
         [bce endEncoding];
         if (bce)
         {
            gfx_media_history_written(c->media_history);
            if (history) gfx_media_history_ring_advance(history, slot);
         }
      }
      if (history && repeated)
         gfx_media_history_ring_advance(history, slot);
   }

   if (c->rt_frame_dims != dims || c->rt_vp_dims != vp_dims)
   {
      metal_main_view_chain_targets(view, &c->engine, v->width, v->height,
            vp_dims, (external && view->context->hdr_enabled));
      c->rt_frame_dims = dims;
      c->rt_vp_dims    = vp_dims;
   }
   c->engine.frame.output_size.x = VIDEO_SCALE_W(vp_dims);
   c->engine.frame.output_size.y = VIDEO_SCALE_H(vp_dims);
   c->engine.frame.output_size.z = 1.0f / VIDEO_SCALE_W(vp_dims);
   c->engine.frame.output_size.w = 1.0f / VIDEO_SCALE_H(vp_dims);

   if (!metal_history_texture(&c->engine, 0)->view)
      return;
   metal_engine_feedback_swap(&c->engine);
   metal_main_view_chain_render(view, &c->engine, NO);
}

/* The last pass's render target, or nil when the last pass draws into
 * each placement, bound by metal_main_view_chain_bind_last */
static id<MTLTexture> metal_view_chain_final(metal_view_chain_t *c)
{
   if (!c->engine.frame.valid)
      return nil;
   return c->engine.pass[c->engine.shader->passes - 1].rt.view;
}

static BOOL metal_main_view_chain_bind_last(metal_main_view_t *view,
      metal_view_chain_t *c, unsigned vp_dims,
      id<MTLRenderCommandEncoder> rce)
{
   BOOL bound;
   size_t last;
   float4_t out_size, vp_size;
   engine_t *e = &c->engine;

   if (!e->frame.valid)
      return NO;
   last     = e->shader->passes - 1;
   out_size = e->pass[last].rt.size_data;
   vp_size  = e->frame.output_size;
   /* This placement's OutputSize and FinalViewportSize, for this draw
    * only: the passes ran sized for the first placement */
   e->frame.output_size.x     = VIDEO_SCALE_W(vp_dims);
   e->frame.output_size.y     = VIDEO_SCALE_H(vp_dims);
   e->frame.output_size.z     = 1.0f / VIDEO_SCALE_W(vp_dims);
   e->frame.output_size.w     = 1.0f / VIDEO_SCALE_H(vp_dims);
   e->pass[last].rt.size_data = e->frame.output_size;
   if (!e->media && retroarch_get_rotation() % 2)
   {
      e->pass[last].rt.size_data.x = e->frame.output_size.y;
      e->pass[last].rt.size_data.y = e->frame.output_size.x;
      e->pass[last].rt.size_data.z = e->frame.output_size.w;
      e->pass[last].rt.size_data.w = e->frame.output_size.z;
   }
   bound = metal_main_view_chain_bind(view, e, last, rce);
   e->pass[last].rt.size_data = out_size;
   e->frame.output_size       = vp_size;
   return bound;
}

static void metal_main_view_free_shader(metal_main_view_t *view,
      struct video_shader *shader)
{
   int i;
   if (!shader)
      return;

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      int j;
      RARCH_STRUCT_ASSIGN(view->engine.pass[i].rt.view, nil);
      RARCH_STRUCT_ASSIGN(view->engine.pass[i].feedback.view, nil);
      memset(&view->engine.pass[i].rt, 0, sizeof(view->engine.pass[i].rt));
      memset(&view->engine.pass[i].feedback, 0, sizeof(view->engine.pass[i].feedback));

      RARCH_STRUCT_ASSIGN(view->engine.pass[i]._state, nil);
      RARCH_STRUCT_ASSIGN(view->engine.pass[i]._viewerState, nil);
      free(view->engine.pass[i].semantics.textures);
      free(view->engine.pass[i].viewer_semantics.textures);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         free(view->engine.pass[i].semantics.cbuffers[j].uniforms);
         free(view->engine.pass[i].viewer_semantics.cbuffers[j].uniforms);
      }
      memset(&view->engine.pass[i].semantics, 0, sizeof(view->engine.pass[i].semantics));
      memset(&view->engine.pass[i].viewer_semantics, 0, sizeof(view->engine.pass[i].viewer_semantics));

      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         RARCH_STRUCT_ASSIGN(view->engine.pass[i].buffers[j], nil);
      }
   }

   for (i = 0; i < GFX_MAX_TEXTURES; i++)
   {
      RARCH_STRUCT_ASSIGN(view->engine.luts[i].view, nil);
   }
   metal_sensor_readers_sync(&view->engine, &view->sensor_readers);

   slang_lent_free(view->viewer_lent);
   view->viewer_lent   = NULL;
   view->viewer_wanted = false;
   view->viewer_tried  = false;
   free(shader);
}

static unsigned metal_mip_levels(unsigned _width, unsigned _height)
{
   unsigned levels = 0;
   unsigned size = _width > _height ? _width : _height;
   if (!size)
      size = 1;
   
   while(size)
   {
      size >>= 1;
      levels++;
   }
   return levels;
}

#if defined(HAVE_RSLC) && !TARGET_OS_SIMULATOR \
   && !(defined(TARGET_OS_MACCATALYST) && TARGET_OS_MACCATALYST)
#define METAL_HAVE_AIR
#endif

/* Whether Metal takes passes as its own binary. Refused for the rest of
 * the session by the first library or pipeline it turns down: every pass
 * after it goes the way of the source. */
enum { METAL_AIR_UNKNOWN = 0, METAL_AIR_TAKEN, METAL_AIR_REFUSED };
static __attribute__((unused)) retro_atomic_int_t metal_air_state;

#ifdef METAL_HAVE_AIR
#if TARGET_OS_OSX
#define METAL_AIR_TARGET RSLC_AIR_MACOS
#else
#define METAL_AIR_TARGET RSLC_AIR_IOS
#endif


/* Whether presets' passes are given to Metal as its own binary, which
 * rslc makes, rather than as source for its compiler: most of a pass's
 * load is that compiler's. The binary is for macOS 10.13, iOS 11;
 * RETROARCH_METAL_AIR=0 has every pass be source, to tell a fault of
 * the binary's from one of the preset's. */
static bool metal_air_wanted(void)
{
   const char *want;
   if (     retro_atomic_load_acquire_int(&metal_air_state) == METAL_AIR_REFUSED
         || metal_msl_version() < 20000)
      return false;
   want = getenv("RETROARCH_METAL_AIR");
   return !want || want[0] != '0' || want[1];
}

/* The entry point of the .metallib in @air, whose reference is taken:
 * Metal reads the bytes where they are and drops it when done. */
static id<MTLFunction> metal_air_function(id<MTLDevice> device,
      struct slang_blob *air)
{
   NSError *err         = nil;
   id<MTLLibrary> lib   = nil;
   id<MTLFunction> func = nil;
   dispatch_data_t data = dispatch_data_create(air->words,
         air->nwords * sizeof(*air->words),
         dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0),
         ^{ slang_blob_unref(air); });
   if (!data)
      return nil;
   lib = RARCH_AUTORELEASE_R([device newLibraryWithData:data error:&err]);
#if !__has_feature(objc_arc)
   dispatch_release(data);
#endif
   if (lib)
      func = RARCH_AUTORELEASE_R([lib newFunctionWithName:@"main0"]);
   if (!func)
      RARCH_WARN("[Metal] A pass's binary was refused: %s.\n",
            err ? err.localizedDescription.UTF8String : "no main0 in it");
   return func;
}

#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* What slang_process() allocated in @sem */
static void metal_pass_semantics_clear(pass_semantics_t *sem)
{
   unsigned i;
   free(sem->textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      free(sem->cbuffers[i].uniforms);
   /* a stage's binary no library was made of */
   for (i = 0; i < 2; i++)
      if (sem->air[i])
         slang_blob_unref(sem->air[i]);
   memset(sem, 0, sizeof(*sem));
}

/* METAL_PRESET_LOAD_BEGIN */
/* A pass on its way into a chain: what the load's step made of its
 * source, then the objects its build made of that. [0] is the pass, [1]
 * its variant with the viewer's colours. Its objects are owned through
 * RARCH_STRUCT_ASSIGN and moved to the chain. */
typedef struct metal_pass_build
{
   pass_semantics_t sem[2];
   char            *src[2][2];  /* vertex, fragment; no source for a binary */
   char            *path;
   __unsafe_unretained id<MTLRenderPipelineState> state[2];
   __unsafe_unretained id<MTLBuffer> buffers[SLANG_CBUFFER_MAX];
   MTLPixelFormat   format;
   unsigned         first;      /* 1: the chain has the pass itself */
   unsigned         variants;
   bool             save_msl;   /* its source is written next to its file */
   bool             refused;    /* Metal turned its binary down */
} metal_pass_build_t;

/* A preset being built beside the chain on screen. The step processes a
 * pass, and a task of its own has Metal make its objects, several at
 * once; the finalizing step moves them into the chain. The load and
 * each build hold a reference. */
typedef struct metal_load
{
   retro_atomic_int_t   refs;
   retro_atomic_int_t   building;
   retro_atomic_int_t   failed;  /* a build failed, or the load ended */
   __unsafe_unretained id<MTLDevice> device;
   struct video_shader *shader;  /* the load's, or NULL for a screen's */
   metal_view_chain_t  *tpl;     /* a screen's: the template it builds */
   void                *include_cache;   /* the step's load's */
   struct slang_text_target text; /* what the steps want of a pass */
   bool                 here;    /* no tasks: its caller waits for it */
   bool                 viewer;  /* the passes' variants are built too */
   slang_lent_t        *viewer_lent; /* or they alone, for the chain on
                                      * screen, its preset only read */
   BOOL                 emits_hdr10;
   BOOL                 emits_hdr16;
   metal_pass_build_t   pass[GFX_MAX_SHADERS];
   texture_t            luts[GFX_MAX_TEXTURES];
} metal_load_t;

static void metal_pass_build_clear(metal_pass_build_t *p)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      metal_pass_semantics_clear(&p->sem[i]);
      free(p->src[i][0]);
      free(p->src[i][1]);
      RARCH_STRUCT_ASSIGN(p->state[i], nil);
   }
   for (i = 0; i < SLANG_CBUFFER_MAX; i++)
      RARCH_STRUCT_ASSIGN(p->buffers[i], nil);
   free(p->path);
   memset(p, 0, sizeof(*p));
}

/* The stage of pass @p's variant @v as a function: of its binary, or of
 * its source compiled. nil when Metal won't have it. */
static id<MTLFunction> metal_pass_function(id<MTLDevice> device,
      metal_pass_build_t *p, unsigned v, unsigned stage)
{
   NSError *err       = nil;
   id<MTLLibrary> lib = nil;
#ifdef METAL_HAVE_AIR
   struct slang_blob *air = p->sem[v].air[stage];
   if (air)
   {
      p->sem[v].air[stage] = NULL;
      return metal_air_function(device, air);
   }
#endif
   if (!p->src[v][stage])
      return nil;
   lib = RARCH_AUTORELEASE_R([device
         newLibraryWithSource:[NSString stringWithUTF8String:p->src[v][stage]]
                      options:nil error:&err]);
   if (!lib)
   {
      RARCH_ERR("[Metal] Unable to compile %s shader: %s.\n",
            stage ? "fragment" : "vertex",
            err ? err.localizedDescription.UTF8String : "no reason given");
      return nil;
   }
#if DEBUG
   if (err)
      RARCH_WARN("[Metal] Warnings compiling %s shader: %s.\n",
            stage ? "fragment" : "vertex",
            err.localizedDescription.UTF8String);
#endif
   return RARCH_AUTORELEASE_R([lib newFunctionWithName:@"main0"]);
}

/* Pass @p's sources of variant @v written next to its file */
static void metal_pass_save_source(const metal_pass_build_t *p, unsigned v)
{
   unsigned i;
   NSString *base = [[NSString stringWithUTF8String:p->path]
         stringByDeletingPathExtension];
   for (i = 0; i < 2; i++)
   {
      NSError *err = nil;
      if (!p->src[v][i])
         continue;
      [[NSString stringWithUTF8String:p->src[v][i]]
            writeToFile:[base stringByAppendingPathExtension:
                  i ? @"fs.metal" : @"vs.metal"]
             atomically:NO
               encoding:NSStringEncodingConversionAllowLossy
                  error:&err];
      if (err)
         RARCH_ERR("[Metal] Unable to save %s shader source: %s.\n",
               i ? "fragment" : "vertex", err.localizedDescription.UTF8String);
   }
}

/* The viewer draws with pass @i's own pipeline then */
static void metal_pass_drop_viewer(metal_pass_build_t *p, unsigned i)
{
   RARCH_WARN("[Metal] Pass %u can't convert a viewer's HDR picture.\n", i);
   metal_pass_semantics_clear(&p->sem[1]);
   free(p->src[1][0]);
   free(p->src[1][1]);
   p->src[1][0] = NULL;
   p->src[1][1] = NULL;
   p->variants  = 1;
}

/* Pass @i's pipelines and constant buffers made, on whichever thread:
 * all it reads was written before the handoff, and nothing else writes
 * it until the build is through. False with @p->refused set where only
 * its binary was turned down: from source it can still be made. */
static bool metal_pass_build_objects(id<MTLDevice> device,
      metal_pass_build_t *p, unsigned i)
{
   unsigned v, j;
   for (v = p->first; v < p->variants; v++)
   {
      NSError *err                     = nil;
      NSString *file                   = [NSString stringWithUTF8String:p->path];
      id<MTLRenderPipelineState> state = nil;
      bool air                         = p->sem[v].air[0] && p->sem[v].air[1];
#ifdef DEBUG
      bool save_msl                    = p->save_msl;
#else
      bool save_msl                    = false;
#endif
      MTLVertexDescriptor *vd          = RARCH_AUTORELEASE_R([MTLVertexDescriptor new]);
      MTLRenderPipelineDescriptor *psd = RARCH_AUTORELEASE_R([MTLRenderPipelineDescriptor new]);
      MTLRenderPipelineColorAttachmentDescriptor *ca = psd.colorAttachments[0];

      vd.attributes[0].offset        = offsetof(VertexSlang, position);
      vd.attributes[0].format        = MTLVertexFormatFloat4;
      vd.attributes[0].bufferIndex   = 4;
      vd.attributes[1].offset        = offsetof(VertexSlang, texCoord);
      vd.attributes[1].format        = MTLVertexFormatFloat2;
      vd.attributes[1].bufferIndex   = 4;
      vd.layouts[4].stride           = sizeof(VertexSlang);
      vd.layouts[4].stepFunction     = MTLVertexStepFunctionPerVertex;

      /* The file's name, for the pass that draws with it as well */
      psd.label = file.lastPathComponent.stringByDeletingPathExtension;

      ca.pixelFormat                 = p->format;
      /* TODO/FIXME (sgc): confirm we never need blending for render passes */
      ca.blendingEnabled             = NO;
      ca.sourceAlphaBlendFactor      = MTLBlendFactorSourceAlpha;
      ca.sourceRGBBlendFactor        = MTLBlendFactorSourceAlpha;
      ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
      ca.destinationRGBBlendFactor   = MTLBlendFactorOneMinusSourceAlpha;

      psd.sampleCount                = 1;
      psd.vertexDescriptor           = vd;
      psd.vertexFunction             = metal_pass_function(device, p, v, 0);
      if (psd.vertexFunction || air)
         psd.fragmentFunction        = metal_pass_function(device, p, v, 1);

      if (psd.vertexFunction && psd.fragmentFunction)
      {
         state = RARCH_AUTORELEASE_R(
               [device newRenderPipelineStateWithDescriptor:psd error:&err]);
         if (!state && !air)
            RARCH_ERR("[Metal] Error creating pipeline state for pass %d: %s.\n", i,
                  err ? err.localizedDescription.UTF8String : "no reason given");
      }

      if (air)
      {
         if (!state)
         {
            RARCH_WARN("[Metal] Pass %u's binary makes no pipeline: %s."
                  " Passes go to Metal as source from here on.\n", i,
                  err ? err.localizedDescription.UTF8String : "no function");
            retro_atomic_store_release_int(&metal_air_state, METAL_AIR_REFUSED);
            p->refused = true;
            return false;
         }
         /* one refused since stays refused */
         retro_atomic_cas_int(&metal_air_state, METAL_AIR_UNKNOWN,
               METAL_AIR_TAKEN);
      }
      if ((save_msl || !state) && p->save_msl)
         metal_pass_save_source(p, v);
      if (!state)
      {
         if (!v)
            return false;
         metal_pass_drop_viewer(p, i);
         break;
      }
      RARCH_STRUCT_ASSIGN(p->state[v], state);
      free(p->src[v][0]);
      free(p->src[v][1]);
      p->src[v][0] = NULL;
      p->src[v][1] = NULL;
   }

   /* the pass's own: a clone that draws its variant has buffers for that */
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      id<MTLBuffer> buf;
      unsigned size = p->sem[0].cbuffers[j].size;
      if (!size)
         continue;
      if (!(buf = RARCH_AUTORELEASE_R([device newBufferWithLength:size
                  options:PLATFORM_METAL_RESOURCE_STORAGE_MODE])))
         return false;
      RARCH_STRUCT_ASSIGN(p->buffers[j], buf);
   }
   return true;
}

static void metal_load_unref(metal_load_t *ld)
{
   unsigned i;
   if (retro_atomic_fetch_add_int(&ld->refs, -1) != 1)
      return;
   for (i = 0; i < GFX_MAX_SHADERS; i++)
      metal_pass_build_clear(&ld->pass[i]);
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      RARCH_STRUCT_ASSIGN(ld->luts[i].view, nil);
   RARCH_STRUCT_ASSIGN(ld->device, nil);
   free(ld);
}

/* The load lets go: its preset or template now, unless they went to the
 * chain, and the passes with the last build. Builds not begun make
 * nothing: there is no load to make it for. */
static void metal_load_end(metal_load_t *ld)
{
   retro_atomic_store_release_int(&ld->failed, 1);
   if (ld->shader)
   {
      unsigned i;
      for (i = 0; i < GFX_MAX_SHADERS; i++)
      {
         free(ld->shader->pass[i].source.string.vertex);
         free(ld->shader->pass[i].source.string.fragment);
      }
      free(ld->shader);
   }
   ld->shader = NULL;
   if (ld->tpl)
      metal_own_unref(NULL, ld->tpl);
   ld->tpl    = NULL;
   slang_lent_free(ld->viewer_lent);
   ld->viewer_lent = NULL;
   metal_load_unref(ld);
}

static void metal_load_build_pass(metal_load_t *ld, unsigned i)
{
   @autoreleasepool
   {
      if (     !metal_pass_build_objects(ld->device, &ld->pass[i], i)
            && !ld->pass[i].refused)
         retro_atomic_store_release_int(&ld->failed, 1);
   }
}

struct metal_build_task
{
   metal_load_t *ld;    /* one reference */
   unsigned      pass;
};

static void metal_build_task_handler(retro_task_t *task)
{
   struct metal_build_task *b = (struct metal_build_task*)task->state;
   if (!retro_atomic_load_acquire_int(&b->ld->failed))
      metal_load_build_pass(b->ld, b->pass);
   /* publishes the pass to the step that waits on building */
   retro_atomic_fetch_add_int(&b->ld->building, -1);
   metal_load_unref(b->ld);
   free(b);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Pass @i built beside the frame and the other passes when the task
 * queue runs on threads; here and now otherwise */
static void metal_load_build(metal_load_t *ld, unsigned i)
{
   struct metal_build_task *b;
   retro_task_t *task;

   if (     !ld->here
         && task_queue_is_threaded()
         && (b = (struct metal_build_task*)malloc(sizeof(*b))))
   {
      if ((task = task_init()))
      {
         b->ld         = ld;
         b->pass       = i;
         retro_atomic_fetch_add_int(&ld->refs, 1);
         retro_atomic_fetch_add_int(&ld->building, 1);
         task->handler = metal_build_task_handler;
         task->state   = b;
         task->flags  |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
         if (task_queue_push(task))
            return;
         /* refused: the task is still ours, and the build is too */
         retro_atomic_fetch_add_int(&ld->building, -1);
         retro_atomic_fetch_add_int(&ld->refs, -1);
         free(task);
      }
      free(b);
   }
   metal_load_build_pass(ld, i);
}

/* Pass @i of @shader processed into @p for the chain @e, whose addresses
 * its semantics point at and which is not otherwise touched. A lent
 * preset (@lent) is only read: slang_process_lent keeps what it makes in
 * @lent. A variant that can't be had is left out. */
static bool metal_load_process_pass(metal_main_view_t *view, metal_load_t *ld,
      const struct video_shader *shader, slang_lent_t *lent, engine_t *e,
      unsigned i)
{
   metal_pass_build_t *p        = &ld->pass[i];
   /* the main preset, which slang_process writes; never a lent one */
   struct video_shader *owned   = lent ? NULL : (struct video_shader *)shader;
   texture_t *source            = i ? &e->pass[i - 1].rt : &e->frame.texture[0];
   unsigned variant;

   metal_pass_build_clear(p);

   matrix_float4x4 *mvp = (i == shader->passes-1)
      ? &e->mvp_last_pass
      : &e->mvp;

   /* clang-format off */
   semantics_map_t semantics_map = {
      {
         /* Original */
         {&e->frame.texture[0].view, 0,
          &e->frame.texture[0].size_data, 0},

         /* Source */
         {&source->view, 0, &source->size_data, 0},

         /* OriginalHistory */
         {&e->frame.texture[0].view,      sizeof(*e->frame.texture),
          &e->frame.texture[0].size_data, sizeof(*e->frame.texture)},

         /* PassOutput */
         {&e->pass[0].rt.view,      sizeof(*e->pass),
          &e->pass[0].rt.size_data, sizeof(*e->pass)},

         /* PassFeedback */
         {&e->pass[0].feedback.view,      sizeof(*e->pass),
          &e->pass[0].feedback.size_data, sizeof(*e->pass)},

         /* User */
         {&e->luts[0].view,      sizeof(*e->luts),
          &e->luts[0].size_data, sizeof(*e->luts)},
      },
      {
         mvp,                              /* MVP */
         &e->pass[i].rt.size_data,    /* OutputSize */
         &e->frame.output_size,       /* FinalViewportSize */
         &e->pass[i].frame_count,     /* FrameCount */
         &e->pass[i].frame_direction, /* FrameDirection */
         &e->pass[i].frame_time_delta,/* FrameTimeDelta */
         &e->pass[i].original_fps,        /* OriginalFPS */
         &e->pass[i].rotation,        /* Rotation */
         &e->pass[i].core_aspect,     /* OriginalAspect */
         &e->pass[i].core_aspect_rot, /* OriginalAspectRotated */
         &e->pass[i].total_subframes, /* TotalSubFrames */
         &e->pass[i].current_subframe,/* CurrentSubFrame */
         &e->pass[i].hdr_mode,         /* HDRMode */
         &e->pass[i].paper_white_nits, /* BrightnessNits */
         &e->pass[i].scanlines,        /* Scanlines */
         &e->pass[i].subpixel_layout,  /* SubpixelLayout */
         &e->pass[i].expand_gamut,     /* ExpandGamut */
         &e->pass[i].inverse_tonemap, /* InverseTonemap */
         &e->pass[i].hdr10,            /* HDR10 */
         NULL,                             /* Gyroscope */
         NULL,                             /* Accelerometer */
         NULL,                             /* AccelerometerRest */
         &e->pass[i].swap_count,      /* SwapCount */
      }
   };
   /* clang-format on */

   semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_ALIAS] =
         semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_NITS];
   semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS] =
         &e->pass[i].peak_nits;
   semantics_map.uniforms[SLANG_SEMANTIC_MAX_NITS_ALIAS] =
         semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS];
   semantics_map.uniforms[SLANG_SEMANTIC_PASSTHROUGH] =
         &e->pass[i].passthrough;
   semantics_map.uniforms[SLANG_SEMANTIC_ENABLE_HDR] =
         &e->pass[i].enable_hdr;

   p->path     = strdup(shader->pass[i].source.path);
   p->save_msl = !lent;
   p->first    = ld->viewer_lent ? 1 : 0;
   p->variants = ld->viewer ? 2 : 1;
   if (!p->path)
      return false;

   for (variant = p->first; variant < p->variants; variant++)
   {
      char **text = lent ? &lent->vertex[i]
         : &owned->pass[i].source.string.vertex;
      semantics_map.viewer_colour = variant != 0;
      semantics_map.include_cache = ld->include_cache;
#ifdef METAL_HAVE_AIR
      semantics_map.air        = metal_air_wanted();
      semantics_map.air_target = METAL_AIR_TARGET;
#endif
      if (variant)
      {
         semantics_map.uniforms[SLANG_SEMANTIC_VIEWER_COLOUR0] = e->pass[i].viewer_colour_rows;
         semantics_map.uniforms[SLANG_SEMANTIC_VIEWER_COLOUR1] = e->pass[i].viewer_colour_rows + 4;
         semantics_map.uniforms[SLANG_SEMANTIC_VIEWER_COLOUR2] = e->pass[i].viewer_colour_rows + 8;
      }
      if (!(lent
            ? slang_process_lent(shader, lent, i, RARCH_SHADER_METAL,
               metal_msl_version(), &semantics_map, &p->sem[variant])
            : slang_process(owned, i, RARCH_SHADER_METAL, metal_msl_version(),
               &semantics_map, &p->sem[variant])))
      {
         if (!variant)
            return false;
         metal_pass_drop_viewer(p, i);
         break;
      }
      /* the build's from here; none for a pass that is Metal's binary */
      p->src[variant][0] = *text;
      *text              = NULL;
      text               = lent ? &lent->fragment[i]
         : &owned->pass[i].source.string.fragment;
      p->src[variant][1] = *text;
      *text              = NULL;
      /* the viewer's would be this one again */
      if (!p->sem[variant].reads_frame)
         p->variants = 1;
   }

   /* the pass's own, as below */
   if (p->first)
   {
      p->format = SelectOptimalPixelFormat(
            glslang_format_to_metal(e->pass[i].semantics.format));
      if (i == shader->passes - 1)
         p->format = view->shader_emits_hdr10
            ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatRGBA16Float;
      return true;
   }

   /* Pipeline colour-attachment format must match the render target
    * the pass will bind.  For intermediate passes this is whatever
    * the shader asked for, optimised; for the last pass it's the
    * drawable format in SDR mode, or the HDR offscreen format in
    * HDR mode.
    *
    * Shader-emitted HDR: if the shader preset explicitly requested
    * A2B10G10R10 (HDR10 PQ) or R16G16B16A16_SFLOAT (FP16 HDR16) as
    * its last-pass format, honour that even when HDR is on — the
    * composite fragment switches paths based on that via
    * metal_context_set_hdr_shader_emits(). */
   p->format = SelectOptimalPixelFormat(glslang_format_to_metal(p->sem[0].format));
   /* A lent preset's is drawn SDR: one that writes HDR fails */
   if (i == shader->passes - 1 && !lent)
   {
      /* Only a format the shader declared itself (#pragma format)
       * means the shader performed its own HDR encode.  A format
       * derived from preset FBO flags (float_framebuffer /
       * rgb10_framebuffer) carries no such intent, so it must not
       * put the composite pass into passthrough. */
      ld->emits_hdr10    = NO;
      ld->emits_hdr16    = NO;
      if (p->sem[0].explicit_format)
      {
         if (   p->sem[0].format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32
             || p->sem[0].format == SLANG_FORMAT_A2B10G10R10_UINT_PACK32)
            ld->emits_hdr10 = YES;
         else if (p->sem[0].format == SLANG_FORMAT_R16G16B16A16_SFLOAT)
            ld->emits_hdr16 = YES;
      }
      if (video_shader_get_hdr_mode(shader) >= 0)
      {
         ld->emits_hdr10 = video_shader_get_hdr_mode(shader) == 1;
         ld->emits_hdr16 = video_shader_get_hdr_mode(shader) == 2;
      }
      /* Match RT format picked in metal_main_view_chain_targets. */
      if (view->hdr_enabled)
         p->format = ld->emits_hdr10
            ? MTLPixelFormatRGB10A2Unorm : MTLPixelFormatRGBA16Float;
   }
   return true;
}

/* The LUTs some pass samples or takes the size of made into @ld, once
 * every pass has said which: one no pass reads is never decoded. Their
 * smaller levels are the finalizing step's, on the frame's own commands. */
static bool metal_load_luts(metal_main_view_t *view, metal_load_t *ld,
      const struct video_shader *shader, const engine_t *e)
{
   unsigned i;
   uint8_t lut_read[GFX_MAX_TEXTURES];

   memset(lut_read, 0, sizeof(lut_read));
   for (i = 0; i < shader->passes; i++)
      slang_semantics_luts_read(&ld->pass[i].sem[0],
            &e->luts[0].view, &e->luts[0].size_data,
            sizeof(*e->luts), shader->luts, lut_read);

   for (i = 0; i < shader->luts; i++)
   {
      struct texture_image image;
      MTLTextureDescriptor *td;
      if (!lut_read[i] || ld->luts[i].view)
         continue;
      memset(&image, 0, sizeof(image));
      image.supports_rgba = true;

      if (!image_texture_load(&image, shader->lut[i].path))
         return false;

      td       = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
            width:image.width height:image.height
            mipmapped:(shader->lut[i].mipmap ? YES : NO)];
      td.usage = MTLTextureUsageShaderRead;
      if (shader->lut[i].mipmap)
         td.mipmapLevelCount = metal_mip_levels(image.width, image.height);

      metal_main_view_init_texture(view, &ld->luts[i], td);
      [ld->luts[i].view replaceRegion:MTLRegionMake2D(0, 0, image.width, image.height)
                          mipmapLevel:0 withBytes:image.pixels
                          bytesPerRow:4 * image.width];
      image_texture_free(&image);
      if (!ld->luts[i].view)
         return false;
   }
   return true;
}

/* @ld's passes and LUTs moved into the chain @e, which has none */
static void metal_load_install(metal_main_view_t *view, metal_load_t *ld,
      const struct video_shader *shader, engine_t *e)
{
   unsigned i, j;
   id<MTLBlitCommandEncoder> bce = nil;
   for (i = 0; i < shader->passes; i++)
   {
      metal_pass_build_t *p       = &ld->pass[i];
      e->pass[i].semantics        = p->sem[0];
      e->pass[i].viewer_semantics = p->sem[1];
      e->pass[i]._state           = p->state[0];
      e->pass[i]._viewerState     = p->state[1];
      memset(p->sem, 0, sizeof(p->sem));
      p->state[0]                 = nil;
      p->state[1]                 = nil;
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         e->pass[i].buffers[j]    = p->buffers[j];
         p->buffers[j]            = nil;
      }
   }
   for (i = 0; i < shader->luts; i++)
   {
      e->luts[i]                  = ld->luts[i];
      ld->luts[i].view            = nil;
      if (!e->luts[i].view || !shader->lut[i].mipmap)
         continue;
      if (!bce)
         bce = [metal_context_blit_command_buffer(view->context) blitCommandEncoder];
      [bce generateMipmapsForTexture:e->luts[i].view];
   }
   [bce endEncoding];
}

/* The variants load @ld built are the chain's, and the viewer's next chain
 * has them */
static void metal_load_install_viewer(metal_main_view_t *view,
      metal_views_t *vs, metal_load_t *ld)
{
   unsigned i;
   metal_media_chain_free(vs);
   for (i = 0; i < view->shader->passes; i++)
   {
      metal_pass_build_t *p               = &ld->pass[i];
      if (!p->state[1])
         continue;
      view->engine.pass[i]._viewerState     = p->state[1];
      view->engine.pass[i].viewer_semantics = p->sem[1];
      p->state[1]                           = nil;
      memset(&p->sem[1], 0, sizeof(p->sem[1]));
   }
   slang_lent_free(view->viewer_lent);
   view->viewer_lent  = ld->viewer_lent;
   ld->viewer_lent    = NULL;
   view->viewer_tried = true;
}

/* A template views' chains are cloned from, for a screen's own preset
 * @preset, lent */
static metal_view_chain_t *metal_main_view_template_new(metal_main_view_t *view,
      const struct video_shader *preset)
{
   metal_view_chain_t *c;
   if (!preset || !preset->passes || preset->passes > GFX_MAX_SHADERS)
      return NULL;
   c = (metal_view_chain_t *)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->refs          = 1;
   c->engine.mvp    = view->engine.mvp;
   c->engine.shader = preset;
   if ((c->engine.lent = (slang_lent_t *)calloc(1, sizeof(*c->engine.lent))))
      return c;
   metal_view_chain_free(c);
   return NULL;
}

/* Tears nothing of the chain on screen down: it draws until the new one
 * is ready */
static metal_load_t *metal_load_new(metal_main_view_t *view,
      shader_load_deferred_t *d)
{
   const struct video_shader *shader;
   metal_load_t *ld = (metal_load_t *)calloc(1, sizeof(*ld));
   if (!ld)
      return NULL;
   retro_atomic_int_init(&ld->refs, 1);
   retro_atomic_int_init(&ld->building, 0);
   retro_atomic_int_init(&ld->failed, 0);
   RARCH_STRUCT_ASSIGN(ld->device, view->context->device);

   if (d->views)
   {
      /* A load for the preset on screen, which stays while it is under
       * way: its passes' variants for HDR pictures, which one was drawn
       * without */
      bool wanted         = view->viewer_wanted;
      view->viewer_wanted = false;
      if (     !wanted || view->viewer_tried || !view->shader
            || !view->hdr_enabled
            || !(ld->viewer_lent = (slang_lent_t *)calloc(1,
                  sizeof(*ld->viewer_lent))))
      {
         metal_load_end(ld);
         return NULL;
      }
      ld->viewer      = true;
      d->total_passes = view->shader->passes;
      d->driver_data  = ld;
      return ld;
   }
   if (d->lent)
   {
      ld->tpl    = metal_main_view_template_new(view, d->lent);
      shader     = ld->tpl ? d->lent : NULL;
   }
   else
   {
      ld->shader = video_shader_deferred_preset(d);
      shader     = ld->shader;
#ifdef HAVE_RSLC
      ld->viewer = view->hdr_enabled && view->viewer_used;
#endif
   }
   if (     !shader
         || !video_shader_check_hdr_output(shader,
               view->context->hdr_active_output_mode))
   {
      metal_load_end(ld);
      return NULL;
   }
#ifdef METAL_HAVE_AIR
   ld->text.air     = metal_air_wanted();
#endif
   ld->text.msl     = !ld->text.air;
   ld->text.version = metal_msl_version();
#ifdef METAL_HAVE_AIR
   if (ld->text.air)
      ld->text.version = METAL_AIR_TARGET;
#endif
   d->text         = &ld->text;
   d->preset       = shader;
   d->total_passes = shader->passes;
   d->driver_data  = ld;
   return ld;
}

static bool metal_load_stop(shader_load_deferred_t *d, bool done)
{
   metal_load_end((metal_load_t *)d->driver_data);
   d->driver_data = NULL;
   d->state       = done ? SHADER_LOAD_DONE : SHADER_LOAD_FAILED;
   return false;
}

/* Load @d's passes and LUTs, all made, into the chain that draws with
 * them: the main one, or the template a screen's views are cloned from */
static bool metal_load_finalize(metal_main_view_t *view, metal_views_t *vs,
      shader_load_deferred_t *d)
{
   metal_load_t *ld = (metal_load_t *)d->driver_data;
   if (ld->viewer_lent)
   {
      metal_load_install_viewer(view, vs, ld);
      return metal_load_stop(d, true);
   }
   if (ld->tpl)
   {
      metal_view_chain_t *tpl = ld->tpl;
      ld->tpl                 = NULL;
      metal_load_install(view, ld, d->lent, &tpl->engine);
      return metal_load_stop(d, metal_vv_own_finalize(vs, &vs->own, tpl,
               d->screen_slot, d->screen_gen, !metal_own_writes_hdr(tpl)));
   }

   /* The views' chains read the preset */
   metal_views_free_chains(vs, 0);
   vs->chains.preset_failed    = false;
   metal_main_view_free_shader(view, view->shader);
   view->shader                = ld->shader;
   view->engine.shader         = ld->shader;
   ld->shader                  = NULL;
   metal_load_install(view, ld, view->shader, &view->engine);
   metal_sensor_readers_sync(&view->engine, &view->sensor_readers);
   view->viewer_tried          = ld->viewer;
   view->viewer_used           = false;

   /* Tell the context what the shader chain's final output looks like.
    * This must happen regardless of hdr_enabled because the context's
    * composite uniform setup branches on both the driver mode and the
    * shader-emit state.  When HDR is off, this is a no-op. */
   view->shader_emits_hdr10    = ld->emits_hdr10;
   view->shader_emits_hdr16    = ld->emits_hdr16;
   metal_context_set_hdr_shader_emits(view->context, view->shader_emits_hdr10,
         view->shader_emits_hdr16);
   view->resize_render_targets = YES;
   view->init_history          = YES;
   return metal_load_stop(d, true);
}

/* One pass of load @d, or its end once every pass is built. True while
 * there is more to do. */
static bool metal_load_step(metal_main_view_t *view, metal_views_t *vs,
      shader_load_deferred_t *d)
{
   unsigned i;
   metal_load_t *ld                 = (metal_load_t *)d->driver_data;
   engine_t *e                      = ld->tpl ? &ld->tpl->engine : &view->engine;
   const struct video_shader *preset = ld->tpl ? d->lent
      : ld->viewer_lent ? view->shader : ld->shader;
   ld->include_cache                 = d->include_cache;

   /* A build failed, or the load is cancelled; builds still running let
    * go of the load when they return */
   if (     d->state != SHADER_LOAD_COMPILING
         || retro_atomic_load_acquire_int(&ld->failed))
      return metal_load_stop(d, false);

   /* not those already built, where only some binaries were refused */
   while (     d->current_pass < d->total_passes
         && (  (   ld->viewer_lent
                 && !e->pass[d->current_pass].semantics.reads_frame)
             || (   ld->pass[d->current_pass].path
                 && !ld->pass[d->current_pass].refused)))
      d->current_pass++;

   if ((i = d->current_pass) < d->total_passes)
   {
      bool built            = false;
      slang_lent_t *lent    = ld->tpl ? e->lent : ld->viewer_lent;
      if (!metal_load_process_pass(view, ld, preset, lent, e, i))
         return metal_load_stop(d, false);
#ifdef METAL_HAVE_AIR
      /* The first binary of the session is tried here, before others are
       * made that Metal might not take either */
      if (     ld->pass[i].sem[ld->pass[i].first].air[0]
            && retro_atomic_load_acquire_int(&metal_air_state) == METAL_AIR_UNKNOWN)
      {
         metal_load_build_pass(ld, i);
         built = !ld->pass[i].refused;
         if (!built && !metal_load_process_pass(view, ld, preset, lent, e, i))
            return metal_load_stop(d, false);
      }
#endif
      if (!built)
         metal_load_build(ld, i);
      if (     i == preset->passes - 1 && !ld->viewer_lent
            && !metal_load_luts(view, ld, preset, e))
         return metal_load_stop(d, false);
      d->current_pass++;
      return true;
   }

   if (retro_atomic_load_acquire_int(&ld->building))
      return true;
   /* the last of them may have failed since the check above */
   if (retro_atomic_load_acquire_int(&ld->failed))
      return metal_load_stop(d, false);
   /* binaries refused after others were taken: those passes again */
   for (i = d->total_passes; i-- > 0; )
      if (ld->pass[i].refused)
         d->current_pass = i;
   if (d->current_pass < d->total_passes)
      return true;
   return metal_load_finalize(view, vs, d);
}

/* Load @d run whole here, its caller waiting for it */
static bool metal_load_whole(metal_main_view_t *view, metal_views_t *vs,
      shader_load_deferred_t *d)
{
   metal_load_t *ld = metal_load_new(view, d);
   if (!ld)
      return false;
   ld->here = true;
   d->state = SHADER_LOAD_COMPILING;
   if (!d->include_cache)
      d->include_cache = glslang_include_cache_new();
   while (metal_load_step(view, vs, d));
   glslang_include_cache_free(d->include_cache);
   d->include_cache = NULL;
   return d->state == SHADER_LOAD_DONE;
}

/* The preset at @path built whole here, for a frontend that loads none in
 * the background; the stock picture without */
static bool metal_main_view_set_shader(metal_main_view_t *view,
      metal_views_t *vs, const char *path)
{
   bool ret                  = false;
   shader_load_deferred_t *d = (shader_load_deferred_t *)calloc(1, sizeof(*d));
   if (d)
   {
      strlcpy(d->preset_path, path, sizeof(d->preset_path));
      ret = metal_load_whole(view, vs, d);
      glslang_include_cache_free(d->include_cache);
      free(d);
   }
   if (!ret)
      metal_main_view_clear_shader(view);
   return ret;
}
/* METAL_PRESET_LOAD_END */
#endif

/* Whether HDR pictures are drawn with the preset: not while a load builds
 * the variants of its passes that do, nor if one can't be had */
static bool metal_viewer_ready(metal_main_view_t *view, metal_views_t *vs)
{
#if defined(HAVE_SLANG) && defined(HAVE_RSLC)
   shader_load_deferred_t *d;
   view->viewer_used = true;
   if (metal_main_view_has_viewer_shader(view))
      return true;
   if (view->viewer_tried)
      return false;
   view->viewer_wanted = true;
   if (video_driver_views_load_want())
      return false;
   if ((d = (shader_load_deferred_t *)calloc(1, sizeof(*d))))
   {
      d->views = true;
      metal_load_whole(view, vs, d);
      free(d);
   }
   view->viewer_tried = true;
#endif
   return metal_main_view_has_viewer_shader(view);
}

static void metal_main_view_clear_shader(metal_main_view_t *view)
{
   metal_main_view_free_shader(view, view->shader);
   view->shader             = NULL;
   view->engine.shader      = NULL;
   view->shader_emits_hdr10 = NO;
   view->shader_emits_hdr16 = NO;
   metal_context_set_hdr_shader_emits(view->context, NO, NO);
   RARCH_LOG("[Metal] Shader cleared, using stock.\n");
}

static MTLPixelFormat glslang_format_to_metal(glslang_format fmt)
{
#undef FMT2
#define FMT2(x, y) case SLANG_FORMAT_##x: return MTLPixelFormat##y

   switch (fmt)
   {
      FMT2(R8_UNORM, R8Unorm);
      FMT2(R8_SINT, R8Sint);
      FMT2(R8_UINT, R8Uint);
      FMT2(R8G8_UNORM, RG8Unorm);
      FMT2(R8G8_SINT, RG8Sint);
      FMT2(R8G8_UINT, RG8Uint);
      FMT2(R8G8B8A8_UNORM, RGBA8Unorm);
      FMT2(R8G8B8A8_SINT, RGBA8Sint);
      FMT2(R8G8B8A8_UINT, RGBA8Uint);
      FMT2(R8G8B8A8_SRGB, RGBA8Unorm_sRGB);

      FMT2(A2B10G10R10_UNORM_PACK32, RGB10A2Unorm);
      FMT2(A2B10G10R10_UINT_PACK32, RGB10A2Uint);

      FMT2(R16_UINT, R16Uint);
      FMT2(R16_SINT, R16Sint);
      FMT2(R16_SFLOAT, R16Float);
      FMT2(R16G16_UINT, RG16Uint);
      FMT2(R16G16_SINT, RG16Sint);
      FMT2(R16G16_SFLOAT, RG16Float);
      FMT2(R16G16B16A16_UINT, RGBA16Uint);
      FMT2(R16G16B16A16_SINT, RGBA16Sint);
      FMT2(R16G16B16A16_SFLOAT, RGBA16Float);

      FMT2(R32_UINT, R32Uint);
      FMT2(R32_SINT, R32Sint);
      FMT2(R32_SFLOAT, R32Float);
      FMT2(R32G32_UINT, RG32Uint);
      FMT2(R32G32_SINT, RG32Sint);
      FMT2(R32G32_SFLOAT, RG32Float);
      FMT2(R32G32B32A32_UINT, RGBA32Uint);
      FMT2(R32G32B32A32_SINT, RGBA32Sint);
      FMT2(R32G32B32A32_SFLOAT, RGBA32Float);

      case SLANG_FORMAT_UNKNOWN:
      default:
         break;
   }
#undef FMT2
   return MTLPixelFormatInvalid;
}

static MTLPixelFormat SelectOptimalPixelFormat(MTLPixelFormat fmt)
{
   switch (fmt)
   {
      case MTLPixelFormatRGBA8Unorm:
         return MTLPixelFormatBGRA8Unorm;

      case MTLPixelFormatRGBA8Unorm_sRGB:
         return MTLPixelFormatBGRA8Unorm_sRGB;

      default:
         break;
   }

   return fmt;
}

static uint32_t metal_get_flags(void *data);

#pragma mark Graphics Context for Metal

/* Metal context data for swap_buffers */
static void *metal_ctx_data = NULL;

static void metal_ctx_swap_buffers(void *data)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)metal_ctx_data;
      if (md)
         metal_context_swap_buffers(md.context);
   }
}

static bool metal_set_shader(void *data,
      enum rarch_shader_type type, const char *path);

typedef struct
{
   const video_info_t *video;
   void *result;
} metal_init_args_t;

/* Defined in ui/drivers/cocoa/cocoa_common.m.  Declared locally (same
 * pattern as the cocoa ctx drivers) to avoid touching the
 * CRLF-formatted cocoa_common.h. */
void cocoa_main_thread_sync(void (*func)(void *userdata), void *userdata);

/* The whole init is main-thread work: setViewType replaces the
 * window's contentView (with threaded video, calling it from the
 * worker raises NSInternalInconsistencyException inside
 * -[NSWindow setContentView:] and aborts), and MetalDriver's
 * -initWithVideo: attaches to the render view (view.device /
 * view.delegate / view.frame) and drives [apple_platform
 * setVideoMode:].  metal_frame needs no such treatment: it presents
 * via CAMetalLayer.nextDrawable, which is the sanctioned off-main
 * path. */
static void metal_init_mainthread(void *userdata)
{
   metal_init_args_t *args = (metal_init_args_t*)userdata;
   MetalDriver *md         = nil;

   [apple_platform setViewType:APPLE_VIEW_TYPE_METAL];

   md = [[MetalDriver alloc] initWithVideo:args->video];
   if (md == nil)
   {
      args->result = NULL;
      return;
   }

   /* Store reference for context swap_buffers calls */
   metal_ctx_data = (__bridge void *)md;
   if (metal_hw_driver_up((__bridge void *)md))
      video_driver_cache_context_ack_set();
   [md startUpscaler];
#ifdef METAL_HEVC_DRIVER
   metal_hevc_start_supported((__bridge void*)md, (__bridge void*)md.context->device,
         md.context->frame_sdr_pipeline, metal_context_movie_hdr_supported(md.context));
#endif

   args->result   = RARCH_BRIDGE_RETAINED(RARCH_AUTORELEASE_R(md));
}

static void *metal_init(
      const video_info_t *video)
{
   metal_init_args_t args;

   args.video      = video;
   args.result     = NULL;

   cocoa_main_thread_sync(metal_init_mainthread, &args);

   return args.result;
}

/* Flag to prevent recursive shader_subframes calls */
static bool metal_subframe_lock = false;

/* Flag and value for swap_interval emulation (like Vulkan) */
static bool metal_swap_interval_lock = false;
static unsigned metal_swap_interval = 1;

static bool metal_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count,
      unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   unsigned frame_width = VIDEO_SCALE_W(dims);
   unsigned frame_height = VIDEO_SCALE_H(dims);
   int j;
   MetalDriver *md = (__bridge MetalDriver *)data;
   metal_context_t *context;

   if (!md)
      return false;
   context = md.context;

   /* The frame itself, not what is shown again of it */
   context->record_frame = video_info->gpu_recording
      && !metal_subframe_lock && !metal_swap_interval_lock;
   context->record_game_only = video_info->record_game_only;
   if (context->record_frame)
      metal_context_make_readable(context);
   else if (!video_info->gpu_recording && context->record_kept)
      metal_context_record_free(context);

   if (![md renderFrame:frame
                   data:data
                  width:frame_width
                 height:frame_height
             frameCount:frame_count
                  pitch:pitch
                    msg:msg
                   info:video_info])
      return false;

   /* Call swap_buffers to acquire next drawable. This moves the blocking
    * acquisition to AFTER presenting (like Vulkan), instead of BEFORE
    * rendering. This is critical for proper 120Hz on ProMotion displays.
    * Under the threaded display pacer the push is already timed to the
    * display, so the next drawable is taken when the next frame draws:
    * held from here it would sit idle for a period, leave one drawable
    * on screen and one queued, and block this thread until the next
    * vblank on every frame - which the pacer reads as a frame queued
    * behind another. */
   if (video_info->threaded_display_pacing)
   {
      @autoreleasepool
      {
         metal_context_release_drawable(md.context);
      }
   }
   else
      metal_ctx_swap_buffers(NULL);

   /* Frame duping for shader_subframes - present multiple times per core frame
    * to match high refresh rate displays (e.g., 60fps core on 120Hz display).
    * This follows the same pattern as the Vulkan driver. */
   if (      (video_info->shader_subframes > 1)
         &&  !metal_subframe_lock
         &&  !video_info->input_driver_nonblock_state
         &&  !video_info->runloop_is_slowmotion
         &&  !video_info->runloop_is_paused
         &&  !(video_info->menu_st_flags & MENU_ST_FLAG_ALIVE))
   {
      metal_subframe_lock = true;
      for (j = 1; j < (int)video_info->shader_subframes; j++)
      {
         /* Re-render and present with NULL frame data (reuse previous
          * frame); the index tells the shader which sub-frame this is */
         video_info->current_subframe = (unsigned)j;
         if (!metal_frame(data, NULL, 0, frame_count, 0, msg, video_info))
         {
            video_info->current_subframe = 0;
            metal_subframe_lock = false;
            return false;
         }
      }
      video_info->current_subframe = 0;
      metal_subframe_lock = false;
   }

   /* Metal doesn't directly support swap_interval > 1, so we fake it by
    * duplicating frames. When display runs at 120Hz but core runs at 60fps,
    * swap_interval = 2, meaning we present each frame twice to fill the gap.
    * This matches Vulkan's behavior in vulkan.c:vulkan_frame(). */
   if (      (metal_swap_interval > 1)
         &&  !(video_info->shader_subframes > 1)
         &&  !video_info->black_frame_insertion
         &&  !metal_swap_interval_lock
         &&  !video_info->input_driver_nonblock_state
         &&  !video_info->runloop_is_slowmotion
         &&  !video_info->runloop_is_paused
         &&  !(video_info->menu_st_flags & MENU_ST_FLAG_ALIVE))
   {
      metal_swap_interval_lock = true;
      for (j = 1; j < (int)metal_swap_interval; j++)
      {
         if (!metal_frame(data, NULL, 0, frame_count, 0, msg, video_info))
         {
            metal_swap_interval_lock = false;
            return false;
         }
      }
      metal_swap_interval_lock = false;
   }

   return true;
}

static void metal_set_nonblock_state(void *data, bool non_block,
      bool adaptive_vsync_enabled, unsigned swap_interval)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   metal_context_set_display_sync(md.context, !non_block);
   /* Presenting a frame again only holds it for another display frame
    * while presents wait on the display; without that it is a second,
    * unpaced present. */
   metal_swap_interval = non_block ? 1 : swap_interval;
}

static bool metal_alive(void *data) { return true; }
static bool metal_has_windowed(void *data) { return true; }
/* apple_platform.hasFocus is [NSApp isActive] (AppKit, main-thread-
 * only); with threaded video this is queried from the worker every
 * frame.  cocoa_has_focus() reads the value the main thread last
 * published, lock-free. */
static bool metal_focus(void *data) { return cocoa_has_focus(NULL); }

static bool metal_suppress_screensaver(void *data, bool disable)
{
   return [apple_platform setDisableDisplaySleep:disable];
}

static bool metal_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      if (md)
      {
         if (type != RARCH_SHADER_SLANG)
         {
            if (path && *path && type != RARCH_SHADER_SLANG)
               RARCH_WARN("[Metal] Only Slang shaders are supported. Falling back to stock.\n");
            path = NULL;
         }

         /* The views' chains read the preset */
         metal_views_free_chains(md.views, 0);
         md.views->chains.preset_failed = false;

         if (!path || !*path)
         {
            metal_main_view_clear_shader(md.frameView);
            return true;
         }

         if (metal_main_view_set_shader(md.frameView, md.views, path))
            return true;
      }
   }
#endif
   return false;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static bool metal_shader_load_begin(void *data, shader_load_deferred_t *d)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      if (     !md || d->type != RARCH_SHADER_SLANG
            || !metal_load_new(md.frameView, d))
         return false;
      /* Libraries, pipelines, buffers and textures are the device's to
       * make, from any thread; what draws is left to the last step */
      d->step_any_thread = true;
      if (!d->views)
         RARCH_LOG("[Metal] Deferred: prepared %u passes for \"%s\".\n",
               d->total_passes, d->preset_path);
      return true;
   }
}

static bool metal_shader_load_step(void *data, shader_load_deferred_t *d)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      if (!md || !d->driver_data)
      {
         d->state = SHADER_LOAD_FAILED;
         return false;
      }
      return metal_load_step(md.frameView, md.views, d);
   }
}
#endif

static void metal_free(void *data)
{
   @autoreleasepool
   {
      __attribute__((unused)) MetalDriver *md = RARCH_BRIDGE_TRANSFER(MetalDriver *, data);
#ifdef METAL_HEVC_DRIVER
      metal_hevc_stop((__bridge void*)md);
#endif
      metal_ctx_data = NULL;
      [md stopUpscaler];
      metal_hw_driver_down(((uint32_t)retro_atomic_load_relaxed_int(
                  &video_state_get_ptr()->flags)
               & VIDEO_FLAG_CACHE_CONTEXT) != 0);
      md = nil;
   }
}

static void metal_set_viewport(void *data, unsigned dims,
      bool force_full, bool allow_rotate)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      [md setViewportDims:dims forceFull:force_full allowRotate:allow_rotate];
}

static void metal_set_rotation(void *data, unsigned rotation)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      [md setRotation:rotation];
}

static void metal_viewport_info(void *data, struct video_viewport *vp)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   *vp = *md.viewport;
}

static bool metal_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      return md && metal_main_view_read_viewport(md.frameView, buffer);
   }
}

static bool metal_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      return md && metal_main_view_read_viewport_begin(md.frameView, rb,
            hdr);
   }
}

/* A recording's frames, on the video thread */
static bool metal_record_acquire(void *data, unsigned dims, bool in_turn,
      struct record_video_data *vid, struct record_video_lease *lease)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      return metal_context_record_acquire(md.context, dims, in_turn, vid,
            lease);
   }
}

static bool metal_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      *bottom_up = false;
      return md && bgrx && metal_context_record_newest(md.context, buffer);
   }
}

static bool metal_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      *bottom_up = false;
      return md && metal_context_record_next(md.context, buffer);
   }
}

static bool metal_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      return md && metal_main_view_read_viewport_hdr(md.frameView, buffer,
            out_meta);
   }
}

#ifdef HAVE_THREADS
typedef struct
{
   void                         *video_data;  /* unretained MetalDriver * */
   struct texture_image         *image;
   enum texture_filter_type      filter_type;
   uintptr_t                     handle;
} metal_texture_cmd_t;
#endif

/* Inner load function -- performs the actual texture creation.
 * Must run on the same thread that owns the Metal context's
 * blit command buffer (the video thread when threaded video is
 * active, otherwise the main thread).
 *
 * Metal's blit command buffer is lazily created on first use
 * and committed during frame end.  It is stored on the shared
 * context, not thread-local.  Mipmapped texture loads
 * encode mipmap-generation commands into this buffer via a
 * BlitCommandEncoder -- and MTLCommandBuffer / MTLCommandEncoder
 * are explicitly documented as single-thread-only.  Concurrent
 * access from the main thread (mid-load) and the video thread
 * (mid-frame-end commit) is undefined behaviour. */
static enum video_texture_update metal_planar_update(MetalDriver *md,
      Texture *t, const struct texture_image *ti);

static uintptr_t metal_load_texture_internal(void *video_data, void *data,
      enum texture_filter_type filter_type)
{
   MetalDriver           *md  = (__bridge MetalDriver *)video_data;
   struct texture_image *img  = (struct texture_image *)data;
   if (!img)
      return 0;

   @autoreleasepool
   {
      struct texture_image image = *img;
      Texture *t;
      if (img->planar)
      {
         if (!(t = RARCH_AUTORELEASE_R(metal_context_new_planar_texture(md.context,
               img, filter_type)))
               || metal_planar_update(md, t, img) != VIDEO_TEXTURE_UPDATE_DONE)
            return 0;
         t->_mediaHistory.managed = true;
         t->_mediaBorrowable = true;
         return (uintptr_t)RARCH_BRIDGE_RETAINED(t);
      }
      t = metal_context_new_texture(md.context, image, filter_type);
      if (t)
      {
         t->_mediaHistory.managed = true;
         t->_mediaBorrowable = true;
      }
      return (uintptr_t)RARCH_BRIDGE_RETAINED(RARCH_AUTORELEASE_R(t));
   }
}

#ifdef HAVE_THREADS
/* Wrap function invoked on the video thread via
 * CMD_CUSTOM_COMMAND.  Writes the handle to cmd->handle rather
 * than the int return channel to avoid truncation on 64-bit
 * Apple platforms where uintptr_t is 64 bits. */
static uintptr_t metal_texture_load_wrap(void *data)
{
   metal_texture_cmd_t *cmd = (metal_texture_cmd_t*)data;
   cmd->handle = metal_load_texture_internal(
         cmd->video_data, cmd->image, cmd->filter_type);
   return 0;
}
#endif

static uintptr_t metal_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
#ifdef HAVE_THREADS
   /* When threaded video is active, mipmapped loads must run on the
    * video thread: they encode mipmap generation into the shared
    * the context's blit command buffer, and MTLCommandBuffer / encoders are
    * single-thread-only, so the encode has to be serialised with the
    * video thread's frame-end commit.
    *
    * Non-mipmapped loads never touch the shared command buffer --
    * they only call MTLDevice newTextureWithDescriptor: (MTLDevice is
    * documented thread-safe), replaceRegion: on the freshly created
    * texture, and read the immutable sampler table -- so they run
    * inline.  Menu icon and thumbnail loads are all non-mipmapped;
    * routing each of them through a video-thread round-trip was a
    * per-icon latency tax on menu population. */
   /* A planar frame is converted on the blit command buffer: there too */
   if (      threaded
         && (   filter_type == TEXTURE_FILTER_MIPMAP_LINEAR
             || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST
             || (data && ((struct texture_image *)data)->planar)))
   {
      metal_texture_cmd_t cmd;
      cmd.video_data  = video_data;
      cmd.image       = (struct texture_image *)data;
      cmd.filter_type = filter_type;
      cmd.handle      = 0;
      video_thread_texture_handle(&cmd, metal_texture_load_wrap);
      return cmd.handle;
   }
#endif

   return metal_load_texture_internal(video_data, data, filter_type);
}

static void metal_unload_texture(void *data,
      bool threaded, uintptr_t handle)
{
   if (!handle)
      return;
   /* Metal command buffers retain their referenced resources,
    * so releasing the handle here does not free the
    * underlying MTLTexture if the video thread's command
    * buffer is still using it -- the Metal runtime refcounts
    * resources across CPU and GPU.  No cross-thread
    * serialisation needed for unload. */
   @autoreleasepool
   {
      __attribute__((unused)) Texture *t = RARCH_BRIDGE_TRANSFER(Texture *, handle);
      t = nil;
   }
}

/* Same-size contents into a texture metal_load_texture made, the way
 * the menu frame and an animated preview stream into the one texture
 * every frame.
 *
 * The pixels go through a staging buffer and a GPU blit rather than
 * replaceRegion:. replaceRegion: writes from the CPU the moment it is
 * called, while the command buffers already committed may still be
 * sampling that texture - a command buffer retains what it samples,
 * which keeps the object alive but says nothing about its contents.
 * The other backends each refuse that: Vulkan checks its fences,
 * D3D11 maps with DO_NOT_WAIT, D3D12 compares a fence tag, and each
 * drops the frame. A blit on the shared blit command buffer needs no
 * such rule - it executes in commit order with the draws around it,
 * and Metal's hazard tracking orders the write against the reads - so
 * the frame is neither raced nor dropped.
 *
 * A mipmapped texture would need its levels regenerated after the
 * copy: refused, so the caller loads a replacement.
 *
 * Must run on the thread that owns the context's blit command buffer (see
 * metal_load_texture_internal): metal_update_texture routes it to
 * the video thread when threaded video is up. */
/* The texture's staging buffer, METAL_STAGING_SLOTS slots of @len
 * bytes, made on first use and kept: a texture streams at one size,
 * and lent slots point into it. */
static bool metal_texture_staging(Texture *t, NSUInteger len)
{
   id<MTLBuffer> buf;
   if (t.staging.length >= len * METAL_STAGING_SLOTS)
      return true;
   /* Grown under a lent slot would leave the producer the old one */
   if (t->_stagingLent)
      return false;
   if (!(buf = [t.texture.device newBufferWithLength:len * METAL_STAGING_SLOTS
               options:PLATFORM_METAL_RESOURCE_STORAGE_MODE]))
      return false;
   t.staging = RARCH_AUTORELEASE_R(buf);
   return true;
}

/* Same-format upload target for the bounded viewer pool. No wait and no
 * copy of the old pixels: the pending upload supplies the entire image. */
static id<MTLTexture> metal_media_new_texture(id<MTLTexture> source)
{
   MTLTextureDescriptor *td = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:source.pixelFormat
      width:source.width height:source.height mipmapped:NO];
   td.usage = source.usage;
   td.storageMode = source.storageMode;
   return RARCH_AUTORELEASE_R([source.device newTextureWithDescriptor:td]);
}

static id<MTLTexture> metal_media_writable(MetalDriver *md, Texture *t)
{
   metal_view_chain_t *c;
   unsigned i, j;
   id<MTLTexture> tex;
   if (!t->_mediaTextureCount || !md.views
         || !(c = md.views->media_chain) || !c->history_borrowed)
      return t.texture;
   for (i = 0; i < t->_mediaTextureCount; i++)
   {
      tex = t->_mediaTextures[i];
      for (j = 0; j < c->history_ring.count; j++)
         if (c->engine.frame.texture[j].view == tex) break;
      if (j == c->history_ring.count) return tex;
   }
   /* At most history-size + 1 versions are retained by the chain. One
    * additional version lets uploads proceed without stealing a reader. */
   if (t->_mediaTextureCount == GFX_MAX_FRAME_HISTORY + 2
         || !(tex = metal_media_new_texture(t.texture)))
      return nil;
   RARCH_STRUCT_ASSIGN(t->_mediaTextures[t->_mediaTextureCount], tex);
   t->_mediaTextureCount++;
   return tex;
}

/* A planar frame into planar texture @t: its planes copied once into a
 * staging slot no conversion is still reading, then converted there by
 * the planar kernel straight into the texture, on the blit command
 * buffer, in order with the draws around it. A slot still the GPU's
 * drops the frame, as an RGBA update does. Must run on the thread that
 * owns the context's blit command buffer. */
static enum video_texture_update metal_planar_encode(metal_context_t *context,
      Texture *t, id<MTLTexture> tex, const struct texture_image *ti)
{
   const struct texture_planar *tp = ti->planar;
   id<MTLComputePipelineState> kernel;
   id<MTLCommandBuffer> cb;
   id<MTLComputeCommandEncoder> ce;
   struct
   {
      uint32_t w, h, y_off, y_stride, cb_off, cr_off, c_stride, c_step;
      float k[8];
   } params;
   NSUInteger w  = ti->width;
   NSUInteger h  = ti->height;
   NSUInteger cw = (w + 1) / 2;
   NSUInteger ch = (h + 1) / 2;
   NSUInteger len, off, y, x, tw;
   unsigned slot, k;
   uint8_t *dst;

   if (     !tp || !tex
         || !tp->planes[0] || !tp->planes[1] || !tp->planes[2]
         || (tp->chroma_step != 1 && tp->chroma_step != 2)
         || tex.width != w || tex.height != h
         || !(kernel = metal_context_planar_kernel(context)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   /* Luma, then Cb and Cr planes, tightly packed; kept a multiple of
    * four so each slot starts aligned */
   len = (w * h + 2 * cw * ch + 3) & ~(NSUInteger)3;
   if (!metal_texture_staging(t, len))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   for (k = 0; k < METAL_STAGING_SLOTS; k++)
   {
      slot = (t->_stagingNext + k) % METAL_STAGING_SLOTS;
      if (!__atomic_load_n(&t->_stagingBusy[slot], __ATOMIC_ACQUIRE))
         break;
   }
   if (k == METAL_STAGING_SLOTS)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (!(cb = metal_context_blit_command_buffer(context)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   t->_stagingNext = (slot + 1) % METAL_STAGING_SLOTS;
   off = (NSUInteger)slot * len;
   dst = (uint8_t *)t.staging.contents + off;
   for (y = 0; y < h; y++)
      memcpy(dst + y * w, tp->planes[0] + y * tp->strides[0], w);
   for (y = 0; y < ch; y++)
   {
      const uint8_t *cbp = tp->planes[1] + y * tp->strides[1];
      const uint8_t *crp = tp->planes[2] + y * tp->strides[2];
      uint8_t *ob        = dst + w * h + y * cw;
      uint8_t *oc        = dst + w * h + cw * ch + y * cw;
      if (tp->chroma_step == 1)
      {
         memcpy(ob, cbp, cw);
         memcpy(oc, crp, cw);
      }
      else
         for (x = 0; x < cw; x++)
         {
            ob[x] = cbp[x * 2];
            oc[x] = crp[x * 2];
         }
   }
#if TARGET_OS_OSX
   if (t.staging.storageMode == MTLStorageModeManaged)
      [t.staging didModifyRange:NSMakeRange(off, len)];
#endif
   params.w        = (uint32_t)w;
   params.h        = (uint32_t)h;
   params.y_off    = 0;
   params.y_stride = (uint32_t)w;
   params.cb_off   = (uint32_t)(w * h);
   params.cr_off   = (uint32_t)(w * h + cw * ch);
   params.c_stride = (uint32_t)cw;
   params.c_step   = 1;
   image_yuv_coefficients(tp->yuv, params.k);
   params.k[6]     = 0.0f;
   params.k[7]     = 0.0f;

   ce = [cb computeCommandEncoder];
   ce.label = @"planar conversion";
   [ce setComputePipelineState:kernel];
   [ce setBuffer:t.staging offset:off atIndex:0];
   [ce setBytes:&params length:sizeof(params) atIndex:1];
   [ce setTexture:tex atIndex:0];
   tw = kernel.threadExecutionWidth;
   if (!tw)
      tw = 8;
   {
      NSUInteger th = kernel.maxTotalThreadsPerThreadgroup / tw;
      MTLSize size, count;
      if (th > 8)
         th = 8;
      if (!th)
         th = 1;
      size  = MTLSizeMake(tw, th, 1);
      count = MTLSizeMake((w + tw - 1) / tw, (h + th - 1) / th, 1);
      [ce dispatchThreadgroups:count threadsPerThreadgroup:size];
   }
   [ce endEncoding];
   __atomic_store_n(&t->_stagingBusy[slot], 1, __ATOMIC_RELEASE);
   {
      Texture *held = t;
      [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
         (void)done;
         __atomic_store_n(&held->_stagingBusy[slot], 0, __ATOMIC_RELEASE);
      }];
   }
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* A planar frame into planar texture @t */
static enum video_texture_update metal_planar_update(MetalDriver *md,
      Texture *t, const struct texture_image *ti)
{
   enum video_texture_update result;
   id<MTLTexture> tex;
   if (!t->_planar)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   tex = metal_media_writable(md, t);
   if (!tex) return VIDEO_TEXTURE_UPDATE_REFUSED;
   result = metal_planar_encode(md.context, t, tex, ti);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
   {
      t.texture = tex;
      t->_mediaHistory.copies = 0;
   }
   return result;
}

/* Through the planar kernel straight into the front slot, the planes
 * copied once into staging of the view's own; on the blit command
 * buffer, so ordered with the draws that sample the slot */
static enum video_texture_update metal_main_view_convert_movie_planes(metal_main_view_t *view,
      const video_frame_import_t *frame, id<MTLTexture> texture)
{
   struct texture_image img;
   enum video_texture_update result;
   if (!texture || texture.pixelFormat != MTLPixelFormatRGBA8Unorm)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!view->movie_planes)
      RARCH_STRUCT_ASSIGN(view->movie_planes,
            RARCH_AUTORELEASE_R([Texture new]));
   /* The staging is made on the slot's device and kept across the
    * sizes it fits; the slot is not held */
   view->movie_planes.texture = texture;
   memset(&img, 0, sizeof(img));
   img.width  = VIDEO_SCALE_W(frame->dims);
   img.height = VIDEO_SCALE_H(frame->dims);
   img.planar = &frame->planar;
   result = metal_planar_encode(view->context, view->movie_planes, texture, &img);
   view->movie_planes.texture = nil;
   return result;
}

static enum video_texture_update metal_update_texture_internal(
      void *video_data, uintptr_t handle, const struct texture_image *ti)
{
   MetalDriver *md = (__bridge MetalDriver *)video_data;
   if (md && handle && ti && ti->planar)
   {
      @autoreleasepool
      {
         return metal_planar_update(md,
               (__bridge Texture *)(void *)handle, ti);
      }
   }
   if (!md || !handle || !ti || !ti->pixels)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   @autoreleasepool
   {
      Texture *t          = (__bridge Texture *)(void *)handle;
      id<MTLTexture> tex  = t.texture;
      if (     !tex
            || tex.mipmapLevelCount > 1
            || tex.width  != ti->width
            || tex.height != ti->height)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      {
         /* The texture's own texel size: RGBA16Float half floats are 8 */
         NSUInteger bpp = (tex.pixelFormat == MTLPixelFormatRGBA16Float)
            ? 8 : 4;
         NSUInteger len = (NSUInteger)ti->width * ti->height * bpp;
         unsigned slot  = METAL_STAGING_SLOTS;
         unsigned k;
         NSUInteger off;
         id<MTLCommandBuffer> cb;
         id<MTLBlitCommandEncoder> bce;

         if (!metal_texture_staging(t, len))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         /* A lent slot holding the frame: the producer wrote it where
          * the blit reads from, once the slot's last blit had run */
         for (k = 0; k < METAL_STAGING_SLOTS; k++)
            if (     (t->_stagingLent & (1u << k))
                  && ti->pixels == (const void*)
                     ((uint8_t *)t.staging.contents + (NSUInteger)k * len))
               slot = k;
         if (slot < METAL_STAGING_SLOTS)
         {
            if (__atomic_load_n(&t->_stagingBusy[slot], __ATOMIC_ACQUIRE))
               /* written early: keep the last frame */
               return VIDEO_TEXTURE_UPDATE_DROPPED;
         }
         else
         {
            /* Otherwise the next slot nobody writes but this path */
            for (k = 0; k < METAL_STAGING_SLOTS; k++)
            {
               slot = (t->_stagingNext + k) % METAL_STAGING_SLOTS;
               if (!(t->_stagingLent & (1u << slot)))
                  break;
            }
            if (k == METAL_STAGING_SLOTS)
               return VIDEO_TEXTURE_UPDATE_DROPPED;
            /* The copy out of this slot from METAL_STAGING_SLOTS
             * frames ago has not finished: the frame is dropped rather
             * than written over the GPU's shoulder, which is the
             * policy the other backends keep. */
            if (__atomic_load_n(&t->_stagingBusy[slot], __ATOMIC_ACQUIRE))
               return VIDEO_TEXTURE_UPDATE_DROPPED;
            t->_stagingNext = (slot + 1) % METAL_STAGING_SLOTS;
         }
         off = (NSUInteger)slot * len;
         if (!(cb = metal_context_blit_command_buffer(md.context)))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         if (!(tex = metal_media_writable(md, t)))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         if (!(t->_stagingLent & (1u << slot)))
            memcpy((uint8_t *)t.staging.contents + off, ti->pixels, len);
#if TARGET_OS_OSX
         if (t.staging.storageMode == MTLStorageModeManaged)
            [t.staging didModifyRange:NSMakeRange(off, len)];
#endif
         if (!(bce = [cb blitCommandEncoder]))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         [bce copyFromBuffer:t.staging
                sourceOffset:off
           sourceBytesPerRow:bpp * ti->width
         sourceBytesPerImage:len
                  sourceSize:MTLSizeMake(ti->width, ti->height, 1)
                   toTexture:tex
            destinationSlice:0
            destinationLevel:0
           destinationOrigin:MTLOriginMake(0, 0, 0)];
         [bce endEncoding];
         t.texture = tex;
         t->_mediaHistory.copies = 0;
         __atomic_store_n(&t->_stagingBusy[slot], 1, __ATOMIC_RELEASE);
         {
            /* The slot is free again when this command buffer is done
             * with it. The handler holds the Texture so the flag it
             * clears is still there to clear. */
            Texture *held = t;
            [cb addCompletedHandler:^(id<MTLCommandBuffer> done) {
               (void)done;
               __atomic_store_n(&held->_stagingBusy[slot], 0,
                     __ATOMIC_RELEASE);
            }];
         }
      }
   }
   return VIDEO_TEXTURE_UPDATE_DONE;
}

#ifdef HAVE_THREADS
/* Runs on the video thread via CMD_CUSTOM_COMMAND; the outcome comes
 * back as the command's return value. */
static uintptr_t metal_texture_update_wrap(void *data)
{
   metal_texture_cmd_t *cmd = (metal_texture_cmd_t*)data;
   return (uintptr_t)metal_update_texture_internal(cmd->video_data,
         cmd->handle, cmd->image);
}
#endif

static enum video_texture_update metal_update_texture(void *video_data,
      uintptr_t handle, const struct texture_image *ti, bool threaded)
{
   if (!handle || !ti)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   /* The update encodes a blit into the context's blit command buffer, which
    * the video thread commits at frame end: the same single-thread
    * rule metal_load_texture follows for mipmapped loads, so under
    * threaded video it runs there too. */
   if (threaded)
   {
      metal_texture_cmd_t cmd;
      cmd.video_data  = video_data;
      cmd.image       = (struct texture_image *)ti;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = handle;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, metal_texture_update_wrap);
   }
#endif

   return metal_update_texture_internal(video_data, handle, ti);
}

/* On the driver's own thread (see texture_lend in video_driver.h):
 * the slot's staging memory, where the update's blit reads from */
static void *metal_texture_lend(void *video_data, uintptr_t handle,
      unsigned slot, size_t pitch, size_t *out_pitch)
{
   void *mem = NULL;
   if (!video_data || !handle || slot >= 2)
      return NULL;
   @autoreleasepool
   {
      Texture *t         = (__bridge Texture *)(void *)handle;
      id<MTLTexture> tex = t.texture;
      NSUInteger bpp, len;
      if (!tex || tex.mipmapLevelCount > 1)
         return NULL;
      bpp = (tex.pixelFormat == MTLPixelFormatRGBA16Float) ? 8 : 4;
      len = (NSUInteger)tex.width * tex.height * bpp;
      if (     (NSUInteger)pitch != (NSUInteger)tex.width * bpp
            || !metal_texture_staging(t, len))
         return NULL;
      t->_stagingLent |= 1u << slot;
      mem = (uint8_t *)t.staging.contents + (NSUInteger)slot * len;
   }
   if (mem && out_pitch)
      *out_pitch = pitch;
   return mem;
}

static bool metal_texture_lend_ready(void *video_data, uintptr_t handle,
      unsigned slot)
{
   Texture *t;
   if (!video_data || !handle || slot >= METAL_STAGING_SLOTS)
      return true;
   t = (__bridge Texture *)(void *)handle;
   if (!(t->_stagingLent & (1u << slot)))
      return true;
   return !__atomic_load_n(&t->_stagingBusy[slot], __ATOMIC_ACQUIRE);
}

typedef struct
{
   void    *data;
   unsigned dims;
   bool     fullscreen;
} metal_set_video_mode_args_t;

static void metal_set_video_mode_mainthread(void *userdata)
{
   metal_set_video_mode_args_t *args = (metal_set_video_mode_args_t*)userdata;
   MetalDriver *md                   = (__bridge MetalDriver *)args->data;

   [md applyVideoMode:args->dims fullscreen:args->fullscreen];
   [apple_platform setCursorVisible:!args->fullscreen];
}

static void metal_set_video_mode(void *data, unsigned dims,
      bool fullscreen)
{
   metal_set_video_mode_args_t args;

   if (!data)
      return;

   args.data       = data;
   args.dims       = dims;
   args.fullscreen = fullscreen;

   /* Window and full-screen surgery is AppKit/UIKit; with threaded
    * video this is reached from the worker thread. */
   cocoa_main_thread_sync(metal_set_video_mode_mainthread, &args);
}

static float metal_get_refresh_rate(void *data)
{
   /* Body consolidated into cocoa_common.m.  Kept as a named
    * poke entry because video_driver_get_refresh_rate falls back
    * to poke->get_refresh_rate when dispserv returns 0. */
   return cocoa_get_refresh_rate();
}

static void metal_set_filtering(void *data, unsigned index, bool smooth, bool ctx_scaling)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_main_view_set_filtering(md.frameView, index, smooth);
}

static void metal_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   MetalDriver *md = (__bridge MetalDriver *)data;

   md.keepAspect = YES;
   [md setNeedsResize];
}

static void metal_apply_state_changes(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   [md setNeedsResize];
}

static void metal_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims,
      float alpha)
{
   MetalDriver *md         = (__bridge MetalDriver *)data;
   bool menu_linear_filter;
   if (!md)
      return;
   /* What the last frame carried, not what the setting says now: the
    * video thread applies this from thread_update_driver_state(). */
   menu_linear_filter      = md.frameMenuLinearFilter;

   metal_menu_set_frame(&md->_menu, frame, dims,
         rgb32 ? RPixelFormatBGRA8Unorm : RPixelFormatBGRA4Unorm,
         menu_linear_filter ? RTextureFilterLinear : RTextureFilterNearest);
}

static void metal_set_texture_enable(void *data, bool state, bool full_screen)
{
   MetalDriver *md    = (__bridge MetalDriver *)data;
   if (!md)
      return;

   md->_menu.enabled  = state;
}

static void metal_show_mouse_mainthread(void *userdata)
{
   [apple_platform setCursorVisible:(userdata != NULL)];
}

static void metal_show_mouse(void *data, bool state)
{
   /* setCursorVisible is NSCursor (AppKit); with threaded video this
    * can be reached from the worker thread. */
   cocoa_main_thread_sync(metal_show_mouse_mainthread,
         state ? (void*)1 : NULL);
}

static bool metal_get_current_sw_framebuffer(void *data,
      struct retro_framebuffer *framebuffer)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return false;
   return metal_main_view_lend_framebuffer(md.frameView, framebuffer);
}

static bool metal_get_hw_render_interface(void *data,
      const struct retro_hw_render_interface **iface)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (     !md
         || video_driver_get_hw_context()->context_type
            != RETRO_HW_CONTEXT_METAL)
      return false;
   *iface = [md hwInterface];
   return true;
}

/* Video thread. The ring's fences are hw_fence_issued_*: the core commits
 * on the queue the frame was committed on, so its work runs after. */
static bool metal_hw_ring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   (void)semaphores; (void)num_semaphores; (void)src_queue_family;
   (void)cmd; (void)num_cmd;
   if (!md)
      return false;
   [md installCoreTexture:(__bridge id<MTLTexture>)image];
   return true;
}

static struct video_shader *metal_get_current_shader(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return NULL;

   return md.frameView->shader;
}

static uint32_t metal_get_flags(void *data)
{
   uint32_t flags  = 0;
   MetalDriver *md = (__bridge MetalDriver *)data;

   BIT32_SET(flags, GFX_CTX_FLAGS_CUSTOMIZABLE_SWAPCHAIN_IMAGES);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);
   if (metal_has_bgr10a2())
      BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif
   if (md && retro_atomic_load_acquire_int(&md.views->allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (md && retro_atomic_load_acquire_int(&md.views->fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);

   return flags;
}

static void metal_set_view_count(void *data, unsigned count)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_views_set_count(md.views, count);
}

static void metal_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len)
{
   /* Body consolidated into cocoa_common.m.  Kept as a named
    * poke entry because video_thread_wrapper.c's
    * thread_get_video_output_size calls poke->get_video_output_size
    * directly, bypassing dispserv_apple. */
   cocoa_get_video_output_size(dims, desc, desc_len);
}

/* HDR poke interface setters.
 *
 * These thin wrappers forward to the context.  When METAL_HDR_AVAILABLE is 0
 * the metal_context_* functions are no-ops, so the wrappers stay valid on older OSes
 * too (the poke interface entries just don't do anything observable).
 *
 * Paper-white and expand-gamut affect composite output per frame via the
 * shared HDRUniforms buffer.  Menu-nits is currently stored but unused;
 * it's reserved for a future separate-menu-compositor path that matches
 * Vulkan's vk->hdr.menu_nits.  Scanlines and subpixel layout drive the
 * CRT-mask branch in hdr_composite_fragment when the output resolution
 * is tall enough. */
static void metal_set_hdr_menu_nits(void *data, float menu_nits)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_context_set_hdr_menu_nits(md.context, menu_nits);
}

static void metal_set_hdr_paper_white_nits(void *data, float paper_white_nits)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_context_set_hdr_paper_white_nits(md.context, paper_white_nits);
}

static void metal_set_hdr_expand_gamut(void *data, unsigned expand_gamut)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_context_set_hdr_expand_gamut(md.context, expand_gamut);
}

static void metal_set_hdr_scanlines(void *data, bool scanlines)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_context_set_hdr_scanlines(md.context, scanlines);
}

static void metal_set_hdr_subpixel_layout(void *data, unsigned subpixel_layout)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_context_set_hdr_subpixel_layout(md.context, subpixel_layout);
}

static retro_time_t metal_get_last_present_time(void *data)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   return md ? metal_context_last_present_time(md.context) : 0;
}

static bool metal_supports_texture_format(void *video_data,
      enum texture_gpu_format fmt)
{
   /* A pix10 image loads as BGR10A2Unorm and updates as raw 32-bit
    * words into it. */
   if (fmt == TEXTURE_GPU_FORMAT_RGB10A2)
      return video_data != NULL && metal_has_bgr10a2();
   /* RGBA16Float from half floats loads and updates on every Apple
    * target */
   if (fmt == TEXTURE_GPU_FORMAT_RGBA16F)
      return video_data != NULL;
   /* Converted by the planar kernel, which every Metal device runs */
   if (fmt == TEXTURE_GPU_FORMAT_YUV420
         || fmt == TEXTURE_GPU_FORMAT_YUV420_STRIDED)
   {
      MetalDriver *md = (__bridge MetalDriver *)video_data;
      return md && metal_context_planar_available(md.context);
   }
   /* stock_fragment_linear shows such a texture as linear scRGB in the
    * RGBA16Float HDR overlay; in SDR there is no linear light */
   if (fmt == TEXTURE_GPU_FORMAT_SCRGB)
   {
      MetalDriver *mdl = (__bridge MetalDriver *)video_data;
      return mdl && mdl.context->hdr_enabled
         && metal_context_linear_shader(mdl.context) != nil;
   }
#if TARGET_OS_OSX
   MetalDriver  *md = (__bridge MetalDriver *)video_data;
   id<MTLDevice> dev;
   if (!md)
      return false;
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1:
      case TEXTURE_GPU_FORMAT_BC2:
      case TEXTURE_GPU_FORMAT_BC3:
      case TEXTURE_GPU_FORMAT_BC7:
      case TEXTURE_GPU_FORMAT_BC4:
      case TEXTURE_GPU_FORMAT_BC5:
         break;
      default:
         return false;
   }
   dev = md.context->device;
   if (apple_runtime_available(APPLE_RUNTIME_VER(11, 0, 0), 0, 0))
      return apple_rt_get_bool(dev,
            sel_registerName("supportsBCTextureCompression")) ? true : false;
   return true; /* BC always available on pre-11 (Intel) Macs */
#else
   (void)video_data;
   (void)fmt;
   return false;
#endif
}

static uintptr_t metal_load_texture_compressed(void *video_data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
#if TARGET_OS_OSX
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)video_data;
      Texture     *t;
      (void)threaded;
      if (!md || !tc || tc->num_mips == 0)
         return 0;
      t = metal_context_new_compressed_texture(md.context, tc, filter_type);
      if (!t)
         return 0;
      t->_mediaHistory.managed = true;
      return (uintptr_t)RARCH_BRIDGE_RETAINED(RARCH_AUTORELEASE_R(t));
   }
#else
   (void)video_data;
   (void)tc;
   (void)threaded;
   (void)filter_type;
   return 0;
#endif
}

/* The frame texture is 32-bit whatever the source; a 16-bit source is
 * converted into it from a staging texture. A new format changes only
 * that, and the frames' size is taken per frame already. */
/* The threaded wrapper's frame buffers, on the driver's own thread */
static void *metal_frame_mem_alloc(void *data, size_t size, uintptr_t *ident,
      bool *cached, unsigned *pitch_align)
{
   void *p = NULL;
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      if (md)
         p = metal_main_view_mem_alloc(md.frameView, size, ident);
   }
   /* Shared storage is host-cached, and a blit reads rows at any pitch
    * on a texel */
   *cached      = true;
   *pitch_align = 1;
   return p;
}

static bool metal_frame_mem_ready(void *data, uintptr_t ident)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   return !md || metal_main_view_mem_ready(md.frameView, ident);
}

static void metal_frame_mem_free(void *data, uintptr_t ident)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      if (md)
         metal_main_view_mem_free(md.frameView, ident);
   }
}

static bool metal_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   @autoreleasepool
   {
      MetalDriver *md = (__bridge MetalDriver *)data;
      (void)input_scale;
      if (!md || md.frameView->format == RPixelFormatBGR10A2Unorm)
         return false;
      metal_main_view_set_format(md.frameView,
            rgb32 ? RPixelFormatBGRX8Unorm : RPixelFormatB5G6R5Unorm);
      return true;
   }
}

/* METAL_FRAME_IMPORT_BEGIN */
static enum video_texture_update metal_import_texture(void *data, uintptr_t *handle,
      const video_frame_import_t *frame, enum texture_filter_type filter)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md || !handle || !frame || (filter != TEXTURE_FILTER_LINEAR
            && filter != TEXTURE_FILTER_NEAREST))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   @autoreleasepool
   {
      id<MTLDevice> device = md.context->device;
      id<MTLCommandBuffer> buffer = metal_context_blit_command_buffer(md.context);
      RArchMetalFrameLease *lease = metal_frame_validate(frame,
            (__bridge void *)device, (__bridge void *)buffer);
      Texture *texture = (__bridge Texture *)(void *)*handle;
      Texture *target = texture;
      bool planar = lease && (lease->view.pixfmt == IMAGE_PIXFMT_NV12
            || lease->view.pixfmt == IMAGE_PIXFMT_P010);
      MTLPixelFormat format;
      bool hdr = false;
      metal_frame_sdr_params_t params;
      if (!lease || (texture && (texture->_planar || texture->_stagingLent)))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      if (planar)
      {
         hdr = metal_frame_hdr_params(&lease->view, &params);
         if (!md.context->frame_sdr_pipeline
               || (hdr ? (!md.context->hdr_enabled || !metal_context_linear_shader(md.context))
                  : !metal_frame_sdr_params(&lease->view, &params))
               || (frame->output_pixfmt && frame->output_pixfmt != (hdr ? IMAGE_PIXFMT_FP16 : IMAGE_PIXFMT_8888)))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         format = hdr ? MTLPixelFormatRGBA16Float : MTLPixelFormatRGBA8Unorm;
      }
      else
      {
         if ((lease->view.pixfmt != IMAGE_PIXFMT_8888
                  && lease->view.pixfmt != IMAGE_PIXFMT_FP16)
               || (frame->output_pixfmt ? frame->output_pixfmt : IMAGE_PIXFMT_8888) != lease->view.pixfmt
               || lease->view.color.primaries != 1
               || lease->view.color.transfer != (lease->view.pixfmt == IMAGE_PIXFMT_FP16 ? 8u : 13u)
               || lease->view.color.matrix || lease->view.color.range != 2
               || (lease->view.pixfmt == IMAGE_PIXFMT_FP16
                  && (!md.context->hdr_enabled || !metal_context_linear_shader(md.context))))
            return VIDEO_TEXTURE_UPDATE_REFUSED;
         format = lease->planes[0].pixelFormat;
      }
      if (!target || target.texture.width != lease->view.width
            || target.texture.height != lease->view.height
            || target.texture.pixelFormat != format)
         target = RARCH_AUTORELEASE_R(metal_context_new_imported_texture(md.context,
               format, lease->view.width, lease->view.height, filter));
      if (!target)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      if (planar ? !(hdr ? metal_frame_convert_hdr(frame, (__bridge void *)device,
               (__bridge void *)buffer, md.context->frame_sdr_pipeline,
               (__bridge void *)target.texture) : metal_frame_convert_sdr(frame, (__bridge void *)device,
               (__bridge void *)buffer, md.context->frame_sdr_pipeline,
               (__bridge void *)target.texture))
            : !metal_frame_copy(frame, (__bridge void *)device,
               (__bridge void *)buffer, (__bridge void *)target.texture))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      if (!texture)
         *handle = (uintptr_t)RARCH_BRIDGE_RETAINED(target);
      else if (target != texture)
      {
         /* Encoded readers retain the old image; keep the public handle. */
         texture.texture = target.texture;
         texture.sampler = target.sampler;
      }
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
}
/* METAL_FRAME_IMPORT_END */

static enum video_texture_update metal_import_movie_frame(void *data,
      const video_frame_import_t *frame)
{
   MetalDriver *md = (__bridge MetalDriver*)data;
   if (!md || !md.frameView) return VIDEO_TEXTURE_UPDATE_REFUSED;
   md.frameView->frame_held.held_src = NULL;
   return metal_main_view_import_movie_frame(md.frameView, frame);
}

static bool metal_get_device(void *data, video_device_info_t *info)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   id<MTLDevice> device = md.context->device;
   if (!device || !info)
      return false;
   info->api                    = VIDEO_DEVICE_METAL;
   info->instance               = NULL;
   info->physical_device        = NULL;
   info->device                 = (__bridge void *)device;
   info->queue                  = NULL;
   info->get_instance_proc_addr  = NULL;
   info->queue_family           = 0;
   info->import_formats         = 0;
#ifdef METAL_HEVC_DRIVER
   if (metal_hevc_owns((__bridge void*)md))
   {
      info->import_formats = IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010;
      info->decode_backends = 1u << VIDEO_HW_DECODE_VIDEOTOOLBOX;
   }
#endif
   /* Movie frames in memory, through the planar kernel */
   if (metal_context_planar_available(md.context))
      info->import_formats |= IMAGE_PIXFMT_I420;
   return true;
}

static const video_poke_interface_t metal_poke_interface = {
   metal_get_flags,
   metal_load_texture,
   metal_unload_texture,
   metal_set_video_mode,
   metal_get_refresh_rate,
   metal_set_filtering,
   metal_get_video_output_size,
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   metal_set_aspect_ratio,
   metal_apply_state_changes,
   metal_set_texture_frame,
   metal_set_texture_enable,
   font_driver_render_msg,
   metal_show_mouse,
   NULL, /* grab_mouse_toggle */
   metal_get_current_shader,
   metal_get_current_sw_framebuffer,
   metal_get_hw_render_interface,
   metal_set_hdr_menu_nits,
   metal_set_hdr_paper_white_nits,
   metal_set_hdr_expand_gamut,
   metal_set_hdr_scanlines,
   metal_set_hdr_subpixel_layout,
   metal_supports_texture_format,
   metal_load_texture_compressed,
   NULL, /* present_last */
   metal_get_last_present_time,
   metal_hw_ring_install,
   hw_fence_issued_new,
   hw_fence_issued_free,
   hw_fence_issued_signal,
   hw_fence_issued_wait,
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   metal_update_texture,
   NULL, /* get_swap_interval_cap */
   metal_texture_lend,
   metal_texture_lend_ready,
   NULL, /* get_last_present_wait */
   metal_set_view_count,
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   metal_set_frame_format,
   metal_frame_mem_alloc,
   metal_frame_mem_ready,
   metal_frame_mem_free,
   metal_get_device,
   metal_import_texture,
   NULL, /* get_last_present_sync */
   metal_record_read,
   metal_import_movie_frame,
   NULL, /* get_menu_framebuffer */
   NULL, /* menu_mem_alloc */
   0,    /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   NULL, /* driver_pacing_set */
   NULL, /* driver_pacing_wait */
   NULL, /* driver_pacing_mark */
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   NULL, /* present_immediate */
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
   metal_read_viewport_begin,
   NULL, /* load_menu_masks */
   metal_record_acquire,
   NULL, /* grow_view_count */
   true, /* shader_off_posts */
   true  /* views_grow_posts */
};

static void metal_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &metal_poke_interface;
}

#ifdef HAVE_OVERLAY
static void metal_overlay_enable(void *data, bool state)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      md->_overlay.enabled = state;
}

static bool metal_overlay_load(void *data,
      const void *images, unsigned num_images)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return NO;

   return metal_overlay_set_images(&md->_overlay,
         (const struct texture_image *)images, NULL, num_images);
}

static bool metal_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (!md)
      return NO;

   return metal_overlay_set_images(&md->_overlay, NULL, textures,
         num_textures);
}

static void metal_overlay_tex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_overlay_set_coords(&md->_overlay, index, x, y, w, h);
}

static void metal_overlay_vertex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      metal_overlay_set_vertices(&md->_overlay, index, x, y, w, h);
}

static void metal_overlay_full_screen(void *data, bool enable)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   if (md)
      md->_overlay.fullscreen = enable;
}

static void metal_overlay_set_alpha(void *data, unsigned index, float mod)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   SpriteVertex *v = md ? metal_overlay_quad(&md->_overlay, index) : NULL;
   if (v)
      metal_overlay_set_color(&md->_overlay, index, rgba16_with_alpha(v->color, mod));
}

static void metal_overlay_set_tint(void *data, unsigned index, uint32_t rgb)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   SpriteVertex *v = md ? metal_overlay_quad(&md->_overlay, index) : NULL;
   if (v)
      metal_overlay_set_color(&md->_overlay, index, rgba16_with_tint(v->color, rgb));
}

static const video_overlay_interface_t metal_overlay_interface = {
   metal_overlay_enable,
   metal_overlay_load,
   metal_overlay_load_textures,
   metal_overlay_tex_geom,
   metal_overlay_vertex_geom,
   metal_overlay_full_screen,
   metal_overlay_set_alpha,
   NULL, NULL, metal_overlay_set_tint,
};

static void metal_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface)
{
   *iface = &metal_overlay_interface;
}
#endif

#ifdef HAVE_GFX_WIDGETS
static bool metal_widgets_enabled(void *data) { return true; }
#endif

static font_renderer_t metal_raster_font = {
   metal_raster_font_init,
   metal_raster_font_free,
   metal_raster_font_render_msg,
   "metal",
   metal_raster_font_get_glyph,
   metal_raster_font_bind_block,
   NULL, /* flush_block */
   metal_raster_font_get_message_width,
   metal_get_line_metrics
};

video_driver_t video_metal = {
   metal_init,
   metal_frame,
   metal_set_nonblock_state,
   metal_alive,
   metal_focus,
   metal_suppress_screensaver,
   metal_has_windowed,
   metal_set_shader,
   metal_free,
   "metal",
   metal_set_viewport,
   metal_set_rotation,
   metal_viewport_info,
   metal_read_viewport,
#ifdef HAVE_OVERLAY
   metal_get_overlay_interface,
#endif
   metal_get_poke_interface,
   NULL, /* wrap_type_to_enum */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   metal_shader_load_begin,
   metal_shader_load_step,
#else
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#endif
#ifdef HAVE_GFX_WIDGETS
   metal_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   metal_read_viewport_hdr,
   &metal_raster_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   metal_read_viewport_bgrx,
   true, /* max_geometry_in_place */
   false, /* views_images */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   1u << RARCH_SHADER_SLANG, /* screen_presets */
   0,    /* unpadded_tail_alignment */
   true  /* shader_loads_away */
#else
   0,    /* screen_presets */
   0,    /* unpadded_tail_alignment */
   false /* shader_loads_away */
#endif
};

static bool gfx_display_metal_media_shader_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   MetalDriver *md = (__bridge MetalDriver *)data;
   Texture *texture = (__bridge Texture *)(void *)image;
   metal_views_t *vs = md.views;
   struct retro_video_view view;
   struct metal_views_draw draw;
   video_views_rect_t rect;
   float colour[16] = {0};
   id<MTLRenderPipelineState> saved;
   if (!md || !texture || !vs->media_shader_enabled || !md.frameView->shader)
      return false;
   if (md.context->hdr_enabled && texture.texture.pixelFormat == MTLPixelFormatRGBA16Float
         && !metal_viewer_ready(md.frameView, vs)) return false;
   if (!vs->media_chain && !vs->media_shader_attempted)
   {
      vs->media_shader_attempted = true;
      vs->media_chain = metal_main_view_chain_new_media(md.frameView, YES);
   }
   if (!vs->media_chain) return false;
   if (!vs->tried) metal_views_init(vs);
   if (vs->failed || (md.context->hdr_enabled && !vs->media_rect16)) return false;
   memset(&view, 0, sizeof(view));
   view.width = VIDEO_SCALE_W(source_dims);
   view.height = VIDEO_SCALE_H(source_dims);
   gfx_media_history_begin(&texture->_mediaHistory, (uintptr_t)vs->media_chain,
         vs->media_chain->media_source == image, vs->media_chain->history_made);
   vs->media_chain->media_source = image;
   vs->media_chain->media_history = &texture->_mediaHistory;
   vs->media_chain->media_owner = texture;
   metal_main_view_chain_render_external(md.frameView, vs->media_chain,
         texture.texture, &view, dims, true);
   vs->media_chain->media_history = NULL;
   vs->media_chain->media_owner = nil;
   draw.video_info = NULL;
   draw.rce = metal_context_rce(md.context);
   draw.sampler = texture.sampler;
   draw.src_dims = source_dims;
   rect.pos = VIDEO_POS_PACK(VIDEO_POS_X(pos), (int)VIDEO_SCALE_H(video_dims)
         - VIDEO_POS_Y(pos) - (int)VIDEO_SCALE_H(dims));
   rect.dims = dims;
   saved = vs->rect;
   if (md.context->hdr_enabled)
   {
      vs->rect = vs->media_rect16;
      hdr_viewer_colour_rows(colour, true, metal_context_hdr_menu_nits(md.context),
            metal_context_hdr_expand_gamut(md.context));
      colour[12] = (float)metal_main_view_viewer_output_mode(md.frameView);
      [draw.rce setFragmentBytes:colour length:sizeof(colour) atIndex:1];
   }
   metal_views_draw_pass(vs, &draw, vs->media_chain, &rect, &rect);
   vs->rect = saved;
   return true;
}

static enum video_texture_update gfx_display_metal_music_upload(void *data,
      uintptr_t texture, unsigned row, const void *pixels)
{
   MetalDriver *md = (__bridge MetalDriver*)data;
   if (!md || !texture) return VIDEO_TEXTURE_UPDATE_REFUSED;
   return metal_display_update_music(&md->_display,
         (__bridge Texture*)(void*)texture, row, pixels);
}

gfx_display_ctx_driver_t gfx_display_ctx_metal = {
   gfx_display_metal_draw,
   gfx_display_metal_draw_pipeline,
   gfx_display_metal_blend_begin,
   gfx_display_metal_blend_end,
   gfx_display_metal_get_default_mvp,
   gfx_display_metal_get_default_vertices,
   gfx_display_metal_get_default_tex_coords,
   &metal_raster_font,
   GFX_VIDEO_DRIVER_METAL,
   "metal",
   false,
   /* handles_vertex_strip: this driver's draw walks
    * draw->coords->vertices rather than reading a fixed four, so a
    * strip may be handed to it whole.
    *
    * It was missing entirely, which is what the pointer-to-bool
    * warning was reporting: scissor_begin was landing in this bool,
    * scissor_end in scissor_begin, and scissor_end was left null. The
    * compiler had been saying so for a while. */
   true,
   gfx_display_metal_scissor_begin,
   gfx_display_metal_scissor_end,
   gfx_display_metal_mesh_draw,
   gfx_display_metal_bloom_begin,
   gfx_display_metal_bloom_end,
   gfx_display_metal_bloom_composite,
   gfx_display_metal_effect_install,
   gfx_display_metal_media_shader_draw,
   gfx_display_metal_blur_rect,
   gfx_display_metal_music_upload,
};
