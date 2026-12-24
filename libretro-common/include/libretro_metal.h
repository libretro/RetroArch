/* Copyright (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------------
 * The following license statement only applies to this libretro API header (libretro_metal.h)
 * ---------------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the
 * "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following
 * conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef LIBRETRO_METAL_H__
#define LIBRETRO_METAL_H__

#include "libretro.h"

/* Metal's objects are void pointers here, so that a core in C or C++ can
 * use this header as well as one in Objective-C, which casts them (under
 * ARC with __bridge). No call here takes a reference away or hands one
 * over. */

#define RETRO_HW_RENDER_INTERFACE_METAL_VERSION 1

/* The id<MTLTexture> with the frame, before
 * video_refresh(RETRO_HW_FRAME_BUFFER_VALID). The width and height given
 * to video_refresh say how much of it, from its top left corner.
 *
 * A 2D texture of one sample, on `device`, with MTLTextureUsageShaderRead,
 * of a format whose values are shown as they are: BGRA8Unorm, RGBA8Unorm
 * or one with more bits, not an _sRGB one. The frontend draws from the
 * texture itself where it can, and keeps a reference for as long as it
 * needs. NULL withdraws the texture: the frames after it have none. */
typedef void (*retro_metal_set_texture_t)(void *handle, void *texture);

/* The frontend goes on reading a texture after video_refresh returns, to
 * draw a frame again or later. So a core keeps one per sync index: bit N
 * of get_sync_index_mask() set means N is an index, and get_sync_index()
 * is the one to render the next frame with. It moves on in video_refresh.
 *
 * What a core renders into the current index's texture has been put behind
 * the frontend's last use of it on `command_queue`, so there is nothing
 * to wait for before rendering. That is about the texture only: memory the
 * CPU writes is free once the core's own command buffers that read it have
 * completed. */
typedef unsigned (*retro_metal_get_sync_index_t)(void *handle);
typedef unsigned (*retro_metal_get_sync_index_mask_t)(void *handle);

/* Returns when the frontend has committed all its uses of the current
 * index's texture. For a core that renders before it knows whether there
 * will be a frame, or outside retro_run; video_refresh has done it for the
 * index it moved to. */
typedef void (*retro_metal_wait_sync_index_t)(void *handle);

/* From RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, in context_reset or
 * after, for a core that asked for RETRO_HW_CONTEXT_METAL. Valid until
 * context_destroy. The calls are made from the thread that calls
 * retro_run. The system can be as old as macOS 10.11, iOS 9 or tvOS 9,
 * with Metal 1.1: ask before using more.
 *
 * A core that sets retro_hw_render_callback::cache_context keeps all of
 * this when the frontend restarts its video, for fullscreen say, and is
 * told nothing. It is still destroyed and reset if the video comes back on
 * another GPU, or with threaded video turned on or off.
 *
 * `device` is the frontend's id<MTLDevice> and `command_queue` its
 * id<MTLCommandQueue>, which the core renders on: it commits the command
 * buffers a frame is made of before it calls video_refresh. Command
 * buffers on a queue run in the order they were committed and Metal keeps
 * track of who writes a texture, so no fence or wait is needed on either
 * side.
 *
 * A core can render on a queue of its own, for work beside the frontend's,
 * with an MTLEvent (macOS 10.14, iOS 12) between the two. Around each frame
 * it commits two empty command buffers on `command_queue`: before it draws
 * into an index's texture again, one that signals the event, which runs
 * once the frontend has read the texture and which the core's queue waits
 * for; and before video_refresh, one that waits for what the core's queue
 * signals when the frame is done.
 *
 * Metal has the first row of a texture at the top, and so does the frame:
 * retro_hw_render_callback::bottom_left_origin is not looked at, nor are
 * get_current_framebuffer and get_proc_address there. */
struct retro_hw_render_interface_metal
{
   /* RETRO_HW_RENDER_INTERFACE_METAL */
   enum retro_hw_render_interface_type interface_type;
   /* RETRO_HW_RENDER_INTERFACE_METAL_VERSION */
   unsigned interface_version;

   /* Passed to every call */
   void *handle;

   void *device;
   void *command_queue;

   retro_metal_set_texture_t         set_texture;
   retro_metal_get_sync_index_t      get_sync_index;
   retro_metal_get_sync_index_mask_t get_sync_index_mask;
   retro_metal_wait_sync_index_t     wait_sync_index;
};

#endif
