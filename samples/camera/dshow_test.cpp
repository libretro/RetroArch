/* DirectShow camera smoke test. No physical video device required.
 * Link with image_yuv_blit.c, pixconv.c, strmiids, ole32, oleaut32, uuid. */
#include <assert.h>
#include "../../camera/drivers/dshow.c"

static unsigned frames;
static BYTE expected;

static void RETRO_CALLCONV planes(const retro_camera_planar_frame *f)
{
   assert(f->width == 2 && f->height == 2 && f->chroma_step == 2);
   assert(f->strides[0] == 2 && f->strides[1] == 2 && f->strides[2] == 2);
   assert(f->planes[0][0] == expected && f->planes[0][3] == 4);
   assert(f->planes[1][0] == 50 && f->planes[2][0] == 90);
   frames++;
}

static void RETRO_CALLCONV rgb(const uint32_t *p, unsigned w,
      unsigned h, size_t pitch)
{
   assert(w == 2 && h == 2 && pitch == 8);
   assert((p[0] & 0xffffff) == 0xff0000 && (p[3] & 0xffffff) == 0xff);
   frames++;
}

static void RETRO_CALLCONV odd_rgb(const retro_camera_planar_frame *f)
{
   assert(f->width == 1 && f->height == 2 && f->chroma_step == 2);
   assert(f->strides[0] == 1 && f->strides[1] == 2 && f->strides[2] == 2);
   assert(f->planes[0][0] == 235 && f->planes[0][1] == 16);
   assert(f->planes[1][0] == 128 && f->planes[2][0] == 128);
   frames++;
}

int main()
{
   char name[64] = {};
   win_camera_step_t step;
   win_camera_step_init(&step, name, true, false);
   win_camera_step_add(&step, L"First");
   win_camera_step_add(&step, L"Second");
   assert(win_camera_step_apply(&step, name, sizeof(name)) && !strcmp(name, "First"));
   win_camera_step_t next;
   win_camera_step_init(&next, name, true, true);
   win_camera_step_add(&next, L"First");
   win_camera_step_add(&next, L"Second");
   assert(win_camera_step_apply(&next, name, sizeof(name)) && !strcmp(name, "video=Second"));
   win_camera_step_t prev;
   win_camera_step_init(&prev, name, false, false);
   win_camera_step_add(&prev, L"First");
   win_camera_step_add(&prev, L"Second");
   assert(win_camera_step_apply(&prev, name, sizeof(name)) && !strcmp(name, "First"));
   win_camera_step_t back;
   win_camera_step_init(&back, name, false, false);
   win_camera_step_add(&back, L"First");
   assert(win_camera_step_apply(&back, name, sizeof(name)) && !*name);
   unsigned raw = 1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER;
   unsigned planar = 1u << RETRO_CAMERA_BUFFER_PLANAR;
   assert(!dshow_init(NULL, 1u << RETRO_CAMERA_BUFFER_OPENGL_TEXTURE, 0));
   dshow_camera_t *cam = (dshow_camera_t*)dshow_init("video=Missing test camera", raw | planar, 0);
   assert(cam && !wcscmp(cam->name, L"Missing test camera"));
   assert(!dshow_start(cam) && !dshow_start(cam));

   VIDEOINFOHEADER info = {};
   AM_MEDIA_TYPE type = {};
   type.formattype = FORMAT_VideoInfo;
   type.pbFormat = (BYTE*)&info;
   type.cbFormat = sizeof(info);
   type.subtype = nv12;
   info.bmiHeader.biWidth = 2;
   info.bmiHeader.biHeight = 2;
   info.bmiHeader.biSizeImage = 12;
   assert(dshow_prepare(cam, &type));
   assert(dshow_reconnect(cam, &type));
   info.bmiHeader.biWidth = 6;
   assert(!dshow_reconnect(cam, &type));
   info.bmiHeader.biWidth = 2;
   cam->running = true;
   BYTE padded[] = {1,2,0,0,3,4,0,0,50,90,0,0};
   cam->lpVtbl->BufferCB(cam, 0, padded, 11);
   assert(!dshow_poll(cam, rgb, NULL, planes));
   for (expected = 1; expected <= 10; expected++)
   {
      padded[0] = expected;
      cam->lpVtbl->BufferCB(cam, 0, padded, 12);
   }
   expected = 10;
   assert(!dshow_poll(cam, rgb, NULL, NULL));
   assert(dshow_poll(cam, rgb, NULL, planes));
   assert(!dshow_poll(cam, rgb, NULL, planes));

   type.subtype = MEDIASUBTYPE_YUY2;
   info.bmiHeader.biSizeImage = 0;
   assert(dshow_prepare(cam, &type));
   BYTE packed[] = {10,40,2,80,3,60,4,100};
   cam->lpVtbl->BufferCB(cam, 0, packed, 8);
   assert(dshow_poll(cam, rgb, NULL, planes));

   type.subtype = MEDIASUBTYPE_RGB24;
   assert(dshow_prepare(cam, &type));
   BYTE dib[] = {0,0,0,255,0,0,0,0,0,0,255,0,0,0,0,0};
   cam->lpVtbl->BufferCB(cam, 0, dib, 16);
   assert(dshow_poll(cam, rgb, NULL, planes));
   assert(frames == 3);
   cam->raw = false;
   info.bmiHeader.biWidth = 1;
   assert(dshow_prepare(cam, &type));
   BYTE mono[] = {0,0,0,0,255,255,255,0};
   cam->lpVtbl->BufferCB(cam, 0, mono, 8);
   assert(dshow_poll(cam, NULL, NULL, odd_rgb));
   assert(frames == 4);
   info.bmiHeader.biWidth = -1;
   assert(!dshow_prepare(cam, &type));
   dshow_free(cam);
   return 0;
}
