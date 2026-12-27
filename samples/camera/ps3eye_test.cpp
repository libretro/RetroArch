/* SPDX-License-Identifier: GPL-3.0-or-later
 * Link with pixconv.c, advapi32 and ole32. No USB hardware required. */
#ifndef HAVE_THREADS
#define HAVE_THREADS 1
#endif
#include "../../camera/drivers/ps3eye.cpp"
#include <assert.h>

using namespace ps3eye;

static unsigned frames;
static BYTE regs[256], sensor_regs[256];

static BOOL WINAPI control(HANDLE, Setup request, BYTE *data, ULONG length,
      ULONG *actual, OVERLAPPED*)
{
   assert(length == 1 && request.length == 1 && request.request == 1);
   if (request.index >= 256)
      return FALSE;
   if (request.direction == 0xc0)
      *data = regs[request.index];
   else
   {
      assert(request.direction == 0x40);
      regs[request.index] = *data;
      if (request.index == 0xf5 && *data == 0x37)
         sensor_regs[regs[0xf2]] = regs[0xf3];
      if (request.index == 0xf5 && *data == 0xf9)
         regs[0xf4] = sensor_regs[regs[0xf2]];
   }
   *actual = 1;
   return TRUE;
}

static BOOL WINAPI reset(HANDLE, BYTE pipe) { return pipe == endpoint; }
static BOOL WINAPI policy(HANDLE, BYTE, ULONG, ULONG, void*) { return TRUE; }

static void RETRO_CALLCONV rgb(const uint32_t *p, unsigned w,
      unsigned h, size_t pitch)
{
   assert(w == 640 && h == 480 && pitch == w * 4);
   for (unsigned i = 0; i < w * h; i++)
      assert(p[i] == 0xffff0000u);
   frames++;
}

static void RETRO_CALLCONV planes(const retro_camera_planar_frame *f)
{
   assert(f->width == 320 && f->height == 240 && f->chroma_step == 2);
   assert(f->planes[0][0] >= 81 && f->planes[0][0] <= 82);
   assert(f->planes[1][0] == 90 && f->planes[2][0] == 240);
   frames++;
}

static void simulate(bool planar)
{
   Handle *handle = (Handle*)init(NULL, planar ? 6 : 2,
         planar ? VIDEO_SCALE_PACK(320, 240) : 0);
   assert(handle);
   Camera *c = handle->active = allocate(handle);
   assert(c);
   Usb u = {};
   u.control = control;
   u.policy = policy;
   u.reset = reset;
   sensor_regs[0x0a] = 0x77;
   sensor_regs[0x0b] = 0x21;
   assert(u.configure(c->quit, planar));
   assert((regs[0x23] & 128) && !regs[0xe0]);
   assert(regs[0xc0] == (planar ? 40 : 80));
   assert(u.led(false) && !(regs[0x23] & 128));

   unsigned n = c->w * c->h;

   BYTE payload[2048] = {12, 4};
   c->packet(payload, 11);
   c->packet(payload, 20);
   payload[1] = 0x46;
   c->packet(payload, 20);
   assert(!poll(handle, rgb, NULL, planes));
   payload[2] = 1;
   for (unsigned i = 0; i < n; )
   {
      unsigned bytes = n - i > 2036 ? 2036 : n - i;
      payload[1] = i + bytes == n ? 6 : 4;
      for (unsigned j = 0; j < bytes; j++)
         payload[12 + j] = ((i + j) & 1) && !(((i + j) / c->w) & 1) ? 255 : 0;
      c->packet(payload, bytes + 12);
      i += bytes;
   }
   assert(poll(handle, rgb, NULL, planes));
   assert(!poll(handle, rgb, NULL, planes));
   destroy(handle);
}

int main()
{
   assert(sizeof(Setup) == 8);
   simulate(false);
   simulate(true);
   assert(frames == 2);
   Handle *cam = (Handle*)init("missing-device", 2, 0);
   assert(cam && !start(cam));
   destroy(cam);
   return 0;
}
