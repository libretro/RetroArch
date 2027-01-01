/* Run via weston.sh on a private display. The source uses RetroArch's
 * Wayland callbacks. A subsurface acts as a separate protocol receiver
 * so the test never dispatches a real drop to the menu. */
#define _GNU_SOURCE
#include "input/common/wayland_common.c"
#include "menu/menu_qr.c"
#include "camera_stub.h"
#include "drag_stub.h"
#include <assert.h>
#include <stdio.h>
#include <time.h>
static gfx_ctx_wayland_data_t ctx;
static struct wl_compositor *comp;
static struct wl_subcompositor *sub;
static struct wl_surface *dest;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm;
static struct wl_data_offer *incoming;
static const char message[] = "RetroArch QR \xe2\x98\x83";
/* Exercise both representations for drag, then for clipboard. */
enum transfer_stage
{
   DRAG_PNG,
   DRAG_TEXT,
   COPY_PNG,
   COPY_TEXT,
   DONE
};
static enum transfer_stage stage;
static size_t used;
static int rd = -1;
static bool ready;
static unsigned char received[65536];

uint64_t cpu_features_get(void)
{
   return 0;
}

retro_time_t cpu_features_get_time_usec(void)
{
   struct timespec t;
   clock_gettime(CLOCK_MONOTONIC, &t);
   return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

static void reg(void *a, struct wl_registry *r, uint32_t name, const char *iface,
                uint32_t v)
{
#define BIND(I, O, V)                                                                \
   if (v >= V && !strcmp(iface, #I))                                                           \
      O = wl_registry_bind(r, name, &I##_interface, V)
   BIND(wl_compositor, comp, 4);
   BIND(wl_subcompositor, sub, 1);
   BIND(wl_shm, shm, 1);
   BIND(wl_seat, seat, 4);
   BIND(wl_data_device_manager, ctx.data_device_manager, 3);
   BIND(xdg_wm_base, wm, 1);
#undef BIND
}

static void removed(void *a, struct wl_registry *r, uint32_t n)
{
}

static const struct wl_registry_listener reg_l = {reg, removed};
static void configured(void *a, struct xdg_surface *s, uint32_t serial)
{
   xdg_surface_ack_configure(s, serial);
   ready = true;
}

static const struct xdg_surface_listener cfg_l = {configured};
static void ping(void *a, struct xdg_wm_base *w, uint32_t s)
{
   xdg_wm_base_pong(w, s);
}

static const struct xdg_wm_base_listener wm_l = {ping};
static struct wl_buffer *draw(struct wl_surface *s, int w, int h, uint32_t color)
{
   int n = w * h * 4, fd = memfd_create("qr", 0);
   assert(fd >= 0 && !ftruncate(fd, n));
   uint32_t *p = mmap(NULL, n, PROT_WRITE, MAP_SHARED, fd, 0);
   assert(p != MAP_FAILED);
   for (int i = 0; i < w * h; i++)
      p[i] = color;
   struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, n);
   struct wl_buffer *b =
       wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
   wl_shm_pool_destroy(pool);
   munmap(p, n);
   close(fd);
   wl_surface_attach(s, b, 0, 0);
   wl_surface_damage(s, 0, 0, w, h);
   wl_surface_commit(s);
   return b;
}

static void set_position(wl_fixed_t x, wl_fixed_t y)
{
   ctx.input.mouse.pos = VIDEO_POS_PACK(wl_fixed_to_int(x), wl_fixed_to_int(y));
}

static void enter(void *a, struct wl_pointer *p, uint32_t serial,
                  struct wl_surface *s, wl_fixed_t x, wl_fixed_t y)
{
   ctx.input.mouse.surface = s;
   set_position(x, y);
}

static void leave(void *a, struct wl_pointer *p, uint32_t serial,
                  struct wl_surface *s)
{
}

static void motion(void *a, struct wl_pointer *p, uint32_t t, wl_fixed_t x,
                   wl_fixed_t y)
{
   set_position(x, y);
   if (stage < COPY_PNG && ctx.input.qr.ticket)
      wl_qr_motion(&ctx, ctx.input.mouse.pos);
}

static void button(void *a, struct wl_pointer *p, uint32_t serial, uint32_t time,
                   uint32_t key, uint32_t state)
{
   if (!state || stage == DONE)
      return;
   fprintf(stderr, "press %u\n", stage);
   if (stage < COPY_PNG)
   { /* Select the modifier state normally supplied by keyboard events. */
      ctx.input.qr.shift = stage == DRAG_TEXT;
      assert(wl_qr_press(&ctx, serial));
   }
   else
   {
      ctx.clipboard_serial = serial;
      assert(stage == COPY_PNG ? qr_copy_image() : qr_copy_text());
   }
}

static void axis(void *a, struct wl_pointer *p, uint32_t t, uint32_t axis,
                 wl_fixed_t v)
{
}

static const struct wl_pointer_listener ptr_l = {enter, leave, motion, button, axis};
static const char *mime(void)
{
   return (stage == DRAG_TEXT || stage == COPY_TEXT) ? TEXT_MIME : "image/png";
}

static void receive(struct wl_data_offer *offer)
{
   int f[2];
   assert(rd < 0 && !pipe2(f, O_NONBLOCK | O_CLOEXEC));
   rd = f[0];
   used = 0;
   wl_data_offer_receive(offer, mime(), f[1]);
   close(f[1]);
}

static void offer_cb(void *a, struct wl_data_device *d, struct wl_data_offer *o)
{
}

static void drag_enter(void *a, struct wl_data_device *d, uint32_t serial,
                       struct wl_surface *s, wl_fixed_t x, wl_fixed_t y,
                       struct wl_data_offer *o)
{
   incoming = o;
   if (!o)
      return;
   wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                             WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
   wl_data_offer_accept(o, serial, s == dest ? mime() : NULL);
}

static void drag_leave(void *a, struct wl_data_device *d)
{
   if (incoming)
      wl_data_offer_destroy(incoming);
   incoming = NULL;
}

static void drag_motion(void *a, struct wl_data_device *d, uint32_t t, wl_fixed_t x,
                        wl_fixed_t y)
{
}

static void drop_cb(void *a, struct wl_data_device *d)
{
   assert(incoming);
   receive(incoming);
   wl_data_offer_finish(incoming);
   drag_leave(a, d);
}

static void selection_cb(void *a, struct wl_data_device *d, struct wl_data_offer *o)
{
   if (o)
   {
      if (stage >= COPY_PNG && stage < DONE && rd < 0)
         receive(o);
      wl_data_offer_destroy(o);
   }
}

static const struct wl_data_device_listener dd_l = {
    offer_cb, drag_enter, drag_leave, drag_motion, drop_cb, selection_cb};

int main(void)
{
   if (!getenv("RQR_PRIVATE_WESTON"))
      return 77;
   struct wl_display *d = wl_display_connect(NULL);
   assert(d);
   struct wl_registry *r = wl_display_get_registry(d);
   wl_registry_add_listener(r, &reg_l, NULL);
   wl_display_roundtrip(d);
   assert(wm && seat && comp && sub && shm && ctx.data_device_manager);
   xdg_wm_base_add_listener(wm, &wm_l, NULL);
   ctx.data_device =
       wl_data_device_manager_get_data_device(ctx.data_device_manager, seat);
   wl_data_device_add_listener(ctx.data_device, &dd_l, NULL);
   clipboard_wl = &ctx;
   struct wl_pointer *pointer = wl_seat_get_pointer(seat);
   wl_pointer_add_listener(pointer, &ptr_l, NULL);
   ctx.surface = wl_compositor_create_surface(comp);
   struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, ctx.surface);
   xdg_surface_add_listener(xs, &cfg_l, NULL);
   struct xdg_toplevel *top = xdg_surface_get_toplevel(xs);
   xdg_toplevel_set_fullscreen(top, NULL);
   wl_surface_commit(ctx.surface);
   while (!ready)
      assert(wl_display_dispatch(d) >= 0);
   dest = wl_compositor_create_surface(comp);
   struct wl_subsurface *ss = wl_subcompositor_get_subsurface(sub, dest, ctx.surface);
   wl_subsurface_set_position(ss, 400, 0);
   struct wl_buffer *right = draw(dest, 400, 600, 0x444444);
   struct wl_buffer *left = draw(ctx.surface, 800, 600, 0xeeeeee);
   ctx.buffer_dims = session.dims = VIDEO_SCALE_PACK(800, 600);
   session.side = 580;
   session.ticket = 1;
   session.ready = true;
   retro_atomic_store_release_int(&qr_active, 1);
   retro_atomic_store_release_int(&qr_enabled, 1);
   assert(rqr_encode(&session.grid, &session.work.scratch, (const uint8_t *)message,
                     strlen(message), RQR_LOW));
   fprintf(stderr, "ready\n");
   while (stage < DONE)
   {
      struct pollfd fd = {wl_display_get_fd(d), POLLIN, 0};
      wl_display_flush(d);
      if (poll(&fd, 1, 5) > 0)
         assert(wl_display_dispatch(d) >= 0);
      wl_qr_poll(&ctx.input.qr);
      if (rd >= 0)
      {
         assert(used < sizeof(received));
         ssize_t n = read(rd, received + used, sizeof(received) - used);
         if (n > 0)
            used += n;
         else if (n < 0)
         {
            assert(errno == EAGAIN || errno == EINTR);
         }
         else
         {
            close(rd);
            rd = -1;
            if (stage == DRAG_TEXT || stage == COPY_TEXT)
               assert(used == strlen(message) && !memcmp(message, received, used));
            else
            {
               assert(qr_scan_png(received, used));
               assert(session.result.length == strlen(message) &&
                      !memcmp(session.result.bytes, message, strlen(message)));
            }
            fprintf(stderr, "pass %d: %zu bytes\n", stage++, used);
         }
      }
   }
   assert(!ctx.input.qr.transfer && !ctx.input.qr.source);
   wayland_clipboard_destroy(&ctx);
   menu_qr_enable(false);
   wl_subsurface_destroy(ss);
   wl_surface_destroy(dest);
   xdg_toplevel_destroy(top);
   xdg_surface_destroy(xs);
   wl_surface_destroy(ctx.surface);
   wl_buffer_destroy(left);
   wl_buffer_destroy(right);
   wl_pointer_release(pointer);
   wl_data_device_release(ctx.data_device);
   wl_data_device_manager_destroy(ctx.data_device_manager);
   wl_seat_destroy(seat);
   wl_shm_destroy(shm);
   wl_subcompositor_destroy(sub);
   wl_compositor_destroy(comp);
   xdg_wm_base_destroy(wm);
   wl_registry_destroy(r);
   wl_display_disconnect(d);
   return 0;
}
