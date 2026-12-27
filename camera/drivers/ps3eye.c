/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later
 * OV534/OV772x register tables and protocol adapted from sanbungi's
 * ps3eyecam v0.1.0, crates/ps3eye-core (GPL-2.0-or-later).
 * https://github.com/sanbungi/ps3eyecam */
#ifdef HAVE_THREADS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cfgmgr32.h>
#include <objbase.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#include <stdlib.h>
#include <string.h>
#include <queues/retro_triple_buffer.h>
#include <gfx/scaler/pixconv.h>
#include "../camera_driver.h"
#include "windows_camera.h"

#define PS3EYE_ENDPOINT      0x81
#define PS3EYE_TRANSFER_SIZE 32768
#define PS3EYE_PACKET_SIZE   2048

static const WCHAR ps3eye_hardware[] = L"USB\\VID_1415&PID_2000&MI_00";

/* WINUSB_SETUP_PACKET, passed by value. */
typedef struct ps3eye_setup
{
   BYTE direction, request;
   WORD value, index, length;
} ps3eye_setup_t;

typedef struct ps3eye_transfer
{
   OVERLAPPED io;
   BYTE bytes[PS3EYE_TRANSFER_SIZE];
   bool pending;
} ps3eye_transfer_t;

typedef struct ps3eye_reg
{
   BYTE reg, value;
} ps3eye_reg_t;

static const ps3eye_reg_t bridge_init[] = {
   {0xe7, 0x3a}, {0xf1, 0x42}, {0x92, 0x01}, {0x93, 0x18}, {0x94, 0x10}, {0x95, 0x10},
   {0xe2, 0x00}, {0xe7, 0x3e}, {0x96, 0x00}, {0x97, 0x20}, {0x97, 0x20}, {0x97, 0x20},
   {0x97, 0x0a}, {0x97, 0x3f}, {0x97, 0x4a}, {0x97, 0x20}, {0x97, 0x15}, {0x97, 0x0b},
   {0x8e, 0x40}, {0x1f, 0x81}, {0xc0, 0x50}, {0xc1, 0x3c}, {0xc2, 0x01}, {0xc3, 0x01},
   {0x50, 0x89}, {0x88, 0x08}, {0x8d, 0x00}, {0x8e, 0x00},
   {0x1c, 0x00},                             /* V_FMT */
   {0x1d, 0x00},                             /* RAW8 */
   {0x1d, 0x02}, {0x1d, 0x00},               /* payload size: 0x200 * 4 = 2048 */
   {0x1d, 0x01}, {0x1d, 0x2c}, {0x1d, 0x00}, /* frame size: 0x12c00 * 4 = 640 * 480 */
   {0x1c, 0x0a},                             /* V_CNTL0 */
   {0x1d, 0x08}, {0x1d, 0x0e},               /* UVC headers on */
   {0x34, 0x05}, {0xe3, 0x04}, {0x89, 0x00}, {0x76, 0x00}, {0xe7, 0x2e}, {0x31, 0xf9},
   {0x25, 0x42}, {0x21, 0xf0}, {0xe5, 0x04}
};
static const ps3eye_reg_t sensor_init[] = {
   {0x12, 0x80}, {0x3d, 0x00}, {0x12, 0x01}, {0x11, 0x01}, {0x14, 0x40}, {0x15, 0x00},
   {0x63, 0xaa}, {0x64, 0x87}, {0x66, 0x00}, {0x67, 0x02}, {0x17, 0x26}, {0x18, 0xa0},
   {0x19, 0x07}, {0x1a, 0xf0}, {0x29, 0xa0}, {0x2a, 0x00}, {0x2c, 0xf0}, {0x20, 0x10},
   {0x4e, 0x0f}, {0x3e, 0xf3}, {0x0d, 0x41}, {0x32, 0x00}, {0x13, 0xf0}, {0x22, 0x7f},
   {0x23, 0x03}, {0x24, 0x40}, {0x25, 0x30}, {0x26, 0xa1}, {0x2a, 0x00}, {0x2b, 0x00},
   {0x13, 0xf7}, {0x0c, 0xc0}, {0x11, 0x00}, {0x0d, 0x41}, {0x8e, 0x00}
};
static const ps3eye_reg_t bridge_vga[] = {
   {0x1c, 0x00}, {0x1d, 0x00}, {0x1d, 0x02}, {0x1d, 0x00}, {0x1d, 0x01}, {0x1d, 0x2c},
   {0x1d, 0x00}, {0xc0, 0x50}, {0xc1, 0x3c}
};
static const ps3eye_reg_t sensor_vga[] = {
   {0x12, 0x01}, {0x17, 0x26}, {0x18, 0xa0}, {0x19, 0x07}, {0x1a, 0xf0}, {0x29, 0xa0},
   {0x2c, 0xf0}, {0x65, 0x20}
};
static const ps3eye_reg_t bridge_qvga[] = {
   {0x1c, 0x00}, {0x1d, 0x00}, {0x1d, 0x02}, {0x1d, 0x00}, {0x1d, 0x00}, {0x1d, 0x4b},
   {0x1d, 0x00}, {0xc0, 0x28}, {0xc1, 0x1e}
};
static const ps3eye_reg_t sensor_qvga[] = {
   {0x12, 0x41}, {0x17, 0x3f}, {0x18, 0x50}, {0x19, 0x03}, {0x1a, 0x78}, {0x29, 0x50},
   {0x2c, 0x78}, {0x65, 0x2f}
};

typedef struct ps3eye_devices
{
   HMODULE lib;
   CONFIGRET (WINAPI *ids)(PCWSTR, PWSTR, ULONG, ULONG);
   CONFIGRET (WINAPI *locate)(DEVINST*, PWSTR, ULONG);
   CONFIGRET (WINAPI *property)(DEVINST, ULONG, ULONG*, void*, ULONG*, ULONG);
   CONFIGRET (WINAPI *key)(DEVINST, REGSAM, ULONG, ULONG, HKEY*, ULONG);
   CONFIGRET (WINAPI *paths)(GUID*, PWSTR, PWSTR, ULONG, ULONG);
   WCHAR list[4096], path[1024], guids[512];
} ps3eye_devices_t;

typedef struct ps3eye_usb
{
   HMODULE lib;
   HANDLE file, device;
   BOOL (WINAPI *initialize)(HANDLE, HANDLE*);
   BOOL (WINAPI *release)(HANDLE);
   BOOL (WINAPI *control)(HANDLE, ps3eye_setup_t, BYTE*, ULONG, ULONG*, OVERLAPPED*);
   BOOL (WINAPI *read)(HANDLE, BYTE, BYTE*, ULONG, ULONG*, OVERLAPPED*);
   BOOL (WINAPI *abort_pipe)(HANDLE, BYTE);
   BOOL (WINAPI *reset)(HANDLE, BYTE);
   BOOL (WINAPI *policy)(HANDLE, BYTE, ULONG, ULONG, void*);
   BOOL (WINAPI *result)(HANDLE, OVERLAPPED*, DWORD*, BOOL);
} ps3eye_usb_t;

typedef struct ps3eye_camera
{
   WCHAR selected[MAX_DEVICE_ID_LEN];
   HANDLE quit;
   LONG refs;
   ps3eye_usb_t usb;
   ps3eye_transfer_t io[2];
   unsigned w, h, used;
   bool planar, assembling, have_id;
   DWORD pts;
   BYTE fid;
   BYTE *pixels;
   retro_triple_buffer_t frames;
} ps3eye_camera_t;

/* Each start has its own buffers. A cancelled USB request can complete
 * after stop, without keeping the menu waiting for the controller. */
typedef struct ps3eye
{
   WCHAR selected[MAX_DEVICE_ID_LEN];
   unsigned dims;
   bool planar;
   ps3eye_camera_t *active;
} ps3eye_t;

static bool ps3eye_devices_init(ps3eye_devices_t *d)
{
   d->lib = win_camera_system_library(L"cfgmgr32.dll");
   return d->lib && win_camera_symbol(d->lib, "CM_Get_Device_ID_ListW", d->ids)
      && win_camera_symbol(d->lib, "CM_Locate_DevNodeW", d->locate)
      && win_camera_symbol(d->lib, "CM_Get_DevNode_Registry_PropertyW", d->property)
      && win_camera_symbol(d->lib, "CM_Open_DevNode_Key", d->key)
      && win_camera_symbol(d->lib, "CM_Get_Device_Interface_ListW", d->paths)
      && d->ids(ps3eye_hardware, d->list, 4096,
            CM_GETIDLIST_FILTER_ENUMERATOR) == CR_SUCCESS;
}

static bool ps3eye_devices_resolve(ps3eye_devices_t *d, WCHAR *id)
{
   unsigned i;
   DEVINST node;
   HKEY params;
   WCHAR service[32];
   ULONG size   = sizeof(service);
   size_t len   = wcslen(ps3eye_hardware);
   memset(service, 0, sizeof(service));
   /* Only interface 0. Never claim the composite device or audio. */
   if (_wcsnicmp(id, ps3eye_hardware, len) || id[len] != L'\\'
         || d->locate(&node, id, 0) != CR_SUCCESS
         || d->property(node, CM_DRP_SERVICE, NULL, service, &size, 0) != CR_SUCCESS
         || lstrcmpiW(service, L"WinUSB")
         || d->key(node, KEY_READ, 0, RegDisposition_OpenExisting, &params, 0) != CR_SUCCESS)
      return false;
   for (i = 0; i < 2; i++)
   {
      WCHAR *s;
      DWORD type;
      DWORD bytes = sizeof(d->guids) - 2 * sizeof(WCHAR);
      memset(d->guids, 0, sizeof(d->guids));
      if (RegQueryValueExW(params, i ? L"DeviceInterfaceGUID" : L"DeviceInterfaceGUIDs",
               NULL, &type, (BYTE*)d->guids, &bytes) != ERROR_SUCCESS
            || (type != REG_SZ && type != REG_MULTI_SZ))
         continue;
      for (s = d->guids; *s; s += wcslen(s) + 1)
      {
         GUID guid;
         if (SUCCEEDED(CLSIDFromString(s, &guid))
               && d->paths(&guid, id, d->path, 1024, 0) == CR_SUCCESS && *d->path)
         {
            RegCloseKey(params);
            return true;
         }
      }
   }
   RegCloseKey(params);
   return false;
}

static bool ps3eye_discover(WCHAR *selected, HANDLE *file, win_camera_step_t *step)
{
   bool found          = false;
   ps3eye_devices_t *d = (ps3eye_devices_t*)calloc(1, sizeof(*d));
   if (!d)
      return false;
   if (ps3eye_devices_init(d))
   {
      WCHAR *id;
      for (id = d->list; *id; id += wcslen(id) + 1)
      {
         if (wcslen(id) >= MAX_DEVICE_ID_LEN
               || (*selected && lstrcmpiW(selected, id))
               || !ps3eye_devices_resolve(d, id))
            continue;
         if (step)
         {
            win_camera_step_add(step, id);
            found = true;
            continue;
         }
         *file = CreateFileW(d->path, GENERIC_READ | GENERIC_WRITE,
               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
               FILE_FLAG_OVERLAPPED, NULL);
         if (*file != INVALID_HANDLE_VALUE)
         {
            memcpy(selected, id, (wcslen(id) + 1) * sizeof(WCHAR));
            found = true;
         }
         break;
      }
   }
   if (d->lib)
      FreeLibrary(d->lib);
   free(d);
   return found;
}

static bool ps3eye_usb_open(ps3eye_usb_t *u, WCHAR *selected)
{
   u->lib = win_camera_system_library(L"winusb.dll");
   return u->lib && win_camera_symbol(u->lib, "WinUsb_Initialize", u->initialize)
      && win_camera_symbol(u->lib, "WinUsb_Free", u->release)
      && win_camera_symbol(u->lib, "WinUsb_ControlTransfer", u->control)
      && win_camera_symbol(u->lib, "WinUsb_ReadPipe", u->read)
      && win_camera_symbol(u->lib, "WinUsb_AbortPipe", u->abort_pipe)
      && win_camera_symbol(u->lib, "WinUsb_ResetPipe", u->reset)
      && win_camera_symbol(u->lib, "WinUsb_SetPipePolicy", u->policy)
      && win_camera_symbol(u->lib, "WinUsb_GetOverlappedResult", u->result)
      && ps3eye_discover(selected, &u->file, NULL)
      && u->initialize(u->file, &u->device);
}

static void ps3eye_usb_close(ps3eye_usb_t *u)
{
   if (u->device)
      u->release(u->device);
   if (u->file && u->file != INVALID_HANDLE_VALUE)
      CloseHandle(u->file);
   if (u->lib)
      FreeLibrary(u->lib);
}

static bool ps3eye_reg(ps3eye_usb_t *u, BYTE address, BYTE *value, bool input)
{
   ULONG size;
   ps3eye_setup_t packet;
   packet.direction = input ? 0xc0 : 0x40;
   packet.request   = 1;
   packet.value     = 0;
   packet.index     = address;
   packet.length    = 1;
   return u->control(u->device, packet, value, 1, &size, NULL) && size == 1;
}

static bool ps3eye_put(ps3eye_usb_t *u, BYTE address, BYTE value)
{
   return ps3eye_reg(u, address, &value, false);
}

static bool ps3eye_sccb(ps3eye_usb_t *u, BYTE op)
{
   unsigned i;
   if (!ps3eye_put(u, 0xf5, op))
      return false;
   for (i = 0; i < 5; i++)
   {
      BYTE status;
      if (!ps3eye_reg(u, 0xf6, &status, true) || status == 4)
         return false;
      if (!status)
         return true;
   }
   return false;
}

static bool ps3eye_sensor(ps3eye_usb_t *u, BYTE address, BYTE value)
{
   return ps3eye_put(u, 0xf2, address) && ps3eye_put(u, 0xf3, value)
      && ps3eye_sccb(u, 0x37);
}

static bool ps3eye_get_sensor(ps3eye_usb_t *u, BYTE address, BYTE *value)
{
   return ps3eye_put(u, 0xf2, address) && ps3eye_sccb(u, 0x33)
      && ps3eye_sccb(u, 0xf9) && ps3eye_reg(u, 0xf4, value, true);
}

static bool ps3eye_bridge_table(ps3eye_usb_t *u, const ps3eye_reg_t *table, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (!ps3eye_put(u, table[i].reg, table[i].value))
         return false;
   return true;
}

static bool ps3eye_sensor_table(ps3eye_usb_t *u, const ps3eye_reg_t *table, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
      if (!ps3eye_sensor(u, table[i].reg, table[i].value))
         return false;
   return true;
}

static bool ps3eye_led(ps3eye_usb_t *u, bool on)
{
   BYTE dir, value;
   return ps3eye_reg(u, 0x21, &dir, true) && ps3eye_put(u, 0x21, dir | 0x80)
      && ps3eye_reg(u, 0x23, &value, true)
      && ps3eye_put(u, 0x23, on ? value | 0x80 : value & 0x7f)
      && (on || ps3eye_put(u, 0x21, dir & 0x7f));
}

static bool ps3eye_configure(ps3eye_usb_t *u, HANDLE quit, bool small_mode)
{
   BYTE hi, lo;
   BYTE raw_io   = 1;
   ULONG timeout = 500;
   u->policy(u->device, 0, 3, sizeof(timeout), &timeout);
   u->policy(u->device, PS3EYE_ENDPOINT, 7, sizeof(raw_io), &raw_io);
   /* Bridge and sensor reset settling times, interruptible on close. */
   if (!ps3eye_put(u, 0xe7, 0x3a) || !ps3eye_put(u, 0xe0, 0x08)
         || WaitForSingleObject(quit, 100) != WAIT_TIMEOUT
         || !ps3eye_put(u, 0xf1, 0x42) || !ps3eye_sensor(u, 0x12, 0x80)
         || WaitForSingleObject(quit, 10) != WAIT_TIMEOUT
         || !ps3eye_get_sensor(u, 0x0a, &hi) || !ps3eye_get_sensor(u, 0x0a, &hi)
         || !ps3eye_get_sensor(u, 0x0b, &lo) || !ps3eye_get_sensor(u, 0x0b, &lo)
         || hi != 0x77 || (lo & 0xf0) != 0x20)
      return false;
   if (     !ps3eye_bridge_table(u, bridge_init, ARRAY_SIZE(bridge_init))
         || !ps3eye_sensor_table(u, sensor_init, ARRAY_SIZE(sensor_init))
         || !ps3eye_put(u, 0xe0, 0x09))
      return false;
   if (small_mode)
   {
      if (     !ps3eye_bridge_table(u, bridge_qvga, ARRAY_SIZE(bridge_qvga))
            || !ps3eye_sensor_table(u, sensor_qvga, ARRAY_SIZE(sensor_qvga)))
         return false;
   }
   else if (   !ps3eye_bridge_table(u, bridge_vga, ARRAY_SIZE(bridge_vga))
            || !ps3eye_sensor_table(u, sensor_vga, ARRAY_SIZE(sensor_vga)))
      return false;
   /* 60 Hz at 640x480, 150 Hz at 320x240. */
   return ps3eye_sensor(u, 0x11, 0) && ps3eye_sensor(u, 0x0d, 0x41)
      && ps3eye_put(u, 0xe5, 4)
      && ps3eye_sensor(u, 0x13, 0xf7) && ps3eye_sensor(u, 0x63, 0xe0)
      && ps3eye_sensor(u, 0x9b, 0) && ps3eye_sensor(u, 0x9c, 32)
      && ps3eye_led(u, true) && u->reset(u->device, PS3EYE_ENDPOINT)
      && ps3eye_put(u, 0xe0, 0);
}

/* The bridge emits 2048-byte payloads with a short final packet.
 * Resynchronise on a new PTS or frame bit after any lost packet. */
static void ps3eye_packet(ps3eye_camera_t *cam, const BYTE *data, unsigned bytes)
{
   DWORD stamp;
   BYTE bit;
   if (bytes < 12 || data[0] != 12 || (data[1] & 0x44) != 4)
   {
      cam->assembling = false;
      return;
   }
   memcpy(&stamp, data + 2, sizeof(stamp));
   bit = data[1] & 1;
   if (!cam->have_id || cam->pts != stamp || cam->fid != bit)
   {
      cam->have_id    = true;
      cam->assembling = true;
      cam->pts        = stamp;
      cam->fid        = bit;
      cam->used       = 0;
   }
   bytes -= 12;
   if (!cam->assembling || bytes > cam->w * cam->h - cam->used)
   {
      cam->assembling = false;
      return;
   }
   memcpy((BYTE*)retro_triple_buffer_back(&cam->frames) + cam->used, data + 12, bytes);
   cam->used += bytes;
   if (data[1] & 2)
   {
      if (cam->used == cam->w * cam->h)
         retro_triple_buffer_publish(&cam->frames);
      cam->assembling = false;
   }
}

static bool ps3eye_submit(ps3eye_usb_t *u, ps3eye_transfer_t *t)
{
   HANDLE event = t->io.hEvent;
   ResetEvent(event);
   memset(&t->io, 0, sizeof(t->io));
   t->io.hEvent = event;
   t->pending   = u->read(u->device, PS3EYE_ENDPOINT, t->bytes,
         PS3EYE_TRANSFER_SIZE, NULL, &t->io)
      || GetLastError() == ERROR_IO_PENDING;
   return t->pending;
}

static void ps3eye_stream(ps3eye_camera_t *cam)
{
   unsigned i;
   ps3eye_usb_t *u = &cam->usb;
   cam->have_id    = false;
   cam->assembling = false;
   if (ps3eye_submit(u, &cam->io[0]) && ps3eye_submit(u, &cam->io[1]))
   {
      for (i = 0; ; i ^= 1)
      {
         HANDLE events[2];
         DWORD bytes, pos;
         ps3eye_transfer_t *t = &cam->io[i];
         events[0] = cam->quit;
         events[1] = t->io.hEvent;
         if (WaitForMultipleObjects(2, events, FALSE, 2000) != WAIT_OBJECT_0 + 1
               || !u->result(u->device, &t->io, &bytes, FALSE))
            break;
         t->pending = false;
         for (pos = 0; pos < bytes; pos += PS3EYE_PACKET_SIZE)
            ps3eye_packet(cam, t->bytes + pos,
                  bytes - pos < PS3EYE_PACKET_SIZE ? bytes - pos : PS3EYE_PACKET_SIZE);
         if (!ps3eye_submit(u, t))
            break;
      }
   }
   u->abort_pipe(u->device, PS3EYE_ENDPOINT);
   for (i = 0; i < 2; i++)
   {
      if (cam->io[i].pending)
      {
         DWORD ignored;
         u->result(u->device, &cam->io[i].io, &ignored, TRUE);
         cam->io[i].pending = false;
      }
   }
}

static void ps3eye_camera_release(ps3eye_camera_t *cam)
{
   unsigned i;
   if (InterlockedDecrement(&cam->refs))
      return;
   if (cam->quit)
      CloseHandle(cam->quit);
   for (i = 0; i < 2; i++)
      if (cam->io[i].io.hEvent)
         CloseHandle(cam->io[i].io.hEvent);
   free(cam->pixels);
   free(cam);
}

static DWORD WINAPI ps3eye_thread(void *data)
{
   ps3eye_camera_t *cam = (ps3eye_camera_t*)data;
   ps3eye_usb_t *u      = &cam->usb;
   for (;;)
   {
      if (u->device)
      {
         if (ps3eye_configure(u, cam->quit, cam->w == 320))
            ps3eye_stream(cam);
         ps3eye_put(u, 0xe0, 0x09);
         ps3eye_led(u, false);
      }
      ps3eye_usb_close(u);
      if (WaitForSingleObject(cam->quit, 1000) != WAIT_TIMEOUT)
         break;
      memset(u, 0, sizeof(*u));
      ps3eye_usb_open(u, cam->selected);
   }
   ps3eye_camera_release(cam);
   return 0;
}

/* Rows alternate green with one other colour: red on even rows, blue
 * on odd ones. 'own' and 'cross' are the shifts of the colour the row
 * has and of the one it lacks. */
static INLINE uint32_t ps3eye_at_green(const BYTE *p, const BYTE *up,
      const BYTE *down, unsigned x, unsigned l, unsigned r,
      unsigned own, unsigned cross)
{
   return 0xff000000u | ((uint32_t)p[x] << 8)
      | ((uint32_t)((p[l] + p[r] + 1) >> 1) << own)
      | ((uint32_t)((up[x] + down[x] + 1) >> 1) << cross);
}

static INLINE uint32_t ps3eye_at_color(const BYTE *p, const BYTE *up,
      const BYTE *down, unsigned x, unsigned l, unsigned r,
      unsigned own, unsigned cross)
{
   return 0xff000000u | ((uint32_t)p[x] << own)
      | ((uint32_t)((p[l] + p[r] + up[x] + down[x] + 2) >> 2) << 8)
      | ((uint32_t)((up[l] + up[r] + down[l] + down[r] + 2) >> 2) << cross);
}

/* Only demosaic frames actually taken. Mirror the Bayer phase at
 * the edges. For NV12 two RGB rows suffice. Width is even. */
static void ps3eye_row(const ps3eye_camera_t *cam, const BYTE *src,
      unsigned y, uint32_t *dst)
{
   unsigned x;
   unsigned w       = cam->w;
   const BYTE *p    = src + y * w;
   const BYTE *up   = y ? p - w : p + w;
   const BYTE *down = y + 1 < cam->h ? p + w : p - w;
   if (y & 1)
   {
      dst[0] = ps3eye_at_color(p, up, down, 0, 1, 1, 0, 16);
      for (x = 1; x + 1 < w; x += 2)
      {
         dst[x]     = ps3eye_at_green(p, up, down, x, x - 1, x + 1, 0, 16);
         dst[x + 1] = ps3eye_at_color(p, up, down, x + 1, x, x + 2, 0, 16);
      }
      dst[x] = ps3eye_at_green(p, up, down, x, x - 1, x - 1, 0, 16);
   }
   else
   {
      dst[0] = ps3eye_at_green(p, up, down, 0, 1, 1, 16, 0);
      for (x = 1; x + 1 < w; x += 2)
      {
         dst[x]     = ps3eye_at_color(p, up, down, x, x - 1, x + 1, 16, 0);
         dst[x + 1] = ps3eye_at_green(p, up, down, x + 1, x, x + 2, 16, 0);
      }
      dst[x] = ps3eye_at_color(p, up, down, x, x - 1, x - 1, 16, 0);
   }
}

static void ps3eye_stop(void *data)
{
   ps3eye_t *handle = (ps3eye_t*)data;
   if (handle->active)
   {
      SetEvent(handle->active->quit);
      ps3eye_camera_release(handle->active);
      handle->active = NULL;
   }
}

static void ps3eye_free(void *data)
{
   ps3eye_stop(data);
   free(data);
}

static void *ps3eye_init(const char *device, uint64_t caps, unsigned dims)
{
   ps3eye_t *handle;
   if (!(caps & ((1u << RETRO_CAMERA_BUFFER_PLANAR) |
                  (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER))))
      return NULL;
   if (!(handle = (ps3eye_t*)calloc(1, sizeof(*handle))))
      return NULL;
   handle->dims   = dims;
   handle->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
   if (device && *device && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            device, -1, handle->selected, MAX_DEVICE_ID_LEN))
   {
      free(handle);
      return NULL;
   }
   return handle;
}

static ps3eye_camera_t *ps3eye_camera_new(const ps3eye_t *handle)
{
   unsigned i, n;
   bool qvga            = handle->dims && VIDEO_SCALE_W(handle->dims) <= 320
         && VIDEO_SCALE_H(handle->dims) <= 240;
   ps3eye_camera_t *cam = (ps3eye_camera_t*)calloc(1, sizeof(*cam));
   if (!cam)
      return NULL;
   cam->refs   = 1;
   cam->w      = qvga ? 320 : 640;
   cam->h      = qvga ? 240 : 480;
   cam->planar = handle->planar;
   memcpy(cam->selected, handle->selected, sizeof(cam->selected));
   n           = cam->w * cam->h;
   cam->pixels = (BYTE*)malloc(cam->planar ? 5 * n + cam->w * 8 : 7 * n);
   cam->quit   = CreateEvent(NULL, TRUE, FALSE, NULL);
   for (i = 0; i < 2; i++)
      cam->io[i].io.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
   if (!cam->pixels || !cam->quit || !cam->io[0].io.hEvent || !cam->io[1].io.hEvent)
   {
      ps3eye_camera_release(cam);
      return NULL;
   }
   retro_triple_buffer_init(&cam->frames, cam->pixels,
         cam->pixels + n, cam->pixels + 2 * n);
   return cam;
}

static bool ps3eye_start(void *data)
{
   ps3eye_camera_t *cam;
   ps3eye_t *handle = (ps3eye_t*)data;
   if (handle->active)
      return true;
   if (!(cam = ps3eye_camera_new(handle)))
      return false;
   if (ps3eye_usb_open(&cam->usb, cam->selected))
   {
      HANDLE thread;
      cam->refs = 2;
      if ((thread = CreateThread(NULL, 0, ps3eye_thread, cam, 0, NULL)))
      {
         CloseHandle(thread);
         handle->active = cam;
         return true;
      }
      cam->refs = 1;
   }
   ps3eye_usb_close(&cam->usb);
   ps3eye_camera_release(cam);
   return false;
}

static bool ps3eye_poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t texture,
      retro_camera_frame_planar_t planar)
{
   BYTE *out;
   const BYTE *src;
   unsigned w, h, y;
   ps3eye_camera_t *cam = ((ps3eye_t*)data)->active;
   (void)texture;
   if (!cam || (cam->planar ? !planar : !raw))
      return false;
   if (!(src = (const BYTE*)retro_triple_buffer_take(&cam->frames)))
      return false;
   InterlockedIncrement(&cam->refs);
   w   = cam->w;
   h   = cam->h;
   out = cam->pixels + 3 * w * h;
   if (cam->planar)
   {
      int strides[3];
      struct retro_camera_planar_frame f;
      uint32_t *rows = (uint32_t*)(out + w * h * 2);
      strides[0]     = (int)w;
      strides[1]     = (int)w;
      strides[2]     = 0;
      for (y = 0; y < h; y += 2)
      {
         BYTE *planes[3];
         planes[0] = out + y * w;
         planes[1] = out + w * h + (y / 2) * w;
         planes[2] = NULL;
         ps3eye_row(cam, src, y, rows);
         ps3eye_row(cam, src, y + 1, rows + w);
         conv_argb8888_yuv420(planes, strides, rows, w, 2, w * 4, 0);
      }
      memset(&f, 0, sizeof(f));
      f.planes[0]   = out;
      f.planes[1]   = out + w * h;
      f.planes[2]   = f.planes[1] + 1;
      f.strides[0]  = w;
      f.strides[1]  = w;
      f.strides[2]  = w;
      f.chroma_step = 2;
      f.width       = w;
      f.height      = h;
      planar(&f);
   }
   else
   {
      for (y = 0; y < h; y++)
         ps3eye_row(cam, src, y, (uint32_t*)out + y * w);
      raw((const uint32_t*)out, w, h, w * 4);
   }
   ps3eye_camera_release(cam);
   return true;
}

bool camera_ps3eye_step(char *device, size_t size, bool next)
{
   WCHAR selected[1];
   win_camera_step_t step;
   selected[0] = 0;
   win_camera_step_init(&step, device, next, false);
   return ps3eye_discover(selected, NULL, &step)
      && win_camera_step_apply(&step, device, size);
}

camera_driver_t camera_ps3eye = {
   ps3eye_init,
   ps3eye_free,
   ps3eye_start,
   ps3eye_stop,
   ps3eye_poll,
   "ps3eye"
};
#endif
