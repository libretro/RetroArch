/* Pointer and data source callbacks share the Wayland seat queue. */
#ifndef WAYLAND_QR_DRAG_H
#define WAYLAND_QR_DRAG_H

#include <features/features_cpu.h>
#include "../../menu/menu_qr.h"

static void wl_qr_release(struct wl_qr_drag *drag)
{
   if (!drag->source && !drag->count && drag->transfer)
   {
      if (drag->core)
         menu_core_drag_release(drag->transfer);
      else
         menu_qr_drag_release(drag->transfer);
      drag->transfer = NULL;
   }
}

static void wl_qr_finish(void *data, struct wl_data_source *source)
{
   struct wl_qr_drag *drag = (struct wl_qr_drag*)data;
   retro_atomic_store_release_int(&drag->outgoing, 0);
   wl_data_source_destroy(source);
   drag->source = NULL;
   /* A receiver may call finish before it drains its pipe. */
   wl_qr_release(drag);
}

static void wl_qr_cancel(void *data, struct wl_data_source *source)
{
   struct wl_qr_drag *drag = (struct wl_qr_drag*)data;
   while (drag->count)
      close(drag->sends[--drag->count].fd);
   if (source)
      wl_qr_finish(drag, source);
   else
      wl_qr_release(drag);
   drag->ticket = 0;
}

/* Resume partial writes from input polling. Never wait for a recipient
 * or start a thread per send. Keep SIGPIPE local to the writing thread. */
static void wl_qr_poll(struct wl_qr_drag *drag)
{
   int64_t now;
   unsigned i = 0;
   if (!drag->transfer)
      return;
   now = cpu_features_get_time_usec();
   if (drag->source && now >= drag->deadline)
   {
      wl_qr_cancel(drag, drag->source);
      return;
   }
   while (i < drag->count)
   {
      struct wl_qr_send *out = drag->sends+i;
      if (now < out->deadline)
      {
         ssize_t n = wl_write_pipe(out->fd, drag->transfer->bytes + out->pos,
               drag->transfer->length - out->pos);
         if (n > 0)
         {
            out->pos += (unsigned)n;
            out->deadline = now+5000000;
         }
         if ((n > 0 && out->pos < drag->transfer->length) ||
               (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
         {
            i++;
            continue;
         }
      }
      close(out->fd);
      *out = drag->sends[--drag->count];
   }
   wl_qr_release(drag);
}

static void wl_qr_send(void *data, struct wl_data_source *source,
      const char *mime, int32_t fd)
{
   struct wl_qr_drag *drag = (struct wl_qr_drag*)data;
   int flags = fcntl(fd, F_GETFL);
   if (source != drag->source || !mime ||
         (drag->text ? (strcmp(mime, TEXT_MIME) && strcmp(mime, "text/plain"))
                     : strcmp(mime, "image/png")) ||
         drag->count >= sizeof(drag->sends)/sizeof(drag->sends[0]) ||
         flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
   {
      close(fd);
      return;
   }
   /* Older seats never send dnd_finished. Once data is requested,
    * bound the remaining loan even if no cancellation follows. */
   if (wl_data_source_get_version(source) < WL_DATA_SOURCE_DND_FINISHED_SINCE_VERSION)
      drag->deadline = cpu_features_get_time_usec()+5000000;
   drag->sends[drag->count].fd = fd;
   drag->sends[drag->count].pos = 0;
   drag->sends[drag->count].deadline = cpu_features_get_time_usec()+5000000;
   drag->count++;
   wl_qr_poll(drag);
}

static void wl_qr_target(void *data, struct wl_data_source *source,
      const char *mime)
{
   (void)data;
   (void)source;
   (void)mime;
}

static void wl_qr_performed(void *data, struct wl_data_source *source)
{
   struct wl_qr_drag *drag = (struct wl_qr_drag*)data;
   (void)source;
   retro_atomic_store_release_int(&drag->outgoing, 0);
   drag->deadline = cpu_features_get_time_usec()+10000000;
}

static void wl_qr_action(void *data, struct wl_data_source *source,
      uint32_t action)
{
   (void)data;
   (void)source;
   (void)action;
}

static const struct wl_data_source_listener wl_qr_listener = {
   wl_qr_target, wl_qr_send, wl_qr_cancel,
   wl_qr_performed, wl_qr_finish, wl_qr_action
};

static bool wl_qr_press(gfx_ctx_wayland_data_t *wl, uint32_t serial)
{
   struct wl_qr_drag *drag = &wl->input.qr;
   unsigned pos = wl->input.mouse.pos;
   bool core = !menu_qr_active();
   if ((core && !BIT_GET(wl->input.key_state, KEY_LEFTCTRL) &&
            !BIT_GET(wl->input.key_state, KEY_RIGHTCTRL)) || !wl->data_device || !wl->data_device_manager ||
         !wl->surface || wl->input.mouse.surface != wl->surface ||
         wl->locked_pointer || drag->transfer ||
         BIT_GET(wl->input.key_state, KEY_LEFTALT))
      return false;
   drag->core = core;
   drag->ticket = core ? menu_core_drag_ticket() :
         menu_qr_drag_hit(VIDEO_POS_X(pos), VIDEO_POS_Y(pos),
         VIDEO_SCALE_W(wl->buffer_dims), VIDEO_SCALE_H(wl->buffer_dims));
   if (!drag->ticket)
      return false;
   drag->press = pos;
   drag->serial = serial;
   drag->text = drag->shift || BIT_GET(wl->input.key_state, KEY_LEFTSHIFT) ||
         BIT_GET(wl->input.key_state, KEY_RIGHTSHIFT);
   return true;
}

static void wl_qr_motion(gfx_ctx_wayland_data_t *wl, unsigned pos)
{
   struct wl_qr_drag *drag = &wl->input.qr;
   struct wl_data_source *source;
   if (!drag->ticket ||
         (abs(VIDEO_POS_X(pos)-VIDEO_POS_X(drag->press)) < 5 &&
          abs(VIDEO_POS_Y(pos)-VIDEO_POS_Y(drag->press)) < 5))
      return;
   drag->transfer = drag->core
         ? menu_core_drag_acquire(drag->ticket, &drag->text)
         : menu_qr_drag_acquire(drag->ticket, drag->text);
   drag->ticket = 0;
   if (!drag->transfer)
      return;

   source = wl_data_device_manager_create_data_source(wl->data_device_manager);
   if (!source || wl_data_source_add_listener(source, &wl_qr_listener, drag) < 0)
   {
      if (source)
         wl_data_source_destroy(source);
      wl_qr_release(drag);
      return;
   }
   if (wl->input.queue)
      wl_proxy_set_queue((struct wl_proxy*)source, wl->input.queue);
   drag->source = source;
   drag->deadline = cpu_features_get_time_usec()+30000000;
   if (drag->text)
   {
      wl_data_source_offer(source, TEXT_MIME);
      wl_data_source_offer(source, "text/plain");
   }
   else
      wl_data_source_offer(source, "image/png");
   if (wl_data_source_get_version(source) >= WL_DATA_SOURCE_SET_ACTIONS_SINCE_VERSION)
      wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
   retro_atomic_store_release_int(&drag->outgoing, 1);
   wl_data_device_start_drag(wl->data_device, source, wl->surface, NULL,
         drag->serial);
}
#endif
