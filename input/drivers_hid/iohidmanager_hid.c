/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2013-2014 - Jason Fetters
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Courtesy Contributor - Olivier Parra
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

#include <stdlib.h>

#include <string/stdstring.h>

#include <IOKit/hid/IOHIDManager.h>
#include <IOKit/hid/IOHIDKeys.h>

#include <retro_miscellaneous.h>

#include "../input_defines.h"
#include "../input_driver.h"
#include "../include/input_pad_view.h"

#include "../connect/joypad_connection.h"
#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

typedef struct apple_input_rec
{
   IOHIDElementCookie cookie;
   uint32_t id;
   struct apple_input_rec *next;
} apple_input_rec_t;

typedef struct apple_hid
{
   IOHIDManagerRef ptr;
   joypad_connection_t *slots;
   /* Each pad no handler reads, as its elements' values left it, lent
    * to the readers (input_pad_view.h): 32 buttons, 11 axes and one
    * hat. The values arrive on the main thread's run loop between
    * frames, never inside one. A handler's pad is its handler's view. */
   input_pad_view_t views[MAX_USERS];
} iohidmanager_hid_t;

struct iohidmanager_controls
{
   IOHIDElementCookie buttons[32];
   unsigned button_count;
   apple_input_rec_t axes[11];
   apple_input_rec_t hat;
};

struct iohidmanager_hid_adapter
{
   /* pad_connection_pad_init() returns int32_t and can return -1 on
    * allocation failure.  Storing the return in uint32_t compiles
    * but makes the `slot == -1` check at the call site a signed/
    * unsigned comparison GCC warns about.  Matches wiiusb_hid_libogc.c's
    * adapter struct which got this right. */
   int32_t slot;
   uint32_t locationId;
   IOHIDDeviceRef handle;
   char name[NAME_MAX_LENGTH];
   apple_input_rec_t *axes;
   apple_input_rec_t *hats;
   /* The device registers either a report callback or a value callback. */
   union
   {
      uint8_t report[2048];
      struct iohidmanager_controls controls;
   } input;
};

enum IOHIDReportType translate_hid_report_type(
   int report_type)
{
   switch (report_type)
   {
      case HID_REPORT_FEATURE:
         return kIOHIDReportTypeFeature;
      case HID_REPORT_INPUT:
         return kIOHIDReportTypeInput;
      case HID_REPORT_OUTPUT:
         return kIOHIDReportTypeOutput;
      case HID_REPORT_COUNT:
      default:
         return kIOHIDReportTypeCount;
   }
}

static CFComparisonResult iohidmanager_sort_elements(const void *val1, const void *val2, void *context)
{
   uint32_t page1   = (uint32_t)IOHIDElementGetUsagePage((IOHIDElementRef)val1);
   uint32_t page2   = (uint32_t)IOHIDElementGetUsagePage((IOHIDElementRef)val2);
   uint32_t use1    = (uint32_t)IOHIDElementGetUsage((IOHIDElementRef)val1);
   uint32_t use2    = (uint32_t)IOHIDElementGetUsage((IOHIDElementRef)val2);
   uint32_t cookie1 = (uint32_t)IOHIDElementGetCookie((IOHIDElementRef)val1);
   uint32_t cookie2 = (uint32_t)IOHIDElementGetCookie((IOHIDElementRef)val2);

   if (page1 != page2)
      return (CFComparisonResult)(page1 > page2);

   if (use1 != use2)
       return (CFComparisonResult)(use1 > use2);

   return (CFComparisonResult)(cookie1 > cookie2);
}

static void iohidmanager_append_record(apple_input_rec_t *rec, apple_input_rec_t *b)
{
   apple_input_rec_t *tmp = rec;
   while (tmp->next)
      tmp = tmp->next;
   tmp->next = b;
}

/* Map button usages to the bit positions expected by autoconfig.
 * Button list example with Nimbus Controller:
 *                  +-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+
 * HID button usage |  1  |  2  |  3  |  4  |  5  |  6  |  7  |  8  | 144 | 145 | 146 | 147 | 547 |
 *  Final Button ID |  0  |  1  |  2  |  3  |  4  |  5  |  6  |  7  |  8  |  9  | 10  | 11  | 12  |
 *                  +-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+-----+
 *           Ranges |<         X/Y/A/B/L1/L2/R1/R2 buttons         >|<        D-PAD        >|MENU |
 *
 * Unique usages precede duplicates. Keep each group in usage order,
 * preserving arrival order for ties. Once full, only a new unique
 * usage or an earlier duplicate can displace a visible button. */
static void iohidmanager_add_button(struct iohidmanager_controls *controls,
      uint32_t *usages, unsigned *unique, uint32_t use, IOHIDElementCookie cookie)
{
   unsigned pos = 0;
   unsigned end = controls->button_count;
   while (pos < *unique && usages[pos] < use)
      pos++;
   if (pos < *unique && usages[pos] == use)
   {
      pos = *unique;
      while (pos < end && usages[pos] <= use)
         pos++;
   }
   else if (*unique < ARRAY_SIZE(controls->buttons))
      (*unique)++;

   if (pos == ARRAY_SIZE(controls->buttons))
      return;
   if (end == ARRAY_SIZE(controls->buttons))
      end--;
   else
      controls->button_count++;
   if (end > pos)
   {
      memmove(usages + pos + 1, usages + pos, (end - pos) * sizeof(*usages));
      memmove(controls->buttons + pos + 1, controls->buttons + pos,
            (end - pos) * sizeof(controls->buttons[0]));
   }
   usages[pos] = use;
   controls->buttons[pos] = cookie;
}

static bool iohidmanager_hid_joypad_query(void *data, unsigned pad)
{
   return pad < MAX_USERS;
}

static const char *iohidmanager_hid_joypad_name(void *data, unsigned pad)
{
   /* TODO/FIXME - implement properly */
   if (pad >= MAX_USERS)
      return NULL;

   return NULL;
}

/* Pad @pad's state: its handler's, or for a pad no handler reads, its
 * elements'; NULL for a handler that cannot lend */
static const input_pad_view_t *iohidmanager_hid_joypad_view(void *data,
      unsigned pad)
{
   iohidmanager_hid_t *hid = (iohidmanager_hid_t*)data;
   if (!hid || pad >= MAX_USERS)
      return NULL;
   if (pad_connection_has_interface(hid->slots, pad))
      return pad_connection_view(&hid->slots[pad]);
   return &hid->views[pad];
}

static void iohidmanager_hid_joypad_get_buttons(void *data,
      unsigned port, input_bits_t *state)
{
   iohidmanager_hid_t *hid   = (iohidmanager_hid_t*)data;
   const input_pad_view_t *v = iohidmanager_hid_joypad_view(data, port);
   if (v)
      *state = v->buttons;
   else if (hid && port < MAX_USERS)
      pad_connection_get_buttons(&hid->slots[port], port, state);
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t iohidmanager_hid_joypad_button(void *data,
      unsigned port, uint16_t joykey)
{
   input_bits_t buttons;
   const input_pad_view_t *v = iohidmanager_hid_joypad_view(data, port);
   if (v)
      return input_pad_view_button(v, joykey);
   /* a handler that cannot lend: its buttons, no hat */
   if (port >= MAX_USERS || GET_HAT_DIR(joykey) || joykey >= 256)
      return 0;
   iohidmanager_hid_joypad_get_buttons(data, port, &buttons);
   return BIT256_GET(buttons, joykey) != 0;
}

static int16_t iohidmanager_hid_joypad_axis(void *data,
      unsigned port, uint32_t joyaxis)
{
   iohidmanager_hid_t   *hid = (iohidmanager_hid_t*)data;
   const input_pad_view_t *v = iohidmanager_hid_joypad_view(data, port);
   int16_t val;

   if (v)
      return input_pad_view_axis(v, joyaxis);
   if (!hid || port >= MAX_USERS)
      return 0;
   /* a handler that cannot lend */
   if (AXIS_NEG_GET(joyaxis) < 16)
   {
      val = pad_connection_get_axis(&hid->slots[port], port,
            AXIS_NEG_GET(joyaxis));
      return (val < 0) ? val : 0;
   }
   if (AXIS_POS_GET(joyaxis) < 16)
   {
      val = pad_connection_get_axis(&hid->slots[port], port,
            AXIS_POS_GET(joyaxis));
      return (val > 0) ? val : 0;
   }
   return 0;
}

static int16_t iohidmanager_hid_joypad_state(
      void *data,
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   unsigned i;
   int16_t ret       = 0;
   uint16_t port_idx = joypad_info->joy_idx;

   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      if (     joykeys[i] != NO_BTN
            && iohidmanager_hid_joypad_button(data, port_idx, joykeys[i]))
         ret |= (1 << i);
      else if (joyaxes[i] != AXIS_NONE &&
            ((float)abs(iohidmanager_hid_joypad_axis(data, port_idx,
                  joyaxes[i])) / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }

   return ret;
}

static bool iohidmanager_hid_joypad_rumble(void *data, unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   iohidmanager_hid_t        *hid   = (iohidmanager_hid_t*)data;
   if (!hid)
      return false;
   return pad_connection_rumble(&hid->slots[pad], pad, effect, strength);
}

static void iohidmanager_hid_set_player(void *data, unsigned pad,
      unsigned player)
{
   iohidmanager_hid_t *hid = (iohidmanager_hid_t*)data;
   if (!hid || pad >= MAX_USERS)
      return;
   pad_connection_set_player(&hid->slots[pad], player);
}

static void iohidmanager_hid_device_send_control(void *data,
      uint8_t *s, size_t len)
{
   struct iohidmanager_hid_adapter *adapter =
      (struct iohidmanager_hid_adapter*)data;

   if (adapter)
      IOHIDDeviceSetReport(adapter->handle,
            kIOHIDReportTypeOutput, 0x01, s + 1, len - 1);
}

static void iohidmanager_hid_device_report(void *data,
      IOReturn result, void *sender,
      IOHIDReportType type, uint32_t reportID, uint8_t *report,
      CFIndex reportLength)
{
   struct iohidmanager_hid_adapter *adapter =
      (struct iohidmanager_hid_adapter*)data;
   iohidmanager_hid_t *hid = (iohidmanager_hid_t*)hid_driver_get_data();

   if (hid && adapter)
      pad_connection_packet(&hid->slots[adapter->slot], adapter->slot,
            adapter->input.report, (uint32_t)(reportLength + 1));
}

/* NOTE: I pieced this together through trial and error,
 * any corrections are welcome. */

static void iohidmanager_hid_device_input_callback(void *data, IOReturn result,
      void* sender, IOHIDValueRef value)
{
   int pushed_button                        = 0;
   iohidmanager_hid_t *hid                  = (iohidmanager_hid_t*)hid_driver_get_data();
   struct iohidmanager_hid_adapter *adapter = (struct iohidmanager_hid_adapter*)data;
   IOHIDElementRef element                  = IOHIDValueGetElement(value);
   uint32_t type                            = (uint32_t)IOHIDElementGetType(element);
   uint32_t page                            = (uint32_t)IOHIDElementGetUsagePage(element);
   uint32_t use                             = (uint32_t)IOHIDElementGetUsage(element);
   uint32_t cookie                          = (uint32_t)IOHIDElementGetCookie(element);
   apple_input_rec_t *tmp                   = NULL;

   if (type != kIOHIDElementTypeInput_Misc)
      if (type != kIOHIDElementTypeInput_Button)
         if (type != kIOHIDElementTypeInput_Axis)
            return;

   /* Joystick handler.
    * TODO: Can GamePad work the same? */

   switch (page)
   {
      case kHIDPage_GenericDesktop:
         switch (type)
         {
            case kIOHIDElementTypeInput_Misc:
               switch (use)
               {
                  case kHIDUsage_GD_Hatswitch:
                     {
                        tmp = adapter->hats;

                        while (tmp && tmp->cookie != (IOHIDElementCookie)cookie)
                           tmp = tmp->next;

                        if (tmp && tmp->cookie == (IOHIDElementCookie)cookie)
                        {
                           /* up, then clockwise in eighths: the
                            * view's hat bits, up 1, down 2, left 4,
                            * right 8; anything else is centred */
                           static const uint16_t ways[8] = {
                              1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4 };
                           CFIndex min = IOHIDElementGetLogicalMin(element);
                           CFIndex range = IOHIDElementGetLogicalMax(element) - min;
                           CFIndex val   = IOHIDValueGetIntegerValue(value);

                           if (range == 3)
                              val *= 2;

                           if (min == 1)
                              val--;

                           hid->views[adapter->slot].hats =
                              (val >= 0 && val < 8) ? ways[val] : 0;
                        }
                     }
                     break;
                  default:
                     tmp = adapter->axes;

                     while (tmp && tmp->cookie != (IOHIDElementCookie)cookie)
                        tmp = tmp->next;

                     if (tmp)
                     {
                        if (tmp->cookie == (IOHIDElementCookie)cookie)
                        {
                           CFIndex min   = IOHIDElementGetPhysicalMin(element);
                           CFIndex state = IOHIDValueGetIntegerValue(value) - min;
                           CFIndex max   = IOHIDElementGetPhysicalMax(element) - min;
                           float val     = (float)state / (float)max;

                           hid->views[adapter->slot].axes[tmp->id] =
                              ((val * 2.0f) - 1.0f) * 32767.0f;
                        }
                     }
                     else
                        pushed_button = 1;
                     break;
               }
               break;
         }
         break;
      case kHIDPage_Consumer:
      case kHIDPage_Button:
         switch (type)
         {
            case kIOHIDElementTypeInput_Misc:
            case kIOHIDElementTypeInput_Button:
               pushed_button = 1;
               break;
         }
         break;
      case kHIDPage_Simulation:
          switch (type)
          {
             case kIOHIDElementTypeInput_Misc:
                 switch (use)
                 {
                 default:
                     tmp = adapter->axes;
                     while (tmp && tmp->cookie != (IOHIDElementCookie)cookie)
                        tmp = tmp->next;
                     if (tmp)
                     {
                        if (tmp->cookie == (IOHIDElementCookie)cookie)
                        {
                           CFIndex min   = IOHIDElementGetPhysicalMin(element);
                           CFIndex state = IOHIDValueGetIntegerValue(value) - min;
                           CFIndex max   = IOHIDElementGetPhysicalMax(element) - min;
                           float val     = (float)state / (float)max;

                           hid->views[adapter->slot].axes[tmp->id] =
                              ((val * 2.0f) - 1.0f) * 32767.0f;
                        }
                     }
                     else
                        pushed_button = 1;
                     break;
                 }
                 break;
          }
          break;
   }

   if (pushed_button)
   {
      const struct iohidmanager_controls *controls = &adapter->input.controls;
      unsigned bit;
      for (bit = 0; bit < controls->button_count; bit++)
         if (controls->buttons[bit] == (IOHIDElementCookie)cookie)
            break;
      if (bit < controls->button_count)
      {
         CFIndex state = IOHIDValueGetIntegerValue(value);
         if (state)
            BIT256_SET(hid->views[adapter->slot].buttons, bit);
         else
            BIT256_CLEAR(hid->views[adapter->slot].buttons, bit);
      }
   }
}

static void iohidmanager_hid_device_remove(IOHIDDeviceRef device, iohidmanager_hid_t* hid)
{
   int i, slot;
   struct iohidmanager_hid_adapter *adapter = NULL;

   /*loop though the controller ports and find the device with a matching IOHINDeviceRef*/
   for (i=0; i<MAX_USERS; i++)
   {
      struct iohidmanager_hid_adapter *a = (struct iohidmanager_hid_adapter*)hid->slots[i].data;
      if (!a || !hid->slots[i].connected)
         continue;
      if (a->handle == device)
      {
         adapter = a;
         break;
      }
   }
   if (!adapter)
   {
      RARCH_DBG("Error removing device %p\n",device, hid);
      return;
   }

   slot = adapter->slot;

   if (hid && adapter && (adapter->slot < MAX_USERS))
   {
      input_autoconfigure_disconnect(adapter->slot, adapter->name);

      /* nothing it held stays held */
      memset(&hid->views[adapter->slot], 0,
            sizeof(hid->views[adapter->slot]));
      hid->slots[adapter->slot].data = NULL;

      pad_connection_pad_deinit(&hid->slots[adapter->slot], adapter->slot);
   }

   free(adapter);
   RARCH_LOG("[IOHID] Device removed from port %d.\n", slot);
}

static int32_t iohidmanager_hid_device_get_int_property(
      IOHIDDeviceRef device, CFStringRef key)
{
   CFNumberRef ref = (CFNumberRef)IOHIDDeviceGetProperty(device, key);

   if (ref && (CFGetTypeID(ref) == CFNumberGetTypeID()))
   {
      int32_t value   = 0;
      CFNumberGetValue((CFNumberRef)ref, kCFNumberIntType, &value);
      return value;
   }

   return 0;
}

static uint16_t iohidmanager_hid_device_get_vendor_id(IOHIDDeviceRef device)
{
   return iohidmanager_hid_device_get_int_property(device,
         CFSTR(kIOHIDVendorIDKey));
}

static uint16_t iohidmanager_hid_device_get_product_id(IOHIDDeviceRef device)
{
   return iohidmanager_hid_device_get_int_property(device,
         CFSTR(kIOHIDProductIDKey));
}

static uint32_t iohidmanager_hid_device_get_location_id(IOHIDDeviceRef device)
{
   return iohidmanager_hid_device_get_int_property(device,
         CFSTR(kIOHIDLocationIDKey));
}

static void iohidmanager_hid_device_get_product_string(
      IOHIDDeviceRef device, char *s, size_t len)
{
   CFStringRef ref = (CFStringRef)
      IOHIDDeviceGetProperty(device, CFSTR(kIOHIDProductKey));
   if (ref)
      CFStringGetCString(ref, s, len, kCFStringEncodingUTF8);
}

static void iohidmanager_hid_device_add_autodetect(unsigned idx,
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

   RARCH_LOG("[IOHID] Port %d: %s.\n", idx, device_name);
}


static void iohidmanager_hid_device_add(IOHIDDeviceRef device, iohidmanager_hid_t* hid)
{
   int i;
   IOReturn ret;
   CFRange range;
   CFMutableArrayRef elements;
   CFArrayRef elements_raw;
   uint16_t dev_vid, dev_pid;
   CFIndex count, element_idx;
   struct iohidmanager_hid_adapter *adapter = NULL;
   struct iohidmanager_controls *controls;
   uint32_t button_usages[32];
   unsigned unique_buttons = 0;
   IOHIDElementCookie duplicate_axes[11];
   unsigned duplicate_count = 0;
   unsigned next_duplicate = 0;
   bool found_axis[11] = {false};

   static const uint32_t axis_use_ids[11]   =
   {
      kHIDUsage_GD_X,
      kHIDUsage_GD_Y,
      kHIDUsage_GD_Rx,
      kHIDUsage_GD_Ry,
      kHIDUsage_GD_Z,
      kHIDUsage_GD_Rz,
      kHIDUsage_Sim_Rudder,
      kHIDUsage_Sim_Throttle,
      kHIDUsage_Sim_Steering,
      kHIDUsage_Sim_Accelerator,
      kHIDUsage_Sim_Brake
   };

   /* check if pad was already registered previously when the application was
      started (by deterministic method). if so do not re-add the pad */
   uint32_t device_location_id = iohidmanager_hid_device_get_location_id(device);

   /* Hoist the !hid check above the hid->slots[i] dereference
    * below.  hid_driver_get_data() can return NULL if a device-
    * match callback fires before iohidmanager_hid_init's
    * assignment or after iohidmanager_hid_free's teardown.
    * The existing 'if (!hid) goto error' guard at line ~669
    * was dead code because the for-loop directly below this
    * comment reads hid->slots[i].data unconditionally -
    * NULL-deref on NULL hid happened before we ever reached
    * the calloc.  Fix by bailing out now before any hid
    * dereference. */
   if (!hid)
      return;

   for (i = 0; i < MAX_USERS; i++)
   {
      struct iohidmanager_hid_adapter *a = (struct iohidmanager_hid_adapter*)hid->slots[i].data;
      if (!a)
         continue;
      if (a->locationId == device_location_id)
      {
         a->handle = device;
         /* While we're not re-adding the controller, we are re-assigning the
            handle so it can be removed properly upon disconnect */
         return;
      }
   }

   if (!(adapter = (struct iohidmanager_hid_adapter*)calloc(1, sizeof(*adapter))))
      return;

   adapter->slot       = -1;
   adapter->handle     = device;
   adapter->locationId = device_location_id;

   ret                 = IOHIDDeviceOpen(device, kIOHIDOptionsTypeNone);

   if (ret != kIOReturnSuccess)
      goto error;

   /* Move the device's run loop to this thread. */
   IOHIDDeviceScheduleWithRunLoop(device, CFRunLoopGetCurrent(),
         kCFRunLoopCommonModes);

#if !TARGET_OS_IPHONE
   iohidmanager_hid_device_get_product_string(device, adapter->name,
         sizeof(adapter->name));
#endif

   dev_vid       = iohidmanager_hid_device_get_vendor_id  (device);
   dev_pid       = iohidmanager_hid_device_get_product_id (device);

   adapter->slot = pad_connection_pad_init(hid->slots,
         adapter->name, dev_vid, dev_pid, adapter,
         &iohidmanager_hid);

   if (adapter->slot == -1)
      goto error;

   if (!*adapter->name)
      strcpy(adapter->name, "Unknown Controller With No Name");

   if (pad_connection_has_interface(hid->slots, adapter->slot))
   {
      /* The pad handler consumes reports directly. Only the value
       * callback needs the sorted elements and per-control records. */
      IOHIDDeviceRegisterInputReportCallback(device,
            adapter->input.report, sizeof(adapter->input.report),
            iohidmanager_hid_device_report, adapter);
      goto autodetect;
   }

   /* scan for buttons, axis, hats */
   elements_raw = IOHIDDeviceCopyMatchingElements(device, NULL, kIOHIDOptionsTypeNone);

   if (!elements_raw)
      goto error;

   count        = CFArrayGetCount(elements_raw);
   elements     = CFArrayCreateMutableCopy(
         kCFAllocatorDefault,(CFIndex)count,elements_raw);
   range        = CFRangeMake(0,count);

   CFRelease(elements_raw);
   if (!elements)
      goto error;

   controls = &adapter->input.controls;
   CFArraySortValues(elements,
         range, iohidmanager_sort_elements, NULL);

   for (element_idx = 0; element_idx < count; element_idx++)
   {
      IOHIDElementType type;
      uint32_t page, use, cookie;
      IOHIDElementRef element = (IOHIDElementRef)CFArrayGetValueAtIndex(
            elements, element_idx);
      if (!element)
         continue;
      type   = IOHIDElementGetType(element);
      page   = (uint32_t)IOHIDElementGetUsagePage(element);
      use    = (uint32_t)IOHIDElementGetUsage(element);
      cookie = (uint32_t)IOHIDElementGetCookie(element);

      if (page == kHIDPage_GenericDesktop || page == kHIDPage_Simulation)
      {
         if (page == kHIDPage_GenericDesktop)
         {
            if (type != kIOHIDElementTypeInput_Misc)
               continue;
            if (use == kHIDUsage_GD_Hatswitch)
            {
               adapter->hats = &controls->hat;
               controls->hat.cookie = (IOHIDElementCookie)cookie;
               continue;
            }
         }
         for (i = 0; i < 11 && axis_use_ids[i] != use; i++)
            ;
         if (i < 11)
         {
            if (found_axis[i])
            {
               if (duplicate_count < ARRAY_SIZE(duplicate_axes))
                  duplicate_axes[duplicate_count++] = (IOHIDElementCookie)cookie;
            }
            else
            {
               apple_input_rec_t *axis = &controls->axes[i];
               found_axis[i] = true;
               axis->id = i;
               axis->cookie = (IOHIDElementCookie)cookie;
               if (adapter->axes)
                  iohidmanager_append_record(adapter->axes, axis);
               else
                  adapter->axes = axis;
            }
            continue;
         }
      }
      else if ((page != kHIDPage_Consumer && page != kHIDPage_Button)
            || (type != kIOHIDElementTypeInput_Misc
               && type != kIOHIDElementTypeInput_Button))
         continue;

      iohidmanager_add_button(controls, button_usages, &unique_buttons,
            use, (IOHIDElementCookie)cookie);
   }
   CFRelease(elements);

   /* Duplicate axes fill unassigned IDs in their original order. */
   for (i = 0; i < 11 && next_duplicate < duplicate_count; i++)
   {
      if (!found_axis[i])
      {
         apple_input_rec_t *axis = &controls->axes[i];
         axis->id = i;
         axis->cookie = duplicate_axes[next_duplicate++];
         iohidmanager_append_record(adapter->axes, axis);
      }
   }

   IOHIDDeviceRegisterInputValueCallback(device,
         iohidmanager_hid_device_input_callback, adapter);

autodetect:
   iohidmanager_hid_device_add_autodetect(adapter->slot,
         adapter->name, iohidmanager_hid.ident, dev_vid, dev_pid);
   return;

error:
   if (adapter->slot >= 0)
   {
      hid->slots[adapter->slot].data = NULL;
      pad_connection_pad_deinit(&hid->slots[adapter->slot], adapter->slot);
   }
   free(adapter);
}

static void iohidmanager_hid_device_matched(void *data, IOReturn result,
      void* sender, IOHIDDeviceRef device)
{
   iohidmanager_hid_t *hid = (iohidmanager_hid_t*) hid_driver_get_data();
   iohidmanager_hid_device_add(device, hid);
}

static void iohidmanager_hid_device_removed(void *data, IOReturn result,
      void* sender, IOHIDDeviceRef device)
{
   iohidmanager_hid_t *hid = (iohidmanager_hid_t*) hid_driver_get_data();
   iohidmanager_hid_device_remove(device, hid);
}


static void iohidmanager_hid_append_matching_dictionary(
      CFMutableArrayRef array,
      uint32_t page, uint32_t use)
{
   CFMutableDictionaryRef matcher = CFDictionaryCreateMutable(
         kCFAllocatorDefault, 0,
         &kCFTypeDictionaryKeyCallBacks,
         &kCFTypeDictionaryValueCallBacks);
   CFNumberRef pagen = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &page);
   CFNumberRef usen  = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &use);

   CFDictionarySetValue(matcher, CFSTR(kIOHIDDeviceUsagePageKey), pagen);
   CFDictionarySetValue(matcher, CFSTR(kIOHIDDeviceUsageKey), usen);
   CFArrayAppendValue(array, matcher);

   CFRelease(pagen);
   CFRelease(usen);
   CFRelease(matcher);
}

static int iohidmanager_hid_manager_init(iohidmanager_hid_t *hid)
{
   if (!hid)
      return -1;
   if (!hid->ptr) /* Already initialized? */
   {
      if (!(hid->ptr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone)))
         return -1;
      IOHIDManagerSetDeviceMatching(hid->ptr, NULL);
      IOHIDManagerScheduleWithRunLoop(hid->ptr, CFRunLoopGetCurrent(),
            kCFRunLoopDefaultMode);
   }
   return 0;
}

static int iohidmanager_hid_manager_free(iohidmanager_hid_t *hid)
{
   if (!hid || !hid->ptr)
      return -1;

   IOHIDManagerUnscheduleFromRunLoop(hid->ptr,
         CFRunLoopGetCurrent(), kCFRunLoopCommonModes);
   IOHIDManagerClose(hid->ptr, kIOHIDOptionsTypeNone);
   CFRelease(hid->ptr);
   hid->ptr = NULL;

   return 0;
}

static int iohidmanager_hid_manager_set_device_matching(
      iohidmanager_hid_t *hid)
{
   /* register call back to dynamically add device plugged when retroarch is
    * running
    * those will be added after the one plugged when retroarch was launched,
    * and by order they are plugged in (so not deterministic) */
   CFMutableArrayRef matcher = CFArrayCreateMutable(kCFAllocatorDefault, 0,
      &kCFTypeArrayCallBacks);

   if (!matcher)
      return -1;

   iohidmanager_hid_append_matching_dictionary(matcher,
      kHIDPage_GenericDesktop,
      kHIDUsage_GD_Joystick);
   iohidmanager_hid_append_matching_dictionary(matcher,
      kHIDPage_GenericDesktop,
      kHIDUsage_GD_GamePad);
   /* The GameCube Adapter reports usage id 0x00 */
   iohidmanager_hid_append_matching_dictionary(matcher, kHIDPage_Game, 0x00);

   IOHIDManagerSetDeviceMatchingMultiple(hid->ptr, matcher);
   IOHIDManagerRegisterDeviceMatchingCallback(hid->ptr,iohidmanager_hid_device_matched, 0);
   IOHIDManagerRegisterDeviceRemovalCallback(hid->ptr,iohidmanager_hid_device_removed, 0);

   CFRelease(matcher);

   return 0;
}

static void *iohidmanager_hid_init(void)
{
   iohidmanager_hid_t *hid_apple = (iohidmanager_hid_t*)
      calloc(1, sizeof(*hid_apple));

   if (!hid_apple)
      return NULL;

   if (!(hid_apple->slots = pad_connection_init(MAX_USERS)))
      goto error;
   if (iohidmanager_hid_manager_init(hid_apple) == -1)
      goto error;
   if (iohidmanager_hid_manager_set_device_matching(hid_apple) == -1)
      goto error;

   return hid_apple;

error:
   if (hid_apple->slots)
      free(hid_apple->slots);
   hid_apple->slots = NULL;
   if (hid_apple)
      free(hid_apple);
   return NULL;
}

static void iohidmanager_hid_free(const void *data)
{
   iohidmanager_hid_t *hid_apple = (iohidmanager_hid_t*)data;

   if (!hid_apple || !hid_apple->ptr)
      return;

   pad_connection_destroy(hid_apple->slots);
   iohidmanager_hid_manager_free(hid_apple);

   if (hid_apple)
      free(hid_apple);
}

static void iohidmanager_hid_poll(void *data) { }

static int32_t iohidmanager_set_report(void *handle, uint8_t report_type, uint8_t report_id, uint8_t *s, size_t len)
{
   struct iohidmanager_hid_adapter *adapter =
      (struct iohidmanager_hid_adapter*)handle;
   if (adapter)
      return IOHIDDeviceSetReport(adapter->handle,
            translate_hid_report_type(report_type), report_id,
            s + 1, len - 1);
   return -1;
}

static int32_t iohidmanager_get_report(void *handle, uint8_t report_type, uint8_t report_id,
      uint8_t *s, size_t len)
{
   struct iohidmanager_hid_adapter *adapter =
      (struct iohidmanager_hid_adapter*)handle;

   if (adapter)
   {
      CFIndex length = len;
      return IOHIDDeviceGetReport(adapter->handle,
            translate_hid_report_type(report_type),
            report_id, s, &length);
   }

   return -1;
}

hid_driver_t iohidmanager_hid = {
   iohidmanager_hid_init,
   iohidmanager_hid_joypad_query,
   iohidmanager_hid_free,
   iohidmanager_hid_joypad_button,
   iohidmanager_hid_joypad_state,
   iohidmanager_hid_joypad_get_buttons,
   iohidmanager_hid_joypad_axis,
   iohidmanager_hid_poll,
   iohidmanager_hid_joypad_rumble,
   iohidmanager_hid_joypad_name,
   "iohidmanager",
   iohidmanager_hid_device_send_control,
   iohidmanager_set_report,
   iohidmanager_get_report,
   NULL, /* set_idle */
   NULL, /* set protocol */
   NULL, /* read */
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* is_bluetooth */
   iohidmanager_hid_set_player,
   iohidmanager_hid_joypad_view
};
