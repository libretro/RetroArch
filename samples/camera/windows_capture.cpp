/* SPDX-License-Identifier: GPL-3.0-or-later
 * Live Windows camera benchmark. Pass mf, dshow or ps3eye and optionally
 * a device name. Frames stay in memory. Link the three camera drivers,
 * image_yuv_blit, pixconv, ole32, oleaut32, uuid, strmiids, advapi32, psapi. */
#define PSAPI_VERSION 1
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include "../../camera/camera_driver.h"

static LARGE_INTEGER frequency;
static double first, last, worst;
static unsigned frames, width, height;

static double now_ms()
{
   LARGE_INTEGER ticks;
   QueryPerformanceCounter(&ticks);
   return 1000.0 * ticks.QuadPart / frequency.QuadPart;
}

static double cpu_ms()
{
   FILETIME create, exit_time, kernel, user;
   ULARGE_INTEGER k, u;
   GetProcessTimes(GetCurrentProcess(), &create, &exit_time, &kernel, &user);
   k.LowPart = kernel.dwLowDateTime;
   k.HighPart = kernel.dwHighDateTime;
   u.LowPart = user.dwLowDateTime;
   u.HighPart = user.dwHighDateTime;
   return (k.QuadPart + u.QuadPart) / 10000.0;
}

static SIZE_T memory()
{
   PROCESS_MEMORY_COUNTERS_EX info = {};
   return GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&info,
         sizeof(info)) ? info.PrivateUsage : 0;
}

static void record_frame(unsigned w, unsigned h)
{
   double now = now_ms();
   width = w;
   height = h;
   if (!frames++)
      first = now;
   else if (now - last > worst)
      worst = now - last;
   last = now;
}

static void RETRO_CALLCONV raw(const uint32_t*, unsigned w, unsigned h, size_t)
{
   record_frame(w, h);
}

static void RETRO_CALLCONV planar(const retro_camera_planar_frame *f)
{
   record_frame(f->width, f->height);
}

int main(int argc, char **argv)
{
   camera_driver_t *drivers[] = {&camera_mf, &camera_dshow, &camera_ps3eye};
   camera_driver_t *driver = NULL;
   for (unsigned i = 0; i < 3; i++)
      if (argc >= 2 && !strcmp(argv[1], drivers[i]->ident))
         driver = drivers[i];
   if (!driver)
      return 1;
   QueryPerformanceFrequency(&frequency);
   for (unsigned mode = 0; mode < 2; mode++)
   {
      frames = 0;
      worst = 0;
      double begin = now_ms();
      void *cam = driver->init(argc > 2 ? argv[2] : NULL,
            1u << (mode ? RETRO_CAMERA_BUFFER_PLANAR : RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER),
            VIDEO_SCALE_PACK(640, 480));
      if (!cam || !driver->start(cam))
      {
         if (cam) driver->free(cam);
         printf("%s: capture unavailable\n", driver->ident);
         return 2;
      }
      double cpu = cpu_ms(), start = now_ms();
      SIZE_T baseline = memory();
      while (now_ms() - start < 10000.0)
         if (!driver->poll(cam, raw, NULL, planar))
            Sleep(1);
      double elapsed = now_ms() - start;
      double busy = cpu_ms() - cpu;
      double delta = (double)memory() - (double)baseline;
      driver->stop(cam);
      driver->free(cam);
      if (frames < 2)
         return 3;
      printf("%s %s %ux%u: %u frames, %.2f fps, first %.2f ms, longest gap %.2f ms, "
            "CPU %.2f%% of one core, private bytes change %+.0f\n", driver->ident,
            mode ? "planar" : "raw", width, height, frames,
            (frames - 1) * 1000.0 / (last - first), first - begin, worst,
            busy * 100.0 / elapsed, delta);
   }
   return 0;
}
