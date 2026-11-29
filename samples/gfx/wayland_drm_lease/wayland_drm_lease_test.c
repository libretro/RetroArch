/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (wayland_drm_lease_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* The DRM lease discovery in gfx/display_servers/dispserv_wl.c, run
 * against a compositor.
 *
 * The real display server is linked, including its wl_display_connect
 * and its roundtrips. What is stubbed is the compositor, built here on
 * libwayland-server and serving a socket this process points
 * WAYLAND_DISPLAY at, so the sequencing under test is the real one:
 * the registry bind, the non-master fd, the connector objects with
 * their name and done, and the release handshake.
 *
 * WHY A COMPOSITOR AND NOT A MOCK
 *
 * Every mistake this code can make is a protocol mistake, and
 * libwayland answers those by killing the connection. A request sent
 * after release, a connector destroyed twice, a listener whose
 * function order does not match the interface: each is a wl_display
 * error that takes RetroArch's Wayland session down at startup, and
 * none of them is visible to a compile, or to a mock that agrees with
 * whatever the client does. A real server on a real socket
 * disconnects exactly the way a real compositor would.
 *
 * WHAT IT PINS
 *
 * 1. Two offered connectors are both reported, the device is
 *    released, and the report's own connection closed afterwards; the
 *    display server's connection is a separate one.
 * 2. The non-master fd the compositor sends is closed. It is sent
 *    from a pipe whose write end is kept here: if the client leaks
 *    its copy, writing to that end does not raise EPIPE.
 * 3. The global present with no connectors, and the global absent
 *    altogether, are each reported, and neither is an error.
 * 4. Where the compositor offers wlroots output management, the mode
 *    list is there on the first call after init, whether the heads
 *    come with the bind or a while after it; a manager that never
 *    lists a head holds init up for a bounded time only.
 * 5. Where the compositor offers xdg-output, the output's logical
 *    size (the desktop after the compositor's scale) is reported
 *    through DISPLAY_METRIC_LOGICAL_WIDTH/HEIGHT on the first call
 *    after init, with or without output management; without
 *    xdg-output those metrics are refused, never made up.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>

#include <boolean.h>
#include <compat/strl.h>

#include <wayland-server-core.h>

#include "drm-lease-v1-server-protocol.h"
#include "wlr-output-management-unstable-v1-server-protocol.h"
#include "xdg-output-unstable-v1-server-protocol.h"

#include "../../../gfx/video_display_server.h"
#include "../../../gfx/common/wayland_drm_lease.h"

/* ---- the log, captured ---- */

#define LOG_MAX  128
#define LOG_LINE 512

static char log_lines[LOG_MAX][LOG_LINE];
static int  log_count;
static bool log_echo;
/* The lease report logs from a thread of its own */
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

static void log_put(const char *fmt, va_list ap)
{
   char line[LOG_LINE];
   vsnprintf(line, sizeof(line), fmt, ap);
   if (log_echo)
      fputs(line, stdout);
   pthread_mutex_lock(&log_lock);
   if (log_count < LOG_MAX)
      strlcpy(log_lines[log_count++], line, LOG_LINE);
   pthread_mutex_unlock(&log_lock);
}

#define LOG_FN(name) \
   void name(const char *fmt, ...) \
   { \
      va_list ap; \
      va_start(ap, fmt); \
      log_put(fmt, ap); \
      va_end(ap); \
   }

LOG_FN(RARCH_LOG)
LOG_FN(RARCH_WARN)
LOG_FN(RARCH_ERR)
LOG_FN(RARCH_DBG)

/* dispserv_wl.c's, as the context calls them */
unsigned gfx_ctx_wl_connector_code(const char *name);
void gfx_ctx_wl_window_connector_set(unsigned code);

static bool log_saw(const char *needle)
{
   int i;
   bool saw = false;
   pthread_mutex_lock(&log_lock);
   for (i = 0; i < log_count && !saw; i++)
      if (strstr(log_lines[i], needle))
         saw = true;
   pthread_mutex_unlock(&log_lock);
   return saw;
}

/* ---- the compositor ---- */

struct comp
{
   struct wl_display   *dpy;
   struct wl_listener   client_destroyed;
   const char          *socket;
   int                  fd_write;   /* our end of the pipe sent as drm_fd */
   int                  lease_write;/* ...and the one sent as lease_fd */
   int                  nconn;
   int                  leases_made;
   int                  leases_gone;
   struct wl_resource  *lease_res;
   struct wl_event_source *revoke_timer;
   bool                 released;
   bool                 client_gone;
   bool                 device_bound;
   struct wl_resource  *wlr_mgr;
   struct wl_event_source *wlr_timer;
   bool                 grant;      /* answer a request, or refuse it */
   bool                 revoke;     /* ...then take it back again */
   char                 requested[64];
};

static struct comp comp;

static const char *conn_names[2] = { "DP-1", "VGA-1" };

static void connector_handle_destroy(struct wl_client *client,
      struct wl_resource *resource)
{
   wl_resource_destroy(resource);
}

static const struct wp_drm_lease_connector_v1_interface connector_impl = {
   connector_handle_destroy,
};

/* ---- the lease request, and the lease ---- */

static void lease_handle_destroy(struct wl_client *client,
      struct wl_resource *resource)
{
   wl_resource_destroy(resource);
}

static void lease_resource_destroyed(struct wl_resource *resource)
{
   comp.leases_gone++;
}

static const struct wp_drm_lease_v1_interface lease_impl = {
   lease_handle_destroy,
};

static void request_handle_request_connector(struct wl_client *client,
      struct wl_resource *resource, struct wl_resource *connector)
{
   const char *name = (const char*)wl_resource_get_user_data(connector);
   if (name)
      strlcpy(comp.requested, name, sizeof(comp.requested));
}

/* Runs on the compositor's own thread, which is the only one that
 * may touch its resources. */
static int revoke_timer_fired(void *data)
{
   if (comp.lease_res)
      wp_drm_lease_v1_send_finished(comp.lease_res);
   return 0;
}

static void request_handle_submit(struct wl_client *client,
      struct wl_resource *resource, uint32_t id)
{
   int pipefd[2];
   struct wl_resource *lease = wl_resource_create(client,
         &wp_drm_lease_v1_interface, 1, id);

   wl_resource_destroy(resource);          /* submit destroys the request */
   if (!lease)
      return;
   wl_resource_set_implementation(lease, &lease_impl, NULL,
         lease_resource_destroyed);

   comp.lease_res = lease;

   if (!comp.grant)
   {
      wp_drm_lease_v1_send_finished(lease);
      return;
   }

   /* A real compositor sends a DRM descriptor for the leased objects;
    * a pipe stands in, so the test can see it closed again. */
   if (pipe(pipefd) == 0)
   {
      wp_drm_lease_v1_send_lease_fd(lease, pipefd[0]);
      close(pipefd[0]);
      comp.lease_write = pipefd[1];
      comp.leases_made++;
   }

   if (comp.revoke)
   {
      comp.revoke_timer = wl_event_loop_add_timer(
            wl_display_get_event_loop(comp.dpy), revoke_timer_fired, NULL);
      if (comp.revoke_timer)
         wl_event_source_timer_update(comp.revoke_timer, 20);
   }
}

static const struct wp_drm_lease_request_v1_interface request_impl = {
   request_handle_request_connector,
   request_handle_submit,
};

static void device_handle_create_lease_request(struct wl_client *client,
      struct wl_resource *resource, uint32_t id)
{
   struct wl_resource *req = wl_resource_create(client,
         &wp_drm_lease_request_v1_interface, 1, id);
   if (req)
      wl_resource_set_implementation(req, &request_impl, NULL, NULL);
}

static void device_handle_release(struct wl_client *client,
      struct wl_resource *resource)
{
   comp.released = true;
   wp_drm_lease_device_v1_send_released(resource);
   wl_resource_destroy(resource);
}

static const struct wp_drm_lease_device_v1_interface device_impl = {
   device_handle_create_lease_request,
   device_handle_release,
};

static void client_destroyed(struct wl_listener *listener, void *data)
{
   __atomic_store_n(&comp.client_gone, true, __ATOMIC_RELEASE);
}

static void device_bind(struct wl_client *client, void *data,
      uint32_t version, uint32_t id)
{
   int i;
   int pipefd[2];
   struct wl_resource *res = wl_resource_create(client,
         &wp_drm_lease_device_v1_interface, 1, id);

   if (!res)
      return;
   wl_resource_set_implementation(res, &device_impl, NULL, NULL);

   comp.client_destroyed.notify = client_destroyed;
   wl_client_add_destroy_listener(client, &comp.client_destroyed);
   __atomic_store_n(&comp.device_bound, true, __ATOMIC_RELEASE);

   /* A compositor sends a non-master DRM fd here. A pipe stands in:
    * it is an fd like any other, and keeping the write end lets the
    * test see whether the client closed its copy. */
   if (pipe(pipefd) == 0)
   {
      wp_drm_lease_device_v1_send_drm_fd(res, pipefd[0]);
      close(pipefd[0]);           /* the compositor's own copy */
      comp.fd_write = pipefd[1];
   }

   for (i = 0; i < comp.nconn && i < 2; i++)
   {
      struct wl_resource *c = wl_resource_create(client,
            &wp_drm_lease_connector_v1_interface, 1, 0);
      if (!c)
         continue;
      wl_resource_set_implementation(c, &connector_impl,
            (void*)conn_names[i], NULL);
      wp_drm_lease_device_v1_send_connector(res, c);
      wp_drm_lease_connector_v1_send_name(c, conn_names[i]);
      wp_drm_lease_connector_v1_send_description(c, "test connector");
      wp_drm_lease_connector_v1_send_connector_id(c, 32 + i);
      wp_drm_lease_connector_v1_send_done(c);
   }

   wp_drm_lease_device_v1_send_done(res);
}

/* ---- wlroots output management ---- */

enum wlr_offer
{
   WLR_NONE = 0,
   WLR_HEADS_AT_BIND,  /* the head comes with the bind */
   WLR_HEADS_LATER,    /* the bind is answered empty, the head later */
   WLR_NO_HEADS,       /* the bind is answered empty, and stays so */
   WLR_TWO_HEADS       /* two heads with the bind, the second with
                        * three modes to the first's two */
};

static enum wlr_offer wlr_offer;

/* Heads and modes are released by the client from version 3 */
static void wlr_res_destroy(struct wl_client *client,
      struct wl_resource *resource)
{
   wl_resource_destroy(resource);
}

static const struct zwlr_output_head_v1_interface wlr_head_impl = {
   wlr_res_destroy
};
static const struct zwlr_output_mode_v1_interface wlr_mode_impl = {
   wlr_res_destroy
};

static void wlr_mgr_create_configuration(struct wl_client *client,
      struct wl_resource *resource, uint32_t id, uint32_t serial)
{
   wl_resource_create(client, &zwlr_output_configuration_v1_interface,
         wl_resource_get_version(resource), id);
}

static void wlr_mgr_stop(struct wl_client *client,
      struct wl_resource *resource) { }

static const struct zwlr_output_manager_v1_interface wlr_mgr_impl = {
   wlr_mgr_create_configuration,
   wlr_mgr_stop
};

static void wlr_send_named_head(struct wl_resource *mgr,
      const char *name, int nmodes)
{
   static const int32_t mhz[3] = { 60000, 50000, 30000 };
   int i;
   struct wl_client   *client = wl_resource_get_client(mgr);
   uint32_t            ver    = wl_resource_get_version(mgr);
   struct wl_resource *head   = wl_resource_create(client,
         &zwlr_output_head_v1_interface, ver, 0);
   struct wl_resource *cur    = NULL;

   wl_resource_set_implementation(head, &wlr_head_impl, NULL, NULL);
   zwlr_output_manager_v1_send_head(mgr, head);
   zwlr_output_head_v1_send_name(head, name);
   for (i = 0; i < nmodes; i++)
   {
      struct wl_resource *mode = wl_resource_create(client,
            &zwlr_output_mode_v1_interface, ver, 0);
      wl_resource_set_implementation(mode, &wlr_mode_impl, NULL, NULL);
      zwlr_output_head_v1_send_mode(head, mode);
      zwlr_output_mode_v1_send_size(mode, 1920, 1080);
      zwlr_output_mode_v1_send_refresh(mode, mhz[i]);
      if (!cur)
         cur = mode;
   }
   zwlr_output_head_v1_send_enabled(head, 1);
   zwlr_output_head_v1_send_current_mode(head, cur);
}

static void wlr_send_head(struct wl_resource *mgr)
{
   wlr_send_named_head(mgr, "DP-1", 2);
}

static int wlr_heads_later(void *data)
{
   if (comp.wlr_mgr)
   {
      wlr_send_head(comp.wlr_mgr);
      zwlr_output_manager_v1_send_done(comp.wlr_mgr, 2);
   }
   return 0;
}

static void wlr_mgr_gone(struct wl_resource *resource)
{
   if (comp.wlr_mgr == resource)
      comp.wlr_mgr = NULL;
}

static void wlr_mgr_bind(struct wl_client *client, void *data,
      uint32_t version, uint32_t id)
{
   struct wl_resource *mgr = wl_resource_create(client,
         &zwlr_output_manager_v1_interface, version, id);
   if (!mgr)
      return;
   wl_resource_set_implementation(mgr, &wlr_mgr_impl, NULL, wlr_mgr_gone);
   comp.wlr_mgr = mgr;
   if (wlr_offer == WLR_HEADS_AT_BIND)
      wlr_send_head(mgr);
   else if (wlr_offer == WLR_TWO_HEADS)
   {
      wlr_send_named_head(mgr, "DP-1", 2);
      wlr_send_named_head(mgr, "HDMI-A-1", 3);
   }
   zwlr_output_manager_v1_send_done(mgr, 1);
   /* Later than the client's roundtrips, sooner than its waits end */
   if (wlr_offer == WLR_HEADS_LATER)
   {
      comp.wlr_timer = wl_event_loop_add_timer(
            wl_display_get_event_loop(comp.dpy), wlr_heads_later, NULL);
      if (comp.wlr_timer)
         wl_event_source_timer_update(comp.wlr_timer, 30);
   }
}

/* ---- an output, and xdg-output's view of it ---- */

/* A 2560x1440 panel at 1.5x: 1707x960 of desktop */
#define OUT_MODE_W    2560
#define OUT_MODE_H    1440
#define OUT_LOGICAL_W 1707
#define OUT_LOGICAL_H 960

static bool out_offer;  /* a wl_output global */
static bool xdg_offer;  /* ...and an xdg-output manager for it */

/* Two outputs as a desktop of two monitors has them: the first as
 * above, the second a 1920x1080 panel at 1x running 50 Hz */
typedef struct
{
   const char *name;
   int mode_w, mode_h, mhz, mm_w, mm_h, logical_w, logical_h;
} test_output_t;
static const test_output_t test_outputs[2] = {
   { "DP-1",     OUT_MODE_W, OUT_MODE_H, 60000, 597, 336,
                 OUT_LOGICAL_W, OUT_LOGICAL_H },
   { "HDMI-A-1", 1920,       1080,       50000, 527, 296, 1920, 1080 }
};
static bool two_outputs;           /* offer test_outputs[1] as well */
static int  remove_second_after;   /* ms; 0: never */
static struct wl_global *second_global;
static struct wl_event_source *remove_timer;

static void out_handle_release(struct wl_client *client,
      struct wl_resource *resource)
{
   wl_resource_destroy(resource);
}

static const struct wl_output_interface out_impl = {
   out_handle_release,
};

static void out_bind(struct wl_client *client, void *data,
      uint32_t version, uint32_t id)
{
   const test_output_t *t  = data ? (const test_output_t*)data
                                  : &test_outputs[0];
   struct wl_resource *out = wl_resource_create(client,
         &wl_output_interface, version, id);
   if (!out)
      return;
   wl_resource_set_implementation(out, &out_impl, (void*)t, NULL);
   wl_output_send_geometry(out, 0, 0, t->mm_w, t->mm_h,
         WL_OUTPUT_SUBPIXEL_UNKNOWN, "Test", "Panel",
         WL_OUTPUT_TRANSFORM_NORMAL);
   wl_output_send_mode(out,
         WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
         t->mode_w, t->mode_h, t->mhz);
   if (version >= 4)
      wl_output_send_name(out, t->name);
   if (version >= 2)
   {
      wl_output_send_scale(out, 2);
      wl_output_send_done(out);
   }
}

static void xdg_res_destroy(struct wl_client *client,
      struct wl_resource *resource)
{
   wl_resource_destroy(resource);
}

static const struct zxdg_output_v1_interface xdg_out_impl = {
   xdg_res_destroy,
};

static void xdg_mgr_get_output(struct wl_client *client,
      struct wl_resource *resource, uint32_t id,
      struct wl_resource *output)
{
   int version = wl_resource_get_version(resource);
   const test_output_t *t = (const test_output_t*)
      wl_resource_get_user_data(output);
   struct wl_resource *xo = wl_resource_create(client,
         &zxdg_output_v1_interface, version, id);
   if (!xo)
      return;
   if (!t)
      t = &test_outputs[0];
   wl_resource_set_implementation(xo, &xdg_out_impl, NULL, NULL);
   zxdg_output_v1_send_logical_position(xo, 0, 0);
   zxdg_output_v1_send_logical_size(xo, t->logical_w, t->logical_h);
   /* From version 3 wl_output.done ends the batch, not xdg_output's */
   if (version < 3)
      zxdg_output_v1_send_done(xo);
   else if (wl_resource_get_version(output) >= 2)
      wl_output_send_done(output);
}

static const struct zxdg_output_manager_v1_interface xdg_mgr_impl = {
   xdg_res_destroy,
   xdg_mgr_get_output,
};

static void xdg_mgr_bind(struct wl_client *client, void *data,
      uint32_t version, uint32_t id)
{
   struct wl_resource *mgr = wl_resource_create(client,
         &zxdg_output_manager_v1_interface, version, id);
   if (mgr)
      wl_resource_set_implementation(mgr, &xdg_mgr_impl, NULL, NULL);
}

/* The second monitor unplugged */
static int remove_second(void *data)
{
   if (second_global)
      wl_global_destroy(second_global);
   second_global = NULL;
   return 0;
}

static void *comp_thread(void *arg)
{
   wl_display_run(comp.dpy);
   return NULL;
}

static bool comp_start(int nconn, bool offer_global)
{
   memset(&comp, 0, sizeof(comp));
   comp.nconn       = nconn;
   comp.fd_write    = -1;
   comp.lease_write = -1;
   comp.grant       = true;
   comp.revoke      = false;

   if (!(comp.dpy = wl_display_create()))
      return false;
   if (!(comp.socket = wl_display_add_socket_auto(comp.dpy)))
      return false;
   if (offer_global && !wl_global_create(comp.dpy,
            &wp_drm_lease_device_v1_interface, 1, NULL, device_bind))
      return false;
   if (wlr_offer != WLR_NONE && !wl_global_create(comp.dpy,
            &zwlr_output_manager_v1_interface, 4, NULL, wlr_mgr_bind))
      return false;
   if (out_offer && !wl_global_create(comp.dpy,
            &wl_output_interface, 4, (void*)&test_outputs[0], out_bind))
      return false;
   second_global = NULL;
   remove_timer  = NULL;
   if (two_outputs && !(second_global = wl_global_create(comp.dpy,
            &wl_output_interface, 4, (void*)&test_outputs[1], out_bind)))
      return false;
   if (two_outputs && remove_second_after > 0)
   {
      if (!(remove_timer = wl_event_loop_add_timer(
                  wl_display_get_event_loop(comp.dpy), remove_second, NULL)))
         return false;
      wl_event_source_timer_update(remove_timer, remove_second_after);
   }
   if (xdg_offer && !wl_global_create(comp.dpy,
            &zxdg_output_manager_v1_interface, 3, NULL, xdg_mgr_bind))
      return false;

   setenv("WAYLAND_DISPLAY", comp.socket, 1);
   return true;
}

static void comp_stop(void)
{
   wl_display_terminate(comp.dpy);
}

/* A descriptor the client held is gone when a write to the pipe's
 * other end raises EPIPE, which it does once every read end closes. */
static bool closed_by_client(int write_end)
{
   char c = 'x';
   ssize_t n;

   if (write_end < 0)
      return false;
   n = write(write_end, &c, 1);
   return (n < 0 && errno == EPIPE);
}

static bool client_closed_the_fd(void)
{
   return closed_by_client(comp.fd_write);
}

/* ---- checks ---- */

static int fails;

static void check(const char *what, bool ok)
{
   if (!ok)
      fails++;
   printf("%s %s\n", ok ? "[pass]" : "[FAIL]", what);
}

static pthread_t comp_tid;

static void finish(void *serv)
{
   if (serv)
      dispserv_wl.destroy(serv);
   comp_stop();
   pthread_join(comp_tid, NULL);
   if (comp.wlr_timer)
      wl_event_source_remove(comp.wlr_timer);
   if (remove_timer)
      wl_event_source_remove(remove_timer);
   remove_timer = NULL;
   /* A client whose hangup the loop had not read yet is still listed */
   wl_display_destroy_clients(comp.dpy);
   wl_display_destroy(comp.dpy);
   if (comp.fd_write >= 0)
      close(comp.fd_write);
   if (comp.lease_write >= 0)
      close(comp.lease_write);
}

static void *start(int nconn, bool offer_global)
{
   void *serv;

   log_count = 0;
   if (!comp_start(nconn, offer_global))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
   serv = dispserv_wl.init();
   /* As video_display_server_init() does once the log is on */
   wl_display_server_report_lease(serv);
   /* The report runs on a thread and a connection of its own, which the
    * display server never waits for; the harness does. It is over once
    * it has logged and, where it bound the lease device, gone. */
   {
      int i;
      for (i = 0; i < 500; i++)
      {
         if (     log_saw("[Lease]")
               && (   !__atomic_load_n(&comp.device_bound, __ATOMIC_ACQUIRE)
                   ||  __atomic_load_n(&comp.client_gone, __ATOMIC_ACQUIRE)))
            break;
         usleep(10000);
      }
   }
   return serv;
}

static void test_two_connectors(void)
{
   void *serv;

   printf("-- a compositor offering two connectors --\n");
   serv = start(2, true);

   check("the display server came up", serv != NULL);
   check("the first connector was reported",  log_saw("\"DP-1\" is offered"));
   check("the second connector was reported", log_saw("\"VGA-1\" is offered"));
   check("the device was released", comp.released);
   check("the non-master fd was closed", client_closed_the_fd());
   check("the report closed its own connection after it", comp.client_gone);
   check("and the route out of here is named",
         log_saw("video_context_driver") && log_saw("\"kms\""));

   finish(serv);
}

static void test_global_without_connectors(void)
{
   void *serv;

   printf("\n-- the global, offering nothing --\n");
   serv = start(0, true);

   check("the display server came up", serv != NULL);
   check("says the compositor offers no connector",
         log_saw("no connector"));
   check("and does not name a route that is not there",
         !log_saw("video_context_driver"));
   check("the device was released", comp.released);
   check("the report closed its own connection after it", comp.client_gone);

   finish(serv);
}

static void test_no_global(void)
{
   void *serv;

   printf("\n-- a compositor without the global --\n");
   serv = start(0, false);

   check("the display server came up", serv != NULL);
   check("says the compositor offers no leases",
         log_saw("offers no DRM leases"));
   check("the client is still connected", !comp.client_gone);

   finish(serv);
}

/* ---- the output modes, right after init ---- */

static double ms_since(const struct timespec *t0)
{
   struct timespec t1;
   clock_gettime(CLOCK_MONOTONIC, &t1);
   return (t1.tv_sec - t0->tv_sec) * 1000.0
        + (t1.tv_nsec - t0->tv_nsec) / 1000000.0;
}

/* Runs inside wl_display_run(): once it has, a terminate is seen */
static bool comp_running;

static void comp_mark_running(void *data)
{
   __atomic_store_n(&comp_running, true, __ATOMIC_RELEASE);
}

/* init, then the list at once, as a refresh rate switch made at
 * startup asks for it; no other call in between */
static void wlr_case(const char *title, enum wlr_offer offer,
      bool want_list)
{
   void *serv;
   void *list;
   unsigned len = 0;
   double took;
   struct timespec t0;

   printf("\n-- %s --\n", title);
   log_count = 0;
   wlr_offer = offer;
   if (!comp_start(0, false))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   comp_running = false;
   wl_event_loop_add_idle(wl_display_get_event_loop(comp.dpy),
         comp_mark_running, NULL);
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
   while (!__atomic_load_n(&comp_running, __ATOMIC_ACQUIRE))
      usleep(1000);

   clock_gettime(CLOCK_MONOTONIC, &t0);
   serv = dispserv_wl.init();
   took = ms_since(&t0);
   list = serv ? dispserv_wl.get_resolution_list(serv, &len) : NULL;

   check("the display server came up", serv != NULL);
   if (want_list)
      check("the first call after init lists the head's two modes",
            list && len == 2);
   else
      check("there is nothing to list", !list && !len);
   check("init was held up for a bounded time only", took < 1000.0);
   free(list);

   finish(serv);
   wlr_offer = WLR_NONE;
}

static void test_wlr_heads_at_bind(void)
{
   wlr_case("output management, the head with the bind",
         WLR_HEADS_AT_BIND, true);
}

static void test_wlr_heads_later(void)
{
   wlr_case("output management, the head after the bind",
         WLR_HEADS_LATER, true);
}

static void test_wlr_no_heads(void)
{
   wlr_case("output management that never lists a head",
         WLR_NO_HEADS, false);
}

/* What video_display_server_has_refresh_rate() answers from a built
 * list, written as it was before servers answered in place */
static bool list_has_rate(const video_display_config_t *l, unsigned n,
      unsigned dims, float hz)
{
   unsigned i;
   for (i = 0; i < n; i++)
      if (     l[i].dims == dims
            && (     (double)l[i].refreshrate == floor(hz)
                  || fabsf(l[i].refreshrate_float - hz) < 0.06f))
         return true;
   return false;
}

/* The display server's in-place answer and the list's agree on the
 * window's head for every listed size and one unlisted, across
 * 20-250 Hz in hundredths */
static bool rate_answers_match(void *serv)
{
   unsigned i, n = 0, found = 0;
   video_display_config_t *l = (video_display_config_t*)
      dispserv_wl.get_resolution_list(serv, &n);
   if (!l)
      return false;
   for (i = 0; i <= n; i++)
   {
      int c;
      unsigned dims = i < n ? l[i].dims : VIDEO_SCALE_PACK(1234, 567);
      for (c = 2000; c <= 25000; c++)
      {
         float hz = (float)c / 100.0f;
         bool want = list_has_rate(l, n, dims, hz);
         if (want != dispserv_wl.has_refresh_rate(serv, dims, hz))
         {
            printf("   %ux%u at %.2f Hz: list %d\n",
                  VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), hz, want);
            free(l);
            return false;
         }
         found += want;
      }
   }
   free(l);
   return found > 0;
}

/* Modes are listed for the output the window is on, as the context
 * tells it by connector, not for the first one; with none told, or
 * one the compositor does not list, for the first */
static void test_wlr_window_head(void)
{
   void *serv;
   unsigned len_first = 0, len_window = 0, len_back = 0, len_gone = 0;
   void *list;

   printf("\n-- output management, the window on the second head --\n");
   log_count = 0;
   wlr_offer = WLR_TWO_HEADS;
   if (!comp_start(0, false))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   comp_running = false;
   wl_event_loop_add_idle(wl_display_get_event_loop(comp.dpy),
         comp_mark_running, NULL);
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
   while (!__atomic_load_n(&comp_running, __ATOMIC_ACQUIRE))
      usleep(1000);

   serv = dispserv_wl.init();
   check("the display server came up", serv != NULL);

   gfx_ctx_wl_window_connector_set(0);
   list = serv ? dispserv_wl.get_resolution_list(serv, &len_first) : NULL;
   free(list);
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("HDMI-A-1"));
   list = serv ? dispserv_wl.get_resolution_list(serv, &len_window) : NULL;
   free(list);
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("DP-1"));
   list = serv ? dispserv_wl.get_resolution_list(serv, &len_back) : NULL;
   free(list);
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("DP-9"));
   list = serv ? dispserv_wl.get_resolution_list(serv, &len_gone) : NULL;
   free(list);

   /* Whether a rate is listed, answered in place from the window's
    * head: 30 Hz is only HDMI-A-1's */
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("HDMI-A-1"));
   check("the window's head answers rates in place as its list does",
         serv && dispserv_wl.has_refresh_rate
         && rate_answers_match(serv));
   check("30 Hz is listed on HDMI-A-1", serv
         && dispserv_wl.has_refresh_rate(serv,
            VIDEO_SCALE_PACK(1920, 1080), 30.0f));
   check("49.95 Hz is the 50 Hz mode", serv
         && dispserv_wl.has_refresh_rate(serv,
            VIDEO_SCALE_PACK(1920, 1080), 49.95f));
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("DP-1"));
   check("DP-1 answers as its list does too",
         serv && rate_answers_match(serv));
   check("30 Hz is not listed on DP-1", serv
         && !dispserv_wl.has_refresh_rate(serv,
            VIDEO_SCALE_PACK(1920, 1080), 30.0f));
   check("nor is a size no head has", serv
         && !dispserv_wl.has_refresh_rate(serv,
            VIDEO_SCALE_PACK(1280, 720), 60.0f));
   gfx_ctx_wl_window_connector_set(0);

   check("with no window output, the first head's two modes",
         len_first == 2);
   check("with the window on HDMI-A-1, that head's three modes",
         len_window == 3);
   check("moved back to DP-1, its two modes", len_back == 2);
   check("on a connector the compositor does not list, the first's",
         len_gone == 2);

   finish(serv);
   wlr_offer = WLR_NONE;
}

/* ---- the window's output among several ---- */

static bool metric_is(void *serv, enum display_metric_types type, float want)
{
   float v = 0.0f;
   return dispserv_wl.get_metrics(serv, type, &v) && v == want;
}

/* Metrics, the refresh rate and the output size are the output the
 * window is on, not the first bound; with none told, one not listed,
 * or the window's monitor unplugged, the first's */
static void test_window_output_metrics(void)
{
   void *serv;
   unsigned dims = 0;
   int i;
   bool fell_back = false;

   printf("\n-- two outputs, the window on the second --\n");
   log_count           = 0;
   out_offer           = true;
   xdg_offer           = true;
   two_outputs         = true;
   remove_second_after = 400;
   if (!comp_start(0, false))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   comp_running = false;
   wl_event_loop_add_idle(wl_display_get_event_loop(comp.dpy),
         comp_mark_running, NULL);
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
   while (!__atomic_load_n(&comp_running, __ATOMIC_ACQUIRE))
      usleep(1000);

   serv = dispserv_wl.init();
   check("the display server came up", serv != NULL);
   if (!serv)
      exit(1);

   gfx_ctx_wl_window_connector_set(0);
   check("no window output: the first's pixel width",
         metric_is(serv, DISPLAY_METRIC_PIXEL_WIDTH, 2560.0f));
   check("no window output: the first's logical width",
         metric_is(serv, DISPLAY_METRIC_LOGICAL_WIDTH, OUT_LOGICAL_W));

   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("HDMI-A-1"));
   check("on HDMI-A-1: its pixel size",
            metric_is(serv, DISPLAY_METRIC_PIXEL_WIDTH,  1920.0f)
         && metric_is(serv, DISPLAY_METRIC_PIXEL_HEIGHT, 1080.0f));
   check("on HDMI-A-1: its physical size",
            metric_is(serv, DISPLAY_METRIC_MM_WIDTH,  527.0f)
         && metric_is(serv, DISPLAY_METRIC_MM_HEIGHT, 296.0f));
   check("on HDMI-A-1: its logical size",
            metric_is(serv, DISPLAY_METRIC_LOGICAL_WIDTH,  1920.0f)
         && metric_is(serv, DISPLAY_METRIC_LOGICAL_HEIGHT, 1080.0f));
   check("on HDMI-A-1: its refresh rate",
         dispserv_wl.get_refresh_rate(serv) == 50.0f);
   dispserv_wl.get_video_output_size(serv, &dims, NULL, 0);
   check("on HDMI-A-1: its output size",
         dims == VIDEO_SCALE_PACK(1920, 1080));

   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("DP-1"));
   check("back on DP-1: its pixel width and rate",
            metric_is(serv, DISPLAY_METRIC_PIXEL_WIDTH, 2560.0f)
         && dispserv_wl.get_refresh_rate(serv) == 60.0f);

   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("DP-9"));
   check("on an output not listed: the first's",
         metric_is(serv, DISPLAY_METRIC_PIXEL_WIDTH, 2560.0f));

   /* The window's monitor goes away: the first's, and nothing read
    * from what was released */
   gfx_ctx_wl_window_connector_set(gfx_ctx_wl_connector_code("HDMI-A-1"));
   for (i = 0; i < 300 && !fell_back; i++)
   {
      fell_back = metric_is(serv, DISPLAY_METRIC_PIXEL_WIDTH, 2560.0f);
      if (!fell_back)
         usleep(10000);
   }
   check("HDMI-A-1 unplugged: the first's again", fell_back);
   check("and the refresh rate follows",
         dispserv_wl.get_refresh_rate(serv) == 60.0f);
   gfx_ctx_wl_window_connector_set(0);

   finish(serv);
   out_offer           = false;
   xdg_offer           = false;
   two_outputs         = false;
   remove_second_after = 0;
}

/* ---- the output's logical size ---- */

static void logical_case(const char *title, bool offer_xdg,
      enum wlr_offer offer)
{
   void *serv;
   void *list;
   unsigned len = 0;
   float w      = 0.0f;
   float h      = 0.0f;
   bool have_w;
   bool have_h;
   double took;
   struct timespec t0;

   printf("\n-- %s --\n", title);
   log_count = 0;
   wlr_offer = offer;
   out_offer = true;
   xdg_offer = offer_xdg;
   if (!comp_start(0, false))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   comp_running = false;
   wl_event_loop_add_idle(wl_display_get_event_loop(comp.dpy),
         comp_mark_running, NULL);
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
   while (!__atomic_load_n(&comp_running, __ATOMIC_ACQUIRE))
      usleep(1000);

   clock_gettime(CLOCK_MONOTONIC, &t0);
   serv   = dispserv_wl.init();
   took   = ms_since(&t0);
   /* Read straight after init, with no event dispatched in between */
   have_w = serv && dispserv_wl.get_metrics(serv,
         DISPLAY_METRIC_LOGICAL_WIDTH,  &w);
   have_h = serv && dispserv_wl.get_metrics(serv,
         DISPLAY_METRIC_LOGICAL_HEIGHT, &h);
   list   = (serv && offer != WLR_NONE)
      ? dispserv_wl.get_resolution_list(serv, &len) : NULL;

   check("the display server came up", serv != NULL);
   if (offer_xdg)
   {
      check("the logical width is the desktop's",
            have_w && w == (float)OUT_LOGICAL_W);
      check("the logical height is the desktop's",
            have_h && h == (float)OUT_LOGICAL_H);
   }
   else
      check("without xdg-output there is no logical size",
            !have_w && !have_h);
   if (offer != WLR_NONE)
      check("the head's modes are listed too", list && len == 2);
   check("init was held up for a bounded time only", took < 1000.0);
   free(list);

   finish(serv);
   wlr_offer = WLR_NONE;
   out_offer = false;
   xdg_offer = false;
}

static void test_logical_size(void)
{
   logical_case("xdg-output, the logical size", true, WLR_NONE);
}

static void test_logical_size_with_management(void)
{
   logical_case("xdg-output beside output management", true,
         WLR_HEADS_LATER);
}

static void test_no_logical_size(void)
{
   logical_case("an output without xdg-output", false, WLR_NONE);
}

/* ---- the lease itself ---- */

/* Bring the compositor up without the display server: the lease
 * module opens its own connection, which is the point of it. */
static void lease_comp_start(int nconn, bool grant)
{
   log_count = 0;
   if (!comp_start(nconn, true))
   {
      printf("[FAIL] could not start the test compositor\n");
      exit(1);
   }
   comp.grant = grant;
   pthread_create(&comp_tid, NULL, comp_thread, NULL);
}

static void lease_comp_stop(void)
{
   /* Defensive: a case that failed to release would otherwise leave
    * the module holding a descriptor from a compositor that is about
    * to go away, and the next case would wait on it. */
   wayland_drm_lease_release();
   comp_stop();
   pthread_join(comp_tid, NULL);
   if (comp.wlr_timer)
      wl_event_source_remove(comp.wlr_timer);
   if (remove_timer)
      wl_event_source_remove(remove_timer);
   remove_timer = NULL;
   /* A client whose hangup the loop had not read yet is still listed */
   wl_display_destroy_clients(comp.dpy);
   wl_display_destroy(comp.dpy);
   if (comp.fd_write >= 0)
      close(comp.fd_write);
   if (comp.lease_write >= 0)
      close(comp.lease_write);
}

static void test_lease_acquire_and_release(void)
{
   int fd;

   printf("\n-- leasing the first offered connector --\n");
   lease_comp_start(2, true);

   fd = wayland_drm_lease_acquire(0);

   check("a descriptor came back", fd >= 0);
   check("the compositor granted one lease", comp.leases_made == 1);
   check("the first connector was the one asked for",
         !strcmp(comp.requested, "DP-1"));
   check("and it is the one reported",
         wayland_drm_lease_connector() != NULL
         && !strcmp(wayland_drm_lease_connector(), "DP-1"));
   check("the device's non-master fd was closed", client_closed_the_fd());

   wayland_drm_lease_release();

   check("release closed the leased descriptor",
         closed_by_client(comp.lease_write));
   check("and dropped the lease object", comp.leases_gone >= 1);
   check("nothing is reported as leased now",
         wayland_drm_lease_connector() == NULL);
   check("the client is gone, not killed mid-protocol", !fails);

   lease_comp_stop();
}

static void test_lease_monitor_index(void)
{
   int fd;

   printf("\n-- the monitor index picks the head --\n");
   lease_comp_start(2, true);

   fd = wayland_drm_lease_acquire(2);

   check("a descriptor came back", fd >= 0);
   check("the second connector was asked for",
         !strcmp(comp.requested, "VGA-1"));
   check("and it is the one reported",
         wayland_drm_lease_connector() != NULL
         && !strcmp(wayland_drm_lease_connector(), "VGA-1"));

   wayland_drm_lease_release();
   lease_comp_stop();
}

static void test_lease_index_past_the_end(void)
{
   printf("\n-- an index past the offer --\n");
   lease_comp_start(2, true);

   check("no descriptor", wayland_drm_lease_acquire(5) < 0);
   check("and no lease was asked for", comp.leases_made == 0);
   check("nothing is reported as leased",
         wayland_drm_lease_connector() == NULL);

   lease_comp_stop();
}

static void test_lease_refused(void)
{
   printf("\n-- a compositor that refuses --\n");
   lease_comp_start(1, false);

   check("no descriptor", wayland_drm_lease_acquire(0) < 0);
   check("the refusal was said out loud", log_saw("refused a lease"));
   check("nothing is reported as leased",
         wayland_drm_lease_connector() == NULL);

   /* A second attempt on a fresh compositor must still work: the
    * refusal must not have left the module holding anything. */
   lease_comp_stop();
   lease_comp_start(1, true);
   check("a later attempt still succeeds",
         wayland_drm_lease_acquire(0) >= 0);
   wayland_drm_lease_release();
   lease_comp_stop();
}

/* The compositor wants the connector back. A client that only looks
 * when a DRM call has failed still has to see it. */
static void test_lease_revoked(void)
{
   int i;
   bool seen = false;

   printf("\n-- the compositor takes the lease back --\n");
   lease_comp_start(1, true);
   comp.revoke = true;   /* armed on its own thread, once granted */

   check("a descriptor came back", wayland_drm_lease_acquire(0) >= 0);

   /* Each call is non-blocking, so the wait is the test's, not the
    * client's: a caller that only looks when a DRM call failed has
    * to see it without ever blocking on the socket. */
   for (i = 0; i < 200 && !seen; i++)
   {
      seen = wayland_drm_lease_revoked();
      if (!seen)
         usleep(10000);
   }

   check("the revoke is seen without blocking", seen);
   check("and stays seen", wayland_drm_lease_revoked());

   wayland_drm_lease_release();
   lease_comp_stop();
}

static void test_lease_without_a_session(void)
{
   char saved[256];
   const char *cur = getenv("WAYLAND_DISPLAY");

   printf("\n-- no Wayland session at all --\n");
   strlcpy(saved, cur ? cur : "", sizeof(saved));
   unsetenv("WAYLAND_DISPLAY");
   log_count = 0;

   check("no descriptor", wayland_drm_lease_acquire(0) < 0);
   check("and it is not reported as a failure",
         !log_saw("refused") && !log_saw("past the"));

   if (saved[0])
      setenv("WAYLAND_DISPLAY", saved, 1);
}

int main(int argc, char **argv)
{
   int i;

   for (i = 1; i < argc; i++)
      if (!strcmp(argv[i], "--verbose"))
         log_echo = true;

   /* A write to a pipe with no reader must return EPIPE, not kill us */
   signal(SIGPIPE, SIG_IGN);

   /* wl_display_connect(NULL) reads these; a stray XDG_RUNTIME_DIR
    * from the host would send the server's socket elsewhere */
   if (!getenv("XDG_RUNTIME_DIR"))
      setenv("XDG_RUNTIME_DIR", "/tmp", 1);

   test_two_connectors();
   test_global_without_connectors();
   test_no_global();

   test_wlr_heads_at_bind();
   test_wlr_heads_later();
   test_wlr_no_heads();
   test_wlr_window_head();
   test_window_output_metrics();

   test_logical_size();
   test_logical_size_with_management();
   test_no_logical_size();

   test_lease_acquire_and_release();
   test_lease_monitor_index();
   test_lease_index_past_the_end();
   test_lease_refused();
   test_lease_revoked();
   test_lease_without_a_session();

   printf("\n%s\n", fails ? "FAILED" : "all checks passed");
   return fails ? 1 : 0;
}
