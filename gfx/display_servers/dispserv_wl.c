/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - RetroArch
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

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>

#include <poll.h>
#include <wayland-client.h>

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "../video_display_server.h"
#if defined(__linux__) && !defined(ANDROID)
/* The vblanks of the CRTC behind the window's output, read from DRM
 * beside the compositor: Wayland has no event for them */
#define DRM_VBLANK_CONNECTOR
#include "../common/drm_vblank.h"
#endif
#include "edid_sysfs.h"
#include "../common/wayland_drm_lease.h"

#include "../../verbosity.h"

#include "../common/mutter_displayconfig.h"
#include "../common/wayland_kwin_output.h"
#include "../common/wayland_wlr_output.h"
#include "../common/wayland/xdg-output-unstable-v1.h"

/* Roundtrips within which a compositor describes the outputs it has:
 * the globals, then the bound objects' state, then the devices KWin's
 * output registry (version 21) announces */
#define WL_DISPSERV_DESCRIBE_ROUNDTRIPS 3
/* A compositor that offers output management but lists no output yet
 * is given this many waits of WL_DISPSERV_OUTPUT_WAIT_MS each */
#define WL_DISPSERV_OUTPUT_WAITS        5
#define WL_DISPSERV_OUTPUT_WAIT_MS      20

unsigned gfx_ctx_wl_connector_code(const char *name);

/* Outputs this server keeps a description of; more than this many at
 * once and the later ones go undescribed */
#define WL_DISPSERV_MAX_OUTPUTS         8

/* One wl_output and what it has said about itself */
typedef struct
{
   struct wl_output       *output;   /* NULL: the slot is free */
   struct zxdg_output_v1  *xdg_output;
   uint32_t global;                  /* its registry name */
   uint32_t seq;                     /* bind order: lowest is first */
   unsigned connector;               /* gfx_ctx_wl_connector_code(name) */
   int      width;
   int      height;
   int      physical_width;          /* mm */
   int      physical_height;         /* mm */
   int      refresh;                 /* mHz */
   /* The output's size after the compositor's scale */
   int      logical_width;
   int      logical_height;
   /* wl_output v4 name: the DRM connector ("HDMI-A-1"), which is the
    * sysfs node the EDID lives under; Wayland itself has no
    * protocol for the EDID */
   char     name[32];
   bool     have_mode;
   bool     have_geometry;
   bool     have_logical;
} wl_dispserv_output_t;

typedef struct
{
   struct wl_display    *dpy;
   struct wl_registry   *registry;
   struct zxdg_output_manager_v1 *xdg_output_manager;
   /* KWin's outputs and their modes, where the compositor is KWin */
   kwin_outputs_t kwin;
   /* wlroots compositors' heads and modes (sway, Hyprland, river) */
   wlr_outputs_t  wlr;
   wl_dispserv_output_t outputs[WL_DISPSERV_MAX_OUTPUTS];
   uint32_t next_seq;
   bool     lease_reported;
} dispserv_wl_t;

/* wl_output listener callbacks */
static void output_handle_geometry(void *data,
      struct wl_output *output,
      int32_t x, int32_t y,
      int32_t physical_width, int32_t physical_height,
      int32_t subpixel,
      const char *make, const char *model,
      int32_t transform)
{
   wl_dispserv_output_t *o = (wl_dispserv_output_t*)data;
   o->physical_width       = physical_width;
   o->physical_height      = physical_height;
   o->have_geometry        = true;
}

static void output_handle_mode(void *data,
      struct wl_output *output,
      uint32_t flags,
      int32_t width, int32_t height,
      int32_t refresh)
{
   wl_dispserv_output_t *o = (wl_dispserv_output_t*)data;
   /* Only use the current/preferred mode */
   if (flags & WL_OUTPUT_MODE_CURRENT)
   {
      o->width     = width;
      o->height    = height;
      o->refresh   = refresh;
      o->have_mode = true;
   }
}

static void output_handle_done(void *data,
      struct wl_output *output) { }
static void output_handle_scale(void *data,
      struct wl_output *output, int32_t factor) { }

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void output_handle_name(void *data,
      struct wl_output *output, const char *name)
{
   wl_dispserv_output_t *o = (wl_dispserv_output_t*)data;
   strlcpy(o->name, name ? name : "", sizeof(o->name));
   o->connector = gfx_ctx_wl_connector_code(o->name);
}
static void output_handle_description(void *data,
      struct wl_output *output, const char *description) { }
#endif

static const struct wl_output_listener output_listener = {
   output_handle_geometry,
   output_handle_mode,
   output_handle_done,
   output_handle_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
   output_handle_name,
   output_handle_description,
#endif
};

static void xdg_output_handle_logical_position(void *data,
      struct zxdg_output_v1 *xdg_output, int32_t x, int32_t y) { }

static void xdg_output_handle_logical_size(void *data,
      struct zxdg_output_v1 *xdg_output, int32_t width, int32_t height)
{
   wl_dispserv_output_t *o = (wl_dispserv_output_t*)data;
   o->logical_width        = width;
   o->logical_height       = height;
   o->have_logical         = width > 0 && height > 0;
}

static void xdg_output_handle_done(void *data,
      struct zxdg_output_v1 *xdg_output) { }
static void xdg_output_handle_name(void *data,
      struct zxdg_output_v1 *xdg_output, const char *name) { }
static void xdg_output_handle_description(void *data,
      struct zxdg_output_v1 *xdg_output, const char *description) { }

static const struct zxdg_output_v1_listener xdg_output_listener = {
   xdg_output_handle_logical_position,
   xdg_output_handle_logical_size,
   xdg_output_handle_done,
   xdg_output_handle_name,
   xdg_output_handle_description,
};

/* The registry may announce the manager and the outputs in any order */
static void wl_display_server_get_xdg_outputs(dispserv_wl_t *serv)
{
   unsigned i;
   if (!serv->xdg_output_manager)
      return;
   for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
   {
      wl_dispserv_output_t *o = &serv->outputs[i];
      if (o->output && !o->xdg_output)
      {
         o->xdg_output = zxdg_output_manager_v1_get_xdg_output(
               serv->xdg_output_manager, o->output);
         zxdg_output_v1_add_listener(o->xdg_output,
               &xdg_output_listener, o);
      }
   }
}

static void wl_dispserv_output_release(wl_dispserv_output_t *o)
{
   if (o->xdg_output)
      zxdg_output_v1_destroy(o->xdg_output);
   if (o->output)
   {
#ifdef WL_OUTPUT_RELEASE_SINCE_VERSION
      if (wl_output_get_version(o->output) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
         wl_output_release(o->output);
      else
#endif
         wl_output_destroy(o->output);
   }
   memset(o, 0, sizeof(*o));
}

/* wl_registry listener */
static void registry_handle_global(void *data,
      struct wl_registry *registry,
      uint32_t name, const char *interface,
      uint32_t version)
{
   dispserv_wl_t *serv = (dispserv_wl_t*)data;

   if (kwin_outputs_bind(&serv->kwin, registry, name, interface, version))
      return;
   if (wlr_outputs_bind(&serv->wlr, registry, name, interface, version))
      return;

   if (strcmp(interface, "wl_output") == 0)
   {
      unsigned i;
      uint32_t want = 2;
      wl_dispserv_output_t *o = NULL;
      for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS && !o; i++)
         if (!serv->outputs[i].output)
            o = &serv->outputs[i];
      if (!o)
         return;
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
      /* v4 adds the name event; take it when the compositor has it */
      if (version >= WL_OUTPUT_NAME_SINCE_VERSION)
         want = WL_OUTPUT_NAME_SINCE_VERSION;
#endif
      o->global = name;
      o->seq    = ++serv->next_seq;
      o->output = (struct wl_output*)
         wl_registry_bind(registry, name, &wl_output_interface, want);
      wl_output_add_listener(o->output, &output_listener, o);
      wl_display_server_get_xdg_outputs(serv);
   }
   else if (!serv->xdg_output_manager
         && strcmp(interface, zxdg_output_manager_v1_interface.name) == 0)
   {
      serv->xdg_output_manager = (struct zxdg_output_manager_v1*)
         wl_registry_bind(registry, name,
               &zxdg_output_manager_v1_interface, MIN(version, 3));
      wl_display_server_get_xdg_outputs(serv);
   }
}

/* An output unplugged: its slot is freed, and the first bound of
 * those left is the fallback from then on */
static void registry_handle_global_remove(void *data,
      struct wl_registry *registry, uint32_t name)
{
   unsigned i;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
      if (serv->outputs[i].output && serv->outputs[i].global == name)
         wl_dispserv_output_release(&serv->outputs[i]);
}

static const struct wl_registry_listener registry_listener = {
   registry_handle_global,
   registry_handle_global_remove,
};

/* Takes whatever the compositor has sent on this connection, without
 * waiting for more: the output is bound and described over the first
 * few calls after init, which report nothing until then. The
 * connection is this display server's own, used only on the thread
 * that calls it, so the context's queue is never touched. */
static void wl_display_server_pump(dispserv_wl_t *serv)
{
   if (!serv || !serv->dpy)
      return;
   wl_display_flush(serv->dpy);
   if (wl_display_prepare_read(serv->dpy) == 0)
   {
      struct pollfd pfd;
      pfd.fd      = wl_display_get_fd(serv->dpy);
      pfd.events  = POLLIN;
      pfd.revents = 0;
      if (poll(&pfd, 1, 0) > 0)
         wl_display_read_events(serv->dpy);
      else
         wl_display_cancel_read(serv->dpy);
   }
   wl_display_dispatch_pending(serv->dpy);
   /* A bind made while dispatching goes out now, not next time */
   wl_display_flush(serv->dpy);
}

#ifdef HAVE_THREADS
/* The DRM lease report needs answers from the compositor; it gets them
 * on a thread and a connection of its own, which nothing waits for. */
static void wl_display_server_lease_report(void *data)
{
   struct wl_display *dpy = wl_display_connect(NULL);
   (void)data;
   if (!dpy)
      return;
   wayland_drm_lease_report(dpy);
   wl_display_disconnect(dpy);
}
#endif

void wl_display_server_report_lease(void *data)
{
#ifdef HAVE_THREADS
   sthread_t *report;
#endif
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   if (!serv || serv->lease_reported)
      return;
   serv->lease_reported = true;
#ifdef HAVE_THREADS
   if ((report = sthread_create(wl_display_server_lease_report, NULL)))
      sthread_detach(report);
#endif
}

/* Whether every output given an xdg-output has had its logical size */
static bool wl_display_server_logical_ready(const dispserv_wl_t *serv)
{
   unsigned i;
   for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
      if (serv->outputs[i].xdg_output && !serv->outputs[i].have_logical)
         return false;
   return true;
}

static bool wl_display_server_outputs_ready(const dispserv_wl_t *serv)
{
   return (kwin_outputs_ready(&serv->kwin) || wlr_outputs_ready(&serv->wlr))
      && wl_display_server_logical_ready(serv);
}

/* Has KWin's or wlroots' output management describe its outputs before
 * init returns, so a refresh rate switch made right after startup finds
 * the mode list. Compositors offering neither cost one roundtrip. */
static void wl_display_server_wait_outputs(dispserv_wl_t *serv)
{
   unsigned i;

   if (wl_display_roundtrip(serv->dpy) < 0)
      return;
   if (!serv->kwin.management && !serv->wlr.manager)
   {
      /* xdg-output's sizes come with the bound objects' state */
      if (!wl_display_server_logical_ready(serv))
         wl_display_roundtrip(serv->dpy);
      return;
   }

   for (i = 1; i < WL_DISPSERV_DESCRIBE_ROUNDTRIPS; i++)
   {
      if (wl_display_server_outputs_ready(serv))
         return;
      if (wl_display_roundtrip(serv->dpy) < 0)
         return;
   }

   /* The compositor has no output to describe yet: take its events as
    * they come, for a bounded number of waits */
   for (i = 0; i < WL_DISPSERV_OUTPUT_WAITS; i++)
   {
      struct pollfd pfd;

      if (wl_display_server_outputs_ready(serv))
         return;
      if (wl_display_flush(serv->dpy) < 0)
         return;
      if (wl_display_prepare_read(serv->dpy) != 0)
      {
         if (wl_display_dispatch_pending(serv->dpy) < 0)
            return;
         continue;
      }
      pfd.fd      = wl_display_get_fd(serv->dpy);
      pfd.events  = POLLIN;
      pfd.revents = 0;
      if (poll(&pfd, 1, WL_DISPSERV_OUTPUT_WAIT_MS) > 0)
      {
         if (wl_display_read_events(serv->dpy) < 0)
            return;
      }
      else
         wl_display_cancel_read(serv->dpy);
      if (wl_display_dispatch_pending(serv->dpy) < 0)
         return;
   }
}

static void *wl_display_server_init(void)
{
   dispserv_wl_t *serv = (dispserv_wl_t*)calloc(1, sizeof(*serv));
   if (!serv)
      return NULL;

   serv->dpy = wl_display_connect(NULL);
   if (!serv->dpy)
   {
      free(serv);
      return NULL;
   }

   serv->registry = wl_display_get_registry(serv->dpy);
   wl_registry_add_listener(serv->registry, &registry_listener, serv);

   wl_display_flush(serv->dpy);

#ifdef RARCH_HAVE_MUTTER_DC
   /* Starts the Mutter worker; its answer is read at each call. */
   mutter_displayconfig_available();
#endif

   wl_display_server_wait_outputs(serv);

   return serv;
}

/* The kinds of connector by DRM_MODE_CONNECTOR_* value, as the
 * kernel names them */
static const char *const wl_connector_kinds[] = {
   "Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO",
   "LVDS", "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP",
   "Virtual", "DSI", "DPI", "Writeback", "SPI", "USB"
};

unsigned gfx_ctx_wl_connector_code(const char *name)
{
   unsigned i;
   unsigned number    = 0;
   const char *dash   = name ? strrchr(name, '-') : NULL;
   const char *digit  = dash ? dash + 1 : NULL;
   size_t kind_len    = dash ? (size_t)(dash - name) : 0;
   if (!kind_len || !*digit)
      return 0;
   for (; *digit; digit++)
   {
      if (*digit < '0' || *digit > '9' || number > 6553)
         return 0;
      number = number * 10 + (unsigned)(*digit - '0');
   }
   if (!number)
      return 0;
   for (i = 1; i < ARRAY_SIZE(wl_connector_kinds); i++)
      if (     strlen(wl_connector_kinds[i]) == kind_len
            && !memcmp(wl_connector_kinds[i], name, kind_len))
         return (i << 16) | number;
   /* either kind of HDMI: DRM_VBLANK_CONNECTOR_HDMI */
   if (kind_len == 4 && !memcmp(name, "HDMI", 4))
      return (0xffu << 16) | number;
   return 0;
}

/* The name a connector code was made from, into s */
static bool wl_connector_name(unsigned code, char *s, size_t len)
{
   char digits[8];
   size_t n, d     = sizeof(digits);
   unsigned kind   = code >> 16;
   unsigned number = code & 0xffffu;
   if (!number || !len)
      return false;
   if (kind == 0xffu)
      n = strlcpy(s, "HDMI", len);
   else if (kind && kind < ARRAY_SIZE(wl_connector_kinds))
      n = strlcpy(s, wl_connector_kinds[kind], len);
   else
      return false;
   digits[--d] = '\0';
   do
   {
      digits[--d] = (char)('0' + number % 10);
      number     /= 10;
   } while (number);
   digits[--d] = '-';
   if (n < len)
      strlcpy(s + n, digits + d, len - n);
   return true;
}

/* The connector of the output the window is on, as the context tells
 * it (input/common/wayland_common.h, whose listeners are named as the
 * ones here are) */
static retro_atomic_int_t wl_window_connector = RETRO_ATOMIC_INT_INITIALIZER(0);

void gfx_ctx_wl_window_connector_set(unsigned code);
unsigned gfx_ctx_wl_window_connector(void);

void gfx_ctx_wl_window_connector_set(unsigned code)
{
   retro_atomic_store_relaxed_int(&wl_window_connector, (int)code);
}

unsigned gfx_ctx_wl_window_connector(void)
{
   return (unsigned)retro_atomic_load_relaxed_int(&wl_window_connector);
}

#ifdef DRM_VBLANK_CLOCK
/* fd -1: not open */
static drm_vblank_t wl_vblank = { -1, 0, false };
/* the connector it was opened for, or could not be */
static unsigned     wl_vblank_connector;

static void wl_vblank_close(void)
{
   if (wl_vblank.fd >= 0)
      close(wl_vblank.fd);
   wl_vblank.fd        = -1;
   wl_vblank_connector = 0;
}

static unsigned wl_display_server_wait_vblank(void *data, unsigned seen,
      unsigned timeout_us, retro_time_t *at)
{
   unsigned connector = gfx_ctx_wl_window_connector();
   if (connector != wl_vblank_connector)
   {
      /* asked once a connector, whatever the answer */
      wl_vblank_close();
      wl_vblank_connector = connector;
      if (connector && !drm_vblank_open_connector(&wl_vblank, connector))
         wl_vblank.fd     = -1;
   }
   if (wl_vblank.fd < 0)
      return 0;
   return drm_vblank_wait(&wl_vblank, wl_vblank.fd, seen, timeout_us, at);
}
#endif

static void wl_display_server_destroy(void *data)
{
   unsigned i;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   if (!serv)
      return;
#ifdef DRM_VBLANK_CLOCK
   wl_vblank_close();
#endif
   kwin_outputs_destroy(&serv->kwin);
   wlr_outputs_destroy(&serv->wlr);
   for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
      wl_dispserv_output_release(&serv->outputs[i]);
   if (serv->xdg_output_manager)
      zxdg_output_manager_v1_destroy(serv->xdg_output_manager);
   if (serv->registry)
      wl_registry_destroy(serv->registry);
   if (serv->dpy)
      wl_display_disconnect(serv->dpy);
   free(serv);
}

/* The output first bound of those still there, or NULL */
static const wl_dispserv_output_t *wl_display_server_first(
      const dispserv_wl_t *serv)
{
   unsigned i;
   const wl_dispserv_output_t *first = NULL;
   for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
   {
      const wl_dispserv_output_t *o = &serv->outputs[i];
      if (o->output && (!first || o->seq < first->seq))
         first = o;
   }
   return first;
}

/* The output the window is on, as the context tells it by connector;
 * else the first bound; NULL with none */
static const wl_dispserv_output_t *wl_display_server_window_output(
      const dispserv_wl_t *serv)
{
   unsigned i;
   unsigned code = gfx_ctx_wl_window_connector();
   if (code)
      for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
         if (serv->outputs[i].output && serv->outputs[i].connector == code)
            return &serv->outputs[i];
   return wl_display_server_first(serv);
}

/* The connector of the output the window is on, else that of the
 * output this server bound first, else NULL. Lent from the output's
 * own name where this server has it bound too (its code was made from
 * that name, so they agree); 's' is written only for an output the
 * window is on that this server has not been told of yet. */
static const char *wl_display_server_target(const dispserv_wl_t *serv,
      char *s, size_t len)
{
   unsigned i;
   const wl_dispserv_output_t *o;
   unsigned code = gfx_ctx_wl_window_connector();
   if (code)
   {
      for (i = 0; i < WL_DISPSERV_MAX_OUTPUTS; i++)
         if (serv->outputs[i].output && serv->outputs[i].connector == code)
            return serv->outputs[i].name;
      if (wl_connector_name(code, s, len))
         return s;
   }
   o = wl_display_server_first(serv);
   return (o && o->name[0]) ? o->name : NULL;
}

#ifdef RARCH_HAVE_MUTTER_DC
/* The head the window is on (wl_output v4), else Mutter's primary */
static void wl_display_server_mutter_target(const char *connector,
      int monitor_index, mutter_dc_target_t *t)
{
   memset(t, 0, sizeof(*t));
   t->connector     = connector;
   t->monitor_index = monitor_index;
}
#endif

/* Modes are listed and switched through Mutter on GNOME, as before,
 * through KWin's own output protocols on KDE, and through wlroots'
 * output management on sway, Hyprland and the like; elsewhere there is
 * nothing to list, and the menu entry and the refresh rate autoswitch
 * stay off as they always were. */
static void *wl_display_server_get_resolution_list(void *data,
      unsigned *len)
{
   char target[32];
   const char *connector;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);

   *len = 0;
   if (!serv)
      return NULL;
   connector = wl_display_server_target(serv,
            target, sizeof(target));
#ifdef RARCH_HAVE_MUTTER_DC
   if (mutter_displayconfig_available())
   {
      mutter_dc_target_t t;
      video_display_config_t *list = NULL;
      wl_display_server_mutter_target(connector, 0, &t);
      if (mutter_displayconfig_get_resolution_list(&t, &list, len)
            != MUTTER_DC_OK)
         return NULL;
      return list;
   }
#endif
   if (kwin_outputs_ready(&serv->kwin))
      return kwin_outputs_resolution_list(&serv->kwin, connector, len);
   if (wlr_outputs_ready(&serv->wlr))
      return wlr_outputs_resolution_list(&serv->wlr, connector, len);
   return NULL;
}

/* Answered from the same backend and head the list comes from, in
 * place */
static bool wl_display_server_has_refresh_rate(void *data,
      unsigned dims, float hz)
{
   char target[32];
   const char *connector;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);

   if (!serv)
      return false;
   connector = wl_display_server_target(serv,
            target, sizeof(target));
#ifdef RARCH_HAVE_MUTTER_DC
   if (mutter_displayconfig_available())
   {
      mutter_dc_target_t t;
      wl_display_server_mutter_target(connector, 0, &t);
      return mutter_displayconfig_has_rate(&t, dims, hz) == MUTTER_DC_OK;
   }
#endif
   if (kwin_outputs_ready(&serv->kwin))
      return kwin_outputs_has_rate(&serv->kwin, connector, dims, hz);
   if (wlr_outputs_ready(&serv->wlr))
      return wlr_outputs_has_rate(&serv->wlr, connector, dims, hz);
   return false;
}

static bool wl_display_server_set_resolution(void *data,
      unsigned dims, int int_hz, float hz, int center,
      int monitor_index, int xoffset, int padjust)
{
   char target[32];
   const char *connector;
   bool ok             = false;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);

   if (!serv)
      return false;
   connector = wl_display_server_target(serv,
            target, sizeof(target));
#ifdef RARCH_HAVE_MUTTER_DC
   if (mutter_displayconfig_available())
   {
      mutter_dc_target_t t;
      wl_display_server_mutter_target(connector, monitor_index, &t);
      /* Asked of Mutter's worker, which applies it later; the new
       * mode's wl_output events arrive through this connection's pump
       * then, so there is nothing here to wait for */
      return mutter_displayconfig_set_resolution(&t, dims, int_hz, hz)
         == MUTTER_DC_OK;
   }
#endif
   /* KWin and wlroots answer applied or failed later, through this
    * connection's events; the request is what can be known now */
   if (kwin_outputs_ready(&serv->kwin))
      ok = kwin_outputs_set_mode(&serv->kwin, connector,
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), int_hz, hz);
   else if (wlr_outputs_ready(&serv->wlr))
      ok = wlr_outputs_set_mode(&serv->wlr, connector,
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), int_hz, hz);
   else
      return false;
   /* The request is only queued: send it now, not whenever this
    * connection is next pumped. That may be never - the restore made
    * on quit is followed by a disconnect, which does not flush. A full
    * socket leaves the rest queued for the next pump; nothing waits. */
   wl_display_flush(serv->dpy);
   return ok;
}

static uint32_t wl_display_server_get_flags(void *data)
{
   uint32_t flags      = 0;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   bool modes          = false;
   wl_display_server_pump((dispserv_wl_t*)data);
#ifdef RARCH_HAVE_MUTTER_DC
   modes = mutter_displayconfig_available();
#endif
   if (!modes && serv)
      modes =  kwin_outputs_ready(&serv->kwin)
            || wlr_outputs_ready(&serv->wlr);
   if (!serv || !modes)
      BIT32_SET(flags, DISPSERV_CTX_NO_RESOLUTION_LIST);
   return flags;
}


/* The rest answer for the output the window is on, else the first */
static float wl_display_server_get_refresh_rate(void *data)
{
   const wl_dispserv_output_t *o;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);
   if (     !serv || !(o = wl_display_server_window_output(serv))
         || !o->have_mode || o->refresh <= 0)
      return 0.0f;
   return (float)o->refresh / 1000.0f;
}

static void wl_display_server_get_video_output_size(void *data,
      unsigned *dims, char *s, size_t len)
{
   const wl_dispserv_output_t *o;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);
   if (     !serv || !(o = wl_display_server_window_output(serv))
         || !o->have_mode)
      return;
   if (dims)
      *dims = VIDEO_SCALE_PACK(o->width, o->height);
}

static bool wl_display_server_get_metrics(void *data,
      enum display_metric_types type, float *value)
{
   const wl_dispserv_output_t *o;
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   wl_display_server_pump((dispserv_wl_t*)data);

   if (!serv || !value || !(o = wl_display_server_window_output(serv)))
      return false;

   switch (type)
   {
      case DISPLAY_METRIC_MM_WIDTH:
         if (!o->have_geometry)
            return false;
         *value = (float)o->physical_width;
         break;
      case DISPLAY_METRIC_MM_HEIGHT:
         if (!o->have_geometry)
            return false;
         *value = (float)o->physical_height;
         break;
      case DISPLAY_METRIC_DPI:
         if (!o->have_mode || !o->have_geometry || o->physical_width <= 0)
            return false;
         *value = (float)o->width * 25.4f / (float)o->physical_width;
         break;
      case DISPLAY_METRIC_PIXEL_WIDTH:
         if (!o->have_mode)
            return false;
         *value = (float)o->width;
         break;
      case DISPLAY_METRIC_PIXEL_HEIGHT:
         if (!o->have_mode)
            return false;
         *value = (float)o->height;
         break;
      case DISPLAY_METRIC_LOGICAL_WIDTH:
         if (!o->have_logical)
            return false;
         *value = (float)o->logical_width;
         break;
      case DISPLAY_METRIC_LOGICAL_HEIGHT:
         if (!o->have_logical)
            return false;
         *value = (float)o->logical_height;
         break;
      case DISPLAY_METRIC_NONE:
      default:
         *value = 0.0f;
         return false;
   }

   return true;
}

/* No Wayland protocol exposes the EDID; the kernel's sysfs copy for
 * the connector the window is on is the only route. Without a name (a
 * compositor below wl_output v4) the first enabled connector's. */
static int wl_display_server_get_edid(void *data, uint8_t *out, size_t max)
{
   char target[32];
   dispserv_wl_t *serv = (dispserv_wl_t*)data;
   const char *name    = serv
      ? wl_display_server_target(serv,
            target, sizeof(target))
      : NULL;
   int n               = edid_sysfs_read(name, out, max);
   wl_display_server_pump((dispserv_wl_t*)data);
   if (n < 0 && name)
      n = edid_sysfs_read(NULL, out, max);
   return n;
}

/* No idle_wait yet, and not by oversight. This server holds its own
 * wl_display connection; input travels on the video context's, a
 * different connection with a different fd, so waiting here would
 * wake on registry and output events and never on a key. The real
 * wait needs the context's display and Wayland's prepare-read pairing
 * (wl_display_prepare_read, poll, then read_events or cancel_read),
 * which other threads dispatching that display must also honor; it
 * wants a live compositor to verify against. Until then the caller
 * sleeps. */

const video_display_server_t dispserv_wl = {
   wl_display_server_init,
   wl_display_server_destroy,
   NULL, /* set_window_opacity */
   NULL, /* set_window_progress */
   NULL, /* set_window_decorations */
   wl_display_server_set_resolution,
   wl_display_server_get_resolution_list,
   NULL, /* get_output_options */
   NULL, /* set_screen_orientation */
   NULL, /* get_screen_orientation */
   wl_display_server_get_refresh_rate,
   wl_display_server_get_video_output_size,
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   wl_display_server_get_metrics,
   wl_display_server_get_flags,
   NULL, /* get_scanline */
#ifdef DRM_VBLANK_CLOCK
   wl_display_server_wait_vblank,
#else
   NULL, /* wait_vblank */
#endif
   NULL, /* modeline_list_outputs */
   NULL, /* modeline_open */
   NULL, /* modeline_close */
   NULL, /* modeline_caps */
   NULL, /* modeline_enum */
   NULL, /* modeline_add */
   NULL, /* modeline_update */
   NULL, /* modeline_delete */
   NULL, /* modeline_set */
   NULL, /* modeline_flush */
   wl_display_server_get_edid,
   NULL /* idle_wait: see the note above */,
   "wayland",
   NULL, /* get_window_refresh_rate */
   NULL, /* begin_media_refresh */
   NULL, /* end_media_refresh */
   NULL, /* media_refresh_current */
   wl_display_server_has_refresh_rate
};
