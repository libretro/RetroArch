/* The macOS/iOS HID driver (input/drivers_hid/iohidmanager_hid.c),
 * built on the host against stand-ins for IOKit
 * (iokit_sdk/) with the real pad connections behind it. Its element
 * callback is handed button, axis and hat values as IOKit would hand
 * them, and the pad is held to:
 *
 * - what the values said: the first 32 buttons, the 11 axes scaled
 *   from their physical range, the hat's eight ways and centre;
 * - what the snapshot bridge assumes of a driver it serves
 *   (joypad_bridge_checked/bridge_view.h), its view included;
 * - a pad unplugged holding nothing, on the last slot too, and nothing
 *   written past the slot it was in. */
#include "../../../input/drivers_hid/iohidmanager_hid.c"

#include <stdio.h>

#include "../joypad_bridge_checked/bridge_view.h"

/* ---- IOKit's objects, as the stand-in header leaves them opaque ---- */
static unsigned test_element_scans, test_report_callbacks, test_value_callbacks;
static CFIndex test_element_count;
static bool test_duplicate_usages;
static struct __CFArray { int unused; } test_elements;
struct __CFNumber { int32_t value; };
struct __IOHIDElement
{
   IOHIDElementType type;
   uint32_t page, usage;
   IOHIDElementCookie cookie;
   CFIndex lmin, lmax, pmin, pmax;
};
struct __IOHIDValue
{
   IOHIDElementRef element;
   CFIndex v;
};

IOHIDElementRef IOHIDValueGetElement(IOHIDValueRef v) { return v->element; }
CFIndex IOHIDValueGetIntegerValue(IOHIDValueRef v) { return v->v; }
IOHIDElementType IOHIDElementGetType(IOHIDElementRef e) { return e->type; }
uint32_t IOHIDElementGetUsagePage(IOHIDElementRef e) { return e->page; }
static unsigned test_usage_reads;
uint32_t IOHIDElementGetUsage(IOHIDElementRef e)
{
   test_usage_reads++;
   return e->usage;
}
IOHIDElementCookie IOHIDElementGetCookie(IOHIDElementRef e) { return e->cookie; }
CFIndex IOHIDElementGetLogicalMin(IOHIDElementRef e) { return e->lmin; }
CFIndex IOHIDElementGetLogicalMax(IOHIDElementRef e) { return e->lmax; }
CFIndex IOHIDElementGetPhysicalMin(IOHIDElementRef e) { return e->pmin; }
CFIndex IOHIDElementGetPhysicalMax(IOHIDElementRef e) { return e->pmax; }

/* the rest of IOKit and CoreFoundation the driver names; the device
 * and manager paths are not run here */
const CFAllocatorRef kCFAllocatorDefault = NULL;
const CFStringRef kCFRunLoopCommonModes  = NULL;
const CFStringRef kCFRunLoopDefaultMode  = NULL;
const CFDictionaryKeyCallBacks kCFTypeDictionaryKeyCallBacks;
const CFDictionaryValueCallBacks kCFTypeDictionaryValueCallBacks;
const CFArrayCallBacks kCFTypeArrayCallBacks;
void CFRelease(CFTypeRef p) { (void)p; }
CFTypeID CFGetTypeID(CFTypeRef p) { (void)p; return 1; }
CFTypeID CFNumberGetTypeID(void) { return 1; }
CFNumberRef CFNumberCreate(CFAllocatorRef a, CFNumberType t, const void *v)
{ (void)a; (void)t; (void)v; return NULL; }
Boolean CFNumberGetValue(CFNumberRef n, CFNumberType t, void *v)
{ (void)t; *(int32_t*)v = n->value; return 1; }
Boolean CFStringGetCString(CFStringRef s, char *b, CFIndex l, uint32_t e)
{ (void)s; (void)e; if (l) *b = '\0'; return 0; }
CFRange CFRangeMake(CFIndex a, CFIndex b) { CFRange r; r.location = a; r.length = b; return r; }
CFIndex CFArrayGetCount(CFArrayRef a) { (void)a; return test_element_count; }
const void *CFArrayGetValueAtIndex(CFArrayRef a, CFIndex i) {
   static struct __IOHIDElement buttons[300];
   (void)a;
   buttons[i].type = kIOHIDElementTypeInput_Button;
   buttons[i].page = kHIDPage_Button;
   buttons[i].usage = (uint32_t)i + 1;
   buttons[i].cookie = (IOHIDElementCookie)(100 + i);
   if (test_duplicate_usages)
   {
      static const uint32_t usages[] = { 7, 7, 3, 3, 7, 5 };
      if (i < (CFIndex)ARRAY_SIZE(usages))
         buttons[i].usage = usages[i];
      else
      {
         buttons[i].type = kIOHIDElementTypeInput_Misc;
         buttons[i].page = kHIDPage_GenericDesktop;
         buttons[i].usage = i == 8 ? kHIDUsage_GD_Y : kHIDUsage_GD_X;
      }
   }
   return &buttons[i];
}
CFMutableArrayRef CFArrayCreateMutable(CFAllocatorRef a, CFIndex n,
      const CFArrayCallBacks *c) { (void)a; (void)n; (void)c; return NULL; }
static unsigned test_array_copies, test_array_sorts;
CFMutableArrayRef CFArrayCreateMutableCopy(CFAllocatorRef a, CFIndex n,
      CFArrayRef s) { (void)a; (void)n; (void)s; test_array_copies++; return &test_elements; }
void CFArrayAppendValue(CFMutableArrayRef a, const void *v) { (void)a; (void)v; }
void CFArraySortValues(CFMutableArrayRef a, CFRange r, CFComparatorFunction f,
      void *c) { (void)a; (void)r; (void)f; (void)c; test_array_sorts++; }
CFMutableDictionaryRef CFDictionaryCreateMutable(CFAllocatorRef a, CFIndex n,
      const CFDictionaryKeyCallBacks *k, const CFDictionaryValueCallBacks *v)
{ (void)a; (void)n; (void)k; (void)v; return NULL; }
void CFDictionarySetValue(CFMutableDictionaryRef d, const void *k,
      const void *v) { (void)d; (void)k; (void)v; }
CFRunLoopRef CFRunLoopGetCurrent(void) { return NULL; }
IOHIDManagerRef IOHIDManagerCreate(CFAllocatorRef a, IOOptionBits o)
{ (void)a; (void)o; return NULL; }
IOReturn IOHIDManagerClose(IOHIDManagerRef m, IOOptionBits o) { (void)m; (void)o; return 0; }
void IOHIDManagerScheduleWithRunLoop(IOHIDManagerRef m, CFRunLoopRef r,
      CFStringRef s) { (void)m; (void)r; (void)s; }
void IOHIDManagerUnscheduleFromRunLoop(IOHIDManagerRef m, CFRunLoopRef r,
      CFStringRef s) { (void)m; (void)r; (void)s; }
void IOHIDManagerSetDeviceMatching(IOHIDManagerRef m, CFDictionaryRef d)
{ (void)m; (void)d; }
void IOHIDManagerSetDeviceMatchingMultiple(IOHIDManagerRef m, CFArrayRef a)
{ (void)m; (void)a; }
void IOHIDManagerRegisterDeviceMatchingCallback(IOHIDManagerRef m,
      IOHIDDeviceCallback c, void *d) { (void)m; (void)c; (void)d; }
void IOHIDManagerRegisterDeviceRemovalCallback(IOHIDManagerRef m,
      IOHIDDeviceCallback c, void *d) { (void)m; (void)c; (void)d; }
IOReturn IOHIDDeviceOpen(IOHIDDeviceRef d, IOOptionBits o) { (void)d; (void)o; return 0; }
void IOHIDDeviceScheduleWithRunLoop(IOHIDDeviceRef d, CFRunLoopRef r,
      CFStringRef s) { (void)d; (void)r; (void)s; }
CFTypeRef IOHIDDeviceGetProperty(IOHIDDeviceRef d, CFStringRef k)
{
   static const struct __CFNumber vendor = { VID_SONY };
   static const struct __CFNumber product = { PID_SONY_DS4 };
   if (d != (IOHIDDeviceRef)(uintptr_t)1)
      return NULL;
   if (!strcmp((const char*)k, kIOHIDVendorIDKey))
      return &vendor;
   if (!strcmp((const char*)k, kIOHIDProductIDKey))
      return &product;
   return NULL;
}
CFArrayRef IOHIDDeviceCopyMatchingElements(IOHIDDeviceRef d, CFDictionaryRef m,
      IOOptionBits o)
{
   (void)d; (void)m; (void)o;
   test_element_scans++;
   return test_element_count ? &test_elements : NULL;
}
void IOHIDDeviceRegisterInputValueCallback(IOHIDDeviceRef d,
      IOHIDValueCallback c, void *x) { (void)d; if (c && x) test_value_callbacks++; }
void IOHIDDeviceRegisterInputReportCallback(IOHIDDeviceRef d, uint8_t *b,
      CFIndex l, IOHIDReportCallback c, void *x)
{
   if (b && l >= 10 && c && x)
   {
      uint8_t test_report[10] = { 1, 192 };
      /* A DS4 USB report with the left stick moved right. */
      test_report_callbacks++;
      memset(b, 0, 10);
      c(x, kIOReturnSuccess, d, kIOHIDReportTypeInput, 1, test_report, 10);
      /* A truncated follow-up must not use the previous last byte. */
      test_report[1] = 64;
      c(x, kIOReturnSuccess, d, kIOHIDReportTypeInput, 1, test_report, 9);
      b[0] = 1;
      b[1] = 64;
      c(x, (IOReturn)-1, d, kIOHIDReportTypeInput, 1, b, 10);
      c(x, kIOReturnSuccess, d, kIOHIDReportTypeInput, 1, b, l + 1);
   }
}
IOReturn IOHIDDeviceSetReport(IOHIDDeviceRef d, IOHIDReportType t, CFIndex i,
      const uint8_t *b, CFIndex l) { (void)d; (void)t; (void)i; (void)b; (void)l; return 0; }
IOReturn IOHIDDeviceGetReport(IOHIDDeviceRef d, IOHIDReportType t, CFIndex i,
      uint8_t *b, CFIndex *l) { (void)d; (void)t; (void)i; (void)b; (void)l; return 0; }

/* ---- the frontend's ---- */
static iohidmanager_hid_t *test_hid;
void RARCH_LOG(const char *f, ...)  { (void)f; }
void RARCH_DBG(const char *f, ...)  { (void)f; }
void RARCH_ERR(const char *f, ...)  { (void)f; }
void RARCH_WARN(const char *f, ...) { (void)f; }
void input_pad_connect(unsigned port, input_device_driver_t *driver)
{ (void)port; (void)driver; }
bool input_device_ignored(uint16_t vid, uint16_t pid)
{ (void)vid; (void)pid; return false; }
void *hid_driver_get_data(void) { return test_hid; }
bool input_autoconfigure_disconnect(unsigned port, const char *name)
{ (void)port; (void)name; return true; }
bool input_autoconfigure_connect(const char *name, const char *display_name,
      const char *phys, const char *driver, unsigned port, unsigned vid,
      unsigned pid)
{ (void)name; (void)display_name; (void)phys; (void)driver; (void)port;
  (void)vid; (void)pid; return true; }

/* ---- the pad, as the hid joypad driver serves it ---- */
static int32_t t_button(unsigned p, uint16_t k)
{ return iohidmanager_hid_joypad_button(test_hid, p, k); }
static int16_t t_axis(unsigned p, uint32_t a)
{ return iohidmanager_hid_joypad_axis(test_hid, p, a); }
static void t_get_buttons(unsigned p, input_bits_t *s)
{ iohidmanager_hid_joypad_get_buttons(test_hid, p, s); }
static int16_t t_state(rarch_joypad_info_t *i, const uint16_t *k,
      const uint32_t *a, unsigned p)
{ return iohidmanager_hid_joypad_state(test_hid, i, k, a, p); }
static const input_pad_view_t *t_view(unsigned p)
{ return iohidmanager_hid_joypad_view(test_hid, p); }

#define BUTTONS 40
#define AXES    11

/* a pad no handler reads on @slot, with BUTTONS buttons (cookies 100
 * on), AXES axes (200 on) and a hat (300) */
static struct iohidmanager_hid_adapter *plug(unsigned slot)
{
   int i;
   struct iohidmanager_hid_adapter *a =
      (struct iohidmanager_hid_adapter*)calloc(1, sizeof(*a));
   struct iohidmanager_controls *controls = &a->input.controls;
   a->slot   = (int32_t)slot;
   a->handle = (IOHIDDeviceRef)(uintptr_t)(slot + 1);
   controls->button_count = ARRAY_SIZE(controls->buttons);
   for (i = 0; i < 32; i++)
      controls->buttons[i] = (IOHIDElementCookie)(100 + i);
   controls->axis_count = AXES;
   for (i = 0; i < AXES; i++)
   {
      controls->axes[i].id = (uint32_t)i;
      controls->axes[i].cookie = (IOHIDElementCookie)(200 + i);
   }
   controls->has_hat = true;
   controls->hat = 300;
   test_hid->slots[slot].data      = a;
   test_hid->slots[slot].connected = true;
   return a;
}

static void send(struct iohidmanager_hid_adapter *a, IOHIDElementType type,
      uint32_t page, uint32_t usage, uint32_t cookie, CFIndex lmin,
      CFIndex lmax, CFIndex pmin, CFIndex pmax, CFIndex v)
{
   struct __IOHIDElement e;
   struct __IOHIDValue   val;
   e.type   = type;  e.page = page; e.usage = usage; e.cookie = cookie;
   e.lmin   = lmin;  e.lmax = lmax; e.pmin  = pmin;  e.pmax   = pmax;
   val.element = &e;
   val.v       = v;
   iohidmanager_hid_device_input_callback(a, 0, NULL, &val);
}

int main(void)
{
   static const uint16_t ways[9] = { 1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4, 0 };
   static const unsigned slots[2] = { 0, MAX_USERS - 1 };
   struct iohidmanager_hid_adapter *ad[2];
   uint32_t want_buttons[2] = { 0, 0 };
   int16_t  want_axes[2][AXES];
   uint16_t want_hat[2]     = { 0, 0 };
   input_device_driver_t drv;
   unsigned n, i, s, bad = 0;

   memset(&drv, 0, sizeof(drv));
   drv.button      = t_button;
   drv.axis        = t_axis;
   drv.get_buttons = t_get_buttons;
   drv.state       = t_state;
   drv.view        = t_view;
   drv.ident       = "hid";

   test_hid        = (iohidmanager_hid_t*)calloc(1, sizeof(*test_hid));
   test_hid->slots = pad_connection_init(MAX_USERS);
   /* A matched controller needs no element array, even if none is available. */
   {
      IOHIDDeviceRef device = (IOHIDDeviceRef)(uintptr_t)1;
      iohidmanager_hid_device_add(device, test_hid);
      if (test_report_callbacks != 1 || test_element_scans)
      {
         printf("FAIL: %u report callbacks, %u element scans\n",
               test_report_callbacks, test_element_scans);
         return 1;
      }
      if (t_axis(0, AXIS_POS(0)) != 16384)
         bad++;
      iohidmanager_hid_device_remove(device, test_hid);
      if (test_hid->slots[0].connected || test_hid->slots[0].data)
         bad++;
   }
   /* No array: never leave a callback or slot pointing at a freed adapter. */
   iohidmanager_hid_device_add((IOHIDDeviceRef)(uintptr_t)2, test_hid);
   if (test_value_callbacks || test_hid->slots[0].connected || test_hid->slots[0].data)
   {
      printf("FAIL: incomplete element setup retained a callback or slot\n");
      return 1;
   }
   /* Check button mapping with more elements than the pad exposes. */
   {
      IOHIDDeviceRef device = (IOHIDDeviceRef)(uintptr_t)2;
      struct iohidmanager_hid_adapter *a;
      test_element_count = 300;
      iohidmanager_hid_device_add(device, test_hid);
      a = (struct iohidmanager_hid_adapter*)test_hid->slots[0].data;
      if (test_array_copies || test_array_sorts)
      {
         printf("FAIL: ordered elements copied or sorted\n");
         return 1;
      }
      if (!a || test_value_callbacks != 1 || a->input.controls.button_count != 32)
         return 1;
      for (i = 0; i < 32; i++)
         if (a->input.controls.buttons[i] != 100 + i)
            bad++;
      iohidmanager_hid_device_remove(device, test_hid);
   }
   /* Distinct button usages first, then stable duplicates. Repeated
    * X axes fill the unclaimed IDs after the real Y axis. */
   {
      static const unsigned expected[] = { 102, 105, 100, 103, 101, 104 };
      IOHIDDeviceRef device = (IOHIDDeviceRef)(uintptr_t)2;
      struct iohidmanager_hid_adapter *a;
      test_duplicate_usages = true;
      test_element_count = 64;
      iohidmanager_hid_device_add(device, test_hid);
      a = (struct iohidmanager_hid_adapter*)test_hid->slots[0].data;
      if (test_array_copies != 1 || test_array_sorts != 1)
         return 1;
      if (!a || a->input.controls.axis_count != AXES
            || a->input.controls.button_count != ARRAY_SIZE(expected))
         return 1;
      for (i = 0; i < ARRAY_SIZE(expected); i++)
         if (a->input.controls.buttons[i] != expected[i])
            bad++;
      for (i = 0; i < AXES; i++)
      {
         unsigned cookie = i == 1 ? 108 : i == 2 ? 107 : 106 + i;
         if (a->input.controls.axes[i].cookie != cookie
               || a->input.controls.axes[i].id != i)
            bad++;
      }
      iohidmanager_hid_device_remove(device, test_hid);
   }
   memset(want_axes, 0, sizeof(want_axes));
   for (s = 0; s < 2; s++)
      ad[s] = plug(slots[s]);

   test_usage_reads = 0;
   send(ad[0], kIOHIDElementTypeInput_Button, kHIDPage_Button,
         1, 100, 0, 1, 0, 1, 0);
   send(ad[0], kIOHIDElementTypeInput_Misc, kHIDPage_Simulation,
         0, 200, 0, 2, 0, 2, 2);
   if (test_usage_reads || test_hid->views[slots[0]].axes[0] != 32767)
      return 1;
   send(ad[0], kIOHIDElementTypeInput_Misc, kHIDPage_Simulation,
         0, 200, 0, 2, 0, 2, 1);

   for (n = 0; n < 4000; n++)
   {
      unsigned k    = n & 1;
      unsigned slot = slots[k];
      unsigned what = bv_rand() % 3;
      if (what == 0)
      {
         unsigned b  = bv_rand() % BUTTONS;
         unsigned on = bv_rand() & 1;
         send(ad[k], kIOHIDElementTypeInput_Button, kHIDPage_Button,
               b + 1, 100 + b, 0, 1, 0, 1, on);
         if (b < 32)
            want_buttons[k] = on ? (want_buttons[k] | (1u << b))
                                 : (want_buttons[k] & ~(1u << b));
      }
      else if (what == 1)
      {
         unsigned ax  = bv_rand() % AXES;
         CFIndex  raw = (CFIndex)(bv_rand() % 256);
         float    val = (float)raw / 255.0f;
         send(ad[k], kIOHIDElementTypeInput_Misc, kHIDPage_GenericDesktop,
               kHIDUsage_GD_X, 200 + ax, 0, 255, 0, 255, raw);
         want_axes[k][ax] = (int16_t)(((val * 2.0f) - 1.0f) * 32767.0f);
      }
      else
      {
         unsigned w = bv_rand() % 9; /* 8 is centred */
         send(ad[k], kIOHIDElementTypeInput_Misc, kHIDPage_GenericDesktop,
               kHIDUsage_GD_Hatswitch, 300, 0, 7, 0, 315, w);
         want_hat[k] = ways[w];
      }

      /* what the values said */
      for (i = 0; i < BUTTONS; i++)
         if (     (t_button(slot, (uint16_t)i) != 0)
               != (i < 32 && ((want_buttons[k] >> i) & 1)))
            bad++;
      for (i = 0; i < AXES; i++)
         if ((int16_t)(t_axis(slot, AXIS_POS(i)) + t_axis(slot, AXIS_NEG(i)))
               != want_axes[k][i])
            bad++;
      if (     (t_button(slot, HAT_MAP(0, HAT_UP_MASK))    != 0) != ((want_hat[k] & 1) != 0)
            || (t_button(slot, HAT_MAP(0, HAT_DOWN_MASK))  != 0) != ((want_hat[k] & 2) != 0)
            || (t_button(slot, HAT_MAP(0, HAT_LEFT_MASK))  != 0) != ((want_hat[k] & 4) != 0)
            || (t_button(slot, HAT_MAP(0, HAT_RIGHT_MASK)) != 0) != ((want_hat[k] & 8) != 0))
         bad++;

      bad += bv_compare(&drv, slot);
      bad += bv_compare_view(&drv, slot);
   }

   /* unplugged, the last slot's pad holds nothing: no button, no axis,
    * no hat left held */
   send(ad[1], kIOHIDElementTypeInput_Misc, kHIDPage_GenericDesktop,
         kHIDUsage_GD_Hatswitch, 300, 0, 7, 0, 315, 0);
   send(ad[1], kIOHIDElementTypeInput_Button, kHIDPage_Button, 1, 100,
         0, 1, 0, 1, 1);
   iohidmanager_hid_device_remove(
         (IOHIDDeviceRef)(uintptr_t)(slots[1] + 1), test_hid);
   if (     t_button(slots[1], HAT_MAP(0, HAT_UP_MASK))
         || t_button(slots[1], 0)
         || t_axis(slots[1], AXIS_POS(0)) || t_axis(slots[1], AXIS_NEG(0)))
      bad++;

   if (bad)
   {
      printf("FAIL iohidmanager_hid_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS iohidmanager_hid_test: 4000 element values; the pad says"
         " what they said, and the bridge reads it as the driver does\n");
   return 0;
}
