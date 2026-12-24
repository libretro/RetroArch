/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../core_instance.h"

#if defined(HAVE_METAL) && defined(CORE_INSTANCE_HAVE_CONSOLES)

#include <string.h>

#include <Foundation/Foundation.h>
#include <Metal/Metal.h>

#include <defines/cocoa_defines.h>
#include <retro_miscellaneous.h>
#include <libretro_metal.h>

#include "video_session_metal.h"

#include "video_driver.h"
#include "../verbosity.h"

/* A console's textures are read as the session's frame is composed, by a
 * command buffer committed there and then, so the one it handed over last
 * is all that a frame composed anew can need: that, the next, and one more
 * for a core with memory of its own per index. */
#define SESSION_MTL_SYNC 3

typedef struct
{
   struct retro_hw_render_interface_metal iface;
   __unsafe_unretained id<MTLTexture> texture; /* owned */
   unsigned index;
} session_mtl_console_t;

typedef struct
{
   struct retro_hw_render_interface_metal driver;
   session_mtl_console_t consoles[VIDEO_SESSION_CONSOLES];
   __unsafe_unretained id<MTLTexture> frame;   /* owned; the driver's */
   __unsafe_unretained MTLRenderPassDescriptor *clear; /* owned */
   MTLPixelFormat refused;                     /* logged once */
} session_mtl_t;

static session_mtl_t session_mtl;

/* What a console is handed */

static void session_mtl_set_texture(void *handle, void *texture)
{
   session_mtl_console_t *c = (session_mtl_console_t*)handle;
   RARCH_STRUCT_ASSIGN(c->texture, (__bridge id<MTLTexture>)texture);
}

static unsigned session_mtl_get_sync_index(void *handle)
{
   return ((const session_mtl_console_t*)handle)->index;
}

static unsigned session_mtl_get_sync_index_mask(void *handle)
{
   (void)handle;
   return (1u << SESSION_MTL_SYNC) - 1;
}

static void session_mtl_wait_sync_index(void *handle) { (void)handle; }

static bool session_mtl_is_metal(
      const struct retro_hw_render_interface *driver)
{
   return driver && driver->interface_type == RETRO_HW_RENDER_INTERFACE_METAL;
}

bool video_session_metal_refresh(unsigned console,
      const struct retro_hw_render_interface *driver)
{
   const struct retro_hw_render_interface_metal *held =
      &session_mtl.consoles[console].iface;

   if (!session_mtl_is_metal(driver))
      return false;
   memcpy(&session_mtl.driver, driver, sizeof(session_mtl.driver));
   return held->device
      && (     held->device        != session_mtl.driver.device
            || held->command_queue != session_mtl.driver.command_queue);
}

const struct retro_hw_render_interface *video_session_metal_interface(
      unsigned console, const struct retro_hw_render_interface *driver)
{
   session_mtl_console_t *c;
   struct retro_hw_render_interface_metal iface;

   if (!session_mtl_is_metal(driver) || console >= VIDEO_SESSION_CONSOLES)
      return NULL;
   c = &session_mtl.consoles[console];
   /* a texture of the device before is no use to this one */
   if (video_session_metal_refresh(console, driver))
      video_session_metal_drop(console);
   memcpy(&iface, driver, sizeof(iface));
   iface.handle              = c;
   iface.set_texture         = session_mtl_set_texture;
   iface.get_sync_index      = session_mtl_get_sync_index;
   iface.get_sync_index_mask = session_mtl_get_sync_index_mask;
   iface.wait_sync_index     = session_mtl_wait_sync_index;
   /* a core's own threads may be reading it */
   if (memcmp(&iface, &c->iface, sizeof(iface)))
      memcpy(&c->iface, &iface, sizeof(iface));
   return (const struct retro_hw_render_interface*)&c->iface;
}

void video_session_metal_staged(unsigned console)
{
   session_mtl_console_t *c = &session_mtl.consoles[console];
   c->index                 = (c->index + 1) % SESSION_MTL_SYNC;
}

void video_session_metal_drop(unsigned console)
{
   session_mtl_console_t *c = &session_mtl.consoles[console];
   RARCH_STRUCT_ASSIGN(c->texture, nil);
   c->index = 0;
}

void video_session_metal_free(void)
{
   unsigned k;

   /* The interfaces stay as they are: console 0 has its context_destroy
    * yet to come, and calls through its own there. */
   for (k = 0; k < VIDEO_SESSION_CONSOLES; k++)
      video_session_metal_drop(k);
   RARCH_STRUCT_ASSIGN(session_mtl.frame, nil);
   RARCH_STRUCT_ASSIGN(session_mtl.clear, nil);
   session_mtl.refused = MTLPixelFormatInvalid;
}

/* The one texture, of the session frame's size and in the first console's
 * format. False when there can be none; @made says that it is a new one. */
static bool session_mtl_frame_make(id<MTLDevice> device, unsigned dims,
      MTLPixelFormat format, bool *made)
{
   MTLTextureDescriptor *td;
   id<MTLTexture> frame = session_mtl.frame;

   if (     frame
         && frame.device      == device
         && frame.pixelFormat == format
         && frame.width       == VIDEO_SCALE_W(dims)
         && frame.height      == VIDEO_SCALE_H(dims))
      return true;
   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return false;
   td             = [MTLTextureDescriptor
      texture2DDescriptorWithPixelFormat:format width:VIDEO_SCALE_W(dims)
      height:VIDEO_SCALE_H(dims) mipmapped:NO];
   td.storageMode = MTLStorageModePrivate;
   td.usage       = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
   RARCH_STRUCT_ASSIGN(session_mtl.frame,
         RARCH_AUTORELEASE_R([device newTextureWithDescriptor:td]));
   if (!session_mtl.frame)
   {
      RARCH_ERR("[Session] No texture of %ux%u for the consoles.\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      return false;
   }
   session_mtl.frame.label = @"Session frame";
   *made                   = true;
   return true;
}

static bool session_mtl_clear(id<MTLCommandBuffer> cb)
{
   id<MTLRenderCommandEncoder> rce;
   MTLRenderPassColorAttachmentDescriptor *color;

   if (!session_mtl.clear)
   {
      RARCH_STRUCT_ASSIGN(session_mtl.clear,
            RARCH_AUTORELEASE_R([MTLRenderPassDescriptor new]));
      color             = session_mtl.clear.colorAttachments[0];
      color.loadAction  = MTLLoadActionClear;
      color.storeAction = MTLStoreActionStore;
      color.clearColor  = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
   }
   color         = session_mtl.clear.colorAttachments[0];
   color.texture = session_mtl.frame;
   rce           = [cb renderCommandEncoderWithDescriptor:session_mtl.clear];
   color.texture = nil;
   [rce endEncoding];
   return rce != nil;
}

bool video_session_metal_compose(unsigned fresh, bool all)
{
   const video_driver_state_t *video_st = video_state_get_ptr();
   unsigned dims   = video_st->session_frame_dims;
   unsigned cell   = video_st->session_cell_dims;
   bool shown      = false;

   if (!session_mtl.driver.device || !session_mtl.driver.command_queue)
      return false;

   RARCH_AUTORELEASEPOOL_BEGIN
   {
      id<MTLCommandBuffer> cb       = nil;
      id<MTLBlitCommandEncoder> bce = nil;
      id<MTLTexture> first          = nil;
      unsigned k;

      for (k = 0; k < video_st->session_consoles && !first; k++)
         if (video_st->session_frames[k].data == RETRO_HW_FRAME_BUFFER_VALID)
            first = session_mtl.consoles[k].texture;
      if (first && session_mtl_frame_make(
               (__bridge id<MTLDevice>)session_mtl.driver.device, dims,
               first.pixelFormat, &all))
         cb = [(__bridge id<MTLCommandQueue>)session_mtl.driver.command_queue
            commandBuffer];
      if (cb)
      {
         cb.label = @"Session consoles";
         shown    = !all || session_mtl_clear(cb);
      }
      for (k = 0; shown && k < video_st->session_consoles; k++)
      {
         const video_session_frame_t *frame = &video_st->session_frames[k];
         id<MTLTexture> texture             = session_mtl.consoles[k].texture;
         NSUInteger x = VIDEO_POS_X(video_st->session_origins[k]);
         NSUInteger y = VIDEO_POS_Y(video_st->session_origins[k]);
         NSUInteger w = MIN(frame->width, VIDEO_SCALE_W(cell));
         NSUInteger h = MIN(frame->height, VIDEO_SCALE_H(cell));

         if (     !texture || frame->data != RETRO_HW_FRAME_BUFFER_VALID
               || !(all || (fresh & (1u << k))))
            continue;
         if (texture.pixelFormat != session_mtl.frame.pixelFormat)
         {
            if (session_mtl.refused != texture.pixelFormat)
               RARCH_ERR("[Session] Console %u hands over pixel format %u,"
                     " the first one %u.\n", k + 1,
                     (unsigned)texture.pixelFormat,
                     (unsigned)session_mtl.frame.pixelFormat);
            session_mtl.refused = texture.pixelFormat;
            continue;
         }
         w = MIN(w, texture.width);
         h = MIN(h, texture.height);
         if (     !w || !h || x + w > VIDEO_SCALE_W(dims)
               || y + h > VIDEO_SCALE_H(dims))
            continue;
         if (!bce)
            bce = [cb blitCommandEncoder];
         [bce copyFromTexture:texture sourceSlice:0 sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(w, h, 1)
                    toTexture:session_mtl.frame destinationSlice:0
             destinationLevel:0 destinationOrigin:MTLOriginMake(x, y, 0)];
      }
      [bce endEncoding];
      if (shown)
      {
         [cb commit];
         session_mtl.driver.set_texture(session_mtl.driver.handle,
               (__bridge void*)session_mtl.frame);
      }
   }
   RARCH_AUTORELEASEPOOL_END
   return shown;
}
#endif
