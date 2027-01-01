/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <stdlib.h>
#include <compat/strl.h>

#ifdef HAVE_NETWORKING
#include <net/net_compat.h>
#include <net/net_socket.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#include "../font_driver.h"
#include "../common/cpu_frame_xrgb.h"
#include "../common/cpu_menu_memory.h"

#include "../../driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../../frontend/frontend_driver.h"

#define xstr(s) str(s)

/* A host that is down must not hang the frontend at startup; the
 * connect is retried this many times and then the driver fails. */
#define NETWORK_VIDEO_CONNECT_ATTEMPTS 5
#define str(s) #s

typedef struct network
{
   /* The menu's frame, a copy where it is not in menu_mem */
   const void *menu_source;
   void *menu_frame;
   size_t menu_frame_cap;
   cpu_frame_xrgb_t xrgb;
   gfx_cpu_menu_memory_t menu_mem;
   int fd;
   enum scaler_pix_fmt video_fmt;
   enum scaler_pix_fmt menu_fmt;
   unsigned menu_dims;
   unsigned menu_pitch;
   /* The size every frame is sent at: the core's last */
   unsigned screen_dims;
   uint16_t port;
   char address[256];
} network_video_t;

static void gfx_ctx_network_input_driver(
      const char *joypad_driver)
{
   (void)joypad_driver;
   /* no input driver of this driver's own: there is no window system
    * here, and the frontend starts the one that goes with that */
   input_driver_video_window(INPUT_WINDOW_KMS, NULL);
}

static void *network_gfx_init(const video_info_t *video)
{
   int fd;
   struct addrinfo *addr = NULL, *next_addr = NULL;
   settings_t *settings                 = config_get_ptr();
   unsigned retries                     = 0;
   network_video_t *network             = (network_video_t*)calloc(1, sizeof(*network));
   const char *joypad_driver            = settings->arrays.input_joypad_driver;


   if (!network)
      return NULL;

   network->video_fmt                   = video->rgb32
      ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565;

   gfx_ctx_network_input_driver(joypad_driver);

   strlcpy(network->address, xstr(NETWORK_VIDEO_HOST), sizeof(network->address));
   network->port = NETWORK_VIDEO_PORT;

   RARCH_LOG("[Network] Connecting to host %s:%d...\n", network->address, network->port);
try_connect:
   retries++;
   fd = socket_init((void**)&addr, network->port, network->address, SOCKET_TYPE_STREAM, 0);

   for (next_addr = addr; fd >= 0; fd = socket_next((void**)&next_addr))
   {
      if (socket_connect_with_timeout(fd, next_addr, 5000))
      {
         /* socket_connect_with_timeout makes the socket non-blocking. */
         if (socket_set_block(fd, true))
            break;
      }

      socket_close(fd);
   }

   if (addr)
      freeaddrinfo_retro(addr);

   network->fd = fd;

   if (network->fd >= 0)
      RARCH_LOG("[Network] Connected to host.\n");
   else
   {
      /* Bounded. socket_connect_with_timeout() above already spends up
       * to five seconds per address, so a host that is down costs about
       * that per attempt on its own; the second between rounds is for a
       * host that refuses instantly - nothing listening on the port -
       * so it is not hammered. Unbounded, as this was, a host that
       * never answers hung the frontend at startup with no way out but
       * killing it. */
      if (retries < NETWORK_VIDEO_CONNECT_ATTEMPTS)
      {
         RARCH_LOG("[Network] Could not connect to host, retrying (%u of %u)...\n",
               retries, (unsigned)NETWORK_VIDEO_CONNECT_ATTEMPTS);
         retro_sleep(1000);
         goto try_connect;
      }
      RARCH_ERR("[Network] Could not connect to host %s:%d after %u attempts.\n",
            network->address, network->port, retries);
      free(network);
      return NULL;
   }

   RARCH_LOG("[Network] Init complete.\n");

   return network;
}

/* Every frame goes out as packed XRGB8888 words the size of the core's */
static bool network_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   const uint32_t *out       = NULL;
   network_video_t *network  = (network_video_t*)data;
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif

   if (!frame || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return true;

#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);
#endif

   /* The 4x4 frame stands in for a core's where there is none */
   if (VIDEO_SCALE_W(dims) > 4 && VIDEO_SCALE_H(dims) > 4)
      network->screen_dims = dims;

#ifdef HAVE_MENU
   if (menu_is_alive)
      out = cpu_frame_xrgb(&network->xrgb, network->screen_dims,
            network->menu_source, network->menu_dims, network->menu_pitch,
            network->menu_fmt);
   else
#endif
   if (network->screen_dims == dims)
      out = cpu_frame_xrgb(&network->xrgb, dims, frame, dims, pitch,
            network->video_fmt);

   if (out && network->fd >= 0)
      socket_send_all_blocking(network->fd, out,
            VIDEO_SCALE_AREA(network->screen_dims) * sizeof(uint32_t), true);

   if (msg)
      font_driver_render_msg(network, msg, strlen(msg), NULL, NULL);

   return true;
}

static void network_gfx_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }

static bool network_gfx_alive(void *data)
{
   /* The video_driver_get_output_dims + conditional set_size dance that
    * used to live here was a copy-paste from d3d8_alive, where the
    * intermediate win32_check_window call mutates the fetched
    * size on window resize.  The network driver has no equivalent
    * windowing step, so the get/set was reading and writing back
    * the same values -- a pure no-op.  Drop it. */
   (void)data;
   return true;
}

static bool network_gfx_focus(void *data) { return true; }
static bool network_gfx_suppress_screensaver(void *data, bool enable) { return false; }
static bool network_gfx_has_windowed(void *data) { return true; }

static void network_gfx_free(void *data)
{
   network_video_t *network = (network_video_t*)data;

   if (!network)
      return;

   if (network->fd >= 0)
      socket_close(network->fd);

   gfx_cpu_menu_memory_destroy(&network->menu_mem);
   cpu_frame_xrgb_free(&network->xrgb);
   free(network->menu_frame);
   free(network);
}

static bool network_gfx_set_shader(void *data,
      enum rarch_shader_type type, const char *path) { return false; }
static void network_gfx_set_rotation(void *data,
      unsigned rotation) { }

#ifdef HAVE_THREADS
/* The menu's frames are composed here when the threaded wrapper asks, and
 * drawn from where they lie */
static void *network_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   network_video_t *vid = (network_video_t*)data;
   return gfx_cpu_menu_memory_alloc(vid ? &vid->menu_mem : NULL, size, id);
}

/* The one shown is drawn with every frame */
static bool network_menu_mem_ready(void *data, uintptr_t id)
{
   const network_video_t *vid = (const network_video_t*)data;
   return !vid || (uintptr_t)vid->menu_source != id;
}

static void network_menu_mem_free(void *data, uintptr_t id)
{
   network_video_t *vid = (network_video_t*)data;
   if (!vid)
      return;
   if ((uintptr_t)vid->menu_source == id)
      vid->menu_source = NULL;
   gfx_cpu_menu_memory_free(&vid->menu_mem, id);
}
#endif

static void network_set_texture_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha)
{
   network_video_t *vid = (network_video_t*)data;
   unsigned pitch = VIDEO_SCALE_W(dims) * (rgb32 ? 4 : 2);
   size_t required = (size_t)pitch * VIDEO_SCALE_H(dims);

   if (!vid || !frame || !required)
      return;

   if (!gfx_cpu_menu_memory_holds(&vid->menu_mem, frame))
   {
      if (required > vid->menu_frame_cap)
      {
         void *tmp = realloc(vid->menu_frame, required);
         if (!tmp)
            return;                     /* keep previous frame intact */
         vid->menu_frame     = tmp;
         vid->menu_frame_cap = required;
      }
      memcpy(vid->menu_frame, frame, required);
      frame = vid->menu_frame;
   }
   vid->menu_source  = frame;
   vid->menu_dims    = dims;
   vid->menu_pitch   = pitch;
   vid->menu_fmt     = rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGBA4444;
}

static void network_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len) { }
static void network_get_video_output_prev(void *data) { }
static void network_get_video_output_next(void *data) { }

static void network_set_video_mode(void *data, unsigned dims,
      bool fullscreen) { }

static const video_poke_interface_t network_poke_interface = {
   NULL, /* get_flags */
   NULL, /* load_texture */
   NULL, /* unload_texture */
   network_set_video_mode,
   NULL, /* get_refresh_rate */
   NULL, /* set_filtering */
   network_get_video_output_size,
   network_get_video_output_prev,
   network_get_video_output_next,
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   NULL, /* apply_state_changes */
#if defined(HAVE_MENU)
   network_set_texture_frame,
   NULL, /* set_texture_enable */
   font_driver_render_msg,
   NULL, /* show_mouse */
#else
   NULL, /* set_texture_frame */
   NULL, /* set_texture_enable */
   NULL, /* set_osd_msg */
   NULL, /* show_mouse */
#endif
   NULL, /* grab_mouse_toggle */
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   NULL, /* supports_texture_format */
   NULL, /* load_texture_compressed */
   NULL, /* present_last */
   NULL, /* get_last_present_time */
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   NULL, /* update_texture */
   NULL, /* get_swap_interval_cap */
   NULL, /* texture_lend */
   NULL, /* texture_lend_ready */
   NULL, /* get_last_present_wait */
   NULL, /* set_view_count */
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   NULL, /* frame_mem_alloc */
#ifdef HAVE_THREADS
   network_menu_mem_ready,
   network_menu_mem_free,
#else
   NULL, /* frame_mem_ready */
   NULL, /* frame_mem_free */
#endif
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   NULL, /* record_read */
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
#ifdef HAVE_THREADS
   network_menu_mem_alloc,
#else
   NULL, /* menu_mem_alloc */
#endif
   0 /* menu_mem_pitch_align */
};

static void network_gfx_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   *iface = &network_poke_interface;
}

static void network_gfx_set_viewport(void *data, unsigned dims,
      bool force_full, bool allow_rotate) { }

video_driver_t video_network = {
   network_gfx_init,
   network_gfx_frame,
   network_gfx_set_nonblock_state,
   network_gfx_alive,
   network_gfx_focus,
   network_gfx_suppress_screensaver,
   network_gfx_has_windowed,
   network_gfx_set_shader,
   network_gfx_free,
   "network",
   network_gfx_set_viewport,
   network_gfx_set_rotation,
   NULL, /* viewport_info */
   NULL, /* read_viewport */
#ifdef HAVE_OVERLAY
   NULL, /* overlay_interface */
#endif
   network_gfx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */
#endif
};
