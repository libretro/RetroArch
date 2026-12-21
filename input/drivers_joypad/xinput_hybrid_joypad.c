/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2013-2015 - pinumbernumber
 *  Copyright (C) 2011-2020 - Daniel De Matteis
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

/* Support 360 controllers on Windows.
 * Said controllers do show under DInput but they have limitations in this mode;
 * The triggers are combined rather than separate and it is not possible to use
 * the guide button.
 *
 * Some wrappers for other controllers also simulate xinput (as it is easier to implement)
 * so this may be useful for those also.
 **/

/* Specialized version of xinput_joypad.c,
 * has both DirectInput and XInput codepaths */

/* TODO/FIXME - integrate dinput_joypad into this version */

#include <limits.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include <boolean.h>
#include <retro_inline.h>
#include <compat/strl.h>
#include <dynamic/dylib.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../config.def.h"

#include "../../tasks/tasks_internal.h"
#include "../input_driver.h"

#include "../../retroarch.h"

#include "../../verbosity.h"
#include "../common/input_ignore_devices.h"
#include "../common/win_pad_ident.h"

#include <queues/task_queue.h>

#include "dinput_joypad.h"
#include "../common/win_raw_device_list.h"

#ifndef __XINPUT_JOYPAD_H
#define __XINPUT_JOYPAD_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#if defined(__WINRT__)
#include <Xinput.h>
#endif

/* Check if the definitions do not already exist.
 * Official and mingw xinput headers have different include guards.
 * Windows 10 API version doesn't have an include guard at all and just uses #pragma once instead
 */
#if ((!_XINPUT_H_) && (!__WINE_XINPUT_H)) && !defined(__WINRT__) && !defined(_XBOX)

#define XINPUT_GAMEPAD_DPAD_UP          0x0001
#define XINPUT_GAMEPAD_DPAD_DOWN        0x0002
#define XINPUT_GAMEPAD_DPAD_LEFT        0x0004
#define XINPUT_GAMEPAD_DPAD_RIGHT       0x0008
#define XINPUT_GAMEPAD_START            0x0010
#define XINPUT_GAMEPAD_BACK             0x0020
#define XINPUT_GAMEPAD_LEFT_THUMB       0x0040
#define XINPUT_GAMEPAD_RIGHT_THUMB      0x0080
#define XINPUT_GAMEPAD_LEFT_SHOULDER    0x0100
#define XINPUT_GAMEPAD_RIGHT_SHOULDER   0x0200
#define XINPUT_GAMEPAD_A                0x1000
#define XINPUT_GAMEPAD_B                0x2000
#define XINPUT_GAMEPAD_X                0x4000
#define XINPUT_GAMEPAD_Y                0x8000

typedef struct
{
   uint16_t wButtons;
   uint8_t  bLeftTrigger;
   uint8_t  bRightTrigger;
   int16_t  sThumbLX;
   int16_t  sThumbLY;
   int16_t  sThumbRX;
   int16_t  sThumbRY;
} XINPUT_GAMEPAD;

typedef struct
{
   uint32_t       dwPacketNumber;
   XINPUT_GAMEPAD Gamepad;
} XINPUT_STATE;

typedef struct
{
   uint16_t wLeftMotorSpeed;
   uint16_t wRightMotorSpeed;
} XINPUT_VIBRATION;

#endif

/* Guide constant is not officially documented. */
#define XINPUT_GAMEPAD_GUIDE 0x0400

#ifndef ERROR_DEVICE_NOT_CONNECTED
#define ERROR_DEVICE_NOT_CONNECTED 1167
#endif

#endif

/* Due to 360 pads showing up under both XInput and DirectInput,
 * and since we are going to have to pass through unhandled
 * joypad numbers to DirectInput, a slightly ugly
 * hack is required here. dinput_joypad_init will fill this.
 *
 * For each pad index, the appropriate entry will be set to -1 if it is not
 * a 360 pad, or the correct XInput user number (0..3 inclusive) if it is.
 */
typedef struct
{
   /* The pad as the poll left it, lent to the readers (input_pad_view.h):
    * the buttons by their index, the d-pad as hat 0, axes 0-3 the
    * sticks and 4 and 5 the triggers */
   input_pad_view_t view;
   bool         connected;
} xinput_joypad_state;

/* TODO/FIXME - static globals */
static int g_xinput_pad_indexes[MAX_USERS];
static bool g_xinput_block_pads             = false;
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
/* For xinput1_n.dll */
static dylib_t g_xinput_dll                 = NULL;
#endif
/* Function pointer, to be assigned with dylib_proc */
typedef uint32_t (__stdcall *XInputGetStateEx_t)(uint32_t, XINPUT_STATE*);
typedef uint32_t (__stdcall *XInputSetState_t)(uint32_t, XINPUT_VIBRATION*);
/* Guide button may or may not be available */
static bool g_xinput_guide_button_supported = false;
static unsigned g_xinput_num_buttons        = 0;
static XInputSetState_t g_XInputSetState;
static XInputGetStateEx_t g_XInputGetStateEx;
#ifdef _XBOX1
static XINPUT_FEEDBACK     g_xinput_rumble_states[4];
#else
static XINPUT_VIBRATION    g_xinput_rumble_states[4];
#endif
static xinput_joypad_state g_xinput_states[4];
static bool xinput_active_port[4] = {0};

/* the rumble writer, shared with the plain XInput driver */
#include "xinput_rumble_writer.h"

static unsigned xinput_hotplug_index = 0;
static unsigned xinput_poll_counter = 0;

/* Buttons are provided by XInput as bits of a uint16.
 * Map from rarch button index (0..10) to a mask to
 * bitwise-& the buttons against.
 * dpad is handled separately. */
static const uint16_t button_index_to_bitmap_code[] =  {
   XINPUT_GAMEPAD_A,
   XINPUT_GAMEPAD_B,
   XINPUT_GAMEPAD_X,
   XINPUT_GAMEPAD_Y,
   XINPUT_GAMEPAD_LEFT_SHOULDER,
   XINPUT_GAMEPAD_RIGHT_SHOULDER,
   XINPUT_GAMEPAD_START,
   XINPUT_GAMEPAD_BACK,
   XINPUT_GAMEPAD_LEFT_THUMB,
   XINPUT_GAMEPAD_RIGHT_THUMB
#ifndef _XBOX
   ,
   XINPUT_GAMEPAD_GUIDE
#endif
};

#ifndef __DINPUT_JOYPAD_INL_H
#define __DINPUT_JOYPAD_INL_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#include <windowsx.h>
#include <dinput.h>
#include <mmsystem.h>

/* Forward declarations. g_pads, g_joypad_cnt, g_dinput_joypad_ctx,
 * g_dinput_enum_inflight and the enumeration job come from
 * dinput_joypad.h. */
extern LPDIRECTINPUT8 g_dinput_ctx;

void dinput_destroy_context(void);
bool dinput_init_context(void);

static void dinput_create_rumble_effects(struct dinput_joypad_data *pad,
      LPDIRECTINPUTDEVICE8 dev)
{
   /* Store rumble parameters in the pad struct so that rumble_props pointers
    * remain valid for the lifetime of the pad (fixes dangling-pointer UB). */
   pad->rumble_force.lMagnitude  = 0;
   pad->rumble_direction         = 0;
   pad->rumble_axis              = DIJOFS_X;

   pad->rumble_envelope.dwSize        = sizeof(DIENVELOPE);
   pad->rumble_envelope.dwAttackLevel  = 5000;
   pad->rumble_envelope.dwAttackTime   = 250000;
   pad->rumble_envelope.dwFadeLevel    = 0;
   pad->rumble_envelope.dwFadeTime     = 250000;

   pad->rumble_props.dwSize                  = sizeof(DIEFFECT);
   pad->rumble_props.dwFlags                 = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
   pad->rumble_props.dwDuration              = INFINITE;
   pad->rumble_props.dwStartDelay            = 0;
   pad->rumble_props.dwTriggerButton         = DIEB_NOTRIGGER;
   pad->rumble_props.dwTriggerRepeatInterval = 0;
   pad->rumble_props.cAxes                   = 1;
   pad->rumble_props.rgdwAxes                = &pad->rumble_axis;
   pad->rumble_props.rglDirection            = &pad->rumble_direction;
   pad->rumble_props.lpEnvelope              = &pad->rumble_envelope;
   pad->rumble_props.cbTypeSpecificParams    = sizeof(DICONSTANTFORCE);
   pad->rumble_props.lpvTypeSpecificParams   = &pad->rumble_force;
   pad->rumble_props.dwGain                  = 0;

   /* --- strong motor (X axis) --- */
#ifdef __cplusplus
   if (IDirectInputDevice8_CreateEffect(dev, GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[0], NULL) != DI_OK)
#else
   if (IDirectInputDevice8_CreateEffect(dev, &GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[0], NULL) != DI_OK)
#endif
      pad->rumble_iface[0] = NULL;

   /* --- weak motor (Y axis) --- */
   pad->rumble_axis = DIJOFS_Y;
#ifdef __cplusplus
   if (IDirectInputDevice8_CreateEffect(dev, GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[1], NULL) != DI_OK)
#else
   if (IDirectInputDevice8_CreateEffect(dev, &GUID_ConstantForce,
         &pad->rumble_props, &pad->rumble_iface[1], NULL) != DI_OK)
#endif
      pad->rumble_iface[1] = NULL;
}

static BOOL CALLBACK enum_axes_cb(
      const DIDEVICEOBJECTINSTANCE *inst, void *p)
{
   DIPROPRANGE          range;
   LPDIRECTINPUTDEVICE8 joypad = (LPDIRECTINPUTDEVICE8)p;

   range.diph.dwSize       = sizeof(DIPROPRANGE);
   range.diph.dwHeaderSize = sizeof(DIPROPHEADER);
   range.diph.dwHow        = DIPH_BYID;
   range.diph.dwObj        = inst->dwType;
   range.lMin              = -0x7fff;
   range.lMax              =  0x7fff;

   IDirectInputDevice8_SetProperty(joypad, DIPROP_RANGE, &range.diph);
   return DIENUM_CONTINUE;
}

/* The DirectInput pad on @port's view; NULL with none there */
static const input_pad_view_t *dinput_joypad_view(unsigned port)
{
   if (port >= MAX_USERS || !g_pads[port].joypad)
      return NULL;
   return &g_pads[port].view;
}

static bool dinput_joypad_query_pad(unsigned port)
{
   return port < MAX_USERS && g_pads[port].joypad;
}

static bool dinput_joypad_set_rumble(unsigned port,
      enum retro_rumble_effect type, uint16_t strength)
{
   /* RETRO_RUMBLE_STRONG == 0, RETRO_RUMBLE_WEAK == 1 — map directly */
   int iface_idx = (type == RETRO_RUMBLE_STRONG) ? 0 : 1;

   if (port >= g_joypad_cnt || !g_pads[port].rumble_iface[iface_idx])
      return false;

   if (strength)
   {
      /* Integer approximation: avoids float/double entirely.
       * strength in [0, 65535], DI_FFNOMINALMAX = 10000.
       * Result fits in DWORD. */
      g_pads[port].rumble_props.dwGain =
            (DWORD)(((unsigned)strength * (unsigned)DI_FFNOMINALMAX) / 65535u);
      IDirectInputEffect_SetParameters(g_pads[port].rumble_iface[iface_idx],
            &g_pads[port].rumble_props, DIEP_GAIN | DIEP_START);
   }
   else
      IDirectInputEffect_Stop(g_pads[port].rumble_iface[iface_idx]);

   return true;
}

static bool dinput_joypad_ctx_create(void)
{
   if (!g_dinput_joypad_ctx)
   {
#ifdef __cplusplus
      if (!(SUCCEEDED(DirectInput8Create(
                     GetModuleHandle(NULL), DIRECTINPUT_VERSION,
                     IID_IDirectInput8,
                     (void**)&g_dinput_joypad_ctx, NULL))))
#else
      if (!(SUCCEEDED(DirectInput8Create(
                     GetModuleHandle(NULL), DIRECTINPUT_VERSION,
                     &IID_IDirectInput8,
                     (void**)&g_dinput_joypad_ctx, NULL))))
#endif
         return false;
   }
   return true;
}

static void dinput_joypad_destroy(void)
{
   unsigned i;

   /* An enumeration still walking the device tree is let go rather
    * than joined: it fills its own job, not g_pads[], and releases
    * what it found when it ends. Nothing here waits on it. */
   dinput_enum_job_abandon();

   /* No input_config_clear_device_name() here. Disconnects are
    * announced from poll() - joypad_driver_reinit() runs it once
    * more before destroy() for exactly that - and
    * input_autoconfigure_disconnect() clears the whole port record.
    * Clearing just the name here left vid, pid and the
    * autoconfigured flag behind, and blanked the field that
    * input_autoconfigure_connect_ex() compares against to suppress
    * a repeat 'configured in port' notification. No other joypad
    * driver does this. */
   for (i = 0; i < MAX_USERS; i++)
      dinput_pad_release(&g_pads[i]);

   g_joypad_cnt = 0;

   if (g_dinput_joypad_ctx)
   {
      IDirectInput8_Release(g_dinput_joypad_ctx);
      g_dinput_joypad_ctx = NULL;
   }
}

static const char *dinput_joypad_name(unsigned port)
{
   if (port < MAX_USERS)
      return g_pads[port].joy_name;
   return NULL;
}

#endif /* __DINPUT_JOYPAD_INL_H */

#ifndef __XINPUT_JOYPAD_INL_H
#define __XINPUT_JOYPAD_INL_H

#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
static bool load_xinput_dll(void)
{
   const char *version = "1.4";
   /* Find the correct path to load the DLL from.
    * Usually this will be from the system directory,
    * but occasionally a user may wish to use a third-party
    * wrapper DLL (such as x360ce); support these by checking
    * the working directory first.
    *
    * No need to check for existence as we will be checking dylib_load's
    * success anyway.
    */

   g_xinput_dll = dylib_load("xinput1_4.dll");
   if (!g_xinput_dll)
   {
      g_xinput_dll = dylib_load("xinput1_3.dll");
      version = "1.3";
   }

   if (!g_xinput_dll)
   {
      RARCH_ERR("[XInput] Failed to load XInput. Ensure DirectX and controller drivers are up to date.\n");
      return false;
   }

   RARCH_LOG("[XInput] Found XInput v%s.\n", version);
   return true;
}
#endif

static void xinput_joypad_make_view(input_pad_view_t *v,
      const XINPUT_GAMEPAD *pad)
{
   unsigned i;
   uint32_t bits = 0;

   for (i = 0; i < g_xinput_num_buttons; i++)
      if (pad->wButtons & button_index_to_bitmap_code[i])
         bits |= (1u << i);
   v->buttons.data[0] = bits;
   v->hats            = (uint16_t)(
           ((pad->wButtons & XINPUT_GAMEPAD_DPAD_UP)    ? 1 : 0)
         | ((pad->wButtons & XINPUT_GAMEPAD_DPAD_DOWN)  ? 2 : 0)
         | ((pad->wButtons & XINPUT_GAMEPAD_DPAD_LEFT)  ? 4 : 0)
         | ((pad->wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) ? 8 : 0));
   v->axes[0]         = (pad->sThumbLX == -32768) ? -32767 : pad->sThumbLX;
   v->axes[1]         = (pad->sThumbLY == -32768) ? -32767 : pad->sThumbLY;
   v->axes[2]         = (pad->sThumbRX == -32768) ? -32767 : pad->sThumbRX;
   v->axes[3]         = (pad->sThumbRY == -32768) ? -32767 : pad->sThumbRY;
   /* a trigger, 0 to 255, as 0 to 32767 */
   v->axes[4]         = (int16_t)(pad->bLeftTrigger  * 32767 / 255);
   v->axes[5]         = (int16_t)(pad->bRightTrigger * 32767 / 255);
}

#endif

/* Each enumeration owns its HID snapshot. Only unfamiliar product
 * GUIDs need it, and only matching VID/PID pairs need a path query. */
typedef struct
{
   HANDLE hDevice;
   LONG   vidpid;
   int8_t is_ig;   /* -1 = not yet checked, 0 = no, 1 = yes */
} dinput_hid_dev_cache_entry_t;

#define DINPUT_LOCAL_DEVICES 32
#define DINPUT_HID_CACHE_PENDING UINT_MAX

static void dinput_hid_dev_cache_build(struct dinput_enum_job *job,
      dinput_hid_dev_cache_entry_t *local_hid)
{
   RAWINPUTDEVICELIST local_raw[DINPUT_LOCAL_DEVICES];
   PRAWINPUTDEVICELIST raw_devs;
   dinput_hid_dev_cache_entry_t *hid = local_hid;
   UINT num_raw_devs;
   unsigned i;

   job->hid_cache     = NULL;
   job->hid_cache_cnt = 0;

   raw_devs = win_raw_device_list_read(local_raw, ARRAY_SIZE(local_raw),
         &num_raw_devs);
   if (!raw_devs)
      return;
   if (!num_raw_devs)
      goto done;
   if (num_raw_devs > DINPUT_LOCAL_DEVICES)
   {
      /* Compact the heap list in place when each output fits in one
       * consumed record. The snapshot then owns it until cache_free. */
      if (raw_devs != local_raw && sizeof(*hid) <= sizeof(*raw_devs))
         hid = (dinput_hid_dev_cache_entry_t*)raw_devs;
      else
      {
         /* The raw list also includes keyboards and mice. Only HID
          * devices need space in the separate cache. */
         unsigned hid_count = 0;
         for (i = 0; i < num_raw_devs; i++)
            if (raw_devs[i].dwType == RIM_TYPEHID)
               hid_count++;

         if (hid_count > DINPUT_LOCAL_DEVICES)
         {
            if (hid_count > (size_t)-1 / sizeof(*hid))
               goto done;
            if (!(hid = (dinput_hid_dev_cache_entry_t*)
                     malloc(hid_count * sizeof(*hid))))
               goto done;
         }
      }
   }

   for (i = 0; i < num_raw_devs; i++)
   {
      HANDLE raw_handle = raw_devs[i].hDevice;
      RID_DEVICE_INFO rdi;
      UINT rdi_size = sizeof(rdi);

      rdi.cbSize    = rdi_size;

      if (   (raw_devs[i].dwType == RIM_TYPEHID)
          && (GetRawInputDeviceInfoA(raw_handle,
              RIDI_DEVICEINFO, &rdi, &rdi_size) != ((UINT)-1)))
      {
         dinput_hid_dev_cache_entry_t *e = &hid[job->hid_cache_cnt++];
         e->hDevice = raw_handle;
         e->vidpid  = MAKELONG(rdi.hid.dwVendorId, rdi.hid.dwProductId);
         e->is_ig   = -1;
      }
   }

   job->hid_cache = hid;
done:
   if (raw_devs != local_raw && (void*)raw_devs != job->hid_cache)
      free(raw_devs);
}

static void dinput_hid_dev_cache_free(struct dinput_enum_job *job,
      dinput_hid_dev_cache_entry_t *local_hid)
{
   if (job->hid_cache != local_hid)
      free(job->hid_cache);
   job->hid_cache     = NULL;
   job->hid_cache_cnt = 0;
}

/* Lazily resolves and memoizes whether the device ID of a cached
 * HID device contains "IG_", in either case (the XInput marker; this
 * information can not be found from DirectInput). */
static bool dinput_hid_dev_cache_is_ig(dinput_hid_dev_cache_entry_t *e)
{
   char path[MAX_PATH];
   char *dev_name = path;
   UINT capacity  = sizeof(path);
   UINT name_size = capacity;
   UINT result;

   if (e->is_ig >= 0)
      return (e->is_ig == 1);

   e->is_ig = 0;
   result = GetRawInputDeviceInfoA(e->hDevice, RIDI_DEVICENAME,
         dev_name, &name_size);
   if (result == (UINT)-1)
   {
      /* Device paths can exceed MAX_PATH. Ask for the full size
       * independently of the size left by a failed read. */
      name_size = 0;
      if (GetRawInputDeviceInfoA(e->hDevice, RIDI_DEVICENAME,
               NULL, &name_size) == (UINT)-1 || name_size <= capacity)
         return false;
      capacity = name_size;
      if (!(dev_name = (char*)malloc(capacity)))
         return false;
      result = GetRawInputDeviceInfoA(e->hDevice, RIDI_DEVICENAME,
            dev_name, &name_size);
   }

   if (result && result != (UINT)-1)
   {
      dev_name[capacity - 1] = '\0';
      e->is_ig = win_pad_path_is_xinput(dev_name);
   }
   if (dev_name != path)
      free(dev_name);
   return (e->is_ig == 1);
}

/* Based on SDL2's implementation. */
static bool guid_is_xinput_device(struct dinput_enum_job *job,
      const GUID* product_guid)
{
   static const GUID common_xinput_guids[] = {
      {MAKELONG(0x28DE, 0x11FF),0x0000,0x0000,{0x00,0x00,0x50,0x49,0x44,0x56,0x49,0x44}}, /* Valve streaming pad */
      {MAKELONG(0x045E, 0x02A1),0x0000,0x0000,{0x00,0x00,0x50,0x49,0x44,0x56,0x49,0x44}}, /* Wired 360 pad */
      {MAKELONG(0x045E, 0x028E),0x0000,0x0000,{0x00,0x00,0x50,0x49,0x44,0x56,0x49,0x44}}  /* wireless 360 pad */
   };
   size_t i;

   /* Check for well known XInput device GUIDs,
    * thereby removing the need for the IG_ check.
    * This lets us skip RAWINPUT for popular devices.
    *
    * Also, we need to do this for the Valve Streaming Gamepad
    * because it's virtualized and doesn't show up in the device list.  */

   for (i = 0; i < ARRAY_SIZE(common_xinput_guids); ++i)
   {
      if (memcmp(product_guid,
               &common_xinput_guids[i], sizeof(GUID)) == 0)
         return true;
   }

   /* Building clears the pending count even on failure, so an empty
    * or unavailable list is queried only once per enumeration. */
   if (job->hid_cache_cnt == DINPUT_HID_CACHE_PENDING)
      dinput_hid_dev_cache_build(job,
            (dinput_hid_dev_cache_entry_t*)job->hid_cache);

   for (i = 0; i < job->hid_cache_cnt; i++)
   {
      dinput_hid_dev_cache_entry_t *e =
         &((dinput_hid_dev_cache_entry_t*)job->hid_cache)[i];
      if (e->vidpid != (LONG)product_guid->Data1)
         continue;
      if (dinput_hid_dev_cache_is_ig(e))
         return true;
   }

   return false;
}

static BOOL CALLBACK enum_joypad_cb_hybrid(
      const DIDEVICEINSTANCE *inst, void *p)
{
   /* Runs on the task queue. Fills the job only, from the XInput
    * snapshot the job took at init; the main thread sees none of it
    * until the job's callback moves it over. */
   struct dinput_enum_job *job    = (struct dinput_enum_job*)p;
   LPDIRECTINPUTDEVICE8 dev       = NULL;
   struct dinput_joypad_data *pad = NULL;
   unsigned idx;

   if (retro_atomic_load_acquire_int(&job->abandoned) || job->cnt == MAX_USERS)
      return DIENUM_STOP;

   idx = job->cnt;
   pad = &job->pads[idx];
   pad->vid = inst->guidProduct.Data1 & 0xFFFF;
   pad->pid = inst->guidProduct.Data1 >> 16;

   /* XInput supplies both state and rumble. Only the identity from
    * DirectInput enumeration is needed for a mapped controller. */
   if (     job->block_xinput
         && job->next_xuser < ARRAY_SIZE(job->xinput_connected)
         && guid_is_xinput_device(job, &inst->guidProduct))
   {
      while (job->next_xuser < ARRAY_SIZE(job->xinput_connected)
            && !job->xinput_connected[job->next_xuser])
         job->next_xuser++;
      if (job->next_xuser < ARRAY_SIZE(job->xinput_connected))
      {
         job->xuser[idx] = (int)job->next_xuser++;
         goto enum_iteration_done;
      }
   }

#ifdef __cplusplus
   if (FAILED(IDirectInput8_CreateDevice(
               job->ctx, inst->guidInstance, &dev, NULL)))
#else
   if (FAILED(IDirectInput8_CreateDevice(
               job->ctx, &inst->guidInstance, &dev, NULL)))
#endif
      return DIENUM_CONTINUE;

   /* Another program reads it and stands in for it (Steam Input), or
    * a pad already listed, on its other link */
   pad->link_addr = dinput_pad_link_addr(dev, pad->vid, pad->pid);
   if (     input_device_ignored((uint16_t)pad->vid, (uint16_t)pad->pid)
         || dinput_pad_is_link(job->pads, job->cnt, pad->link_addr))
   {
      IDirectInputDevice8_Release(dev);
      memset(pad, 0, sizeof(*pad));
      return DIENUM_CONTINUE;
   }

   /* Set data format to simple joystick */
   IDirectInputDevice8_SetDataFormat(dev, &c_dfDIJoystick2);
   IDirectInputDevice8_SetCooperativeLevel(dev, job->hwnd,
         DISCL_EXCLUSIVE | DISCL_BACKGROUND);

   IDirectInputDevice8_EnumObjects(dev, enum_axes_cb,
         dev, DIDFT_ABSAXIS);

   dinput_create_rumble_effects(pad, dev);

enum_iteration_done:
   /* Only accepted pads outlive the enumeration callback. */
   dinput_pad_copy_names(pad, inst);
   pad->joypad = dev;
   job->cnt++;
   return DIENUM_CONTINUE;
}

static void dinput_enum_hybrid_run(struct dinput_enum_job *job)
{
   /* EnumDevices calls back synchronously, so the first lookup can
    * borrow this storage until the walk returns. */
   dinput_hid_dev_cache_entry_t local_hid[DINPUT_LOCAL_DEVICES];
   job->hid_cache     = local_hid;
   job->hid_cache_cnt = DINPUT_HID_CACHE_PENDING;

   IDirectInput8_EnumDevices(job->ctx, DI8DEVCLASS_GAMECTRL,
         enum_joypad_cb_hybrid, job, DIEDFL_ATTACHEDONLY);

   dinput_hid_dev_cache_free(job, local_hid);
}

/* Main thread: fire autoconfiguration for the published pads (both
 * the dinput-handled ones and the XInput-blocked ones), mark the
 * active XInput ports, then flag the enumeration as complete for
 * waiters. */
static void dinput_enum_hybrid_autoconf_flush(void)
{
   unsigned i;

   for (i = 0; i < g_joypad_cnt; i++)
   {
      int xuser = g_xinput_pad_indexes[i];

      if (xuser < 0 && !g_pads[i].joypad)
         continue;

      if (xuser > -1)
      {
         input_autoconfigure_connect(
               g_pads[i].joy_name,
               NULL, NULL,
               xinput_joypad.ident,
               i,
               g_pads[i].vid,
               g_pads[i].pid);

         if (xuser < 4)
            xinput_active_port[xuser] = true;
      }
      else
         input_autoconfigure_connect(
               g_pads[i].joy_name,
               g_pads[i].joy_friendly_name,
               NULL,
               dinput_joypad.ident,
               i,
               g_pads[i].vid,
               g_pads[i].pid);
   }
}

static void dinput_enum_hybrid_done(struct dinput_enum_job *job)
{
   unsigned i;
   memcpy(g_xinput_pad_indexes, job->xuser, sizeof(g_xinput_pad_indexes));
   for (i = 0; i < g_joypad_cnt; i++)
      if (g_xinput_pad_indexes[i] < 0)
         dinput_pad_report_rumble(i, &g_pads[i]);
   dinput_enum_hybrid_autoconf_flush();
}

static void dinput_joypad_init_hybrid(void *data)
{
   int i;
   struct dinput_enum_job *job = NULL;

   memset(g_pads, 0, sizeof(g_pads));
   g_joypad_cnt = 0;

   if (!(job = dinput_enum_job_new()))
   {
      RARCH_ERR("[XInput] Could not allocate pad enumeration.\n");
      return;
   }

   for (i = 0; i < 4; ++i)
      job->xinput_connected[i] = g_xinput_states[i].connected;
   job->block_xinput = g_xinput_block_pads;

   dinput_enum_job_start(job, dinput_enum_hybrid_run,
         dinput_enum_hybrid_done);
}

#define PAD_INDEX_TO_XUSER_INDEX(pad) (g_xinput_pad_indexes[(pad)])

static const char *xinput_joypad_name(unsigned pad)
{
   /* On platforms with dinput support, we are able
    * to get a name from the device itself */
   if (pad >= g_joypad_cnt && pad < MAX_USERS && g_xinput_pad_indexes[pad] >= 0)
      return "XInput Controller";
   return dinput_joypad_name(pad);
}

static void *xinput_joypad_init(void *data)
{
   int i;
   XINPUT_STATE dummy_state;

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
   if (!g_xinput_dll)
      if (!load_xinput_dll())
         goto error;

   /* If we get here then an xinput DLL is correctly loaded.
    * First try to load ordinal 100 (XInputGetStateEx).
    */
   g_XInputGetStateEx = (XInputGetStateEx_t)dylib_proc(
         g_xinput_dll, (const char*)100);
#elif defined(__WINRT__)
   /* XInputGetStateEx is not available on WinRT */
   g_XInputGetStateEx = NULL;
#else
   g_XInputGetStateEx = (XInputGetStateEx_t)XInputGetStateEx;
#endif
   g_xinput_guide_button_supported = true;

   if (!g_XInputGetStateEx)
   {
      /* no ordinal 100. (Presumably a wrapper.) Load the ordinary
       * XInputGetState, at the cost of losing guide button support.
       */
      g_xinput_guide_button_supported = false;
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
      g_XInputGetStateEx = (XInputGetStateEx_t)dylib_proc(
            g_xinput_dll, "XInputGetState");
#else
      g_XInputGetStateEx = (XInputGetStateEx_t)XInputGetState;
#endif

      if (!g_XInputGetStateEx)
      {
         RARCH_ERR("[XInput] Failed to init: DLL is invalid or corrupt.\n");
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
         dylib_close(g_xinput_dll);
#endif
         /* DLL was loaded but did not contain the correct function. */
         goto error;
      }
      RARCH_WARN("[XInput] No guide button support.\n");
   }

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
   g_XInputSetState = (XInputSetState_t)dylib_proc(
         g_xinput_dll, "XInputSetState");
#else
   g_XInputSetState = (XInputSetState_t)XInputSetState;
#endif
   if (!g_XInputSetState)
   {
      RARCH_ERR("[XInput] Failed to init: DLL is invalid or corrupt.\n");
#if defined(HAVE_DYLIB) && !defined(__WINRT__)
      dylib_close(g_xinput_dll);
#endif
      goto error; /* DLL was loaded but did not contain the correct function. */
   }

   /* Zero out the states. */
   for (i = 0; i < 4; ++i)
   {
      memset(&g_xinput_states[i].view, 0, sizeof(g_xinput_states[i].view));
      g_xinput_states[i].connected                    =
         !(g_XInputGetStateEx(i, &dummy_state) == ERROR_DEVICE_NOT_CONNECTED);
   }

   for (i = 0; i < MAX_USERS; ++i)
      g_xinput_pad_indexes[i] = -1;
   for (i = 0; i < 4; ++i)
      xinput_active_port[i] = false;

   if (  (!g_xinput_states[0].connected) &&
         (!g_xinput_states[1].connected) &&
         (!g_xinput_states[2].connected) &&
         (!g_xinput_states[3].connected))
#ifdef __WINRT__
      goto succeeded;
#else
      goto error;
#endif

   g_xinput_block_pads = true;

   /* We're going to have to be buddies with dinput if we want to be able
    * to use XInput and non-XInput controllers together. This creates
    * the joypad-owned DirectInput context (separate from the shared
    * keyboard/mouse context); creation is cheap and stays
    * synchronous so a failure still selects the fallback driver
    * exactly as before. */
   if (!dinput_joypad_ctx_create())
   {
      g_xinput_block_pads = false;
      goto error;
   }

   /* Pad enumeration - the actual stall vector - runs on the task
    * queue; autoconfiguration and XInput active-port marking happen
    * in its main-thread callback once the pads are published. */
   dinput_joypad_init_hybrid(data);

#ifdef __WINRT__
succeeded:
#endif
   /* non-hat button. */
   g_xinput_num_buttons = g_xinput_guide_button_supported ? 11 : 10;

#ifdef XINPUT_RUMBLE_THREAD
   xinput_rumble_start();
#endif

   return (void*)-1;

error:
   /* non-hat button. */
   g_xinput_num_buttons = g_xinput_guide_button_supported ? 11 : 10;

   return NULL;
}

static bool xinput_joypad_query_pad(unsigned pad)
{
   int xuser = PAD_INDEX_TO_XUSER_INDEX(pad);
   if (xuser > -1)
      return g_xinput_states[xuser].connected;
   return dinput_joypad_query_pad(pad);
}

/* The pad on @port's view: an XInput pad's or a DirectInput one's,
 * read in the poll alone and the same until the next; NULL with none */
static const input_pad_view_t *xinput_joypad_view(unsigned port)
{
   int xuser;
   if (port >= MAX_USERS)
      return NULL;
   xuser = PAD_INDEX_TO_XUSER_INDEX(port);
   if (xuser == -1)
      return dinput_joypad_view(port);
   return g_xinput_states[xuser].connected
      ? &g_xinput_states[xuser].view : NULL;
}

static int32_t xinput_joypad_button(unsigned port, uint16_t joykey)
{
   const input_pad_view_t *v = xinput_joypad_view(port);
   return v ? input_pad_view_button(v, joykey) : 0;
}

static void xinput_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   const input_pad_view_t *v = xinput_joypad_view(port);
   if (v)
      *state = v->buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t xinput_joypad_axis(unsigned port, uint32_t joyaxis)
{
   const input_pad_view_t *v = xinput_joypad_view(port);
   return v ? input_pad_view_axis(v, joyaxis) : 0;
}

static int16_t xinput_joypad_state_func(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   const input_pad_view_t *v = xinput_joypad_view(joypad_info->joy_idx);
   return v ? input_pad_view_state(v, joypad_info, joykeys, joyaxes) : 0;
}

/* DirectInput enumerates all pads, so its port can differ from the
 * XInput user when both kinds of controller are attached. */
static unsigned xinput_hybrid_port(unsigned xuser)
{
   unsigned port;
   for (port = 0; port < MAX_USERS; port++)
      if (g_xinput_pad_indexes[port] == (int)xuser)
         return port;
   return MAX_USERS;
}

static void xinput_joypad_poll(void)
{
   unsigned i;
   unsigned probe_port = 4;
   bool scan_all = false;

   dinput_enum_job_poll();

#ifdef __WINRT__
   scan_all = !g_dinput_enum_inflight;
   for (i = 0; i < 4; i++)
      if (xinput_active_port[i])
         scan_all = false;
#endif

   /* Wait for enumeration to publish the initial port assignments. */
   if (!g_dinput_enum_inflight && ++xinput_poll_counter >= 15)
   {
      xinput_poll_counter = 0;
      /* Spend the probe on an idle slot. Live pads already get a read. */
      for (i = 0; i < 4; i++)
      {
         unsigned slot = xinput_hotplug_index;
         xinput_hotplug_index = (slot + 1) % 4;
         if (!xinput_active_port[slot])
         {
            probe_port = slot;
            break;
         }
      }
   }

   for (i = 0; i < 4; i++)
   {
      DWORD status;
      XINPUT_STATE tmp_xstate;
      xinput_joypad_state *state = &g_xinput_states[i];

      if (!xinput_active_port[i] && i != probe_port && !scan_all)
         continue;

      status = g_XInputGetStateEx(i, &tmp_xstate);
      if (status == ERROR_SUCCESS)
      {
         xinput_joypad_make_view(&state->view, &tmp_xstate.Gamepad);
         state->connected = true;
         if (!xinput_active_port[i])
         {
            unsigned port = xinput_hybrid_port(i);
            /* A pad first seen after enumeration needs its own free port. */
            if (port == MAX_USERS)
            {
               for (port = g_joypad_cnt; port < MAX_USERS; port++)
                  if (g_xinput_pad_indexes[port] < 0)
                     break;
               if (port == MAX_USERS)
                  continue;
               g_xinput_pad_indexes[port] = (int)i;
            }
            xinput_active_port[i] = true;
            input_autoconfigure_connect(xinput_joypad_name(port),
                  NULL, NULL, xinput_joypad.ident, port,
                  port < g_joypad_cnt ? g_pads[port].vid : 0,
                  port < g_joypad_cnt ? g_pads[port].pid : 0);
         }
      }
      else if (xinput_active_port[i])
      {
         /* A transient error releases controls without removing the pad. */
         memset(&state->view, 0, sizeof(state->view));
         if (status == ERROR_DEVICE_NOT_CONNECTED)
         {
            unsigned port = xinput_hybrid_port(i);
            state->connected = false;
            xinput_active_port[i] = false;
            if (port < MAX_USERS)
            {
               input_autoconfigure_disconnect(port, xinput_joypad_name(port));
               if (port >= g_joypad_cnt)
                  g_xinput_pad_indexes[port] = -1;
            }
         }
      }
   }

   for (i = 0; i < MAX_USERS; i++)
   {
      HRESULT ret;
      struct dinput_joypad_data *pad  = &g_pads[i];
      bool                    polled  = g_xinput_pad_indexes[i] < 0;
      if (!polled || !pad || !pad->joypad)
         continue;

      /* nothing held, hats centred, unless the pad reads */
      dinput_pad_release_state(pad);

      /* If this fails, something *really* bad must have happened. */
      if (FAILED(IDirectInputDevice8_Poll(pad->joypad)))
         if (
                  FAILED(IDirectInputDevice8_Acquire(pad->joypad))
               || FAILED(IDirectInputDevice8_Poll(pad->joypad))
            )
            continue;

      ret = IDirectInputDevice8_GetDeviceState(pad->joypad,
            sizeof(DIJOYSTATE2), &pad->joy_state);

      if (ret == DIERR_INPUTLOST || ret == DIERR_NOTACQUIRED)
      {
         dinput_pad_release_state(pad);
         input_autoconfigure_disconnect(i, g_pads[i].joy_friendly_name);
      }
      else
         dinput_pad_make_view(pad);
   }
}

static bool xinput_joypad_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   XINPUT_VIBRATION *state, prev;
   int xuser = PAD_INDEX_TO_XUSER_INDEX(pad);

   if (xuser == -1)
      return dinput_joypad_set_rumble(pad, effect, strength);

   state = &g_xinput_rumble_states[xuser];
   prev  = *state;

   /* Consider the low frequency (left) motor the "strong" one. */
   if (effect == RETRO_RUMBLE_STRONG)
      state->wLeftMotorSpeed  = strength;
   else if (effect == RETRO_RUMBLE_WEAK)
      state->wRightMotorSpeed = strength;

   /* Rumble state unchanged? */
   if (   (state->wLeftMotorSpeed  == prev.wLeftMotorSpeed)
       && (state->wRightMotorSpeed == prev.wRightMotorSpeed))
      return true;

#ifdef XINPUT_RUMBLE_THREAD
   /* noted here, written by the rumble writer */
   if (xinput_rumble_writer)
   {
      retro_atomic_store_release_int(&xinput_rumble_want[xuser],
            (int)(((uint32_t)state->wLeftMotorSpeed << 16)
               | state->wRightMotorSpeed));
      input_output_writer_wake(xinput_rumble_writer);
      return g_XInputSetState != NULL;
   }
#endif

   return g_XInputSetState && (g_XInputSetState(xuser, state) == ERROR_SUCCESS);
}

static void xinput_joypad_destroy(void)
{
   int i;

#ifdef XINPUT_RUMBLE_THREAD
   /* before the function it calls is let go of */
   xinput_rumble_stop();
#endif

   for (i = 0; i < 4; ++i)
   {
      memset(&g_xinput_states[i].view, 0, sizeof(g_xinput_states[i].view));
      g_xinput_states[i].connected                    = false;
   }

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
   dylib_close(g_xinput_dll);

   g_xinput_dll        = NULL;
#endif
   g_XInputGetStateEx  = NULL;
   g_XInputSetState    = NULL;

   dinput_joypad_destroy();

   g_xinput_block_pads = false;
}

input_device_driver_t xinput_joypad = {
   xinput_joypad_init,
   xinput_joypad_query_pad,
   xinput_joypad_destroy,
   xinput_joypad_button,
   xinput_joypad_state_func,
   xinput_joypad_get_buttons,
   xinput_joypad_axis,
   xinput_joypad_poll,
   xinput_joypad_rumble,
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   xinput_joypad_name,
   "xinput",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   xinput_joypad_view
};
