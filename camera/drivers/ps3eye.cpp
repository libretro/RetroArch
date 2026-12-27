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
#include <new>
#include <queues/retro_triple_buffer.h>
#include <gfx/scaler/pixconv.h>
#include "../camera_driver.h"
#include "windows_camera.h"

namespace ps3eye {
const WCHAR hardware[] = L"USB\\VID_1415&PID_2000&MI_00";
const BYTE endpoint = 0x81;
const unsigned transfer_size = 32768;

struct Setup
{
   BYTE direction, request;
   WORD value, index, length;
};

struct Transfer
{
   OVERLAPPED io;
   BYTE bytes[transfer_size];
   bool pending;
};

struct Register { BYTE reg, value; };

static const Register bridge_init[] = {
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
    {0x25, 0x42}, {0x21, 0xf0}, {0xe5, 0x04},
};
static const Register sensor_init[] = {
    {0x12, 0x80}, {0x3d, 0x00}, {0x12, 0x01}, {0x11, 0x01}, {0x14, 0x40}, {0x15, 0x00},
    {0x63, 0xaa}, {0x64, 0x87}, {0x66, 0x00}, {0x67, 0x02}, {0x17, 0x26}, {0x18, 0xa0},
    {0x19, 0x07}, {0x1a, 0xf0}, {0x29, 0xa0}, {0x2a, 0x00}, {0x2c, 0xf0}, {0x20, 0x10},
    {0x4e, 0x0f}, {0x3e, 0xf3}, {0x0d, 0x41}, {0x32, 0x00}, {0x13, 0xf0}, {0x22, 0x7f},
    {0x23, 0x03}, {0x24, 0x40}, {0x25, 0x30}, {0x26, 0xa1}, {0x2a, 0x00}, {0x2b, 0x00},
    {0x13, 0xf7}, {0x0c, 0xc0}, {0x11, 0x00}, {0x0d, 0x41}, {0x8e, 0x00},
};
static const Register bridge_vga[] = {
    {0x1c, 0x00}, {0x1d, 0x00}, {0x1d, 0x02}, {0x1d, 0x00}, {0x1d, 0x01}, {0x1d, 0x2c},
    {0x1d, 0x00}, {0xc0, 0x50}, {0xc1, 0x3c},
};
static const Register sensor_vga[] = {
    {0x12, 0x01}, {0x17, 0x26}, {0x18, 0xa0}, {0x19, 0x07}, {0x1a, 0xf0}, {0x29, 0xa0},
    {0x2c, 0xf0}, {0x65, 0x20},
};
static const Register bridge_qvga[] = {
    {0x1c, 0x00}, {0x1d, 0x00}, {0x1d, 0x02}, {0x1d, 0x00}, {0x1d, 0x00}, {0x1d, 0x4b},
    {0x1d, 0x00}, {0xc0, 0x28}, {0xc1, 0x1e},
};
static const Register sensor_qvga[] = {
    {0x12, 0x41}, {0x17, 0x3f}, {0x18, 0x50}, {0x19, 0x03}, {0x1a, 0x78}, {0x29, 0x50},
    {0x2c, 0x78}, {0x65, 0x2f},
};


struct Devices
{
   HMODULE lib;
   CONFIGRET (WINAPI *ids)(PCWSTR, PWSTR, ULONG, ULONG);
   CONFIGRET (WINAPI *locate)(DEVINST*, PWSTR, ULONG);
   CONFIGRET (WINAPI *property)(DEVINST, ULONG, ULONG*, void*, ULONG*, ULONG);
   CONFIGRET (WINAPI *key)(DEVINST, REGSAM, ULONG, ULONG, HKEY*, ULONG);
   CONFIGRET (WINAPI *paths)(GUID*, PWSTR, PWSTR, ULONG, ULONG);
   WCHAR list[4096], path[1024], guids[512];

   bool init()
   {
      lib = win_camera_system_library(L"cfgmgr32.dll");
      return lib && win_camera_symbol(lib, "CM_Get_Device_ID_ListW", ids)
         && win_camera_symbol(lib, "CM_Locate_DevNodeW", locate)
         && win_camera_symbol(lib, "CM_Get_DevNode_Registry_PropertyW", property)
         && win_camera_symbol(lib, "CM_Open_DevNode_Key", key)
         && win_camera_symbol(lib, "CM_Get_Device_Interface_ListW", paths)
         && ids(hardware, list, 4096, CM_GETIDLIST_FILTER_ENUMERATOR) == CR_SUCCESS;
   }

   bool resolve(WCHAR *id)
   {
      DEVINST node;
      HKEY params;
      WCHAR service[32] = {};
      ULONG size = sizeof(service);
      /* Only interface 0. Never claim the composite device or audio. */
      if (_wcsnicmp(id, hardware, wcslen(hardware)) || id[wcslen(hardware)] != L'\\'
            || locate(&node, id, 0) != CR_SUCCESS
            || property(node, CM_DRP_SERVICE, NULL, service, &size, 0) != CR_SUCCESS
            || lstrcmpiW(service, L"WinUSB")
            || key(node, KEY_READ, 0, RegDisposition_OpenExisting, &params, 0) != CR_SUCCESS)
         return false;
      for (unsigned i = 0; i < 2; i++)
      {
         DWORD type, bytes = sizeof(guids) - 2 * sizeof(WCHAR);
         memset(guids, 0, sizeof(guids));
         if (RegQueryValueExW(params, i ? L"DeviceInterfaceGUID" : L"DeviceInterfaceGUIDs",
                  NULL, &type, (BYTE*)guids, &bytes) != ERROR_SUCCESS
               || (type != REG_SZ && type != REG_MULTI_SZ))
            continue;
         for (WCHAR *s = guids; *s; s += wcslen(s) + 1)
         {
            GUID guid;
            if (SUCCEEDED(CLSIDFromString(s, &guid))
                  && paths(&guid, id, path, 1024, 0) == CR_SUCCESS && *path)
            {
               RegCloseKey(params);
               return true;
            }
         }
      }
      RegCloseKey(params);
      return false;
   }
};

static bool discover(WCHAR *selected, HANDLE *file, win_camera_step_t *step)
{
   Devices *d = (Devices*)calloc(1, sizeof(Devices));
   if (!d)
      return false;
   bool found = false;
   if (d->init())
      for (WCHAR *id = d->list; *id; id += wcslen(id) + 1)
      {
         if (wcslen(id) >= MAX_DEVICE_ID_LEN
               || (*selected && lstrcmpiW(selected, id)) || !d->resolve(id))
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
   if (d->lib) FreeLibrary(d->lib);
   free(d);
   return found;
}

struct Usb
{
   HMODULE lib;
   HANDLE file, device;
   BOOL (WINAPI *initialize)(HANDLE, HANDLE*);
   BOOL (WINAPI *release)(HANDLE);
   BOOL (WINAPI *control)(HANDLE, Setup, BYTE*, ULONG, ULONG*, OVERLAPPED*);
   BOOL (WINAPI *read)(HANDLE, BYTE, BYTE*, ULONG, ULONG*, OVERLAPPED*);
   BOOL (WINAPI *abort_pipe)(HANDLE, BYTE);
   BOOL (WINAPI *reset)(HANDLE, BYTE);
   BOOL (WINAPI *policy)(HANDLE, BYTE, ULONG, ULONG, void*);
   BOOL (WINAPI *result)(HANDLE, OVERLAPPED*, DWORD*, BOOL);

   bool open(WCHAR *selected)
   {
      lib = win_camera_system_library(L"winusb.dll");
      return lib && win_camera_symbol(lib, "WinUsb_Initialize", initialize)
         && win_camera_symbol(lib, "WinUsb_Free", release)
         && win_camera_symbol(lib, "WinUsb_ControlTransfer", control)
         && win_camera_symbol(lib, "WinUsb_ReadPipe", read)
         && win_camera_symbol(lib, "WinUsb_AbortPipe", abort_pipe)
         && win_camera_symbol(lib, "WinUsb_ResetPipe", reset)
         && win_camera_symbol(lib, "WinUsb_SetPipePolicy", policy)
         && win_camera_symbol(lib, "WinUsb_GetOverlappedResult", result)
         && discover(selected, &file, NULL)
         && initialize(file, &device);
   }

   void close()
   {
      if (device) release(device);
      if (file && file != INVALID_HANDLE_VALUE) CloseHandle(file);
      if (lib) FreeLibrary(lib);
   }

   bool reg(BYTE address, BYTE &value, bool input)
   {
      Setup packet = {(BYTE)(input ? 0xc0 : 0x40), 1, 0, address, 1};
      ULONG size;
      return control(device, packet, &value, 1, &size, NULL) && size == 1;
   }

   bool put(BYTE addr, BYTE value) { return reg(addr, value, false); }

   bool sccb(BYTE op)
   {
      if (!put(0xf5, op))
         return false;
      for (unsigned i = 0; i < 5; i++)
      {
         BYTE status;
         if (!reg(0xf6, status, true) || status == 4)
            return false;
         if (!status)
            return true;
      }
      return false;
   }

   bool sensor(BYTE addr, BYTE value)
   {
      return put(0xf2, addr) && put(0xf3, value) && sccb(0x37);
   }

   bool get_sensor(BYTE addr, BYTE &value)
   {
      return put(0xf2, addr) && sccb(0x33) && sccb(0xf9) && reg(0xf4, value, true);
   }

   template<size_t N> bool sequence(const Register (&table)[N], bool camera)
   {
      for (size_t i = 0; i < N; i++)
         if (!(camera ? sensor(table[i].reg, table[i].value)
                      : put(table[i].reg, table[i].value)))
            return false;
      return true;
   }

   bool led(bool on)
   {
      BYTE dir, value;
      return reg(0x21, dir, true) && put(0x21, dir | 0x80)
         && reg(0x23, value, true) && put(0x23, on ? value | 0x80 : value & 0x7f)
         && (on || put(0x21, dir & 0x7f));
   }

   bool configure(HANDLE quit, bool small_mode)
   {
      BYTE hi, lo, raw_io = 1;
      ULONG timeout = 500;
      policy(device, 0, 3, sizeof(timeout), &timeout);
      policy(device, endpoint, 7, sizeof(raw_io), &raw_io);
      /* Bridge and sensor reset settling times, interruptible on close. */
      if (!put(0xe7, 0x3a) || !put(0xe0, 0x08)
            || WaitForSingleObject(quit, 100) != WAIT_TIMEOUT
            || !put(0xf1, 0x42) || !sensor(0x12, 0x80)
            || WaitForSingleObject(quit, 10) != WAIT_TIMEOUT
            || !get_sensor(0x0a, hi) || !get_sensor(0x0a, hi)
            || !get_sensor(0x0b, lo) || !get_sensor(0x0b, lo)
            || hi != 0x77 || (lo & 0xf0) != 0x20)
         return false;
      if (!sequence(bridge_init, false) || !sequence(sensor_init, true)
            || !put(0xe0, 0x09))
         return false;
      if (small_mode)
      {
         if (!sequence(bridge_qvga, false) || !sequence(sensor_qvga, true))
            return false;
      }
      else if (!sequence(bridge_vga, false) || !sequence(sensor_vga, true))
         return false;
      /* 60 Hz at 640x480, 150 Hz at 320x240. */
      return sensor(0x11, 0) && sensor(0x0d, 0x41) && put(0xe5, 4)
         && sensor(0x13, 0xf7) && sensor(0x63, 0xe0)
         && sensor(0x9b, 0) && sensor(0x9c, 32)
         && led(true) && reset(device, endpoint) && put(0xe0, 0);
   }
};

struct Camera
{
   WCHAR selected[MAX_DEVICE_ID_LEN];
   HANDLE quit;
   LONG refs;
   Usb usb;
   Transfer io[2];
   unsigned w, h, used;
   bool planar, assembling, have_id;
   DWORD pts;
   BYTE fid;
   BYTE *pixels;
   retro_triple_buffer_t frames;

   /* The bridge emits 2048-byte payloads with a short final packet.
    * Resynchronise on a new PTS or frame bit after any lost packet. */
   void packet(const BYTE *data, unsigned bytes)
   {
      if (bytes < 12 || data[0] != 12 || (data[1] & 0x44) != 4)
      {
         assembling = false;
         return;
      }
      DWORD stamp;
      memcpy(&stamp, data + 2, sizeof(stamp));
      BYTE bit = data[1] & 1;
      if (!have_id || pts != stamp || fid != bit)
      {
         have_id = assembling = true;
         pts = stamp;
         fid = bit;
         used = 0;
      }
      bytes -= 12;
      if (!assembling || bytes > w * h - used)
      {
         assembling = false;
         return;
      }
      memcpy((BYTE*)retro_triple_buffer_back(&frames) + used, data + 12, bytes);
      used += bytes;
      if (data[1] & 2)
      {
         if (used == w * h)
            retro_triple_buffer_publish(&frames);
         assembling = false;
      }
   }

   bool submit(Usb &usb, Transfer &t)
   {
      HANDLE event = t.io.hEvent;
      ResetEvent(event);
      memset(&t.io, 0, sizeof(t.io));
      t.io.hEvent = event;
      t.pending = usb.read(usb.device, endpoint, t.bytes, transfer_size, NULL, &t.io)
            || GetLastError() == ERROR_IO_PENDING;
      return t.pending;
   }

   void stream(Usb &usb)
   {
      have_id = assembling = false;
      if (submit(usb, io[0]) && submit(usb, io[1]))
         for (unsigned index = 0; ; index ^= 1)
         {
            Transfer &t = io[index];
            HANDLE events[] = {quit, t.io.hEvent};
            DWORD bytes;
            if (WaitForMultipleObjects(2, events, FALSE, 2000) != WAIT_OBJECT_0 + 1
                  || !usb.result(usb.device, &t.io, &bytes, FALSE))
               break;
            t.pending = false;
            for (DWORD i = 0; i < bytes; i += 2048)
               packet(t.bytes + i, bytes - i < 2048 ? bytes - i : 2048);
            if (!submit(usb, t))
               break;
         }
      usb.abort_pipe(usb.device, endpoint);
      for (unsigned i = 0; i < 2; i++)
         if (io[i].pending)
         {
            DWORD ignored;
            usb.result(usb.device, &io[i].io, &ignored, TRUE);
            io[i].pending = false;
         }
   }

   void release()
   {
      if (InterlockedDecrement(&refs))
         return;
      if (quit) CloseHandle(quit);
      for (unsigned i = 0; i < 2; i++)
         if (io[i].io.hEvent) CloseHandle(io[i].io.hEvent);
      free(pixels);
      this->~Camera();
      free(this);
   }

   static DWORD WINAPI run(void *data)
   {
      Camera *cam = (Camera*)data;
      Usb &u = cam->usb;
      for (;;)
      {
         if (u.device)
         {
            if (u.configure(cam->quit, cam->w == 320))
               cam->stream(u);
            u.put(0xe0, 0x09);
            u.led(false);
         }
         u.close();
         if (WaitForSingleObject(cam->quit, 1000) != WAIT_TIMEOUT)
            break;
         memset(&u, 0, sizeof(u));
         u.open(cam->selected);
      }
      cam->release();
      return 0;
   }
   /* Only demosaic frames actually taken. Mirror the Bayer phase at
    * the edges. For NV12 two RGB rows suffice. */
   void row(const BYTE *src, unsigned y, uint32_t *dst) const
   {
      const BYTE *p = src + y * w;
      const BYTE *up = y ? p - w : p + w;
      const BYTE *down = y + 1 < h ? p + w : p - w;
      for (unsigned x = 0; x < w; x++)
      {
         unsigned l = x ? x - 1 : 1;
         unsigned r = x + 1 < w ? x + 1 : x - 1;
         unsigned a = p[l] + p[r], b = up[x] + down[x];
         unsigned red, green, blue;
         if ((x ^ y) & 1)
         {
            unsigned other = (up[l] + up[r] + down[l] + down[r] + 2) >> 2;
            red   = (y & 1) ? other : p[x];
            green = (a + b + 2) >> 2;
            blue  = (y & 1) ? p[x] : other;
         }
         else
         {
            red   = (((y & 1) ? b : a) + 1) >> 1;
            green = p[x];
            blue  = (((y & 1) ? a : b) + 1) >> 1;
         }
         dst[x] = 0xff000000u | (red << 16) | (green << 8) | blue;
      }
   }
};

/* Each start has its own buffers. A cancelled USB request can complete
 * after stop, without keeping the menu waiting for the controller. */
struct Handle
{
   WCHAR selected[MAX_DEVICE_ID_LEN];
   unsigned dims;
   bool planar;
   Camera *active;
};

static void stop(void *data)
{
   Handle *handle = (Handle*)data;
   if (handle->active)
   {
      SetEvent(handle->active->quit);
      handle->active->release();
      handle->active = NULL;
   }
}

static void destroy(void *data)
{
   stop(data);
   free(data);
}

static void *init(const char *device, uint64_t caps, unsigned dims)
{
   if (!(caps & ((1u << RETRO_CAMERA_BUFFER_PLANAR) |
                  (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER))))
      return NULL;
   Handle *handle = (Handle*)calloc(1, sizeof(Handle));
   if (!handle)
      return NULL;
   handle->dims = dims;
   handle->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
   if (device && *device && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            device, -1, handle->selected, MAX_DEVICE_ID_LEN))
   {
      free(handle);
      return NULL;
   }
   return handle;
}

static Camera *allocate(Handle *handle)
{
   void *memory = malloc(sizeof(Camera));
   if (!memory)
      return NULL;
   Camera *cam = new(memory) Camera();
   bool qvga = handle->dims && VIDEO_SCALE_W(handle->dims) <= 320
         && VIDEO_SCALE_H(handle->dims) <= 240;
   cam->refs = 1;
   cam->w = qvga ? 320 : 640;
   cam->h = qvga ? 240 : 480;
   cam->planar = handle->planar;
   memcpy(cam->selected, handle->selected, sizeof(cam->selected));
   unsigned n = cam->w * cam->h;
   cam->pixels = (BYTE*)malloc(cam->planar ? 5 * n + cam->w * 8 : 7 * n);
   cam->quit = CreateEvent(NULL, TRUE, FALSE, NULL);
   for (unsigned i = 0; i < 2; i++)
      cam->io[i].io.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL);
   if (!cam->pixels || !cam->quit || !cam->io[0].io.hEvent || !cam->io[1].io.hEvent)
   {
      cam->release();
      return NULL;
   }
   retro_triple_buffer_init(&cam->frames, cam->pixels,
         cam->pixels + n, cam->pixels + 2 * n);
   return cam;
}

static bool start(void *data)
{
   Handle *handle = (Handle*)data;
   if (handle->active)
      return true;
   Camera *cam = allocate(handle);
   if (!cam)
      return false;
   if (cam->usb.open(cam->selected))
   {
      cam->refs = 2;
      HANDLE thread = CreateThread(NULL, 0, Camera::run, cam, 0, NULL);
      if (thread)
      {
         CloseHandle(thread);
         handle->active = cam;
         return true;
      }
      cam->refs = 1;
   }
   cam->usb.close();
   cam->release();
   return false;
}

static bool poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t, retro_camera_frame_planar_t planar)
{
   Camera *cam = ((Handle*)data)->active;
   if (!cam || (cam->planar ? !planar : !raw))
      return false;
   const BYTE *src = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   if (!src)
      return false;
   InterlockedIncrement(&cam->refs);
   unsigned w = cam->w, h = cam->h;
   BYTE *out = cam->pixels + 3 * w * h;
   if (cam->planar)
   {
      retro_camera_planar_frame f = {};
      uint32_t *rows = (uint32_t*)(out + w * h * 2);
      int strides[] = {(int)w, (int)w, 0};
      for (unsigned y = 0; y < h; y += 2)
      {
         BYTE *planes[] = {out + y * w, out + w * h + (y / 2) * w, NULL};
         cam->row(src, y, rows);
         cam->row(src, y + 1, rows + w);
         conv_argb8888_yuv420(planes, strides, rows, w, 2, w * 4, 0);
      }
      f.planes[0] = out;
      f.planes[1] = out + w * h;
      f.planes[2] = f.planes[1] + 1;
      f.strides[0] = f.strides[1] = f.strides[2] = w;
      f.chroma_step = 2;
      f.width = w;
      f.height = h;
      planar(&f);
   }
   else
   {
      for (unsigned y = 0; y < h; y++)
         cam->row(src, y, (uint32_t*)out + y * w);
      raw((const uint32_t*)out, w, h, w * 4);
   }
   cam->release();
   return true;
}
}

bool camera_ps3eye_step(char *device, size_t size, bool next)
{
   WCHAR selected[1] = {};
   win_camera_step_t step;
   win_camera_step_init(&step, device, next, false);
   return ps3eye::discover(selected, NULL, &step) && win_camera_step_apply(&step, device, size);
}

camera_driver_t camera_ps3eye = {
   ps3eye::init, ps3eye::destroy, ps3eye::start, ps3eye::stop, ps3eye::poll, "ps3eye"
};
#endif
