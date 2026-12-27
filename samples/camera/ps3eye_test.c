/* SPDX-License-Identifier: GPL-3.0-or-later
 * Link with pixconv.c, advapi32 and ole32. No USB hardware required. */
#ifndef HAVE_THREADS
#define HAVE_THREADS 1
#endif
#include "../../camera/drivers/ps3eye.c"
#include <assert.h>

static unsigned frames;
static BYTE regs[256], sensor_regs[256];

static BOOL WINAPI control(HANDLE device, ps3eye_setup_t request, BYTE *data,
      ULONG length, ULONG *actual, OVERLAPPED *io)
{
   assert(!device && !io);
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

static BOOL WINAPI reset(HANDLE device, BYTE pipe)
{
   return !device && pipe == PS3EYE_ENDPOINT;
}

static BOOL WINAPI policy(HANDLE device, BYTE pipe, ULONG type,
      ULONG size, void *value)
{
   return !device && pipe != 1 && type && size && value;
}

static void RETRO_CALLCONV rgb(const uint32_t *p, unsigned w,
      unsigned h, size_t pitch)
{
   unsigned i;
   assert(w == 640 && h == 480 && pitch == w * 4);
   for (i = 0; i < w * h; i++)
      assert(p[i] == 0xffff0000u);
   frames++;
}

static void RETRO_CALLCONV planes(const struct retro_camera_planar_frame *f)
{
   assert(f->width == 320 && f->height == 240 && f->chroma_step == 2);
   assert(f->planes[0][0] >= 81 && f->planes[0][0] <= 82);
   assert(f->planes[1][0] == 90 && f->planes[2][0] == 240);
   frames++;
}

/* Every pixel against the plain definition, on noise, edges included. */
static void demosaic(const ps3eye_camera_t *cam)
{
   static uint32_t row[640];
   unsigned x, y;
   unsigned w = cam->w, h = cam->h;
   uint32_t seed = 1;
   BYTE *src     = (BYTE*)malloc(w * h);
   assert(src);
   for (x = 0; x < w * h; x++)
   {
      seed   = seed * 1103515245u + 12345u;
      src[x] = (BYTE)(seed >> 16);
   }
   for (y = 0; y < h; y++)
   {
      const BYTE *p    = src + y * w;
      const BYTE *up   = y ? p - w : p + w;
      const BYTE *down = y + 1 < h ? p + w : p - w;
      ps3eye_row(cam, src, y, row);
      for (x = 0; x < w; x++)
      {
         unsigned red, green, blue;
         unsigned l     = x ? x - 1 : 1;
         unsigned r     = x + 1 < w ? x + 1 : x - 1;
         unsigned side  = p[l] + p[r];
         unsigned above = up[x] + down[x];
         if ((x ^ y) & 1)
         {
            unsigned diag = (up[l] + up[r] + down[l] + down[r] + 2) >> 2;
            red   = (y & 1) ? diag : p[x];
            green = (side + above + 2) >> 2;
            blue  = (y & 1) ? p[x] : diag;
         }
         else
         {
            red   = (((y & 1) ? above : side) + 1) >> 1;
            green = p[x];
            blue  = (((y & 1) ? side : above) + 1) >> 1;
         }
         assert(row[x] == (0xff000000u | (red << 16) | (green << 8) | blue));
      }
   }
   free(src);
}

static void simulate(bool planar)
{
   unsigned i, n;
   ps3eye_usb_t u;
   ps3eye_camera_t *c;
   BYTE payload[PS3EYE_PACKET_SIZE];
   ps3eye_t *handle = (ps3eye_t*)ps3eye_init(NULL, planar ? 6 : 2,
         planar ? VIDEO_SCALE_PACK(320, 240) : 0);
   assert(handle);
   c = handle->active = ps3eye_camera_new(handle);
   assert(c);
   memset(&u, 0, sizeof(u));
   u.control         = control;
   u.policy          = policy;
   u.reset           = reset;
   sensor_regs[0x0a] = 0x77;
   sensor_regs[0x0b] = 0x21;
   assert(ps3eye_configure(&u, c->quit, planar));
   assert((regs[0x23] & 128) && !regs[0xe0]);
   assert(regs[0xc0] == (planar ? 40 : 80));
   assert(ps3eye_led(&u, false) && !(regs[0x23] & 128));

   n = c->w * c->h;

   memset(payload, 0, sizeof(payload));
   payload[0] = 12;
   payload[1] = 4;
   ps3eye_packet(c, payload, 11);
   ps3eye_packet(c, payload, 20);
   payload[1] = 0x46;
   ps3eye_packet(c, payload, 20);
   assert(!ps3eye_poll(handle, rgb, NULL, planes));
   payload[2] = 1;
   for (i = 0; i < n; )
   {
      unsigned j;
      unsigned bytes = n - i > 2036 ? 2036 : n - i;
      payload[1] = i + bytes == n ? 6 : 4;
      for (j = 0; j < bytes; j++)
         payload[12 + j] = ((i + j) & 1) && !(((i + j) / c->w) & 1) ? 255 : 0;
      ps3eye_packet(c, payload, bytes + 12);
      i += bytes;
   }
   assert(ps3eye_poll(handle, rgb, NULL, planes));
   assert(!ps3eye_poll(handle, rgb, NULL, planes));
   demosaic(c);
   ps3eye_free(handle);
}

int main(void)
{
   ps3eye_t *cam;
   assert(sizeof(ps3eye_setup_t) == 8);
   simulate(false);
   simulate(true);
   assert(frames == 2);
   cam = (ps3eye_t*)ps3eye_init("missing-device", 2, 0);
   assert(cam && !ps3eye_start(cam));
   ps3eye_free(cam);
   return 0;
}
