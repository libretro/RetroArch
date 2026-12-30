/* Exercise the source callbacks with libwayland proxies on a local socket
 * pair. No desktop session, physical pointer or compositor required. */
#define _GNU_SOURCE
#include <assert.h>
#include <sys/socket.h>
#include "../../../input/common/wayland_common.c"
#include "../../../menu/menu_qr.c"
#include "camera_stub.h"
#include "drag_stub.h"

static retro_time_t now;
static struct wl_data_device_manager *manager;
static struct wl_qr_drag drag;
static const char payload[] = "Wayland QR \xe2\x98\x83";

uint64_t cpu_features_get(void)
{
   return 0;
}

retro_time_t cpu_features_get_time_usec(void)
{
   return now;
}

static void start(bool text)
{
   assert(!drag.transfer && !drag.source && !drag.count);
   drag.transfer = menu_qr_drag_acquire(session.ticket, text);
   assert(drag.transfer);
   assert(!menu_qr_drag_acquire(session.ticket, text));
   drag.text = text;
   drag.source = wl_data_device_manager_create_data_source(manager);
   assert(drag.source);
   drag.deadline = now + 30000000;
}

static int request(const char *mime, bool broken)
{
   int fds[2];
   assert(pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0);
   assert(fcntl(fds[0], F_SETPIPE_SZ, 4096) > 0);
   if (broken)
      close(fds[0]);
   wl_qr_listener.send(&drag, drag.source, mime, fds[1]);
   return broken ? -1 : fds[0];
}

static void modifier_only(struct wl_registry *registry)
{
   static gfx_ctx_wayland_data_t wl;
   struct wl_compositor *compositor = wl_registry_bind(registry, 2,
         &wl_compositor_interface, 1);
   wl.seat = wl_registry_bind(registry, 3, &wl_seat_interface, 1);
   wl.surface = wl_compositor_create_surface(compositor);
   wl.data_device_manager = manager;
   wl.data_device = wl_data_device_manager_get_data_device(manager, wl.seat);
   session.dims = wl.buffer_dims = VIDEO_SCALE_PACK(640, 480);
   session.side = 464;
   wl.input.mouse.surface = wl.surface;
   wl.input.mouse.pos = VIDEO_POS_PACK(320, 240);
   wl_keyboard_handle_modifiers(&wl, NULL, 1, 1, 0, 0, 0);
   assert(wl_qr_press(&wl, 7) && wl.input.qr.text);
   wl_keyboard_handle_modifiers(&wl, NULL, 2, 0, 0, 0, 0);
   assert(wl.input.qr.text && wl.input.qr.serial == 7);
   wl_qr_motion(&wl, VIDEO_POS_PACK(322, 241));
   assert(!wl.input.qr.source && wl.input.qr.ticket);
   wl_qr_motion(&wl, VIDEO_POS_PACK(330, 240));
   assert(wl.input.qr.source && wl.input.qr.transfer);
   assert(wl.input.qr.transfer->length == strlen(payload));
   wl_qr_cancel(&wl.input.qr, wl.input.qr.source);
   assert(wl_qr_press(&wl, 8) && !wl.input.qr.text);
   wl_qr_cancel(&wl.input.qr, NULL);
   wl_data_device_release(wl.data_device);
   wl_surface_destroy(wl.surface);
   wl_seat_destroy(wl.seat);
   wl_compositor_destroy(compositor);
}

static void slow_read(void)
{
   uint8_t bytes[1024];
   const menu_qr_transfer_t *transfer;
   static uint8_t expected[QR_PNG_BYTES];
   unsigned pos = 0, length;
   int fd;
   start(false);
   transfer = drag.transfer;
   length = transfer->length;
   assert(length <= sizeof(expected));
   memcpy(expected, transfer->bytes, length);
   fd = request("image/png", false);
   assert(drag.count == 1 && drag.sends[0].pos < transfer->length);
   wl_qr_poll(&drag);
   assert(drag.count == 1);
   wl_qr_listener.dnd_drop_performed(&drag, drag.source);
   wl_qr_listener.dnd_finished(&drag, drag.source);
   assert(!drag.source && drag.transfer && !menu_qr_drag_acquire(1, true));
   /* Read up to the last pipe refill. After the last write the receiver
    * owns the remaining bytes, and source storage can be reused. */
   while (drag.count)
   {
      ssize_t n = read(fd, bytes, sizeof(bytes));
      assert(n > 0 && !memcmp(transfer->bytes+pos, bytes, n));
      pos += (unsigned)n;
      wl_qr_poll(&drag);
   }
   assert(!drag.transfer);
   while (pos < length)
   {
      ssize_t n = read(fd, bytes, sizeof(bytes));
      assert(n > 0 && !memcmp(expected+pos, bytes, n));
      pos += (unsigned)n;
   }
   assert(read(fd, bytes, sizeof(bytes)) == 0);
   close(fd);
}

#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
static retro_atomic_int_t returned;
static uint8_t sample_png[52000];

static void return_png(void *bytes)
{
   assert(bytes == sample_png);
   retro_atomic_inc_int(&returned);
}

static void check_png_loan(void)
{
   static gfx_ctx_wayland_data_t wl;
   struct clipboard_png *png = clipboard_png_acquire();
   struct clipboard_png *next, *extra;
   int fd[2], second[2], capacity;
   unsigned i;
   size_t pos = 0;
   uint8_t bytes[1024];
   assert(png == &clipboard_png_slots[0]);
   png->release = return_png;
   png->data = sample_png;
   png->size = 8;
   retro_atomic_int_init(&png->refs, 1);
   wl.clipboard_owner = png;
   for (i = 0; i < sizeof(sample_png); i++)
      sample_png[i] = (uint8_t)(i * 13 + i / 251);

   /* Only the advertised MIME can retrieve the exact binary selection. */
   strcpy(png->mime, "application/x-libretro-sample");
   assert(pipe(fd) == 0);
   clipboard_send(&wl, NULL, "image/png", fd[1]);
   assert(read(fd[0], bytes, sizeof(bytes)) == 0);
   close(fd[0]);
   assert(pipe(fd) == 0);
   clipboard_send(&wl, NULL, png->mime, fd[1]);
   assert(read(fd[0], bytes, sizeof(bytes)) == 8);
   assert(!memcmp(bytes, sample_png, 8));
   close(fd[0]);

   strcpy(png->mime, "image/png");
   /* Small and broken pipes finish synchronously. */
   assert(pipe(fd) == 0);
   clipboard_send(&wl, NULL, "image/png", fd[1]);
   assert(retro_atomic_load_acquire_int(&png->refs) == 1);
   assert(read(fd[0], bytes, sizeof(bytes)) == 8);
   assert(!memcmp(bytes, sample_png, 8));
   assert(read(fd[0], bytes, sizeof(bytes)) == 0);
   close(fd[0]);
   assert(pipe(fd) == 0);
   close(fd[0]);
   clipboard_send(&wl, NULL, "image/png", fd[1]);
   assert(retro_atomic_load_acquire_int(&png->refs) == 1);

   /* Force one partial send and one initially full pipe. */
   png->size = sizeof(sample_png);
   assert(pipe(fd) == 0 && pipe(second) == 0);
   capacity = fcntl(fd[1], F_SETPIPE_SZ, 4096);
   assert(capacity > 0 && capacity < (int)png->size);
   assert(fcntl(second[1], F_SETFL, O_NONBLOCK) == 0);
   while (write(second[1], sample_png, sizeof(bytes)) > 0) { }
   assert(errno == EAGAIN);
   clipboard_send(&wl, NULL, "image/png", fd[1]);
   clipboard_send(&wl, NULL, "image/png", second[1]);
   assert(retro_atomic_load_acquire_int(&png->refs) == 3);
   next = clipboard_png_acquire();
   assert(next == &clipboard_png_slots[1]);
   clipboard_png_release(png);
   assert(!retro_atomic_load_acquire_int(&returned));
   extra = clipboard_png_acquire();
   assert(extra && extra != png && extra != next);
   clipboard_png_return(extra);
   close(second[0]);
   while (pos < sizeof(sample_png))
   {
      ssize_t n = read(fd[0], bytes, sizeof(bytes));
      assert(n > 0 && pos + n <= sizeof(sample_png));
      assert(!memcmp(bytes, sample_png + pos, n));
      pos += n;
   }
   assert(read(fd[0], bytes, sizeof(bytes)) == 0);
   close(fd[0]);
   for (i = 0; i < 5000 && retro_atomic_load_acquire_int(&clipboard_png_busy[0]); i++)
      usleep(1000);
   assert(!retro_atomic_load_acquire_int(&clipboard_png_busy[0]));
   assert(retro_atomic_load_acquire_int(&returned) == 1);
   assert(clipboard_png_acquire() == png);
   clipboard_png_return(png);
   clipboard_png_return(next);
}
#endif

int main(void)
{
   int sockets[2], fd, other;
   char bytes[64];
   struct wl_display *display;
   struct wl_registry *registry;
#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
   check_png_loan();
#endif
   assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
   display = wl_display_connect_to_fd(sockets[0]);
   assert(display);
   registry = wl_display_get_registry(display);
   manager = wl_registry_bind(registry, 1, &wl_data_device_manager_interface, 3);
   assert(manager);
   retro_atomic_store_release_int(&qr_active, 1);
   assert(rqr_encode(&session.grid, &session.work.scratch,
            (const uint8_t*)payload, strlen(payload), RQR_LOW));
   session.ticket = 1;
   session.ready = true;
   modifier_only(registry);
   slow_read();

   start(true);
   fd = request(TEXT_MIME, false);
   assert(read(fd, bytes, sizeof(bytes)) == (ssize_t)strlen(payload));
   assert(!memcmp(bytes, payload, strlen(payload)));
   assert(read(fd, bytes, sizeof(bytes)) == 0);
   close(fd);
   fd = request("image/png", false);
   assert(read(fd, bytes, sizeof(bytes)) == 0);
   close(fd);
   request("text/plain", true);
   assert(!drag.count);
   wl_qr_listener.cancelled(&drag, drag.source);
   assert(!drag.transfer);

   start(false);
   fd = request("image/png", false);
   other = request("image/png", false);
   assert(drag.count == 2);
   close(other);
   wl_qr_poll(&drag);
   assert(drag.count == 1);
   now += 6000000;
   wl_qr_poll(&drag);
   assert(!drag.count && drag.source);
   close(fd);
   now += 30000000;
   wl_qr_poll(&drag);
   assert(!drag.transfer && !drag.source);

   wl_data_device_manager_destroy(manager);
   wl_registry_destroy(registry);
   wl_display_disconnect(display);
   close(sockets[1]);
   return 0;
}
