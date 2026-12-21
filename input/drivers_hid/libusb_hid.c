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

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __FreeBSD__
#include <libusb.h>
#else
#include <libusb-1.0/libusb.h>
#endif

#include <rthreads/rthreads.h>
#include <features/features_cpu.h>
#include <compat/strl.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>

#include "../connect/joypad_connection.h"
#include "usb_hid_state.h"
#include "../input_defines.h"
#include "../../tasks/tasks_internal.h"
#include "../input_driver.h"
#include "../../verbosity.h"

/* Transfer callbacks are declared LIBUSB_CALL (WINAPI on Windows);
 * older and non-upstream headers may not define it. */
#ifndef LIBUSB_CALL
#define LIBUSB_CALL
#endif

#ifndef LIBUSB_CAP_HAS_HOTPLUG
#define LIBUSB_CAP_HAS_HOTPLUG 0x0001
#endif

/* libusb 1.0.21 added libusb_interrupt_event_handler(), which wakes a
 * thread blocked handling events. With it the poll thread can block
 * until there is work and still be stopped at once; without it, it has
 * to come up every 100 ms to look at its quit flag. FreeBSD's own
 * libusb is kept on the old path: its API version does not track
 * upstream's feature set. */
#if defined(LIBUSB_API_VERSION) && LIBUSB_API_VERSION >= 0x01000105 \
      && !defined(__FreeBSD__)
#define LIBUSB_HID_CAN_INTERRUPT 1
#endif

typedef struct libusb_hid
{
   libusb_context *ctx;
   struct libusb_adapter *active;
   joypad_connection_t *slots;
   sthread_t *poll_thread;
   int can_hotplug;
#if defined(__FreeBSD__) && LIBUSB_API_VERSION <= 0x01000102
   libusb_hotplug_callback_handle hp;
#else
   int hp; /* libusb_hotplug_callback_handle is just int */
#endif
   retro_atomic_int_t quit;
} libusb_hid_t;

/* Each pad is driven by libusb's asynchronous transfers, completed on
 * the poll thread; there is no thread per pad. One IN transfer is kept
 * submitted for as long as the pad is attached, with no timeout: it
 * completes when the pad sends a report, and is resubmitted from its
 * callback. Commands (rumble, LEDs) are queued and sent one at a time
 * on a single OUT transfer, so they go out in order and as soon as the
 * endpoint takes them, never behind a read.
 *
 * Removal cancels whatever is in flight and parks the adapter on a
 * retire list. Cancellation, like every completion, is delivered by
 * event handling, and the adapter is freed once both transfers have
 * come back - by the poll thread between event batches, never from a
 * callback. Nothing waits on a transfer, and nothing takes a lock. */

/* Both pooled and heap commands carry their payload after the header. */
typedef struct libusb_command
{
   mpsc_stack_node_t link;   /* first: a node is its command */
   uint16_t len;             /* bounded by LIBUSB_SEND_QUEUE_MAX */
   uint16_t capacity;        /* heap payload space across reuses */
} libusb_command_t;

/* Bytes of commands an adapter holds before it drops new ones. */
#define LIBUSB_SEND_QUEUE_MAX 4096
#define LIBUSB_HID_SHORT_BYTES 64
#define LIBUSB_REMOVING 1
#define LIBUSB_SENDER   2

struct libusb_adapter
{
   libusb_hid_t *hid;
   struct libusb_device *device;
   libusb_device_handle *handle;
   int interface_number;
   int endpoint_out;

   uint8_t name[NAME_MAX_LENGTH];

   int32_t slot;

   struct libusb_transfer *in_transfer;
   struct libusb_transfer *out_transfer;

   /* Commands come from any thread - the frontend's rumble, a pad
    * handler on the event-handling thread - and are pushed on
    * 'pending'. Whichever thread holds 'out_busy' sends them, one at a
    * time and in order: it alone touches 'queue' (those taken off
    * 'pending', in send order) and 'in_flight'. */
   mpsc_stack_t pending;
   libusb_command_t *queue;
   libusb_command_t *in_flight;
   /* One short command in flight and another waiting. Each slot stays
    * claimed through the transfer callback, including cancellation. */
   retro_atomic_int_t short_busy[2];
   /* One completed short overflow command, claimed by exchange. */
   retro_atomic_ptr_t short_spare;
   retro_atomic_int_t out_busy;
   retro_atomic_int_t queued_bytes;
   /* Removal (bit 0) and send_control() calls (increments of 2). */
   retro_atomic_int_t sender_gate;
   /* The event-handling thread's alone. */
   bool in_busy;

   struct libusb_adapter *next;
};

/* Removed adapters whose transfers have not all come back yet. Only
 * the event-handling thread touches it. */
static struct libusb_adapter *retiring = NULL;

static void LIBUSB_CALL libusb_adapter_out_cb(struct libusb_transfer *transfer);

/* Has the poll thread come round between event batches, where it frees
 * removed adapters. Without an interrupt it comes round every 100 ms
 * anyway. */
static void libusb_hid_wake(libusb_hid_t *hid)
{
#ifdef LIBUSB_HID_CAN_INTERRUPT
   libusb_interrupt_event_handler(hid->ctx);
#else
   (void)hid;
#endif
}

/* Place command headers before the variable-length IN buffer so an
 * odd endpoint size cannot misalign them. The 64-byte payload keeps
 * the next header aligned as well. */
#define LIBUSB_HID_SHORT_STRIDE (sizeof(libusb_command_t) + LIBUSB_HID_SHORT_BYTES)

static libusb_command_t *libusb_hid_short_command(
      struct libusb_adapter *adapter, unsigned index)
{
   return (libusb_command_t*)((uint8_t*)(adapter + 1)
         + index * LIBUSB_HID_SHORT_STRIDE);
}

static void libusb_command_release(struct libusb_adapter *adapter,
      libusb_command_t *cmd)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(adapter->short_busy); i++)
      if (cmd == libusb_hid_short_command(adapter, i))
      {
         retro_atomic_store_release_int(&adapter->short_busy[i], 0);
         return;
      }
   if (     cmd->capacity <= LIBUSB_HID_SHORT_BYTES
         && !retro_atomic_load_relaxed_ptr(&adapter->short_spare)
         && retro_atomic_cas_ptr(&adapter->short_spare, NULL, cmd))
      return;
   free(cmd);
}

/* The holder of out_busy: the next command in send order, or NULL. */
static libusb_command_t *libusb_adapter_next_command(
      struct libusb_adapter *adapter)
{
   libusb_command_t *cmd;
   mpsc_stack_node_t *node, *order = NULL;

   if ((cmd = adapter->queue))
   {
      adapter->queue = (libusb_command_t*)cmd->link.next;
      return cmd;
   }
   if (mpsc_stack_empty(&adapter->pending))
      return NULL;

   /* Pushed newest first. Return the oldest directly and reverse
    * only the commands that will wait behind it. */
   node = mpsc_stack_drain(&adapter->pending);
   while (node && node->next)
   {
      mpsc_stack_node_t *next = node->next;
      node->next = order;
      order      = node;
      node       = next;
   }
   adapter->queue = (libusb_command_t*)order;
   return (libusb_command_t*)node;
}

/* The holder of out_busy: sends the next command, or lets go of the
 * claim when none is left. A command pushed while it lets go was left
 * to it by a sender that found the claim held, so it looks again once
 * it has let go, and takes the claim back for one. Submitting takes
 * libusb's own locks; nothing of ours is held. */
static void libusb_adapter_send_next(struct libusb_adapter *adapter)
{
   for (;;)
   {
      libusb_command_t *cmd;

      while ((cmd = libusb_adapter_next_command(adapter)))
      {
         size_t _len = cmd->len;
         retro_atomic_fetch_sub_int(&adapter->queued_bytes, (int)_len);
         if (retro_atomic_load_seq_cst_int(&adapter->sender_gate) & LIBUSB_REMOVING)
         {
            libusb_command_release(adapter, cmd);
            continue;
         }
         /* The transfer borrows the payload until its callback, even
          * on cancellation. Publish ownership before submission. */
         adapter->in_flight = cmd;
         libusb_fill_interrupt_transfer(adapter->out_transfer,
               adapter->handle, (unsigned char)adapter->endpoint_out,
               (unsigned char*)(cmd + 1), (int)_len,
               libusb_adapter_out_cb, adapter, 1000);
         /* The callback sends the next one. A command that fails to
          * go is dropped, as one that fails on the wire is. */
         if (libusb_submit_transfer(adapter->out_transfer) == LIBUSB_SUCCESS)
            return;
         adapter->in_flight = NULL;
         libusb_command_release(adapter, cmd);
      }

      retro_atomic_store_release_int(&adapter->out_busy, 0);
      retro_atomic_thread_fence_seq_cst();
      if (     mpsc_stack_empty(&adapter->pending)
            || retro_atomic_exchange_int(&adapter->out_busy, 1))
         return;
   }
}

static void LIBUSB_CALL libusb_adapter_out_cb(struct libusb_transfer *transfer)
{
   struct libusb_adapter *adapter = (struct libusb_adapter*)transfer->user_data;
   libusb_command_release(adapter, adapter->in_flight);
   adapter->in_flight = NULL;

   /* Whatever happened to this one, send the next. A command that
    * failed or timed out is dropped, as it was when sent inline. */
   libusb_adapter_send_next(adapter);
}

static void LIBUSB_CALL libusb_adapter_in_cb(struct libusb_transfer *transfer)
{
   struct libusb_adapter *adapter = (struct libusb_adapter*)transfer->user_data;
   libusb_hid_t *hid              = adapter->hid;
   bool resubmit                  = false;

   /* in_busy and removal are the event-handling thread's, as this
    * callback is. */
   adapter->in_busy = false;
   if (!(retro_atomic_load_acquire_int(&adapter->sender_gate) & LIBUSB_REMOVING))
      resubmit = (   transfer->status == LIBUSB_TRANSFER_COMPLETED
                  || transfer->status == LIBUSB_TRANSFER_TIMED_OUT);

   /* Removal and this callback both run on the event-handling thread,
    * so a slot that is not being removed is not deinitialised under
    * this call. */
   if (     resubmit
         && transfer->status == LIBUSB_TRANSFER_COMPLETED
         && transfer->actual_length > 0
         && hid && hid->slots)
      pad_connection_packet(&hid->slots[adapter->slot], adapter->slot,
            transfer->buffer, transfer->actual_length);

   /* Anything else - the device went away, an error, a cancel - ends
    * the reads. */
   if (!resubmit)
   {
      if (     transfer->status != LIBUSB_TRANSFER_CANCELLED
            && transfer->status != LIBUSB_TRANSFER_NO_DEVICE)
         RARCH_WARN("[libusb] Reads from \"%s\" stopped (transfer status %d).\n",
               (const char*)adapter->name, (int)transfer->status);
      return;
   }

   adapter->in_busy = (libusb_submit_transfer(transfer) == LIBUSB_SUCCESS);
}

static void libusb_hid_device_send_control(void *data,
      uint8_t *s, size_t len)
{
   struct libusb_adapter *adapter = (struct libusb_adapter*)data;
   libusb_command_t *cmd = NULL;

   if (!adapter || !adapter->endpoint_out)
      return;

   if (retro_atomic_fetch_add_int(&adapter->sender_gate, LIBUSB_SENDER)
         & LIBUSB_REMOVING)
      goto done;

   if (     len > LIBUSB_SEND_QUEUE_MAX
         || retro_atomic_fetch_add_int(&adapter->queued_bytes, (int)len)
            + len > LIBUSB_SEND_QUEUE_MAX)
   {
      if (len <= LIBUSB_SEND_QUEUE_MAX)
         retro_atomic_fetch_sub_int(&adapter->queued_bytes, (int)len);
      RARCH_WARN("[libusb] Adapter write buffer is full, cannot write send control.\n");
      goto done;
   }
   if (len <= LIBUSB_HID_SHORT_BYTES)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(adapter->short_busy); i++)
         if (     !retro_atomic_load_relaxed_int(&adapter->short_busy[i])
               && !retro_atomic_exchange_int(&adapter->short_busy[i], 1))
         {
            cmd = libusb_hid_short_command(adapter, i);
            break;
         }
      if (!cmd && retro_atomic_load_relaxed_ptr(&adapter->short_spare))
      {
         cmd = (libusb_command_t*)retro_atomic_exchange_ptr(
               &adapter->short_spare, NULL);
         if (cmd && cmd->capacity < len)
         {
            free(cmd);
            cmd = NULL;
         }
      }
   }
   if (!cmd)
   {
      if (!(cmd = (libusb_command_t*)malloc(sizeof(*cmd) + len)))
      {
         retro_atomic_fetch_sub_int(&adapter->queued_bytes, (int)len);
         goto done;
      }
      cmd->capacity = (uint16_t)len;
   }
   cmd->len = (uint16_t)len;
   memcpy(cmd + 1, s, len);
   mpsc_stack_push(&adapter->pending, &cmd->link);

   /* Sends it now if no send is in flight; else the holder will. */
   retro_atomic_thread_fence_seq_cst();
   if (!retro_atomic_exchange_int(&adapter->out_busy, 1))
      libusb_adapter_send_next(adapter);

done:
   {
      /* The last sender out of a removed adapter has the poll thread
       * free it: no transfer of its own is left to wake that. Taken
       * before letting go, after which the adapter may be gone. */
      libusb_hid_t *hid = adapter->hid;
      int state = retro_atomic_fetch_sub_int(
            &adapter->sender_gate, LIBUSB_SENDER);
      if (state == (LIBUSB_REMOVING | LIBUSB_SENDER) && hid)
         libusb_hid_wake(hid);
   }
}

/* Releases everything an adapter owns. Only for an adapter with no
 * transfer in flight. */
static void libusb_adapter_destroy(struct libusb_adapter *adapter)
{
   if (adapter->in_transfer)
      libusb_free_transfer(adapter->in_transfer);
   if (adapter->out_transfer)
      libusb_free_transfer(adapter->out_transfer);
   if (adapter->handle)
   {
      /* Releasing an unclaimed interface is a harmless error return. */
      libusb_release_interface(adapter->handle, adapter->interface_number);
      libusb_close(adapter->handle);
   }
   /* Commands nobody sent. */
   {
      libusb_command_t *cmd;
      while ((cmd = libusb_adapter_next_command(adapter)))
         libusb_command_release(adapter, cmd);
   }
   free(retro_atomic_load_relaxed_ptr(&adapter->short_spare));
   free(adapter);
}

/* Frees the removed adapters whose transfers have all come back. On
 * the event-handling thread, outside any callback. Returns true when
 * none are left. */
static bool libusb_hid_reap(void)
{
   struct libusb_adapter **link = &retiring;

   while (*link)
   {
      struct libusb_adapter *adapter = *link;
      bool idle;

      idle =   !adapter->in_busy
            && !retro_atomic_load_seq_cst_int(&adapter->out_busy)
            && !(retro_atomic_load_seq_cst_int(&adapter->sender_gate)
                  & ~LIBUSB_REMOVING);

      if (!idle)
      {
         link = &adapter->next;
         continue;
      }
      *link = adapter->next;
      libusb_adapter_destroy(adapter);
   }
   return retiring == NULL;
}

static void libusb_hid_device_add_autodetect(unsigned idx,
      const char *device_name, const char *driver_name,
      uint16_t dev_vid, uint16_t dev_pid)
{
   input_autoconfigure_connect(
         device_name,
         NULL, NULL,
         "hid",
         idx,
         dev_vid,
         dev_pid
         );
}

#define LIBUSB_HID_INPUT_MAX 2048

struct libusb_hid_endpoints
{
   int interface_number;
   int endpoint_in;
   int endpoint_out;
   int endpoint_in_max_size;
};

static void libusb_get_description(struct libusb_device *device,
      struct libusb_hid_endpoints *ep)
{
   int j;
   unsigned i, k;
   struct libusb_config_descriptor *config;

   int desc_ret = libusb_get_config_descriptor(device, 0, &config);

   if (desc_ret != 0)
   {
      RARCH_ERR("[libusb] Error %d getting libusb config descriptor.\n", desc_ret);
      return;
   }

   for (i = 0; i < (int)config->bNumInterfaces; i++)
   {
      const struct libusb_interface *inter = &config->interface[i];

      for (j = 0; j < inter->num_altsetting; j++)
      {
         const struct libusb_interface_descriptor *interdesc =
            &inter->altsetting[j];

#if 0
         if (interdesc->bInterfaceClass == LIBUSB_CLASS_HID)
#endif
         {
            ep->interface_number = (int)interdesc->bInterfaceNumber;

            for (k = 0; k < (int)interdesc->bNumEndpoints; k++)
            {
               const struct libusb_endpoint_descriptor *epdesc =
                  &interdesc->endpoint[k];
               bool is_int = (epdesc->bmAttributes & LIBUSB_TRANSFER_TYPE_MASK)
                  == LIBUSB_TRANSFER_TYPE_INTERRUPT;
               bool is_out = (epdesc->bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK)
                  == LIBUSB_ENDPOINT_OUT;
               bool is_in = (epdesc->bEndpointAddress & LIBUSB_ENDPOINT_DIR_MASK)
                  == LIBUSB_ENDPOINT_IN;

               if (is_int)
               {
                  if (is_in)
                  {
                     ep->endpoint_in = epdesc->bEndpointAddress;
                     ep->endpoint_in_max_size = epdesc->wMaxPacketSize;
                  }
                  if (is_out)
                     ep->endpoint_out = epdesc->bEndpointAddress;
               }
            }
         }

         goto ret;
      }
   }

ret:
   libusb_free_config_descriptor(config);
}

static int add_adapter(void *data, struct libusb_device *dev)
{
   int rc;
   libusb_device_handle *device_handle = NULL;
   struct libusb_device_descriptor desc;
   const char *device_name         = NULL;
   struct libusb_hid          *hid = (struct libusb_hid*)data;
   struct libusb_adapter *adapter;
   struct libusb_hid_endpoints ep = {0};
   size_t command_bytes;

   if (!hid)
      return -1;

   /* Enumeration and the hotplug queue can announce the same device.
    * Only an active handle owns its slot. A later replug is valid. */
   for (adapter = hid->active; adapter; adapter = adapter->next)
      if (adapter->device == dev)
         return 0;

   if (libusb_get_device_descriptor(dev, &desc) != LIBUSB_SUCCESS)
   {
      RARCH_ERR("[libusb] Error getting device descriptor.\n");
      return -1;
   }

   /* Preserve the startup scan's ID filter without fetching the
    * descriptor a second time. Hotplug accepts devices with zero IDs. */
   if (!hid->can_hotplug && (!desc.idVendor || !desc.idProduct))
      return -1;

   /* Pad matching requires a nonempty product name. */
   if (!desc.iProduct)
      return -1;

   libusb_get_description(dev, &ep);
   if (!ep.endpoint_in || !ep.endpoint_in_max_size)
   {
      RARCH_ERR("[libusb] Could not find HID config for device.\n");
      return -1;
   }

   if (libusb_open(dev, &device_handle) != LIBUSB_SUCCESS)
   {
      RARCH_ERR("[libusb] Error opening device 0x%p (VID/PID: %04x:%04x).\n",
            (void*)dev, desc.idVendor, desc.idProduct);
      return -1;
   }

   /* The optional OUT slots and the IN buffer remain owned by the
    * adapter through transfer completion or cancellation. */
   if (ep.endpoint_in_max_size > LIBUSB_HID_INPUT_MAX)
      ep.endpoint_in_max_size = LIBUSB_HID_INPUT_MAX;
   command_bytes = ep.endpoint_out
      ? ARRAY_SIZE(adapter->short_busy) * LIBUSB_HID_SHORT_STRIDE : 0;
   adapter = (struct libusb_adapter*)calloc(1, sizeof(*adapter)
         + command_bytes + ep.endpoint_in_max_size);
   if (!adapter)
   {
      libusb_close(device_handle);
      return -1;
   }
   adapter->handle           = device_handle;
   adapter->device           = dev;
   adapter->interface_number = ep.interface_number;
   adapter->endpoint_out     = ep.endpoint_out;
   adapter->slot             = -1;

   mpsc_stack_init(&adapter->pending);
   retro_atomic_ptr_init(&adapter->short_spare, NULL);
   if (ep.endpoint_out)
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(adapter->short_busy); i++)
         retro_atomic_int_init(&adapter->short_busy[i], 0);
   }
   /* A handler may queue commands during init. Hold the sender
    * until the interface is claimed and the first read is live. */
   adapter->hid = hid;
   retro_atomic_int_init(&adapter->out_busy, 1);
   retro_atomic_int_init(&adapter->queued_bytes, 0);
   retro_atomic_int_init(&adapter->sender_gate, 0);

   if (libusb_get_string_descriptor_ascii(adapter->handle,
            desc.iProduct, adapter->name, sizeof(adapter->name)) <= 0
         || !adapter->name[0])
      goto error;
   device_name = (const char*)adapter->name;

   adapter->slot = pad_connection_pad_init(hid->slots,
         device_name, desc.idVendor, desc.idProduct,
         adapter, &libusb_hid);

   if (adapter->slot == -1)
      goto error;

   if (!pad_connection_has_interface(hid->slots, adapter->slot))
   {
      RARCH_ERR("[libusb] Interface not found (%s) (VID/PID: %04x:%04x).\n",
         adapter->name, desc.idVendor, desc.idProduct);
      goto error;
   }

   RARCH_LOG("[libusb] Interface found: \"%s\".\n", adapter->name);

   adapter->in_transfer = libusb_alloc_transfer(0);
   if (ep.endpoint_out)
      adapter->out_transfer = libusb_alloc_transfer(0);

   if (!adapter->in_transfer || (ep.endpoint_out && !adapter->out_transfer))
   {
      RARCH_ERR("[libusb] Error allocating transfers.\n");
      goto error;
   }

   if (libusb_kernel_driver_active(adapter->handle, 0) == 1
         && libusb_detach_kernel_driver(adapter->handle, 0))
   {
      RARCH_ERR("[libusb] Error detaching handle 0x%p from kernel.\n", adapter->handle);
      goto error;
   }

   rc = libusb_claim_interface(adapter->handle, adapter->interface_number);

   if (rc != LIBUSB_SUCCESS)
   {
      RARCH_ERR("[libusb] Error claiming interface %d.\n", adapter->interface_number);
      goto error;
   }

   RARCH_LOG("[libusb] Device 0x%p attached (VID/PID: %04x:%04x).\n",
         adapter->device, desc.idVendor, desc.idProduct);

   libusb_fill_interrupt_transfer(adapter->in_transfer, adapter->handle,
         (unsigned char)ep.endpoint_in, (unsigned char*)(adapter + 1) + command_bytes,
         ep.endpoint_in_max_size, libusb_adapter_in_cb, adapter, 0);
   if (libusb_submit_transfer(adapter->in_transfer) != LIBUSB_SUCCESS)
   {
      RARCH_ERR("[libusb] Error starting reads from the adapter.\n");
      goto error;
   }
   adapter->in_busy = true;

   adapter->next = hid->active;
   hid->active   = adapter;
   libusb_adapter_send_next(adapter);

   libusb_hid_device_add_autodetect(adapter->slot,
         device_name, libusb_hid.ident, desc.idVendor, desc.idProduct);

   return 0;

error:
   /* Startup commands are still queued, with no transfer in flight. */
   if (adapter->slot >= 0 && hid->slots)
      pad_connection_pad_deinit(&hid->slots[adapter->slot], adapter->slot);
   libusb_adapter_destroy(adapter);
   return -1;
}

/* @gone: the pad left, and is said to have; not when the driver is
 * only stopping, as every joypad driver does at a restart. */
static int remove_adapter(void *data, struct libusb_device *dev, bool gone)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;
   struct libusb_adapter **link;

   if (!hid)
      return -1;

   for (link = &hid->active; *link; link = &(*link)->next)
   {
      struct libusb_adapter *adapter = *link;

      if (adapter->device != dev)
         continue;

      if (gone)
         input_autoconfigure_disconnect(adapter->slot,
               (const char*)adapter->name);

      /* No new reads or sends from here on; cancel what is in
       * flight. The cancellations come back through event handling,
       * and the adapter is freed by libusb_hid_reap() once both have.
       * Nothing here waits for them - this can be running inside the
       * hotplug callback, on the very thread that delivers them. */
      retro_atomic_fetch_or_int(&adapter->sender_gate, LIBUSB_REMOVING);
      /* A sender that claims the OUT transfer after this sees the
       * flag and sends nothing; one that claimed it before may still
       * submit after the cancel, and is reaped when that completes,
       * within its one-second timeout. */
      if (adapter->in_busy)
         libusb_cancel_transfer(adapter->in_transfer);
      if (retro_atomic_load_seq_cst_int(&adapter->out_busy))
         libusb_cancel_transfer(adapter->out_transfer);

      if (hid->slots && adapter->slot >= 0)
         pad_connection_pad_deinit(&hid->slots[adapter->slot], adapter->slot);

      *link         = adapter->next;
      adapter->next = retiring;
      retiring      = adapter;
      return 0;
   }

   return -1;
}

static int libusb_hid_hotplug_callback(struct libusb_context *ctx,
      struct libusb_device *dev, libusb_hotplug_event event, void *user_data)
{
   libusb_hid_t *hid = (libusb_hid_t*)user_data;

   switch (event)
   {
      case LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED:
         add_adapter(hid, dev);
         break;
      case LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT:
         remove_adapter(hid, dev, true);
         break;
      default:
         RARCH_WARN("[libusb] Unhandled event: %d\n", event);
         break;
   }

   return 0;
}

static bool libusb_hid_joypad_query(void *data, unsigned pad)
{
   return pad < MAX_USERS;
}

static const char *libusb_hid_joypad_name(void *data, unsigned pad)
{
   /* TODO/FIXME - implement properly */
   if (pad >= MAX_USERS)
      return NULL;

   return NULL;
}

static void libusb_hid_joypad_get_buttons(void *data, unsigned port,
      input_bits_t *state)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;
   if (hid && port < MAX_USERS)
      pad_connection_get_buttons(&hid->slots[port], port, state);
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t libusb_hid_joypad_button(void *data,
      unsigned port, uint16_t joykey)
{
   input_bits_t buttons;
   /* every one get_buttons() says: a home button's menu toggle is past
    * the first 32; no hat, the handlers give theirs as the D-pad */
   if (port >= MAX_USERS || GET_HAT_DIR(joykey) || joykey >= 256)
      return 0;
   libusb_hid_joypad_get_buttons(data, port, &buttons);
   return BIT256_GET(buttons, joykey) != 0;
}

static bool libusb_hid_joypad_rumble(void *data, unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   libusb_hid_t        *hid   = (libusb_hid_t*)data;
   if (!hid)
      return false;
   return pad_connection_rumble(&hid->slots[pad], pad, effect, strength);
}

static void libusb_hid_set_player(void *data, unsigned pad, unsigned player)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;
   if (!hid || pad >= MAX_USERS)
      return;
   pad_connection_set_player(&hid->slots[pad], player);
}

static int16_t libusb_hid_joypad_axis(void *data,
      unsigned port, uint32_t joyaxis)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;
   if (!hid || port >= MAX_USERS)
      return 0;
   return usb_hid_bound_axis(&hid->slots[port], port, joyaxis);
}

static int16_t libusb_hid_joypad_state(
      void *data,
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;
   unsigned idx = joypad_info->joy_idx;
   if (!hid || idx >= MAX_USERS)
      return 0;
   return usb_hid_bound_state(&hid->slots[idx], joypad_info, joykeys, joyaxes);
}

static void libusb_hid_free(const void *data)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;

   /* The poll thread runs the hotplug callbacks, which add to and
    * remove from the adapter list; stop it first so the list is this
    * thread's alone while it is torn down.  (It used to be joined
    * after, with the callbacks racing the loop below.) */
   if (hid->poll_thread)
   {
      retro_atomic_store_release_int(&hid->quit, 1);
#ifdef LIBUSB_HID_CAN_INTERRUPT
      /* Wakes the poll thread out of its wait for events, so the join
       * below returns as soon as it has seen the flag. If it is not in
       * the wait yet, its next call returns at once instead. */
      libusb_interrupt_event_handler(hid->ctx);
#endif
      sthread_join(hid->poll_thread);
   }

   /* No more arrivals while the adapters are torn down: the events
    * pumped below would otherwise deliver them. */
   if (hid->can_hotplug)
   {
      libusb_hotplug_deregister_callback(hid->ctx, hid->hp);
      hid->can_hotplug = 0;
   }

   while (hid->active)
   {
      if (remove_adapter(hid, hid->active->device, false) == -1)
      {
         /* Cannot happen - the head is on the list - but the old
          * loop would have spun here forever if it did. */
         RARCH_ERR("[libusb] Could not remove device %p.\n",
               hid->active->device);
         break;
      }
   }

   /* The poll thread is gone, so the cancellations are delivered here.
    * Each call returns as soon as libusb has events to hand over, and
    * cancelled transfers come back promptly; the deadline only bounds
    * a device stack that never answers, whose adapters are then left
    * allocated rather than freed under a transfer still in flight. */
   if (hid->ctx)
   {
      retro_time_t deadline = cpu_features_get_time_usec() + 2000000;

      while (!libusb_hid_reap())
      {
         struct timeval timeout;
         retro_time_t left = deadline - cpu_features_get_time_usec();

         if (left <= 0)
         {
            RARCH_ERR("[libusb] Transfers still in flight at shutdown; "
                  "leaving their adapters allocated.\n");
            break;
         }
         timeout.tv_sec  = (long)(left / 1000000);
         timeout.tv_usec = (long)(left % 1000000);
         libusb_handle_events_timeout_completed(hid->ctx, &timeout, NULL);
      }
   }

   if (hid->slots)
      pad_connection_destroy(hid->slots);

   if (!retiring && hid->ctx)
      libusb_exit(hid->ctx);
   free(hid);
}

static void poll_thread(void *data)
{
   libusb_hid_t *hid = (libusb_hid_t*)data;

   while (!retro_atomic_load_acquire_int(&hid->quit))
   {
#ifdef LIBUSB_HID_CAN_INTERRUPT
      /* Shutdown interrupts this wait. Only the loop reads quit,
       * since libusb would read a completion flag non-atomically. */
      libusb_handle_events_completed(hid->ctx, NULL);
      libusb_hid_reap();
#else
      /* No way to interrupt the wait: block for up to 100 ms per lap
       * and look at the flag in between. The timeout used to be zero,
       * so this thread returned immediately every call and spun a
       * core for as long as the driver was loaded. */
      struct timeval timeout;
      timeout.tv_sec  = 0;
      timeout.tv_usec = 100000;
      libusb_handle_events_timeout_completed(hid->ctx,
            &timeout, NULL);
      libusb_hid_reap();
#endif
   }
}

static void *libusb_hid_init(void)
{
   int ret;
   libusb_hid_t *hid = (libusb_hid_t*)calloc(1, sizeof(*hid));

   if (!hid)
      goto error;

   retro_atomic_int_init(&hid->quit, 0);
   ret = libusb_init(&hid->ctx);

   if (ret < 0)
      goto error;

#if LIBUSB_API_VERSION <= 0x01000102
   /* API is too old, so libusb_has_capability function does not exist.
    * Since we can't be sure, we assume for now there might be hot-plugging
    * capability and continue on until we're told otherwise.
    */
   hid->can_hotplug = 1;
#else
   /* Ask libusb if it supports hotplug and store the result.
    * Note: On Windows this will probably be false, see:
    *  https://github.com/libusb/libusb/issues/86
    */
   if (libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG))
      hid->can_hotplug = 1;
   else
      hid->can_hotplug = 0;
#endif

   hid->slots = pad_connection_init(MAX_USERS);

   if (!hid->slots)
      goto error;

   if (hid->can_hotplug)
   {
      /* LIBUSB_HOTPLUG_ENUMERATE below delivers an ARRIVED for every
       * device already attached, during registration, so the initial
       * scan is the hotplug path's.  Enumerating here as well, as this
       * used to, added every pad twice: the second add_adapter()
       * opened a second handle and failed claiming the interface. */
      ret = libusb_hotplug_register_callback(
            hid->ctx,
            (libusb_hotplug_event)(LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED |
            LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT),
            (libusb_hotplug_flag)LIBUSB_HOTPLUG_ENUMERATE,
            LIBUSB_HOTPLUG_MATCH_ANY,
            LIBUSB_HOTPLUG_MATCH_ANY,
            LIBUSB_HOTPLUG_MATCH_ANY,
            libusb_hid_hotplug_callback,
            hid,
            &hid->hp);

      if (ret != LIBUSB_SUCCESS)
      {
         /* Creating the hotplug callback has failed. We assume libusb
          * is still okay to continue and just update our knowledge of
          * the situation accordingly.
          */
         RARCH_WARN("[libusb] Failed to create a hotplug callback.\n");
         hid->can_hotplug = 0;
      }
   }

   if (!hid->can_hotplug)
   {
      /* No hotplug: one scan at start is all the devices there will
       * ever be. */
      struct libusb_device **devices = NULL;
      ssize_t i, count = libusb_get_device_list(hid->ctx, &devices);
      if (count < 0)
      {
         RARCH_ERR("[libusb] Error listing devices (%d).\n", (int)count);
         goto error;
      }
      for (i = 0; i < count; i++)
         add_adapter(hid, devices[i]);

      if (devices)
         libusb_free_device_list(devices, 1);
   }

   hid->poll_thread = sthread_create(poll_thread, hid);

   if (!hid->poll_thread)
   {
      RARCH_ERR("[libusb] Error creating polling thread.");
      goto error;
   }

   return hid;

error:
   if (hid)
      libusb_hid_free(hid);
   return NULL;
}

static void libusb_hid_poll(void *data)
{
   (void)data;
}

hid_driver_t libusb_hid = {
   libusb_hid_init,
   libusb_hid_joypad_query,
   libusb_hid_free,
   libusb_hid_joypad_button,
   libusb_hid_joypad_state,
   libusb_hid_joypad_get_buttons,
   libusb_hid_joypad_axis,
   libusb_hid_poll,
   libusb_hid_joypad_rumble,
   libusb_hid_joypad_name,
   "libusb",
   libusb_hid_device_send_control,
   NULL, /* set_report */
   NULL, /* get_report */
   NULL, /* set_idle */
   NULL, /* set_protocol */
   NULL, /* read */
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* is_bluetooth */
   libusb_hid_set_player
};
