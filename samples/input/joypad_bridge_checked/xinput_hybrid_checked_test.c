/* The Windows joypad driver with XInput and DirectInput pads side by
 * side (xinput_hybrid_joypad.c), held to what the snapshot bridge
 * assumes of a driver it serves (see bridge_view.h). The driver source
 * is included for its tables; DirectInput's pad table and its views
 * come from dinput_joypad.c, linked beside it as in the build. Ports 0
 * and 1 are XInput pads, 2 and 3 DirectInput ones: each pad's state is
 * filled here by hand and made its view as the driver's poll makes it.
 * Neither API is called, so it runs under Wine with no controller. */
#include <windows.h>
#include <string.h>

static unsigned path_queries;
static UINT device_count, retry_count;
static unsigned list_reads;

static UINT WINAPI read_test_list(PRAWINPUTDEVICELIST devices,
      PUINT capacity, UINT stride)
{
   UINT i;
   list_reads++;
   if (!devices || *capacity < device_count)
   {
      *capacity = device_count;
      device_count = retry_count;
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return devices ? (UINT)-1 : 0;
   }
   for (i = 0; i < device_count; i++)
   {
      devices[i].dwType  = i ? RIM_TYPEHID : RIM_TYPEMOUSE;
      devices[i].hDevice = (HANDLE)(uintptr_t)(i + 1);
   }
   return device_count;
}

static UINT WINAPI read_test_device(HANDLE device, UINT command,
      LPVOID data, PUINT capacity)
{
   const char *path = (const char*)device;
   UINT needed;

   if (command == RIDI_DEVICEINFO)
   {
      RID_DEVICE_INFO *info = (RID_DEVICE_INFO*)data;
      info->hid.dwVendorId  = 123;
      info->hid.dwProductId = (DWORD)(uintptr_t)device;
      return sizeof(*info);
   }

   path_queries++;
   if (!path || command != RIDI_DEVICENAME)
   {
      SetLastError(ERROR_INVALID_HANDLE);
      return (UINT)-1;
   }
   if (!*path)
      return 0;
   needed = (UINT)strlen(path) + 1;
   if (!data)
   {
      *capacity = needed;
      return 0;
   }
   if (*capacity < needed)
   {
      SetLastError(ERROR_INSUFFICIENT_BUFFER);
      return (UINT)-1;
   }
   memcpy(data, path, needed);
   return needed;
}

#define GetRawInputDeviceList read_test_list
#define GetRawInputDeviceInfoA read_test_device
#include "../../../input/drivers_joypad/xinput_hybrid_joypad.c"
#undef GetRawInputDeviceInfoA
#undef GetRawInputDeviceList

#include "bridge_view.h"

#include "dinput_enum_check.h"

static unsigned check_device_list(UINT initial, UINT count, unsigned reads)
{
   static struct dinput_enum_job job;
   dinput_hid_dev_cache_entry_t local_hid[DINPUT_LOCAL_DEVICES];
   dinput_hid_dev_cache_entry_t *entries;
   unsigned i, errors;

   device_count = initial;
   retry_count  = count;
   list_reads   = 0;
   dinput_hid_dev_cache_build(&job, local_hid);
   entries = (dinput_hid_dev_cache_entry_t*)job.hid_cache;
   errors  = list_reads != reads || job.hid_cache_cnt != (count ? count - 1 : 0);
   if (count && (entries == local_hid) != (count <= DINPUT_LOCAL_DEVICES))
      errors++;
   for (i = 0; i < job.hid_cache_cnt; i++)
      if (entries[i].vidpid != MAKELONG(123, i + 2) || entries[i].is_ig != -1)
         errors++;
   dinput_hid_dev_cache_free(&job, local_hid);
   return errors || job.hid_cache || job.hid_cache_cnt;
}

static unsigned check_hid_paths(void)
{
   char path[MAX_PATH + 8];
   dinput_hid_dev_cache_entry_t entry = { NULL, 0, -1 };
   unsigned errors = 0;

   entry.hDevice = (HANDLE)"HID#VID_1234&ig_00";
   if (!dinput_hid_dev_cache_is_ig(&entry)
         || !dinput_hid_dev_cache_is_ig(&entry) || path_queries != 1)
      errors++;

   /* The marker past the local buffer must still be found. */
   memset(path, 'x', MAX_PATH);
   memcpy(path + MAX_PATH, "IG_01", 6);
   entry.hDevice = (HANDLE)path;
   entry.is_ig   = -1;
   if (!dinput_hid_dev_cache_is_ig(&entry))
      errors++;

   entry.hDevice = (HANDLE)"";
   entry.is_ig   = -1;
   if (dinput_hid_dev_cache_is_ig(&entry))
      errors++;

   entry.hDevice = NULL;
   entry.is_ig   = -1;
   if (dinput_hid_dev_cache_is_ig(&entry) || entry.is_ig != 0)
      errors++;
   return errors;
}

int main(void)
{
   static const uint16_t expected_buttons[] = {
      XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
      XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER,
      XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_BACK, XINPUT_GAMEPAD_LEFT_THUMB,
      XINPUT_GAMEPAD_RIGHT_THUMB, XINPUT_GAMEPAD_GUIDE
   };
   static const DWORD povs[] = {
      0xFFFFFFFF, 0, 4500, 9000, 13500, 18000, 22500, 27000, 31500,
      100, 36000 };
   unsigned n, i, bad = check_hid_paths();

   g_xinput_pad_indexes[0] = 0;
   g_xinput_pad_indexes[1] = 1;
   for (i = 2; i < MAX_USERS; i++)
      g_xinput_pad_indexes[i] = -1;

   bad += check_device_list(0, 0, 1);
   bad += check_device_list(3, 3, 1);
   bad += check_device_list(65, 65, 2);
   bad += check_device_list(65, 3, 2); /* devices left before the retry */
   bad += check_ignored_pad(enum_joypad_cb_hybrid);
   for (n = 0; n < 4000; n++)
   {
      unsigned port = n % 4;

      if (port < 2)
      {
         XINPUT_GAMEPAD test_gamepad;
         XINPUT_GAMEPAD *pad = &test_gamepad;
         g_xinput_states[port].connected = true;
         pad->wButtons      = (WORD)bv_rand();
         pad->bLeftTrigger  = (BYTE)bv_rand();
         pad->bRightTrigger = (BYTE)bv_rand();
         pad->sThumbLX      = (SHORT)bv_rand_axis();
         pad->sThumbLY      = (SHORT)bv_rand_axis();
         pad->sThumbRX      = (SHORT)bv_rand_axis();
         pad->sThumbRY      = (SHORT)bv_rand_axis();
         g_xinput_guide_button_supported = (n & 4) != 0;
         xinput_joypad_make_view(&g_xinput_states[port].view, pad);
         for (i = 0; i < ARRAY_SIZE(expected_buttons); i++)
            if (     (xinput_joypad.button(port, (uint16_t)i) != 0)
                  != ((pad->wButtons & expected_buttons[i]) != 0
                        && (i != 10 || g_xinput_guide_button_supported)))
               bad++;
         if (     (xinput_joypad.button(port, HAT_MAP(0, HAT_LEFT_MASK)) != 0)
               != ((pad->wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0))
            bad++;
         if (xinput_joypad.axis(port, AXIS_POS(5)) != pad->bRightTrigger * 32767 / 255)
            bad++;
      }
      else
      {
         struct dinput_joypad_data *pad = &g_pads[port];
         DIJOYSTATE2 report;
         memset(&report, 0, sizeof(report));
         pad->joypad = (LPDIRECTINPUTDEVICE8)(uintptr_t)1; /* never called through */
         for (i = 0; i < ARRAY_SIZE_RGB_BUTTONS; i++)
            report.rgbButtons[i] = (bv_rand() & 1) ? 0x80 : 0;
         for (i = 0; i < 4; i++)
            report.rgdwPOV[i] = povs[bv_rand() % (sizeof(povs) / sizeof(povs[0]))];
         report.lX  = bv_rand_axis();
         report.lRz = bv_rand_axis();
         dinput_pad_make_view(&pad->view, &report);
         for (i = 0; i < ARRAY_SIZE_RGB_BUTTONS; i++)
            if (     (xinput_joypad.button(port, (uint16_t)i) != 0)
                  != (report.rgbButtons[i] != 0))
               bad++;
         if (     (xinput_joypad.button(port, HAT_MAP(1, HAT_UP_MASK)) != 0)
               != (   report.rgdwPOV[1] == 0
                   || report.rgdwPOV[1] == 4500
                   || report.rgdwPOV[1] == 31500))
            bad++;
         if ((int16_t)(xinput_joypad.axis(port, AXIS_POS(5))
                  + xinput_joypad.axis(port, AXIS_NEG(5)))
               != (int16_t)report.lRz)
            bad++;
      }
      bad += bv_compare(&xinput_joypad, port);
      bad += bv_compare_view(&xinput_joypad, port);
   }

   /* a DirectInput pad that does not read holds nothing, its hats
    * centred rather than up */
   g_pads[2].view.hats = 0xFFFF;
   dinput_pad_release_state(&g_pads[2]);
   if (xinput_joypad.button(2, HAT_MAP(0, HAT_UP_MASK)))
      bad++;
   /* ports with nothing on them, and past the table */
   g_xinput_states[1].connected = false;
   g_pads[5].joypad             = NULL;
   if (     xinput_joypad.view(1) || xinput_joypad.view(5)
         || xinput_joypad.view(MAX_USERS) || xinput_joypad.button(MAX_USERS, 0))
      bad++;

   if (bad)
   {
      printf("FAIL xinput_hybrid_checked_test: %u disagreements\n", bad);
      return 1;
   }
   printf("PASS xinput_hybrid_checked_test: 4000 random pads; what the bridge"
         " would read is what the driver says\n");
   return 0;
}
