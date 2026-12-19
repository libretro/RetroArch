/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2013-2014 - Jason Fetters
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

#include "../include/wiiu/hid.h"
#include <wiiu/os/event.h>
#include <wiiu/os/time.h>
#include <string/stdstring.h>

/* The polling thread and the frontend share no list and take no lock.
 * Each keeps its own list of adapters, and they pass adapters to each
 * other, and the HID callbacks pass attach events to the polling
 * thread, through lock-free stacks:
 *
 *   attach callback -> hid_events     -> polling thread
 *   polling thread  -> hid_new        -> frontend: adapters to set up
 *   frontend        -> hid_retired    -> polling thread: to free
 *
 * An adapter's state moves on from each value on one thread only - see
 * ADAPTER_STATE_* - so no two threads ever write it from the same
 * state. */
static mpsc_stack_t hid_events;
/* One outstanding notification can use this slot. Overlapping callbacks
 * allocate their own events instead of waiting for the consumer. */
static wiiu_attach_event wiiu_hid_event_slot;
static retro_atomic_int_t wiiu_hid_event_busy;
static mpsc_stack_t hid_new;
static mpsc_stack_t hid_retired;
/* The polling thread's adapters, linked by next */
static wiiu_adapter_t *poll_adapters;
/* The frontend's, linked by next_frontend */
static wiiu_adapter_t *frontend_adapters;
/* Wakes the polling thread: a read completed, a device attached or
 * detached, the frontend readied or retired an adapter, or it is time
 * to stop. Auto-reset, so a signal that lands while the thread is busy
 * is not lost - its next wait returns at once. */
static OSEvent hid_wake;

/* How long shutdown waits for reads still in flight. */
#define WIIU_HID_DRAIN_US 5000000

/* Forward declarations */
static void wiiu_hid_attach(wiiu_hid_t *hid, wiiu_attach_event *event);

static void wiiu_hid_report_hid_error(const char *msg, wiiu_adapter_t *adapter, int32_t err)
{
   int16_t hid_err_code = err & 0xffff;
   int16_t err_category = (err >> 16) & 0xffff;
   const char *device   = *adapter->device_name ? adapter->device_name : "unknown";

   switch (hid_err_code)
   {
      case -100:
         RARCH_ERR("[HID] Invalid RM command (%s).\n", device);
         break;
      case -102:
         RARCH_ERR("[HID] Invalid IOCTL command (%s).\n", device);
         break;
      case -103:
         RARCH_ERR("[HID] Bad vector count (%s).\n", device);
         break;
      case -104:
         RARCH_ERR("[HID] Invalid memory bank (%s).\n", device);
         break;
      case -105:
         RARCH_ERR("[HID] Invalid memory alignment (%s).\n", device);
         break;
      case -106:
         RARCH_ERR("[HID] Invalid data size (%s).\n", device);
         break;
      case -107:
         RARCH_ERR("[HID] Request cancelled (%s).\n", device);
         break;
      case -108:
         RARCH_ERR("[HID] Request timed out (%s).\n", device);
         break;
      case -109:
         RARCH_ERR("[HID] Request aborted (%s).\n", device);
         break;
      case -110:
         RARCH_ERR("[HID] Client priority error (%s).\n", device);
         break;
      case -111:
         RARCH_ERR("[HID] Invalid device handle (%s).\n", device);
         break;
      default:
#if 0
         RARCH_ERR("[HID] Unknown error (%d:%d: %s).\n",
            err_category, hid_err_code, device);
#else
         (void)err_category;
         break;
#endif
   }
}

static bool wiiu_hid_joypad_query(void *data, unsigned slot)
{
   wiiu_hid_t *hid = (wiiu_hid_t *)data;
   if (!hid)
      return false;

   return slot < joypad_state.max_slot;
}

/* The pad in @slot, held until wiiu_hid_put_pad(): at shutdown the
 * polling thread tears down the pads still plugged in. NULL, holding
 * nothing, for none. */
static joypad_connection_t *wiiu_hid_get_pad(wiiu_hid_t *hid, unsigned slot)
{
   joypad_connection_t *result;
   if (!wiiu_hid_joypad_query(hid, slot))
      return NULL;
   result = &joypad_state.pads[slot];
   if (!pad_connection_acquire(result))
      return NULL;
   if (!result->connected || !result->iface || !result->connection)
   {
      pad_connection_release(result);
      return NULL;
   }
   return result;
}

static void wiiu_hid_put_pad(joypad_connection_t *pad)
{
   pad_connection_release(pad);
}

static const char *wiiu_hid_joypad_name(void *data, unsigned slot)
{
   const char *name         = NULL;
   joypad_connection_t *pad = wiiu_hid_get_pad((wiiu_hid_t *)data, slot);

   if (!pad)
      return NULL;
   if (pad->iface->get_name)
      name = pad->iface->get_name(pad->connection);
   wiiu_hid_put_pad(pad);
   return name;
}

/* The caller holds the pad for the duration of these reads. */
static void wiiu_hid_pad_buttons(joypad_connection_t *pad, input_bits_t *state)
{
   BIT256_CLEAR_ALL_PTR(state);
   if (pad && pad->iface->get_buttons)
      pad->iface->get_buttons(pad->connection, state);
}

static void wiiu_hid_joypad_get_buttons(void *data, unsigned slot, input_bits_t *state)
{
   joypad_connection_t *pad = wiiu_hid_get_pad((wiiu_hid_t *)data, slot);
   wiiu_hid_pad_buttons(pad, state);
   if (pad)
      wiiu_hid_put_pad(pad);
}

static int16_t wiiu_hid_joypad_button(void *data,
      unsigned slot, uint16_t joykey)
{
   input_bits_t buttons;
   /* every one get_buttons() says; no hat, the handlers give theirs as
    * the D-pad */
   if (GET_HAT_DIR(joykey) || joykey >= 256)
      return 0;
   wiiu_hid_joypad_get_buttons(data, slot, &buttons);
   return BIT256_GET(buttons, joykey) != 0;
}

static int16_t wiiu_hid_pad_axis(joypad_connection_t *pad, uint32_t joyaxis)
{
   int16_t ret = 0;
   if (!pad->iface->get_axis)
      return 0;
   /* the sticks, then what a handler has past them */
   if (AXIS_NEG_GET(joyaxis) < 16)
   {
      int16_t val = pad->iface->get_axis(pad->connection, AXIS_NEG_GET(joyaxis));
      if (val < 0)
         ret = val;
   }
   else if (AXIS_POS_GET(joyaxis) < 16)
   {
      int16_t val = pad->iface->get_axis(pad->connection, AXIS_POS_GET(joyaxis));
      if (val > 0)
         ret = val;
   }
   return ret;
}

static int16_t wiiu_hid_joypad_axis(void *data, unsigned slot, uint32_t joyaxis)
{
   int16_t ret              = 0;
   joypad_connection_t *pad = wiiu_hid_get_pad((wiiu_hid_t *)data, slot);
   if (!pad)
      return 0;
   ret = wiiu_hid_pad_axis(pad, joyaxis);
   wiiu_hid_put_pad(pad);
   return ret;
}

static int16_t wiiu_hid_joypad_state(void *data,
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   unsigned i;
   input_bits_t buttons;
   int16_t ret       = 0;
   bool have_buttons = false;
   joypad_connection_t *pad = wiiu_hid_get_pad((wiiu_hid_t *)data, joypad_info->joy_idx);

   /* Keep one slot alive across the button and axis bindings. */
   if (!pad)
      return 0;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      const uint16_t joykey  = joykeys[i];
      const uint32_t joyaxis = joyaxes[i];
      if (joykey < 256 && !GET_HAT_DIR(joykey))
      {
         if (!have_buttons)
         {
            wiiu_hid_pad_buttons(pad, &buttons);
            have_buttons = true;
         }
         if (BIT256_GET(buttons, joykey))
         {
            ret |= (1 << i);
            continue;
         }
      }
      if (joyaxis != AXIS_NONE &&
            ((float)abs(wiiu_hid_pad_axis(pad, joyaxis))
             / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }

   wiiu_hid_put_pad(pad);
   return ret;
}

static bool wiiu_hid_joypad_rumble(void *data, unsigned slot,
      enum retro_rumble_effect effect, uint16_t strength)
{
   joypad_connection_t *pad = wiiu_hid_get_pad((wiiu_hid_t *)data, slot);

   if (!pad)
      return false;
   if (pad->iface->set_rumble)
      pad->iface->set_rumble(pad->connection, effect, strength);
   wiiu_hid_put_pad(pad);
   return false;
}

static void *wiiu_hid_alloc_zeroed(size_t alignment, size_t len)
{
   void *result = memalign(alignment, len);
   if (result)
      memset(result, 0, len);
   return result;
}

static void wiiu_hid_init_lists(void)
{
   retro_atomic_int_init(&wiiu_hid_event_busy, 0);
   mpsc_stack_init(&hid_events);
   mpsc_stack_init(&hid_new);
   mpsc_stack_init(&hid_retired);
   poll_adapters     = NULL;
   frontend_adapters = NULL;
   OSInitEvent(&hid_wake, FALSE, OS_EVENT_MODE_AUTO);
}

/* The pad off the frontend's slots and its driver data gone */
static void wiiu_hid_release_pad(wiiu_adapter_t *adapter)
{
   if (!adapter->pad_driver || !adapter->pad_driver_data)
      return;
   pad_connection_pad_deregister(joypad_state.pads, adapter->pad_driver,
         adapter->pad_driver_data);
   adapter->pad_driver->deinit(adapter->pad_driver_data);
   adapter->pad_driver_data = NULL;
}

static void wiiu_hid_delete_adapter(wiiu_adapter_t *adapter)
{
   if (!adapter)
      return;
   free(adapter);
}


/**
 * Block until all the HIDRead() calls have returned.
 */
static void wiiu_hid_polling_thread_cleanup(OSThread *thread, void *stack)
{
   int incomplete          = 0;
   uint64_t waited_us      = 0;
   wiiu_adapter_t *adapter = NULL;

   RARCH_LOG("[HID] Waiting for in-flight reads to finish.\n");

   /* The HID client is gone and the frontend is in wiiu_hid_free(),
      waiting on this thread, so every adapter is this thread's now:
      those the frontend retired too, which are still on this list. */
   for (;;)
   {
      incomplete = 0;
      for (adapter = poll_adapters; adapter != NULL; adapter = adapter->next)
      {
         if (retro_atomic_load_acquire_int(&adapter->state)
               == ADAPTER_STATE_READING)
            incomplete++;
      }

      if (incomplete == 0)
      {
         RARCH_LOG("[HID] All in-flight reads complete.\n");
         mpsc_stack_drain(&hid_retired);
         while (poll_adapters)
         {
            RARCH_LOG("[HID] Shutting down adapter...\n");
            adapter       = poll_adapters;
            poll_adapters = adapter->next;
            wiiu_hid_release_pad(adapter);
            wiiu_hid_delete_adapter(adapter);
         }
         return;
      }

      /* Each completing read signals hid_wake, so this wakes as each
       * one finishes rather than on a 5 ms lap. The waits add up to the
       * old five seconds at most; past that the adapters are left, as
       * before, rather than freed under a read still in flight. */
      if (waited_us >= WIIU_HID_DRAIN_US)
      {
         RARCH_WARN("[HID] Timed out waiting for in-flight read to finish.\n");
         return;
      }
      {
         OSTime start = OSGetSystemTime();
         OSWaitEventWithTimeout(&hid_wake,
               (OSTime)OSMicroseconds(WIIU_HID_DRAIN_US - waited_us));
         waited_us += ticks_to_us(OSGetSystemTime() - start);
      }
   }
}

/* Polling thread */
static void wiiu_hid_detach(uint32_t handle)
{
   wiiu_adapter_t *adapter;

   for (adapter = poll_adapters; adapter != NULL; adapter = adapter->next)
   {
      /* Its reads stop; it is then wound down and handed back to the
       * frontend to retire. */
      if (adapter->handle == handle)
      {
         adapter->connected = false;
         break;
      }
   }
}

static void wiiu_hid_release_event(wiiu_hid_event_t *event)
{
   if (event == &wiiu_hid_event_slot.header)
      retro_atomic_store_release_int(&wiiu_hid_event_busy, 0);
   else
      free(event);
}

/* Most wakes are read completions. Avoid an atomic exchange on empty
 * queues. A later push signals the polling thread, or is picked up on
 * the next frontend poll for hid_new. Shutdown drains unconditionally. */
static mpsc_stack_node_t *wiiu_hid_poll_queue(mpsc_stack_t *queue)
{
   return mpsc_stack_empty(queue) ? NULL : mpsc_stack_drain(queue);
}

/* Polling thread: the events since the last call, in the order they
 * came */
static void wiiu_handle_attach_events(wiiu_hid_t *hid)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(
         wiiu_hid_poll_queue(&hid_events));

   while (node)
   {
      wiiu_hid_event_t *event = (wiiu_hid_event_t *)node;
      node                     = node->next;
      if (event->type == HID_DEVICE_ATTACH)
         wiiu_hid_attach(hid, (wiiu_attach_event *)event);
      else
         wiiu_hid_detach(event->handle);
      wiiu_hid_release_event(event);
   }
}

/* Polling thread: adapters the frontend has retired, off this thread's
 * list and freed */
static void wiiu_hid_free_retired(void)
{
   mpsc_stack_node_t *node = wiiu_hid_poll_queue(&hid_retired);

   while (node)
   {
      wiiu_adapter_t *retired = (wiiu_adapter_t *)node;
      wiiu_adapter_t **link   = &poll_adapters;
      node                    = node->next;
      while (*link && *link != retired)
         link = &(*link)->next;
      if (*link)
         *link = retired->next;
      wiiu_hid_delete_adapter(retired);
   }
}

static void wiiu_hid_read_loop_callback(uint32_t handle, int32_t err,
              uint8_t *buffer, uint32_t buffer_size, void *userdata)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)userdata;
   if (!adapter)
   {
      RARCH_ERR("[HID] read_loop_callback: Bad userdata.\n");
      return;
   }

   if (err < 0)
      wiiu_hid_report_hid_error("async read failed", adapter, err);

   /* The packet first: once the state says READY, the polling thread
    * may wind the adapter down. */
   if (retro_atomic_load_acquire_int(&adapter->state) == ADAPTER_STATE_READING)
   {
      if (err == 0)
         adapter->pad_driver->packet_handler(adapter->pad_driver_data, buffer, buffer_size);
      retro_atomic_store_release_int(&adapter->state, ADAPTER_STATE_READY);
   }

   /* The polling thread issues the next read; shutdown also waits on
    * this to see reads finish. */
   OSSignalEvent(&hid_wake);
}


/* Polling thread: the next read for each ready adapter, and those done
 * reading handed back to the frontend */
static void wiiu_poll_adapters(wiiu_hid_t *hid)
{
   wiiu_adapter_t *it;

   for (it = poll_adapters; it != NULL; it = it->next)
   {
      int state = retro_atomic_load_acquire_int(&it->state);

      if (state == ADAPTER_STATE_READY)
      {
         if (it->connected)
         {
            retro_atomic_store_release_int(&it->state, ADAPTER_STATE_READING);
            HIDRead(it->handle, it->rx_buffer, it->rx_size,
                  wiiu_hid_read_loop_callback, it);
            continue;
         }
         state = ADAPTER_STATE_DONE;
      }

      if (state == ADAPTER_STATE_DONE)
         retro_atomic_store_release_int(&it->state, ADAPTER_STATE_GC);
   }
}

static int wiiu_hid_polling_thread(int argc, const char **argv)
{
   wiiu_hid_t *hid = (wiiu_hid_t *)argv;

   while (!retro_atomic_load_acquire_int(&hid->polling_thread_quit))
   {
      wiiu_handle_attach_events(hid);
      wiiu_hid_free_retired();
      wiiu_poll_adapters(hid);
      /* Nothing to do until something signals: see hid_wake. */
      OSWaitEvent(&hid_wake);
   }

   return 0;
}

static bool wiiu_hid_start_polling_thread(wiiu_hid_t *hid, size_t stack_size)
{
   OSThread *thread = hid->polling_thread;
   uint8_t *stack   = (uint8_t *)hid->polling_thread_stack;

   RARCH_LOG("[HID] Starting polling thread.\n");
   thread->tag = OS_THREAD_TAG;
   retro_atomic_int_init(&hid->polling_thread_quit, 0);

   if (!OSCreateThread(thread, wiiu_hid_polling_thread,
            1, (char *)hid, stack + stack_size, stack_size,
            10, OS_THREAD_ATTRIB_AFFINITY_CPU2))
   {
      RARCH_LOG("[HID] OSCreateThread failed.\n");
      return false;
   }

   OSSetThreadCleanupCallback(thread, wiiu_hid_polling_thread_cleanup);
   OSResumeThread(thread);
   return true;
}

static void wiiu_hid_stop_polling_thread(wiiu_hid_t *hid)
{
   int thread_result = 0;

   if (!hid || !hid->polling_thread)
      return;

   /* Unregister our HID client so we don't get any new events. */
   if (hid->client)
   {
     HIDDelClient(hid->client);
     hid->client = NULL;
   }

   /* tell the thread it's time to stop, and wake it to see that. */
   retro_atomic_store_release_int(&hid->polling_thread_quit, 1);
   OSSignalEvent(&hid_wake);
   /* This returns once the thread runs and the cleanup method completes. */
   OSJoinThread(hid->polling_thread, &thread_result);
   hid->polling_thread = NULL;
   hid->polling_thread_stack = NULL;
}

static void wiiu_hid_log_device(HIDDevice *device)
{
   RARCH_DBG("                handle: %d\n",     device->handle);
   RARCH_DBG("  physical_device_inst: %d\n",     device->physical_device_inst);
   RARCH_DBG("                   vid: 0x%04x\n", SWAP_IF_BIG(device->vid));
   RARCH_DBG("                   pid: 0x%04x\n", SWAP_IF_BIG(device->pid));
   RARCH_DBG("       interface_index: %d\n",     device->interface_index);
   RARCH_DBG("             sub_class: %d\n",     device->sub_class);
   RARCH_DBG("              protocol: %d\n",     device->protocol);
   RARCH_DBG("    max_packet_size_rx: %d\n",     device->max_packet_size_rx);
   RARCH_DBG("    max_packet_size_tx: %d\n",     device->max_packet_size_tx);
}

static void wiiu_hid_get_device_name(HIDDevice *device, wiiu_attach_event *event)
{
   /* Synchronous request. Keep the four-byte alignment and the 46-byte
    * limit used for Wii U Pro detection. Larger requests fail on some pads. */
   union
   {
      uint32_t alignment;
      uint8_t bytes[46];
   } descriptor;
   int32_t i, result;

   memset(descriptor.bytes, 0, sizeof(descriptor.bytes));
   result = HIDGetDescriptor(device->handle, 3, 2, 0, descriptor.bytes,
         sizeof(descriptor.bytes), NULL, NULL);
   /* Skip the header and keep the low byte of each UTF-16LE code unit.
    * At most 22 bytes go into the zeroed 32-byte event name. */
   for (i = 2; i < result && i < (int32_t)sizeof(descriptor.bytes); i += 2)
      event->device_name[(i - 2) / 2] = descriptor.bytes[i];
}

static int32_t wiiu_attach_callback(HIDClient *client,
      HIDDevice *device, uint32_t attach)
{
   wiiu_hid_event_t *event;

   if (!device)
   {
      if (attach)
         RARCH_LOG("[HID] NULL device.\n");
      return DEVICE_UNUSED;
   }

   if (attach)
      wiiu_hid_log_device(device);
   /* Ignore mice and keyboards as HID devices. */
   if (device->protocol > 0)
      return DEVICE_UNUSED;

   if (!retro_atomic_exchange_int(&wiiu_hid_event_busy, 1))
      event = &wiiu_hid_event_slot.header;
   else
   {
      size_t bytes = attach == HID_DEVICE_ATTACH
            ? sizeof(wiiu_attach_event) : sizeof(*event);
      if (!(event = memalign(4, bytes)))
         return DEVICE_UNUSED;
   }

   if (attach == HID_DEVICE_ATTACH)
   {
      wiiu_attach_event *info = (wiiu_attach_event *)event;

      info->vendor_id          = device->vid;
      info->product_id         = device->pid;
      info->interface_index    = device->interface_index;
      info->max_packet_size_rx = device->max_packet_size_rx;
      info->max_packet_size_tx = device->max_packet_size_tx;
      memset(info->device_name, 0, sizeof(info->device_name));
      wiiu_hid_get_device_name(device, info);
   }

   event->type   = attach;
   event->handle = device->handle;
   mpsc_stack_push(&hid_events, &event->node);
   OSSignalEvent(&hid_wake);

   return DEVICE_USED;
}

static size_t wiiu_hid_aligned_size(size_t len)
{
   return (len + 63) & ~(size_t)63;
}

static void *wiiu_hid_init(void)
{
   /* The client, thread and stack all live until OSJoinThread returns.
    * Keep each on its own cache lines within the driver allocation. */
   const size_t stack_size    = 0x8000;
   size_t client_offset       = wiiu_hid_aligned_size(sizeof(wiiu_hid_t));
   size_t thread_offset       = client_offset + wiiu_hid_aligned_size(sizeof(HIDClient));
   size_t stack_offset        = thread_offset + wiiu_hid_aligned_size(sizeof(OSThread));
   uint8_t *storage           = wiiu_hid_alloc_zeroed(64, stack_offset + stack_size);
   wiiu_hid_t *hid            = (wiiu_hid_t *)storage;

   if (!hid)
      return NULL;

   hid->polling_thread       = (OSThread *)(storage + thread_offset);
   hid->polling_thread_stack = storage + stack_offset;
   wiiu_hid_init_lists();
   if (!wiiu_hid_start_polling_thread(hid, stack_size))
   {
      free(hid);
      return NULL;
   }

   hid->client = (HIDClient *)(storage + client_offset);
   HIDAddClient(hid->client, wiiu_attach_callback);
   return hid;
}

static void wiiu_hid_free(const void *data)
{
   wiiu_hid_t *hid = (wiiu_hid_t*)data;

   if (!hid)
      return;

   wiiu_hid_stop_polling_thread(hid);
   free(hid);

   {
      /* Attach events the polling thread did not get to */
      mpsc_stack_node_t *node = mpsc_stack_drain(&hid_events);
      while (node)
      {
         mpsc_stack_node_t *next = node->next;
         wiiu_hid_release_event((wiiu_hid_event_t *)node);
         node = next;
      }
   }
   /* The polling thread freed every adapter on its way out, those
    * still on the frontend's list or on their way to it among them. */
   mpsc_stack_drain(&hid_new);
   frontend_adapters = NULL;
}

static uint8_t wiiu_hid_try_init_driver_multi(wiiu_adapter_t *adapter, joypad_connection_entry_t *entry)
{
   adapter->pad_driver_data = entry->iface->init(adapter, -1, &wiiu_hid);
   if (!adapter->pad_driver_data)
      return ADAPTER_STATE_DONE;
   pad_connection_pad_register(joypad_state.pads, adapter->pad_driver, adapter->pad_driver_data, adapter, &hidpad_driver, SLOT_AUTO);
   return ADAPTER_STATE_READY;
}

static uint8_t wiiu_hid_try_init_driver(wiiu_adapter_t *adapter)
{
   int slot;
   joypad_connection_entry_t *entry = find_connection_entry(adapter->vendor_id, adapter->product_id, adapter->device_name);
   if (!entry)
   {
      RARCH_LOG("[HID] Failed to find entry for vid: 0x%04x, pid: 0x%04x, name: %s.\n",
            SWAP_IF_BIG(adapter->vendor_id),
            SWAP_IF_BIG(adapter->product_id),
            adapter->device_name);
      return ADAPTER_STATE_DONE;
   }

   RARCH_LOG("[HID] Found entry for: vid: 0x%04x, pid: 0x%04x, name: %s.\n",
         SWAP_IF_BIG(adapter->vendor_id),
         SWAP_IF_BIG(adapter->product_id),
         adapter->device_name);

   adapter->pad_driver = entry->iface;

   if (entry->iface->multi_pad)
      return wiiu_hid_try_init_driver_multi(adapter, entry);

   slot = pad_connection_find_vacant_pad(joypad_state.pads);
   if (slot < 0)
   {
      RARCH_LOG("[HID] wiiu_hid_try_init_driver: No slot available.\n");
      return ADAPTER_STATE_DONE;
   }

   adapter->pad_driver_data = entry->iface->init(adapter, slot, &wiiu_hid);

   if (!adapter->pad_driver_data)
   {
      RARCH_LOG("[HID] wiiu_hid_try_init_driver: Pad init failed.\n");
      pad_connection_release_slot(&joypad_state.pads[slot]);
      return ADAPTER_STATE_DONE;
   }

   pad_connection_pad_register(joypad_state.pads, adapter->pad_driver, adapter->pad_driver_data, adapter, &hidpad_driver, slot);

   return ADAPTER_STATE_READY;
}


/* Frontend: adapters the polling thread found set up, those it is done
 * with retired, and multi-pad devices refreshed */
static void wiiu_hid_process_adapters(wiiu_hid_t *hid)
{
   mpsc_stack_node_t *node = mpsc_stack_reverse(
         wiiu_hid_poll_queue(&hid_new));
   wiiu_adapter_t **link   = &frontend_adapters;
   bool wake               = false;

   while (node)
   {
      wiiu_adapter_t *adapter = (wiiu_adapter_t *)node;
      node                    = node->next;
      adapter->next_frontend  = frontend_adapters;
      frontend_adapters       = adapter;
   }

   while (*link)
   {
      wiiu_adapter_t *adapter = *link;

      switch (retro_atomic_load_acquire_int(&adapter->state))
      {
         case ADAPTER_STATE_NEW:
            /* READY wants its first read, DONE its winding down: both
             * the polling thread's to do. */
            retro_atomic_store_release_int(&adapter->state,
                  wiiu_hid_try_init_driver(adapter));
            wake = true;
            break;
         case ADAPTER_STATE_READY:
         case ADAPTER_STATE_READING:
            if (adapter->pad_driver && adapter->pad_driver->multi_pad)
               pad_connection_pad_refresh(joypad_state.pads, adapter->pad_driver, adapter->pad_driver_data, adapter, &hidpad_driver);
            break;
         case ADAPTER_STATE_GC:
            /* No read in flight and none to come: off this list, and
             * back to the polling thread to free. */
            *link = adapter->next_frontend;
            wiiu_hid_release_pad(adapter);
            mpsc_stack_push(&hid_retired, &adapter->node);
            wake = true;
            continue;
         default:
            break;
      }
      link = &adapter->next_frontend;
   }

   if (wake)
      OSSignalEvent(&hid_wake);
}

static void wiiu_hid_poll(void *data)
{
   wiiu_hid_t *hid = (wiiu_hid_t *)data;
   if (!hid)
      return;

   wiiu_hid_process_adapters(hid);
}

static void wiiu_hid_stage_output(wiiu_adapter_t *adapter,
      const uint8_t *src, size_t len)
{
   memcpy(adapter->tx_buffer, src, len);
   if (len < (size_t)adapter->tx_size)
      memset(adapter->tx_buffer + len, 0, adapter->tx_size - len);
}

static void wiiu_hid_send_control(void *data, uint8_t *s, size_t len)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)data;
   int32_t result;

   if (!adapter)
   {
      RARCH_ERR("[HID] send_control: Bad adapter.\n");
      return;
   }

   if (!s || !len || len > (size_t)adapter->tx_size)
      return;
   wiiu_hid_stage_output(adapter, s, len);

   /* From testing, HIDWrite returns an error that looks like it's two
    * int16_t's bitmasked together. For example, one error I saw when trying
    * to write a single byte was 0xffe2ff97, which works out to -30 and -105.
    *  I have no idea what these mean. */
   result = HIDWrite(adapter->handle, adapter->tx_buffer, adapter->tx_size, NULL, NULL);
   if (result < 0)
   {
      int16_t r1 =  (result & 0x0000FFFF);
      int16_t r2 = ((result & 0xFFFF0000) >> 16);
      RARCH_LOG("[HID] Write failed: %08x (%d:%d)\n", result, r2, r1);
   }
}

static bool wiiu_hid_prepare_report(wiiu_adapter_t *adapter,
      uint8_t report_id, const uint8_t *src, size_t len)
{
   if (!adapter || !src || !len || len > (size_t)adapter->tx_size)
      return false;
   if (*src == report_id)
   {
      src++;
      len--;
   }
   wiiu_hid_stage_output(adapter, src, len);
   return true;
}

static int32_t wiiu_hid_set_report(void *data, uint8_t report_type,
               uint8_t report_id, uint8_t *report_data, size_t report_length)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)data;
   if (!wiiu_hid_prepare_report(adapter, report_id, report_data, report_length))
      return -1;

   return HIDSetReport(adapter->handle,
         report_type,
         report_id,
         adapter->tx_buffer,
         adapter->tx_size,
         NULL, NULL);
}

static int32_t wiiu_hid_get_report(void *handle, uint8_t report_type, uint8_t report_id,
      uint8_t *report_data, size_t report_length)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)handle;
   if (!wiiu_hid_prepare_report(adapter, report_id, report_data, report_length))
      return -1;

   return HIDGetReport(adapter->handle,
         report_type,
         report_id,
         adapter->tx_buffer,
         adapter->tx_size,
         NULL, NULL);
}

static int32_t wiiu_hid_set_idle(void *data, uint8_t duration)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)data;
   if (!adapter)
      return -1;

   return HIDSetIdle(adapter->handle,
         adapter->interface_index,
         duration,
         NULL, NULL);
}

static int32_t wiiu_hid_set_protocol(void *data, uint8_t protocol)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)data;
   if (!adapter)
      return -1;

   return HIDSetProtocol(adapter->handle,
         adapter->interface_index,
         protocol,
         NULL, NULL);
}

static int32_t wiiu_hid_read(void *data, void *buffer, size_t len)
{
   wiiu_adapter_t *adapter = (wiiu_adapter_t *)data;
   int32_t result;
   if (!adapter)
      return -1;
   if (len > adapter->rx_size)
      return -1;
   if ((result = HIDRead(adapter->handle, buffer, len, NULL, NULL)) < 0)
      wiiu_hid_report_hid_error("read failed", adapter, result);
   return result;
}

static wiiu_adapter_t *wiiu_hid_new_adapter(wiiu_attach_event *event)
{
   /* Endpoint sizes are 16-bit. Keep the adapter and both buffers
    * on separate cache lines for the lifetime of pending reads. */
   size_t rx_offset = wiiu_hid_aligned_size(sizeof(wiiu_adapter_t));
   size_t rx_size   = wiiu_hid_aligned_size(event->max_packet_size_rx);
   size_t tx_size   = wiiu_hid_aligned_size(event->max_packet_size_tx);
   wiiu_adapter_t *adapter = wiiu_hid_alloc_zeroed(
         64, rx_offset + rx_size + tx_size);

   if (!adapter)
      return NULL;

   adapter->handle          = event->header.handle;
   adapter->interface_index = event->interface_index;
   adapter->product_id      = event->product_id;
   adapter->vendor_id       = event->vendor_id;
   adapter->rx_size         = (int32_t)rx_size;
   adapter->tx_size         = (int32_t)tx_size;
   adapter->rx_buffer       = (uint8_t *)adapter + rx_offset;
   adapter->tx_buffer       = adapter->rx_buffer + rx_size;
   memcpy(adapter->device_name, event->device_name, sizeof(adapter->device_name));
   adapter->connected       = true;

   return adapter;
}

static void wiiu_hid_attach(wiiu_hid_t *hid, wiiu_attach_event *event)
{
   wiiu_adapter_t *adapter = wiiu_hid_new_adapter(event);

   if (!adapter)
   {
      RARCH_ERR("[HID] Failed to allocate adapter.\n");
      wiiu_hid_delete_adapter(adapter);
      return;
   }

   adapter->hid        = hid;
   retro_atomic_int_init(&adapter->state, ADAPTER_STATE_NEW);

   /* On this thread's list, and to the frontend to set up */
   adapter->next       = poll_adapters;
   poll_adapters       = adapter;
   mpsc_stack_push(&hid_new, &adapter->node);
}

hid_driver_t wiiu_hid = {
   wiiu_hid_init,
   wiiu_hid_joypad_query,
   wiiu_hid_free,
   wiiu_hid_joypad_button,
   wiiu_hid_joypad_state,
   wiiu_hid_joypad_get_buttons,
   wiiu_hid_joypad_axis,
   wiiu_hid_poll,
   wiiu_hid_joypad_rumble,
   wiiu_hid_joypad_name,
   "wiiu",
   wiiu_hid_send_control,
   wiiu_hid_set_report,
   wiiu_hid_get_report,
   wiiu_hid_set_idle,
   wiiu_hid_set_protocol,
   wiiu_hid_read,
};
