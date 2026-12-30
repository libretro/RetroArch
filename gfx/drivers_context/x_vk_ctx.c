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

#include <stdint.h>
#include <stdlib.h>
#include <signal.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <string/stdstring.h>
#include <compat/strcasestr.h>
#include <retro_timers.h>
#include <X11/Xatom.h>
#include <X11/Xlib-xcb.h>
#include <xcb/xcb.h>

#include "../../configuration.h"
#include "../../frontend/frontend_driver.h"
#include "../../input/input_driver.h"
#include "../../verbosity.h"
#include "../common/x11_common.h"

#ifdef HAVE_XINERAMA
#include "../common/xinerama_common.h"
#endif

#include "../common/vulkan_common.h"

typedef struct gfx_ctx_x_vk_data
{
#ifdef HAVE_XF86VM
   bool should_reset_mode;
#endif
   bool is_fullscreen;
   /* Whether a present goes past a compositor
    * (gfx_ctx_x_vk_present_immediate) */
   bool uncomposed;

   int interval;

   gfx_ctx_vulkan_data_t vk;
   /* The swapchain's own connection to the server, see
    * gfx_ctx_x_vk_wsi_connection(). */
   xcb_connection_t *wsi_conn;
} gfx_ctx_x_vk_data_t;

typedef struct x_vk_hints
{
   unsigned long flags;
   unsigned long functions;
   unsigned long decorations;
   long          inputMode;
   unsigned long status;
} x_vk_hints_t;


static int x_vk_nul_handler(Display *dpy, XErrorEvent *event) { return 0; }

#ifdef HAVE_VIDEO_WINDOWS
static xcb_connection_t *gfx_ctx_x_vk_wsi_connection(
      gfx_ctx_x_vk_data_t *x);

/* On the visual the main window takes; what draws to the window, and
 * how, is the video driver's. */
static bool gfx_ctx_x_vk_window_create(void *data,
      const video_window_request_t *request, video_window_native_t *window)
{
   XVisualInfo vi_template;
   XVisualInfo *vi;
   bool ok;
   int nvisuals = 0;
   if (!data || !g_x11_dpy)
      return false;
   memset(&vi_template, 0, sizeof(vi_template));
   vi_template.screen = DefaultScreen(g_x11_dpy);
   if (!(vi = XGetVisualInfo(g_x11_dpy, VisualScreenMask, &vi_template,
               &nvisuals)))
      return false;
   ok = nvisuals > 0 && x11_video_window_create(data, request, window,
         vi->visual, vi->depth);
   XFree(vi);
   if (ok)
   {
      /* As vulkan_surface_create() takes the main window's */
      window->display = gfx_ctx_x_vk_wsi_connection(
            (gfx_ctx_x_vk_data_t*)data);
      window->surface = &((x11_video_window_t*)window->state)->handle;
      x11_video_window_show(window, NULL, None);
   }
   return ok;
}

/* Kept by the last driver: adopted where it is on the visual a window
 * made now would be on */
static bool gfx_ctx_x_vk_window_take(void *data, unsigned screen,
      video_window_native_t *window, unsigned *display)
{
   XVisualInfo vi_template;
   XVisualInfo *vi;
   bool ok;
   int nvisuals = 0;
   if (!data || !g_x11_dpy)
      return false;
   memset(&vi_template, 0, sizeof(vi_template));
   vi_template.screen = DefaultScreen(g_x11_dpy);
   if (!(vi = XGetVisualInfo(g_x11_dpy, VisualScreenMask, &vi_template,
               &nvisuals)))
      return false;
   ok = nvisuals > 0 && x11_video_window_take(data, screen, window,
         display, vi->visualid);
   XFree(vi);
   if (ok)
   {
      window->display = gfx_ctx_x_vk_wsi_connection(
            (gfx_ctx_x_vk_data_t*)data);
      window->surface = &((x11_video_window_t*)window->state)->handle;
      x11_video_window_taken(window);
   }
   return ok;
}

static const gfx_ctx_window_driver_t gfx_ctx_x_vk_windows = {
   gfx_ctx_x_vk_window_create,
   x11_video_window_update,
   x11_video_window_poll,
   NULL, /* bind_gl */
   NULL, /* present_gl */
   x11_video_window_destroy,
   x11_video_window_keep,
   gfx_ctx_x_vk_window_take
};
#endif

/* The swapchain presents through a connection of its own. A software
 * WSI writes each frame into its connection as image data, and every
 * request the frontend makes on a shared connection - the input
 * driver's keymap and pointer queries, the event pump - would wait
 * behind that frame. Nothing the frontend asks the server then queues
 * behind a present, whichever thread presents. The window is the
 * frontend's; the server does not care which client draws to it. The
 * frontend's own connection is used only if a second one cannot be
 * opened. */
static xcb_connection_t *gfx_ctx_x_vk_wsi_connection(
      gfx_ctx_x_vk_data_t *x)
{
   if (!x->wsi_conn)
   {
      xcb_connection_t *conn = xcb_connect(DisplayString(g_x11_dpy), NULL);
      if (xcb_connection_has_error(conn))
      {
         xcb_disconnect(conn);
         RARCH_WARN("[Vulkan] No second X connection for the swapchain,"
               " presenting on the frontend's.\n");
         return XGetXCBConnection(g_x11_dpy);
      }
      x->wsi_conn = conn;
   }
   return x->wsi_conn;
}

static void gfx_ctx_x_vk_destroy_resources(gfx_ctx_x_vk_data_t *x)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (g_x11_dpy)
      x11_video_windows_free(x, x11_video_window_destroy);
#endif
   x11_input_ctx_destroy();

   if (g_x11_dpy)
   {
      vulkan_context_destroy(&x->vk, g_x11_win != 0);
   }

   /* After the swapchain and surface: the server frees what the
    * swapchain made on this connection when it closes. */
   if (x->wsi_conn)
   {
      xcb_disconnect(x->wsi_conn);
      x->wsi_conn = NULL;
   }

   if (g_x11_win && g_x11_dpy)
   {
#ifdef HAVE_XINERAMA
      /* Save last used monitor for later. */
      xinerama_save_last_used_monitor(DefaultRootWindow(g_x11_dpy));
#endif
      x11_window_destroy(false);
   }

   x11_colormap_destroy();

#ifdef HAVE_XF86VM
   if (g_x11_dpy)
   {
      if (x->should_reset_mode)
      {
         x11_exit_fullscreen(g_x11_dpy);
         x->should_reset_mode = false;
      }
   }
#endif
}

static void gfx_ctx_x_vk_destroy(void *data)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;
   if (!x)
      return;

   gfx_ctx_x_vk_destroy_resources(x);

   free(data);
}

static void gfx_ctx_x_vk_swap_interval(void *data, int interval)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;

   if (x->interval != interval)
   {
      x->interval     = interval;
      if (x->vk.swapchain)
         x->vk.flags |= VK_DATA_FLAG_NEED_NEW_SWAPCHAIN;
   }
}

static bool gfx_ctx_x_vk_presentable(void *data)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;
   /* Unmapped is asked of X directly; the swapchain check covers the
    * moment before it has been torn down or rebuilt. */
   if (!x11_presentable(data))
      return false;
   return x && x->vk.swapchain != VK_NULL_HANDLE;
}

static void gfx_ctx_x_vk_swap_buffers(void *data)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;

   if (x->vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
   {
      x->vk.context.flags &= ~VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;
      /* No swapchain - the window is minimised or zero-sized, and
       * the create is retried in vulkan_acquire_next_image() below,
       * which throttles that path itself. Nothing to present and
       * nothing to wait for here. */
      if (x->vk.swapchain != VK_NULL_HANDLE)
         vulkan_present(&x->vk, x->vk.context.current_swapchain_index);
   }
   vulkan_acquire_next_image(&x->vk);
}

static void gfx_ctx_x_vk_check_window(void *data, bool *quit,
      bool *resize, unsigned *dims)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;
   x11_check_window(data, quit, resize, dims);

   if (x->vk.flags & VK_DATA_FLAG_NEED_NEW_SWAPCHAIN)
      *resize = true;
}

static bool gfx_ctx_x_vk_set_resize(void *data, unsigned dims)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;

   if (!x)
      return false;

   /*
    * X11 loses focus on monitor/resolution swap and exits fullscreen.
    * Set window on top again to maintain both fullscreen and resolution.
    */
   if (x->is_fullscreen)
   {
      XMapRaised(g_x11_dpy, g_x11_win);
      RARCH_LOG("[Vulkan] Resized fullscreen resolution to %ux%u.\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   }

   /* FIXME/TODO - threading error here */

   if (!vulkan_create_swapchain(&x->vk, dims, x->interval))
   {
      RARCH_ERR("[Vulkan] Failed to update swapchain.\n");
      x->vk.swapchain              = VK_NULL_HANDLE;
      return false;
   }

   if (x->vk.flags & VK_DATA_FLAG_CREATED_NEW_SWAPCHAIN)
   {
      vulkan_acquire_next_image(&x->vk);
      x->vk.context.flags         |=  VK_CTX_FLAG_INVALID_SWAPCHAIN;
   }
   x->vk.flags                    &= ~VK_DATA_FLAG_NEED_NEW_SWAPCHAIN;
   return true;
}

static void *gfx_ctx_x_vk_init(void *data)
{
   int nelements           = 0;
   int major               = 0;
   int minor               = 0;
   gfx_ctx_x_vk_data_t *x  = (gfx_ctx_x_vk_data_t*)
      calloc(1, sizeof(gfx_ctx_x_vk_data_t));

   if (!x)
      return NULL;

   XInitThreads();

   if (!x11_connect())
      goto error;

   /* Use XCB WSI since it's the most supported WSI over legacy Xlib. */
   if (!vulkan_context_init(&x->vk, VULKAN_WSI_XCB))
      goto error;

   return x;

error:
   if (x)
   {
      gfx_ctx_x_vk_destroy_resources(x);
      free(x);
   }
   g_x11_screen = 0;

   return NULL;
}

static bool gfx_ctx_x_vk_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   XEvent event;
#ifdef HAVE_XF86VM
   bool true_full            = false;
#endif
   int val                   = 0;
   int x_off                 = 0;
   int y_off                 = 0;
   XVisualInfo *vi           = NULL;
   XSetWindowAttributes swa  = {0};
   int (*old_handler)(Display*, XErrorEvent*) = NULL;
   gfx_ctx_x_vk_data_t *x    = (gfx_ctx_x_vk_data_t*)data;
   Atom net_wm_icon          = XInternAtom(g_x11_dpy, "_NET_WM_ICON", False);
   Atom cardinal             = XInternAtom(g_x11_dpy, "CARDINAL", False);
   settings_t *settings      = config_get_ptr();
   unsigned opacity          = settings->uints.video_window_opacity 
      * ((unsigned)-1 / 100.0);
   bool disable_composition  = settings->bools.video_disable_composition;
   bool show_decorations     = settings->bools.video_window_show_decorations;
   bool windowed_full        = settings->bools.video_windowed_fullscreen;
   unsigned video_monitor_index = settings->uints.video_monitor_index;

   frontend_driver_install_signal_handler();

   if (!x)
      return false;

   /* A toggle of the window there is, by its window manager */
   if (g_x11_win && x11_fullscreen_in_place())
   {
      x->is_fullscreen = fullscreen;
      x->uncomposed    = x11_fullscreen_change(dims, fullscreen,
            disable_composition, video_monitor_index);
      return true;
   }

   {
      XVisualInfo vi_template;
      /* For default case, just try to obtain a visual from template. */
      int nvisuals = 0;

      memset(&vi_template, 0, sizeof(vi_template));
      vi_template.screen = DefaultScreen(g_x11_dpy);
      vi                 = XGetVisualInfo(g_x11_dpy, VisualScreenMask, &vi_template, &nvisuals);
      if (!vi || nvisuals < 1)
         goto error;
   }

   swa.colormap = g_x11_cmap = XCreateColormap(g_x11_dpy,
         RootWindow(g_x11_dpy, vi->screen), vi->visual, AllocNone);
   swa.event_mask            = StructureNotifyMask 
	                     | KeyPressMask 
			     | KeyReleaseMask
                             | LeaveWindowMask 
			     | EnterWindowMask
                             | ButtonReleaseMask 
			     | ButtonPressMask
                             | FocusChangeMask;
   swa.override_redirect     = False;

   x->is_fullscreen          = fullscreen;

#ifdef HAVE_XF86VM
   if (fullscreen && !windowed_full)
   {
      if (x11_enter_fullscreen(g_x11_dpy, width, height))
      {
         char *wm_name           = x11_get_wm_name(g_x11_dpy);
         x->should_reset_mode    = true;
         true_full               = true;

         if (wm_name)
         {
            RARCH_LOG("[Vulkan] Window manager is %s.\n", wm_name);

            if (compat_strcasestr(wm_name, "xfwm"))
            {
               RARCH_LOG("[Vulkan] Using override-redirect workaround.\n");
               swa.override_redirect = True;
            }
            free(wm_name);
         }
         if (!x11_has_net_wm_fullscreen(g_x11_dpy))
            swa.override_redirect = True;
      }
      else
         RARCH_ERR("[Vulkan] Entering true fullscreen failed. Will attempt windowed mode.\n");
   }
#endif

   if (video_monitor_index)
      g_x11_screen = video_monitor_index - 1;

#ifdef HAVE_XINERAMA
   if (fullscreen || g_x11_screen != 0)
   {
      unsigned new_width  = width;
      unsigned new_height = height;

      if (xinerama_get_coord(g_x11_dpy, g_x11_screen,
               &x_off, &y_off, &new_width, &new_height))
         RARCH_LOG("[Vulkan] Using Xinerama on screen #%u.\n", g_x11_screen);
      else
         RARCH_LOG("[Vulkan] Xinerama is not active on screen.\n");

      if (fullscreen)
      {
         width  = new_width;
         height = new_height;
      }
   }
#endif

   RARCH_DBG("[Vulkan] X = %d, Y = %d, W = %u, H = %u.\n",
         x_off, y_off, width, height);

   g_x11_win = XCreateWindow(g_x11_dpy, RootWindow(g_x11_dpy, vi->screen),
         x_off, y_off, width, height, 0,
         vi->depth, InputOutput, vi->visual,
         CWBorderPixel | CWColormap | CWEventMask | CWOverrideRedirect,
         &swa);
   XSetWindowBackground(g_x11_dpy, g_x11_win, 0);

   XChangeProperty(g_x11_dpy, g_x11_win, net_wm_icon, cardinal, 32, PropModeReplace, (const unsigned char*)x11_retroarch_icon, (int)x11_retroarch_icon_len);

   if (fullscreen && disable_composition)
   {
      uint32_t                value = 1;
      Atom net_wm_bypass_compositor = XInternAtom(g_x11_dpy, "_NET_WM_BYPASS_COMPOSITOR", False);

      RARCH_LOG("[Vulkan] Requesting compositor bypass.\n");
      XChangeProperty(g_x11_dpy, g_x11_win, net_wm_bypass_compositor, cardinal, 32, PropModeReplace, (const unsigned char*)&value, 1);
   }

   x->uncomposed = x11_window_uncomposed(fullscreen && disable_composition);

   if (opacity < (unsigned)-1)
   {
      Atom net_wm_opacity = XInternAtom(g_x11_dpy, "_NET_WM_WINDOW_OPACITY", False);
      XChangeProperty(g_x11_dpy, g_x11_win, net_wm_opacity, cardinal, 32, PropModeReplace, (const unsigned char*)&opacity, 1);
   }

   if (!show_decorations)
   {
      /* We could have just set _NET_WM_WINDOW_TYPE_DOCK instead, 
       * but that removes the window from any taskbar/panel,
       * so we are forced to use the old motif hints method. */
      x_vk_hints_t hints;
      Atom property     = XInternAtom(g_x11_dpy, "_MOTIF_WM_HINTS", False);

      hints.flags       = 2;
      hints.decorations = 0;

      XChangeProperty(g_x11_dpy, g_x11_win, property, property, 32, PropModeReplace, (const unsigned char*)&hints, 5);
   }

   x11_set_window_attr(g_x11_dpy, g_x11_win);
   x11_update_title(NULL);

   if (fullscreen)
   {
      /* Give the window a fullscreen hint before it is shown.
       * This helps GNOME + X11 enter fullscreen properly */
      x11_set_net_wm_fullscreen_hint(g_x11_dpy, g_x11_win);
   }

   if (fullscreen)
      x11_show_mouse(data, false);

#ifdef HAVE_XF86VM
   if (true_full)
   {
      RARCH_LOG("[Vulkan] Using true fullscreen.\n");
      XMapRaised(g_x11_dpy, g_x11_win);
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
   }
   else
#endif
   if (fullscreen)
   {
      /* We attempted true fullscreen, but failed.
       * Attempt using windowed fullscreen. */

      XMapRaised(g_x11_dpy, g_x11_win);
      RARCH_LOG("[Vulkan] Using windowed fullscreen.\n");

      /* We have to move the window to the screen we want
       * to go fullscreen on first.
       * x_off and y_off usually get ignored in XCreateWindow().
       */
      x11_move_window(g_x11_dpy, g_x11_win, x_off, y_off, width, height);
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
   }
   else
   {
      XMapWindow(g_x11_dpy, g_x11_win);
      /* If we want to map the window on a different screen,
       * we'll have to do it by force.
       * Otherwise, we should try to let the window manager sort it out.
       * x_off and y_off usually get ignored in XCreateWindow(). */
      if (g_x11_screen)
         x11_move_window(g_x11_dpy, g_x11_win, x_off, y_off, width, height);
   }

   x11_event_queue_check(&event);

   if (fullscreen)
   {
      /* Ask for fullscreen again after the window is visible. Some
       * GNOME + X11 setups ignore the first request if it happens too
       * early, which causes RetroArch to only maximise the window */
      x11_set_net_wm_fullscreen(g_x11_dpy, g_x11_win);
      XFlush(g_x11_dpy);
   }

   {
      bool quit, resize;
      unsigned dims = 0;
      x11_check_window(x, &quit, &resize, &dims);

      /* FIXME/TODO - threading error here */

      /* Use XCB surface since it's the most supported WSI. */
      if (!vulkan_surface_create(&x->vk, VULKAN_WSI_XCB,
               gfx_ctx_x_vk_wsi_connection(x), &g_x11_win,
               VIDEO_SCALE_PACK(width, height), x->interval))
         goto error;
   }

   XSync(g_x11_dpy, False);

   x11_install_quit_atom();

   gfx_ctx_x_vk_swap_interval(data, x->interval);

   /* This can blow up on some drivers.
    * It's not fatal, so override errors for this call. */
   old_handler = XSetErrorHandler(x_vk_nul_handler);
   XSetInputFocus(g_x11_dpy, g_x11_win, RevertToNone, CurrentTime);
   XSync(g_x11_dpy, False);
   XSetErrorHandler(old_handler);

   XFree(vi);
   vi = NULL;

#ifdef HAVE_XF86VM
   if (!x11_input_ctx_new(true_full))
      goto error;
#else
   if (!x11_input_ctx_new(false))
      goto error;
#endif
   x11_fullscreen_window_made(VIDEO_SCALE_PACK(width, height), fullscreen,
#ifdef HAVE_XF86VM
         true_full
#else
         false
#endif
         );

   return true;

error:
   if (vi)
      XFree(vi);

   /* Do not destroy `x` here.  The caller in
    * gfx/drivers/vulkan.c::vulkan_init treats a false return
    * from set_video_mode as a failure of the in-flight `vk_t`
    * construction and runs vulkan_free() on it, which calls
    * ctx_driver->destroy(ctx_data) -- i.e. gfx_ctx_x_vk_destroy()
    * -- on the very pointer we already freed.  That second call
    * walks freed memory in gfx_ctx_x_vk_destroy_resources() and
    * then free()s the same pointer again.  Leave cleanup to the
    * caller's single normal-path destroy.  Cocoa / Android
    * already do this; this matches them. */
   g_x11_screen = 0;

   return false;
}

static void gfx_ctx_x_vk_input_driver(void *data,
      const char *joypad_name)
{
   /* no input driver of this context's own: the frontend starts the
    * one that goes with an X11 window */
   input_driver_video_window(INPUT_WINDOW_X11, NULL);
}

static enum gfx_ctx_api gfx_ctx_x_vk_get_api(void *data)
{
   return GFX_CTX_VULKAN_API;
}

static bool gfx_ctx_x_vk_bind_api(void *data, enum gfx_ctx_api api,
      unsigned major, unsigned minor) { return (api == GFX_CTX_VULKAN_API); }

static void gfx_ctx_x_vk_bind_hw_render(void *data, bool enable) { }

static void *gfx_ctx_x_vk_get_context_data(void *data)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;
   return &x->vk.context;
}

static uint32_t gfx_ctx_x_vk_get_flags(void *data)
{
   gfx_ctx_x_vk_data_t *x     = (gfx_ctx_x_vk_data_t*)data;
   uint32_t flags             = 0;

   if (x11_fullscreen_in_place())
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);

   /* What the swapchain settled when it was made, rather than a walk of
    * present_modes while the thread that draws rewrites it */
   if (retro_atomic_load_acquire_int(
            &x->vk.context.supports_adaptive_vsync))
      BIT32_SET(flags, GFX_CTX_FLAGS_ADAPTIVE_VSYNC);

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
#endif

   return flags;
}

static void gfx_ctx_x_vk_set_flags(void *data, uint32_t flags) { }

/* The swapchain's mode is the driver's to know; whether a compositor
 * shows the window is this context's. */
static bool gfx_ctx_x_vk_present_immediate(void *data)
{
   gfx_ctx_x_vk_data_t *x = (gfx_ctx_x_vk_data_t*)data;
   return x && x->uncomposed;
}

const gfx_ctx_driver_t gfx_ctx_vk_x = {
   gfx_ctx_x_vk_init,
   gfx_ctx_x_vk_destroy,
   gfx_ctx_x_vk_get_api,
   gfx_ctx_x_vk_bind_api,
   gfx_ctx_x_vk_swap_interval,
   gfx_ctx_x_vk_set_video_mode,
   x11_get_video_size,
#ifdef HAVE_XF86VM
   x11_get_refresh_rate,
#else
   NULL,
#endif
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_metrics - handled by display server */
   NULL,
   x11_update_title,
   gfx_ctx_x_vk_check_window,
   gfx_ctx_x_vk_set_resize,
   x11_has_focus,
   x11_suspend_screensaver,
   true, /* has_windowed */
   gfx_ctx_x_vk_swap_buffers,
   gfx_ctx_x_vk_input_driver,
   NULL, /* get_proc_address */
   NULL,
   NULL,
   x11_show_mouse,
   "vk_x",
   gfx_ctx_x_vk_get_flags,
   gfx_ctx_x_vk_set_flags,

   gfx_ctx_x_vk_bind_hw_render,
   gfx_ctx_x_vk_get_context_data,
   NULL, /* make_current */
   NULL, /* create_surface */
   NULL  /* destroy_surface */,
   gfx_ctx_x_vk_presentable,
   NULL, /* last_present_time */
   NULL, /* release_current */
   NULL, /* shared_context_new */
   NULL, /* shared_context_bind */
   NULL, /* shared_context_free */
#ifdef HAVE_VIDEO_WINDOWS
   &gfx_ctx_x_vk_windows,
#else
   NULL, /* windows */
#endif
   gfx_ctx_x_vk_present_immediate
};
