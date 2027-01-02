/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

/* What the Direct3D 9 drivers share to have a core render with their
 * device: libretro_d3d9.h. How the driver compiles its own shaders does
 * not enter into it: the core draws with its own, and hands over a
 * texture. */

#ifndef _D3D9_HW_H
#define _D3D9_HW_H

#include "d3d9_common.h"
#include "../video_driver.h"

#ifdef D3D9_HW_RENDER
#include "../video_thread_hw_fence.h"
#ifdef HAVE_RUNAHEAD
#include "../../runahead.h"
#endif

/* --- libretro_d3d9.h ----------------------------------------------------
 * The core and the driver take turns on the device. Unthreaded they never
 * overlap and a turn is bookkeeping. Under the wrapper the turn is one
 * atomic word; a waiting frontend goes first, and a waiter parks on an
 * eventcount. The frontend takes it for the frame, restore, a
 * screenshot, and for the fonts and textures it makes,
 * fills and drops (d3d9_device_begin), which the video thread does
 * between frames as well. The wrapper's other commands run while the main
 * thread waits. */

#define D3D9_HW_TURN_CORE     1
#define D3D9_HW_TURN_FRONTEND 2
#define D3D9_HW_TURN_WAITING  4

#ifdef HAVE_THREADS
/* Until the turn word has none of @busy, or changed */
static void d3d9_hw_turn_park(d3d9_video_t *d3d, int busy)
{
   int key = retro_eventcount_prepare_wait(&d3d->hw.turn_ec);
   if (retro_atomic_load_acquire_int(&d3d->hw.turn) & busy)
      retro_eventcount_commit_wait(&d3d->hw.turn_ec, key);
   else
      retro_eventcount_cancel_wait(&d3d->hw.turn_ec);
}
#endif

/* The frontend's turn; recursive on the frontend's thread */
static void d3d9_hw_enter(d3d9_video_t *d3d)
{
   if (!d3d->hw.enable)
      return;
   if (d3d->hw.fe_depth++)
      return;
#ifdef HAVE_THREADS
   if (d3d->hw.shared)
   {
      for (;;)
      {
         int t = retro_atomic_load_acquire_int(&d3d->hw.turn);
         if (!(t & (D3D9_HW_TURN_CORE | D3D9_HW_TURN_FRONTEND)))
         {
            if (retro_atomic_cas_int(&d3d->hw.turn, t,
                     D3D9_HW_TURN_FRONTEND))
               break;
            continue;
         }
         /* Say so, then wait for the core to give it back */
         if (     !(t & D3D9_HW_TURN_WAITING)
               && !retro_atomic_cas_int(&d3d->hw.turn, t,
                  t | D3D9_HW_TURN_WAITING))
            continue;
         d3d9_hw_turn_park(d3d, D3D9_HW_TURN_CORE);
      }
   }
#endif
}

static void d3d9_hw_leave(d3d9_video_t *d3d)
{
   if (!d3d->hw.enable || --d3d->hw.fe_depth)
      return;
   /* On the way out: unthreaded, the core's callbacks may lock and
    * unlock inside the frontend's turn */
   d3d->hw.frontend_used = true;
#ifdef HAVE_THREADS
   if (d3d->hw.shared)
   {
      retro_atomic_store_release_int(&d3d->hw.turn, 0);
      retro_eventcount_notify(&d3d->hw.turn_ec);
   }
#endif
}

static bool d3d9_hw_lock_context(void *handle)
{
   bool used;
   d3d9_video_t *d3d = (d3d9_video_t*)handle;
#ifdef HAVE_THREADS
   if (d3d->hw.shared)
   {
      /* Only the holder finds its own id: it clears it before release */
      int self = (int)GetCurrentThreadId();
      if (retro_atomic_load_relaxed_int(&d3d->hw.core_tid) == self)
      {
         d3d->hw.core_depth++;
         return false;
      }
      while (!retro_atomic_cas_int(&d3d->hw.turn, 0, D3D9_HW_TURN_CORE))
         d3d9_hw_turn_park(d3d, ~0);
      retro_atomic_store_relaxed_int(&d3d->hw.core_tid, self);
   }
#endif
   d3d->hw.core_depth++;
   used                  = d3d->hw.frontend_used;
   d3d->hw.frontend_used = false;
   return used;
}

static void d3d9_hw_unlock_context(void *handle)
{
   d3d9_video_t *d3d = (d3d9_video_t*)handle;
   if (!d3d->hw.core_depth || --d3d->hw.core_depth)
      return;
#ifdef HAVE_THREADS
   if (d3d->hw.shared)
   {
      int t;
      retro_atomic_store_relaxed_int(&d3d->hw.core_tid, 0);
      /* The waiting bit stays: the frontend goes first */
      do
      {
         t = retro_atomic_load_acquire_int(&d3d->hw.turn);
      } while (!retro_atomic_cas_int(&d3d->hw.turn, t,
               t & ~D3D9_HW_TURN_CORE));
      if (t & D3D9_HW_TURN_WAITING)
         retro_eventcount_notify(&d3d->hw.turn_ec);
   }
#endif
}

/* With the device held: the release may be the texture's last */
static void d3d9_hw_take_texture(d3d9_video_t *d3d,
      LPDIRECT3DTEXTURE9 tex)
{
   D3DSURFACE_DESC desc;
   if (tex == d3d->hw.tex)
      return;
   if (tex)
      IDirect3DTexture9_AddRef(tex);
   if (d3d->hw.tex)
      IDirect3DTexture9_Release(d3d->hw.tex);
   d3d->hw.tex      = tex;
   d3d->hw.tex_dims = 0;
   if (tex && SUCCEEDED(IDirect3DTexture9_GetLevelDesc(tex, 0, &desc)))
      d3d->hw.tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);
}

static void d3d9_hw_set_texture(void *handle, LPDIRECT3DTEXTURE9 tex)
{
   d3d9_hw_take_texture((d3d9_video_t*)handle, tex);
}

/* No wrapper: the frame reads the texture inside video_refresh */
static unsigned d3d9_hw_get_sync_index(void *handle)
{
   (void)handle;
   return 0;
}

static unsigned d3d9_hw_get_sync_index_mask(void *handle)
{
   (void)handle;
   return 1;
}

static void d3d9_hw_wait_sync_index(void *handle)
{
   (void)handle;
}

/* A device without Ex loses the core's default pool on a reset */
static bool d3d9_hw_reset_costs(d3d9_video_t *d3d)
{
   return d3d->hw.enable && !d3d9_dev_is_ex(d3d->dev);
}

/* and the core could only be told of it on its own thread */
static bool d3d9_hw_reset_barred(d3d9_video_t *d3d)
{
   return d3d->hw.shared && d3d9_hw_reset_costs(d3d);
}

/* Once until d3d9_hw_context_reset; never on the video thread */
static void d3d9_hw_context_destroy(d3d9_video_t *d3d)
{
   struct retro_hw_render_callback *hwr;
   if (!d3d->hw.enable || d3d->hw.lost || d3d->hw.shared)
      return;
   d3d9_hw_take_texture(d3d, NULL);
   d3d->hw.lost = true;
   hwr          = video_driver_get_hw_context();
#ifdef HAVE_RUNAHEAD
   /* Managed states may hold objects of the context about to go */
   serialization_clear_history();
#endif
   if (hwr->context_destroy)
      hwr->context_destroy();
}

static void d3d9_hw_context_reset(d3d9_video_t *d3d)
{
   struct retro_hw_render_callback *hwr = video_driver_get_hw_context();
   d3d->hw.iface.device  = d3d->dev;
   d3d->hw.lost          = false;
   d3d->hw.frontend_used = true;
   if (hwr->context_reset)
      hwr->context_reset();
}

/* The state the driver's drawing assumes, which the core may change */
static void d3d9_hw_state_record(d3d9_video_t *d3d)
{
   unsigned i;
   LPDIRECT3DDEVICE9 dev = d3d->dev;
   if (FAILED(IDirect3DDevice9_BeginStateBlock(dev)))
      return;
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, D3DZB_FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_FILLMODE, D3DFILL_SOLID);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_STENCILENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_CLIPPLANEENABLE, 0);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, TRUE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_SRGBWRITEENABLE, FALSE);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_MULTISAMPLEMASK, 0xFFFFFFFF);
   IDirect3DDevice9_SetRenderState(dev, D3DRS_WRAP0, 0);
   IDirect3DDevice9_SetStreamSourceFreq(dev, 0, 1);
   /* A frame of any size: no border to sample */
   IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
   IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
   for (i = 0; i < 16; i++)
   {
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MAXMIPLEVEL, 0);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_MIPMAPLODBIAS, 0);
      IDirect3DDevice9_SetSamplerState(dev, i, D3DSAMP_SRGBTEXTURE, 0);
   }
   if (FAILED(IDirect3DDevice9_EndStateBlock(dev, &d3d->hw.state)))
      d3d->hw.state = NULL;
}

static void d3d9_hw_state_apply(d3d9_video_t *d3d)
{
   unsigned i;
   LPDIRECT3DSURFACE9 back = NULL;
   if (d3d->hw.state)
      IDirect3DStateBlock9_Apply(d3d->hw.state);
   /* Also sets the viewport and the scissor rect to the whole of it */
   if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(d3d->dev, 0, 0,
               D3DBACKBUFFER_TYPE_MONO, &back)))
   {
      IDirect3DDevice9_SetRenderTarget(d3d->dev, 0, back);
      IDirect3DSurface9_Release(back);
   }
   for (i = 1; i < 4; i++)
      IDirect3DDevice9_SetRenderTarget(d3d->dev, i, NULL);
   IDirect3DDevice9_SetDepthStencilSurface(d3d->dev, NULL);
}

/* The wrapper's ring hands over the slot's texture by pointer; the frame
 * takes the driver's reference, holding the device */
static bool d3d9_hw_ring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   (void)semaphores; (void)num_semaphores; (void)src_queue_family;
   (void)cmd; (void)num_cmd;
   if (!d3d || !d3d->hw.enable || !image)
      return false;
   d3d->hw.ring_tex = (LPDIRECT3DTEXTURE9)image;
   return true;
}

/* @compile: the driver's D3DCompile, NULL if it found none; @tag its log
 * tag */
static void d3d9_hw_init(d3d9_video_t *d3d, const video_info_t *info,
      retro_d3d9_compile_t compile, const char *tag)
{
   d3d->hw.shared                    = false;
#ifdef HAVE_THREADS
   d3d->hw.shared                    = info->is_threaded
      && retro_eventcount_init(&d3d->hw.turn_ec);
   retro_atomic_int_init(&d3d->hw.turn, 0);
   retro_atomic_int_init(&d3d->hw.core_tid, 0);
#endif
   d3d->hw.frontend_used             = true;
   d3d->hw.iface.interface_type      = RETRO_HW_RENDER_INTERFACE_D3D9;
   d3d->hw.iface.interface_version   = RETRO_HW_RENDER_INTERFACE_D3D9_VERSION;
   d3d->hw.iface.handle              = d3d;
   d3d->hw.iface.device              = d3d->dev;
   d3d->hw.iface.D3DCompile          = compile;
   d3d->hw.iface.lock_context        = d3d9_hw_lock_context;
   d3d->hw.iface.unlock_context      = d3d9_hw_unlock_context;
   d3d->hw.iface.set_texture         = d3d9_hw_set_texture;
   d3d->hw.iface.get_sync_index      = d3d9_hw_get_sync_index;
   d3d->hw.iface.get_sync_index_mask = d3d9_hw_get_sync_index_mask;
   d3d->hw.iface.wait_sync_index     = d3d9_hw_wait_sync_index;
   RARCH_LOG("%s Hardware render interface version %u%s.\n", tag,
         d3d->hw.iface.interface_version,
         d3d->hw.shared ? ", device shared with the video thread" : "");
}

enum d3d9_hw_restore
{
   D3D9_HW_RESTORE_GO = 0, /* and d3d9_hw_restore_end after it */
   D3D9_HW_RESTORE_KEEP,   /* the device stays as it is */
   D3D9_HW_RESTORE_REBUILD /* not here: the main thread makes a new one */
};

/* Before the driver resets the device or makes its own objects anew */
static enum d3d9_hw_restore d3d9_hw_restore_begin(d3d9_video_t *d3d,
      const char *tag)
{
   if (d3d->hw.enable && d3d->hw.shared)
   {
      if (d3d->hw.reinit_asked)
         return D3D9_HW_RESTORE_REBUILD;
      /* Only a new interval comes here (a lost device asks the main
       * thread for a rebuild): the core could only be told on its own
       * thread, and a rebuild starts at the configured interval again,
       * so the device keeps the one it has. */
      if (d3d->needs_restore && d3d9_hw_reset_costs(d3d))
      {
         if (!d3d->hw.interval_kept)
            RARCH_WARN("%s Threaded video without Direct3D9Ex: "
                  "V-Sync stays as the device was made.\n", tag);
         d3d->hw.interval_kept = true;
         d3d->needs_restore    = false;
         return D3D9_HW_RESTORE_KEEP;
      }
   }
   if (d3d->needs_restore && d3d9_hw_reset_costs(d3d))
      d3d9_hw_context_destroy(d3d);
   d3d9_hw_enter(d3d);
   return D3D9_HW_RESTORE_GO;
}

static void d3d9_hw_restore_end(d3d9_video_t *d3d, bool restored)
{
   d3d9_hw_leave(d3d);
   if (restored && d3d->hw.lost)
      d3d9_hw_context_reset(d3d);
}

/* The frontend's turn for a frame, d3d9_hw_leave after it, and the ring's
 * texture taken up; false if there is no device to draw it with */
static bool d3d9_hw_frame_begin(d3d9_video_t *d3d)
{
   d3d9_hw_enter(d3d);
   if (d3d->hw.ring_tex)
   {
      d3d9_hw_take_texture(d3d, d3d->hw.ring_tex);
      d3d->hw.ring_tex = NULL;
   }
   return !(d3d->hw.shared && d3d->hw.reinit_asked && d3d->needs_restore);
}

/* The driver's hold on the core's texture, as the driver goes */
static void d3d9_hw_free(d3d9_video_t *d3d)
{
   d3d9_hw_take_texture(d3d, NULL);
   d3d->hw.ring_tex = NULL;
#ifdef HAVE_THREADS
   if (d3d->hw.shared)
      retro_eventcount_free(&d3d->hw.turn_ec);
#endif
}

static bool d3d9_get_hw_render_interface(void *data,
      const struct retro_hw_render_interface **iface)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   *iface            = (const struct retro_hw_render_interface*)
      &d3d->hw.iface;
   return d3d->hw.enable;
}

static void d3d9_invalidate_hw_render_cache(void *data)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   if (!d3d || !d3d->hw.enable)
      return;
   d3d9_hw_enter(d3d);
   d3d9_hw_take_texture(d3d, NULL);
   d3d->hw.ring_tex = NULL;
   d3d9_hw_leave(d3d);
}

/* Queued by the wrapper, so the core may be on the device meanwhile */
static bool d3d9_hw_screenshot_poll(void *handle, bool block)
{
   bool ret;
   d3d9_video_t *d3d = d3d9_screenshot_driver(handle);
   d3d9_hw_enter(d3d);
   ret = d3d9_screenshot_poll(handle, block);
   d3d9_hw_leave(d3d);
   return ret;
}

static void d3d9_hw_screenshot_release(void *handle)
{
   d3d9_video_t *d3d = d3d9_screenshot_driver(handle);
   d3d9_hw_enter(d3d);
   d3d9_screenshot_release(handle);
   d3d9_hw_leave(d3d);
}
#endif

/* Around what uses the device outside the frame. The video thread makes
 * and drops fonts and textures between frames too, and a hardware core
 * may be on the device then (libretro_d3d9.h). */
static void d3d9_device_begin(d3d9_video_t *d3d)
{
#ifdef D3D9_HW_RENDER
   if (d3d)
      d3d9_hw_enter(d3d);
#endif
}

static void d3d9_device_end(d3d9_video_t *d3d)
{
#ifdef D3D9_HW_RENDER
   if (d3d)
      d3d9_hw_leave(d3d);
#endif
}

#ifndef _XBOX
/* Immutable menu icons do not need the persistent system-memory twin
 * used by updatable Ex textures. Upload one strip, then keep separate
 * default-pool textures so filtering stays inside each icon. */
static bool d3d9_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   d3d9_video_t *video = (d3d9_video_t*)data;
   LPDIRECT3DSURFACE9 stage = NULL;
   D3DLOCKED_RECT map;
   unsigned i, y, size;
   bool mip = filter == TEXTURE_FILTER_MIPMAP_LINEAR || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   bool ok = false;

   if (r8 || !video || !video->dev || !images || !ids || count < 2 || count > 8)
      return false;
   size = images[0].width;
   if (!size || size > 256)
      return false;
   for (i = 0; i < count; i++)
      if (images[i].width != size || images[i].height != size
            || !images[i].pixels || images[i].fp16 || images[i].pix10
            || images[i].planar || images[i].compressed)
         return false;
   d3d9_device_begin(video);
   memset(ids, 0, count * sizeof(*ids));
   if (!d3d9_dev_is_ex(video->dev) ||
         FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(video->dev,
               size, size * count, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &stage, NULL)))
      goto end;
   if (FAILED(IDirect3DSurface9_LockRect(stage, &map, NULL, D3DLOCK_NOSYSLOCK)))
      goto end;
   for (i = 0; i < count; i++)
      for (y = 0; y < size; y++)
         memcpy((uint8_t*)map.pBits + (i * size + y) * map.Pitch,
               images[i].pixels + y * size, size * 4);
   if (FAILED(IDirect3DSurface9_UnlockRect(stage)))
      goto end;
   for (i = 0; i < count; i++)
   {
      LPDIRECT3DTEXTURE9 tex = NULL;
      LPDIRECT3DSURFACE9 dst = NULL;
      RECT src = {0};
      HRESULT hr;
      src.top = i * size;
      src.right = size;
      src.bottom = src.top + size;
      if (FAILED(IDirect3DDevice9_CreateTexture(video->dev, size, size, 1,
                  mip ? D3DUSAGE_AUTOGENMIPMAP : 0, D3DFMT_A8R8G8B8,
                  D3DPOOL_DEFAULT, &tex, NULL)))
         goto end;
      ids[i] = (uintptr_t)tex;
      if (FAILED(IDirect3DTexture9_GetSurfaceLevel(tex, 0, &dst)))
         goto end;
      hr = IDirect3DDevice9_UpdateSurface(video->dev, stage, &src, dst, NULL);
      IDirect3DSurface9_Release(dst);
      if (FAILED(hr))
         goto end;
   }
   ok = true;
end:
   if (stage)
      IDirect3DSurface9_Release(stage);
   if (!ok)
      for (i = 0; i < count; i++)
         if (ids[i])
            IDirect3DTexture9_Release((LPDIRECT3DTEXTURE9)ids[i]);
   d3d9_device_end(video);
   return ok;
}

static bool d3d9_device_read_viewport_begin(void *data,
      video_readback_t *rb, bool hdr)
{
   bool began;
   (void)hdr;
   d3d9_device_begin((d3d9_video_t*)data);
   began = d3d9_screenshot_begin((d3d9_video_t*)data, rb);
   d3d9_device_end((d3d9_video_t*)data);
   if (!began)
      return false;
#ifdef D3D9_HW_RENDER
   rb->poll    = d3d9_hw_screenshot_poll;
   rb->release = d3d9_hw_screenshot_release;
#endif
   return true;
}
#endif

static uintptr_t d3d9_device_load_texture_compressed(void *data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   uintptr_t id;
   /* Declined there under threading, on the main thread: no turn to take */
   if (threaded)
      return 0;
   d3d9_device_begin((d3d9_video_t*)data);
   id = d3d9_load_texture_compressed(data, tc, threaded, filter_type);
   d3d9_device_end((d3d9_video_t*)data);
   return id;
}

#endif
