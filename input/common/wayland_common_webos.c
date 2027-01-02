/*  RetroArch - A frontend for libretro.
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

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <poll.h>
#include <unistd.h>
#include <string/stdstring.h>

#include "wayland_common.h"
#include "wayland_common_webos.h"
#include "config.def.h"
#include "../../frontend/frontend_driver.h"
#include "../../gfx/common/wayland_common.h"
#include "../../gfx/video_driver.h"
#include "../../verbosity.h"
#include "../../runloop.h"
#include "../input_keymaps.h"
#ifdef HAVE_MENU
#include "../../menu/menu_input.h"
#endif

#include "../../gfx/common/wayland/webos-shell.h"

#ifdef HAVE_WEBOS_EXTRA_PROTOS
#include "../../gfx/common/wayland/webos-foreign.h"
#include "../../gfx/common/wayland/webos-surface-group.h"
#include "../../gfx/common/wayland/webos-input-manager.h"
#endif

#ifdef HAVE_USERLAND
#include <webos-helpers/libhelpers.h>

#include <compat/strl.h>
#include <retro_atomic.h>
#include "formats/rjson.h"
#endif

#ifdef HAVE_USERLAND
/* Subscriptions live for the process: the bus keeps these
 * contexts and calls back through them from its own thread. */
static HContext webos_register_ctx;
static HContext webos_screensaver_ctx;
static char webos_client_name[64];
/* Whether the TV's screensaver is held off, published by the main
 * thread for the Luna callback */
static retro_atomic_int_t webos_screensaver_hold;
static bool webos_app_registered;
static bool webos_screensaver_registered;
#endif

uint8_t webos_wl_special_keymap[webos_wl_key_size] = {0};

typedef struct seat_info
{
   struct wl_seat *seat;
   uint32_t global_id;
   struct wl_keyboard *wl_keyboard;
   struct wl_pointer *wl_pointer;
   struct wl_touch *wl_touch;
   struct wp_cursor_shape_device_v1 *cursor_shape_device;
   struct zwp_relative_pointer_v1 *relative_pointer;
   struct wl_data_device *data_device;
   struct wl_list link;
   gfx_ctx_wayland_data_t *wl;
} seat_info_t;

const char *get_app_id()
{
   const char *appId = getenv("APPID");
   if (!appId || !*appId || strcmp(appId, "com.palm.devmode.openssh") == 0)
       appId = WEBOS_APP_ID;

   return appId;
}

bool LunaRequest(const char *uri,
   const char *payload,
   void *context)
{
#ifdef HAVE_USERLAND
   int ret = HLunaServiceCall(uri, payload, context);
   if (ret != 0)
   {
      RARCH_LOG("LunaRequest: call to %s failed (code %d)\n", uri, ret);
      return false;
   }
#endif
   return true;
}

#ifdef HAVE_USERLAND
static bool registerAppCallback(LSHandle* sh, LSMessage* msg, void* context)
{
   RARCH_DBG("[LunaRequest] registerAppCallback returned.\n");
   return true;
}

static void RegisterApp(void)
{
   if (webos_app_registered)
      return;

   webos_register_ctx.pub      = true;
   webos_register_ctx.multiple = true;
   webos_register_ctx.callback = &registerAppCallback;
   webos_register_ctx.userdata = NULL;

   webos_app_registered = LunaRequest(
         "luna://com.webos.service.applicationmanager/registerApp",
         "{}", &webos_register_ctx);
}
#endif

static void webos_shell_surface_handle_state_changed(void *data,
      struct wl_webos_shell_surface *webos_shell_surface,
      uint32_t state)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   
   wl->webos_surface_state = state;
   
   switch (state)
   {
      case WL_WEBOS_SHELL_SURFACE_STATE_FULLSCREEN:
         wl->fullscreen = true;
         wl->maximized = false;
         break;
      case WL_WEBOS_SHELL_SURFACE_STATE_MAXIMIZED:
         wl->fullscreen = false;
         wl->maximized = true;
         break;
      case WL_WEBOS_SHELL_SURFACE_STATE_MINIMIZED:
         wl->fullscreen = false;
         wl->maximized = false;
         break;
      case WL_WEBOS_SHELL_SURFACE_STATE_DEFAULT:
      default:
         wl->fullscreen = false;
         wl->maximized = false;
         break;
   }
}

static void webos_shell_surface_handle_position_changed(void *data,
      struct wl_webos_shell_surface *webos_shell_surface,
      int32_t x, int32_t y)
{
}

static void webos_shell_surface_handle_close(void *data,
      struct wl_webos_shell_surface *webos_shell_surface)
{
   frontend_driver_set_signal_handler_state(1);
}

static void webos_shell_surface_handle_exposed(void *data,
      struct wl_webos_shell_surface *webos_shell_surface,
      struct wl_array *rectangles)
{
}

static void webos_shell_surface_handle_state_about_to_change(void *data,
      struct wl_webos_shell_surface *webos_shell_surface,
      uint32_t state)
{
}

static void wl_seat_handle_name_webos(void *data,
   struct wl_seat *seat,
   const char *name)
{
}

const struct wl_webos_shell_surface_listener webos_shell_surface_listener = {
   .state_changed = webos_shell_surface_handle_state_changed,
   .position_changed = webos_shell_surface_handle_position_changed,
   .close = webos_shell_surface_handle_close,
   .exposed = webos_shell_surface_handle_exposed,
   .state_about_to_change = webos_shell_surface_handle_state_about_to_change,
};

static void wl_seat_handle_capabilities_webos(void *data,
   struct wl_seat *seat, unsigned caps)
{
   seat_info_t *si = (seat_info_t*)data;

   if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !si->wl_keyboard)
   {
      si->wl_keyboard = wl_seat_get_keyboard(seat);
      wl_keyboard_add_listener(si->wl_keyboard, &keyboard_listener, si->wl);
   }
   else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && si->wl_keyboard)
   {
      wl_keyboard_destroy(si->wl_keyboard);
      si->wl_keyboard = NULL;
   }
   if ((caps & WL_SEAT_CAPABILITY_POINTER) && !si->wl_pointer)
   {
      si->wl_pointer = wl_seat_get_pointer(seat);
      wl_pointer_add_listener(si->wl_pointer, &pointer_listener, si->wl);
   }
   else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && si->wl_pointer)
   {
      wl_pointer_destroy(si->wl_pointer);
      si->wl_pointer = NULL;
   }
}

const struct wl_seat_listener webos_seat_listener = {
   wl_seat_handle_capabilities_webos,
   wl_seat_handle_name_webos,
};

static void wl_registry_handle_global_webos(void *data,
      struct wl_registry *reg,
      uint32_t id,
      const char *interface,
      uint32_t version)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   RARCH_DBG("[Wayland/webOS] Registry: %s (id=%u, version=%u)\n",
             interface, id, version);

   if (string_is_equal(interface, "wl_compositor"))
      wl->compositor = (struct wl_compositor*)wl_registry_bind(reg,
            id, &wl_compositor_interface, MIN(version, 3));
   else if (string_is_equal(interface, "wl_output"))
   {
      display_output_t *od   = (display_output_t*)calloc(1, sizeof(*od));
      output_info_t *oi      = (output_info_t*)calloc(1, sizeof(*oi));
      /* NULL-check both callocs: od->output = oi and oi->output/
       * global_id/scale writes NULL-deref on OOM.  Free whichever
       * succeeded and skip adding this output.  Mirrors the fix
       * in the upstream wayland_common.c sibling. */
      if (!od || !oi)
      {
         free(od);
         free(oi);
      }
      else
      {
         od->output             = oi;
         oi->output             = (struct wl_output*)wl_registry_bind(reg,
            id, &wl_output_interface, MIN(version, 2));
         oi->global_id          = id;
         oi->scale              = 1;
         wl_output_add_listener(oi->output, &output_listener, oi);
         wl_list_insert(&wl->all_outputs, &od->link);
      }
   }
   else if (string_is_equal(interface, "wl_seat"))
   {
      seat_info_t *si = calloc(1, sizeof(*si));
      /* NULL-check: the field writes below NULL-deref on OOM.
       * Skip this seat - the compositor will re-emit
       * wl_registry.global if it needs us to retry, and missing
       * seats are handled gracefully by downstream input
       * dispatch (no devices reported from that seat). */
      if (!si)
         return;
      si->seat = (struct wl_seat*)wl_registry_bind(reg, id, &wl_seat_interface, MIN(version, 4));
      /* The seat goes on the input queue, and the keyboard and pointer
       * made from it follow it there, so only the input driver's poll
       * handles their events (wayland_input_dispatch()). Nothing has
       * been read off the connection since the bind - this is the
       * registry's handler - so no event of the seat's is on the
       * default queue. */
      if (wl->input.queue)
         wl_proxy_set_queue((struct wl_proxy*)si->seat, wl->input.queue);
      si->global_id = id;
      si->wl = wl;
      wl_seat_add_listener(si->seat, &webos_seat_listener, si);
      wl_list_insert(&wl->all_seats, &si->link);
   }
   else if (string_is_equal(interface, "wl_shm"))
      wl->shm = (struct wl_shm*)wl_registry_bind(reg,
         id, &wl_shm_interface, 1);
   else if (string_is_equal(interface, "wl_data_device_manager"))
      wl->data_device_manager = (struct wl_data_device_manager*)wl_registry_bind(reg,
         id, &wl_data_device_manager_interface, MIN(version, 1));
   else if (string_is_equal(interface, "wl_shell"))
      wl->shell = (struct wl_shell*)wl_registry_bind(reg,
         id, &wl_shell_interface, 1);
   else if (string_is_equal(interface, "wl_webos_shell"))
      wl->webos_shell = (struct wl_webos_shell*)wl_registry_bind(reg,
         id, &wl_webos_shell_interface, 1);
#ifdef HAVE_WEBOS_EXTRA_PROTOS
   else if (string_is_equal(interface, "wl_webos_foreign"))
      wl->webos_foreign = (struct wl_webos_foreign*)wl_registry_bind(reg,
         id, &wl_webos_foreign_interface, MIN(version, 1));
   else if (string_is_equal(interface, "wl_webos_surface_group_compositor"))
      wl->webos_surface_group_compositor = 
         (struct wl_webos_surface_group_compositor*)wl_registry_bind(reg,
         id, &wl_webos_surface_group_compositor_interface, 1);
   else if (string_is_equal(interface, "wl_webos_input_manager"))
      wl->webos_input_manager = (struct wl_webos_input_manager*)wl_registry_bind(reg,
         id, &wl_webos_input_manager_interface, 1);
#endif
}

static void wl_registry_handle_global_remove_webos(void *data,
      struct wl_registry *registry,
      uint32_t id)
{
   display_output_t *od, *tmp;
   seat_info_t *si, *tmp_seat;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   wl_list_for_each_safe(od, tmp, &wl->all_outputs, link)
   {
      output_info_t *oi = od->output;
      if (oi->global_id == id)
      {
         wl_output_destroy(oi->output);
         wl_list_remove(&od->link);
         free(oi->make);
         free(oi->model);
         free(oi);
         free(od);
         break;
      }
   }

   wl_list_for_each_safe(si, tmp_seat, &wl->all_seats, link)
   {
      if (si->global_id == id)
      {
         if (si->wl_keyboard) wl_keyboard_destroy(si->wl_keyboard);
         if (si->wl_pointer) wl_pointer_destroy(si->wl_pointer);
         if (si->wl_touch) wl_touch_destroy(si->wl_touch);
         if (si->relative_pointer) zwp_relative_pointer_v1_destroy(si->relative_pointer);
         if (si->cursor_shape_device) wp_cursor_shape_device_v1_destroy(si->cursor_shape_device);
         if (si->data_device) wl_data_device_destroy(si->data_device);
         wl_seat_destroy(si->seat);
         wl_list_remove(&si->link);
         free(si);
      }
   }
}

const struct wl_registry_listener registry_listener_webos = {
   .global = wl_registry_handle_global_webos,
   .global_remove = wl_registry_handle_global_remove_webos,
};

void gfx_ctx_wl_get_video_size_webos(void *data, unsigned *dims)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (!wl)
      return;

   if (!wl->reported_display_size)
   {
      display_output_t *od;
      output_info_t *oi = wl->current_output;

      wl->reported_display_size = true;

      if (!oi)
         wl_list_for_each(od, &wl->all_outputs, link)
         {
            oi = od->output;
            break;
         }

      if (oi)
         *dims = oi->dims;
      else
         *dims = VIDEO_SCALE_PACK(DEFAULT_WINDOW_WIDTH,
               DEFAULT_WINDOW_HEIGHT);
   }
   else
      *dims = VIDEO_SCALE_PACK(
            VIDEO_SCALE_W(wl->dims) * wl->buffer_scale,
            VIDEO_SCALE_H(wl->dims) * wl->buffer_scale);
}

void gfx_ctx_wl_destroy_resources_webos(gfx_ctx_wayland_data_t *wl)
{
   wl_frame_destroy(&wl->frame);

   if (wl->cursor.theme)
      wl_cursor_theme_destroy(wl->cursor.theme);

#ifdef HAVE_XKBCOMMON
   free_xkb();
#endif

   if (wl->wl_keyboard)
      wl_keyboard_destroy(wl->wl_keyboard);
   if (wl->wl_pointer)
      wl_pointer_destroy(wl->wl_pointer);
   if (wl->wl_touch)
      wl_touch_destroy(wl->wl_touch);

   if (wl->cursor.surface)
      wl_surface_destroy(wl->cursor.surface);

   if (wl->shell_surface)
      wl_shell_surface_destroy(wl->shell_surface);
   if (wl->webos_shell_surface)
      wl_webos_shell_surface_destroy(wl->webos_shell_surface);
   if (wl->surface)
      wl_surface_destroy(wl->surface);

#ifdef HAVE_WEBOS_EXTRA_PROTOS
   if (wl->webos_input_manager)
      wl_webos_input_manager_destroy(wl->webos_input_manager);
   if (wl->webos_surface_group_compositor)
      wl_webos_surface_group_compositor_destroy(wl->webos_surface_group_compositor);
   if (wl->webos_foreign)
      wl_webos_foreign_destroy(wl->webos_foreign);
#endif
   if (wl->seat)
      wl_seat_destroy(wl->seat);
   if (wl->webos_shell)
      wl_webos_shell_destroy(wl->webos_shell);
   if (wl->data_device_manager)
      wl_data_device_manager_destroy(wl->data_device_manager);

   while (!wl_list_empty(&wl->current_outputs))
   {
      surface_output_t *os = wl_container_of(wl->current_outputs.next, os, link);
      wl_list_remove(&os->link);
      free(os);
   }
   while (!wl_list_empty(&wl->all_outputs))
   {
      display_output_t *od = wl_container_of(wl->all_outputs.next, od, link);
      output_info_t *oi    = od->output;
      wl_output_destroy(oi->output);
      wl_list_remove(&od->link);
      free(oi->make);
      free(oi->model);
      free(oi);
      free(od);
   }
   while (!wl_list_empty(&wl->all_seats))
   {
      seat_info_t *si = wl_container_of(wl->all_seats.next, si, link);
      if (si->wl_keyboard) wl_keyboard_destroy(si->wl_keyboard);
      if (si->wl_pointer) wl_pointer_destroy(si->wl_pointer);
      if (si->wl_touch) wl_touch_destroy(si->wl_touch);
      if (si->relative_pointer) zwp_relative_pointer_v1_destroy(si->relative_pointer);
      if (si->cursor_shape_device) wp_cursor_shape_device_v1_destroy(si->cursor_shape_device);
      if (si->data_device) wl_data_device_destroy(si->data_device);
      wl_seat_destroy(si->seat);
      wl_list_remove(&si->link);
      free(si);
   }

   if (wl->shm)
      wl_shm_destroy(wl->shm);
   if (wl->compositor)
      wl_compositor_destroy(wl->compositor);
   if (wl->registry)
      wl_registry_destroy(wl->registry);

   /* after the seats and their devices, which were on it, and before
    * the connection */
   if (wl->input.queue)
      wl_event_queue_destroy(wl->input.queue);
   wl->input.queue              = NULL;

   if (wl->input.dpy)
   {
      wl_display_flush(wl->input.dpy);
      wl_display_disconnect(wl->input.dpy);
   }

   wl->input.dpy                = NULL;
   wl->registry                 = NULL;
   wl->compositor               = NULL;
   wl->shm                      = NULL;
   wl->shell                    = NULL;
   wl->shell_surface            = NULL;
   wl->webos_shell              = NULL;
   wl->seat                     = NULL;
   wl->surface                  = NULL;
   wl->webos_shell_surface      = NULL;
   wl->wl_touch                 = NULL;
   wl->wl_pointer               = NULL;
   wl->wl_keyboard              = NULL;

   wl->dims          = 0;
   wl->buffer_dims   = 0;
}

void gfx_ctx_wl_update_title_webos(void *data)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   const char *title          = video_driver_lend_window_title(NULL, false);

   if (wl && wl->webos_shell_surface && title)
   {
      wl_webos_shell_surface_set_property(wl->webos_shell_surface,
            "title", title);
      wl_webos_shell_surface_set_property(wl->webos_shell_surface,
            "appId", get_app_id());
   }
}

bool gfx_ctx_wl_init_webos(
      driver_configure_handler_t driver_configure_handler, gfx_ctx_wayland_data_t **wwl)
{
   int i;
   const char *displayId;
   gfx_ctx_wayland_data_t *wl;

#ifdef HAVE_USERLAND
   RegisterApp();
#endif

   /* webOS hands the screen back to the Home dashboard the moment a
    * native app destroys its only wl_surface, so a content load takes
    * back the window the previous context kept. */
   if ((*wwl = gfx_ctx_wl_take_kept(driver_configure_handler)))
      return true;

   *wwl = calloc(1, sizeof(gfx_ctx_wayland_data_t));
   wl = *wwl;

   if (!wl)
      return false;

   wl_list_init(&wl->all_outputs);
   wl_list_init(&wl->current_outputs);
   wl_list_init(&wl->all_seats);

   frontend_driver_destroy_signal_handler_state();

   wl->input.dpy       = wl_display_connect(NULL);
   wl->buffer_scale    = 1;
   /* The seat's events get a queue of their own, which only the input
    * driver's poll dispatches, as on other Wayland compositors.
    * RETROARCH_WAYLAND_INPUT_QUEUE=0 in the environment leaves them on
    * the default queue, where with threaded video the video thread and
    * the poll both dispatched them. */
   wl->input.queue     = NULL;
   if (wl->input.dpy)
   {
      const char *off = getenv("RETROARCH_WAYLAND_INPUT_QUEUE");
      if (!off || off[0] != '0')
         wl->input.queue = wl_display_create_queue(wl->input.dpy);
   }
   wl->floating_dims   = VIDEO_SCALE_PACK(DEFAULT_WINDOW_WIDTH,
         DEFAULT_WINDOW_HEIGHT);

   if (!wl->input.dpy)
   {
      RARCH_ERR("[Wayland/webOS] Failed to connect to Wayland server.\n");
      return false;
   }

   frontend_driver_install_signal_handler();

   wl->registry = wl_display_get_registry(wl->input.dpy);
   wl_registry_add_listener(wl->registry, &registry_listener_webos, wl);
   /* first roundtrip to bind compositor globals */
   wl_display_dispatch(wl->input.dpy);
   /* second roundtrip for listeners on bound globals (wl_output, wl_seat) */
   wl_display_roundtrip(wl->input.dpy);
   /* the seat's events that roundtrip read were sorted into the input
    * queue: its capabilities, and with them the keyboard and the
    * pointer, are wanted before the window is set up. The input driver
    * is not polling yet, so nothing else dispatches this queue. */
   if (wl->input.queue)
   {
      wl_display_dispatch_queue_pending(wl->input.dpy, wl->input.queue);
      wl_display_roundtrip(wl->input.dpy);
      wl_display_dispatch_queue_pending(wl->input.dpy, wl->input.queue);
   }

   if (!wl->compositor)
   {
      RARCH_ERR("[wayland/webOS] Failed to bind compositor.\n");
      return false;
   }

   if (!wl->shm)
   {
      RARCH_ERR("[wayland/webOS] Failed to bind shm.\n");
      return false;
   }

   if (!wl->shell)
   {
      RARCH_ERR("[wayland/webOS] Failed to bind shell.\n");
      return false;
   }

   if (!wl->webos_shell)
   {
      RARCH_ERR("[wayland/webOS] Failed to bind webOS shell.\n");
      return false;
   }

   wl->surface = wl_compositor_create_surface(wl->compositor);

   wl->shell_surface = wl_shell_get_shell_surface(wl->shell, wl->surface);

   if (wl->shell_surface == NULL)
   {
      RARCH_ERR("[wayland/webOS] Can't create shell surface");
      return false;
   }

   wl_shell_surface_set_toplevel(wl->shell_surface);

   wl->webos_shell_surface = wl_webos_shell_get_shell_surface(
      wl->webos_shell, wl->surface);

   if (wl->webos_shell_surface == NULL)
   {
      RARCH_ERR("[wayland/webOS] Can't create webos shell surface");
      return false;
   }

   wl_webos_shell_surface_add_listener(wl->webos_shell_surface,
      &webos_shell_surface_listener, wl);

   displayId = getenv("DISPLAY_ID");
   if (!displayId || !*displayId)
      displayId = "0";

   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "appId", get_app_id());
   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "title", "RetroArch");
   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "displayAffinity", displayId);

   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "_WEBOS_ACCESS_POLICY_KEYS_BACK", "true");

   /* Allow long press of the remote back button */
   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "_WEBOS_ACCESS_POLICY_KEYS_EXIT", "true");

   wl_webos_shell_surface_set_property(wl->webos_shell_surface,
      "_WEBOS_CURSOR_SLEEP_TIME", "5000");

   wl_surface_commit(wl->surface);

   /* not a dispatch: with the input on its own queue there may be no event to wait for */
   wl_display_roundtrip(wl->input.dpy);
   wl->configured = true;

   wl_display_roundtrip(wl->input.dpy);

   wl->input.fd = wl_display_get_fd(wl->input.dpy);

   wl->input.keyboard_focus = true;
   wl->input.mouse.focus    = true;

   wl->cursor.surface        = wl_compositor_create_surface(wl->compositor);
   gfx_ctx_wl_cursor_load(wl);

   wl->num_active_touches = 0;

   for (i = 0; i < MAX_TOUCHES; i++)
   {
      wl->active_touch_positions[i].active = false;
      wl->active_touch_positions[i].id     = -1;
      wl->active_touch_positions[i].x      = 0;
      wl->active_touch_positions[i].y      = 0;
   }

   flush_wayland_fd(&wl->input);

   return true;
}

bool gfx_ctx_wl_set_video_mode_common_size_webos(gfx_ctx_wayland_data_t *wl,
      unsigned width, unsigned height, bool fullscreen)
{
   if (!wl)
      return false;

   wl->dims          = VIDEO_SCALE_PACK(
         width  ? width  : DEFAULT_WINDOW_WIDTH,
         height ? height : DEFAULT_WINDOW_HEIGHT);
   wl->buffer_dims   = wl->dims;

   return true;
}

bool gfx_ctx_wl_set_video_mode_common_fullscreen_webos(gfx_ctx_wayland_data_t *wl,
      bool fullscreen)
{
   if (!wl)
      return false;

   if (fullscreen)
   {
      wl_webos_shell_surface_set_state(wl->webos_shell_surface,
            WL_WEBOS_SHELL_SURFACE_STATE_FULLSCREEN);
      wl->fullscreen = true;
      wl->cursor.visible = false;
      gfx_ctx_wl_show_mouse(wl, false);
   }
   else
   {
      wl_webos_shell_surface_set_state(wl->webos_shell_surface,
            WL_WEBOS_SHELL_SURFACE_STATE_DEFAULT);
      wl->fullscreen = false;
      wl->cursor.visible = true;
   }

   wl_surface_commit(wl->surface);
   flush_wayland_fd(&wl->input);

   return true;
}

/* Main thread, once per input poll: hold off the TV's screensaver
 * only while content plays, not in the menu or paused. */
void webos_screensaver_publish(void)
{
#ifdef HAVE_USERLAND
   int hold = input_config_get_suspend_screensaver_enable()
         && !(runloop_get_flags() & RUNLOOP_FLAG_PAUSED);
#ifdef HAVE_MENU
   if (menu_driver_alive())
      hold = 0;
#endif
   if (retro_atomic_load_relaxed_int(&webos_screensaver_hold) != hold)
      retro_atomic_store_relaxed_int(&webos_screensaver_hold, hold);
#endif
}

#ifdef HAVE_USERLAND
static bool screenSaverCallback(LSHandle* sh, LSMessage* reply, void* context)
{
   char *resp;
   enum rjson_type t;
   HContext response_ctx;
   bool suspend_screensaver;
   rjsonwriter_t *w = NULL;
   rjson_t *json    = NULL;
   const char *key  = NULL, *val = NULL;
   const char *msg        = HLunaServiceMessage(reply);
   size_t _len            = msg ? strlen(msg) : 0;
   char state[32]         = {0};
   char timestamp[64]     = {0};
   const char *clientName = (context && ((HContext*)context)->userdata)
                            ? (const char *)((HContext*)context)->userdata
                            : "";

   RARCH_DBG("[LunaRequest] screenSaverCallback: %s\n", msg ? msg : "(null)");
   if (!msg || !_len)
      return true;

   json = rjson_open_string(msg, _len);
   while ((t = rjson_next(json)) != RJSON_DONE && t != RJSON_ERROR)
   {
      if (t == RJSON_STRING)
      {
         key = rjson_get_string(json, NULL);
         t   = rjson_next(json);
         if (t == RJSON_STRING || t == RJSON_NUMBER)
         {
            val = rjson_get_string(json, NULL);
            if (strcmp(key, "state") == 0)
               strlcpy(state, val, sizeof(state));
            else if (strcmp(key, "timestamp") == 0)
               strlcpy(timestamp, val, sizeof(timestamp));
         }
      }
   }
   rjson_free(json);

   if (strcmp(state, "Active") != 0)
      return true;

   suspend_screensaver = retro_atomic_load_relaxed_int(
         &webos_screensaver_hold) != 0;

   w                   = rjsonwriter_open_memory();
   rjsonwriter_raw(w, "{", 1);
   rjsonwriter_add_string(w, "clientName");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_add_string(w, clientName);
   rjsonwriter_raw(w, ",", 1);
   rjsonwriter_add_string(w, "ack");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_rawf(w, "%s", suspend_screensaver ? "false" : "true");
   rjsonwriter_raw(w, ",", 1);
   rjsonwriter_add_string(w, "timestamp");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_add_string(w, timestamp);
   rjsonwriter_raw(w, "}", 1);

   resp = rjsonwriter_get_memory_buffer(w, NULL);
   RARCH_DBG("[LunaRequest] responseScreenSaverRequest payload: %s\n", resp);

   memset(&response_ctx, 0, sizeof(response_ctx));
   response_ctx.multiple = false;
   response_ctx.pub = true;
   response_ctx.callback = NULL;

   HLunaServiceCall(
      "luna://com.webos.service.tvpower/power/responseScreenSaverRequest",
      resp, &response_ctx);

   rjsonwriter_free(w);
   return true;
}
#endif

bool gfx_ctx_wl_suppress_screensaver_webos(void *data, bool state)
{
#ifdef HAVE_USERLAND
   char payload[256];

   /* Stands until the first input poll publishes */
   retro_atomic_store_relaxed_int(&webos_screensaver_hold, state ? 1 : 0);

   /* One subscription answers every request; with the setting off
    * there is nothing to ask the TV for until it is turned on. */
   if (webos_screensaver_registered || !state)
      return state;

   strlcpy(webos_client_name, get_app_id(), sizeof(webos_client_name));
   webos_screensaver_ctx.pub      = 1;
   webos_screensaver_ctx.multiple = 1;
   webos_screensaver_ctx.callback = &screenSaverCallback;
   webos_screensaver_ctx.userdata = webos_client_name;

   snprintf(payload, sizeof(payload),
            "{\"clientName\":\"%s\",\"subscribe\":true}",
            webos_client_name);

   webos_screensaver_registered = LunaRequest(
      "luna://com.webos.service.tvpower/power/registerScreenSaverRequest",
      payload,
      &webos_screensaver_ctx);
   return webos_screensaver_registered;
#else
   return false;
#endif
}

void gfx_ctx_wl_check_window_webos(gfx_ctx_wayland_data_t *wl,
      void (*get_video_size)(void*, unsigned*),
      bool *quit, bool *resize, unsigned *dims)
{
   unsigned new_dims;
   flush_wayland_fd(&wl->input);

   get_video_size(wl, &new_dims);

   if (new_dims != *dims)
   {
      *dims   = new_dims;
      *resize = true;
   }

   *quit = (bool)frontend_driver_get_signal_handler_state();
}

void wl_keyboard_handle_key_webos(void *data,
      struct wl_keyboard *keyboard,
      uint32_t serial,
      uint32_t time,
      uint32_t key,
      uint32_t state)
{
   int value = (state == WL_KEYBOARD_KEY_STATE_PRESSED) ? 1 : 0;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   uint32_t keysym            = key;

   /* Handle 'duplicate' inputs that correspond
    * to the same RETROK_* key */
   switch (key)
   {
      case KEY_WAYLAND_WEBOS_BACK:
         webos_wl_special_keymap[webos_wl_key_back] = WL_KEYBOARD_KEY_STATE_PRESSED;
         keysym = KEY_BACKSPACE;
         break;
      case KEY_WAYLAND_WEBOS_RED:
         keysym = KEY_X;
         break;
      case KEY_WAYLAND_WEBOS_GREEN:
         keysym = KEY_Z;
         break;
      case KEY_WAYLAND_WEBOS_YELLOW:
         keysym = KEY_S;
         break;
      case KEY_WAYLAND_WEBOS_BLUE:
         keysym = KEY_A;
         break;
      case KEY_OK:
      case KEY_SELECT:
         keysym = KEY_ENTER;
         break;
      case KEY_EXIT:
         keysym = KEY_F1;
         break;
      default:
         break;
   }

   if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
      BIT_SET(wl->input.key_state, keysym);
   else if (state == WL_KEYBOARD_KEY_STATE_RELEASED)
      BIT_CLEAR(wl->input.key_state, keysym);

   /* OSK: D-pad / Enter navigate and confirm the grid; do not inject
    * text-cursor moves or '\n' line submission from those keys. */
   if (input_driver_text_entry_active())
   {
      switch (keysym)
      {
         case KEY_UP:
         case KEY_DOWN:
         case KEY_LEFT:
         case KEY_RIGHT:
         case KEY_ENTER:
            return;
         default:
            break;
      }
   }

#ifdef HAVE_XKBCOMMON
   if (handle_xkb(keysym, value) == 0)
      return;
#endif

   input_keyboard_event(value,
         input_keymaps_translate_keysym_to_rk(keysym),
         0, 0, RETRO_DEVICE_KEYBOARD);
}

