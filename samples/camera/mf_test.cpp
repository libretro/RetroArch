/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later
 * Link with pixconv.c, image_yuv_blit.c, ole32 and uuid. Optional input:
 * ffmpeg -f lavfi -i color=red:s=64x48:r=30 -frames:v 8 -c:v libx264 red.mp4
 */
#ifndef HAVE_THREADS
#define HAVE_THREADS 1
#endif
#include "../../camera/drivers/mf.c"
#include <assert.h>

static unsigned frames;
static bool movie;

static void RETRO_CALLCONV planes(const retro_camera_planar_frame *f)
{
   assert(f->chroma_step == 2 && f->planes[2] == f->planes[1] + 1);
   assert(f->strides[0] == f->width && f->strides[1] == f->width);
   if (movie)
   {
      assert(f->width == 64 && f->height == 48);
      assert(f->planes[2][0] > 200 && f->planes[1][0] < 120);
   }
   else
   {
      assert(f->width == 2 && f->height == 2);
      assert(f->planes[0][0] == 10 && f->planes[0][3] == 4);
      assert(f->planes[1][0] == 50 && f->planes[2][0] == 90);
      assert(f->flags == RETRO_CAMERA_PLANAR_BT709);
   }
   frames++;
}

static void RETRO_CALLCONV rgb(const uint32_t *p, unsigned w,
      unsigned h, size_t pitch)
{
   assert(pitch == w * 4);
   if (movie)
   {
      assert(w == 64 && h == 48);
      assert((p[0] & 0xff0000) > 0xdc0000 && (p[0] & 255) < 30);
   }
   else
   {
      assert(w == 2 && h == 2);
      assert(p[0] == 3 && p[3] == 2);
   }
   frames++;
}

static void synthetic(mf_api_t &api)
{
   mf_camera_t cam = {};
   IMFMediaType *type = NULL;
   assert(SUCCEEDED(api.media_type(&type)));
   assert(SUCCEEDED(type->lpVtbl->SetUINT64(type, MF_MT_FRAME_SIZE, ((UINT64)2 << 32) | 2)));
   assert(SUCCEEDED(type->lpVtbl->SetUINT32(type, MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709)));
   cam.thread = GetCurrentThread();
   cam.planar = true;
   assert(SUCCEEDED(type->lpVtbl->SetGUID(type, MF_MT_SUBTYPE, MFVideoFormat_NV12)));
   assert(mf_prepare(&cam, type));
   BYTE padded[] = {1,2,0,0,3,4,0,0,50,90,0,0};
   DWORD length = 11;
   mf_publish(&cam, padded, 4, &length);
   assert(!mf_poll(&cam, rgb, NULL, planes));
   length++;
   for (BYTE i = 1; i <= 10; i++)
   {
      padded[0] = i;
      mf_publish(&cam, padded, 4, &length);
   }
   assert(!mf_poll(&cam, rgb, NULL, NULL));
   assert(mf_poll(&cam, rgb, NULL, planes));
   assert(!mf_poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   assert(SUCCEEDED(type->lpVtbl->SetGUID(type, MF_MT_SUBTYPE, MFVideoFormat_YUY2)));
   assert(mf_prepare(&cam, type));
   BYTE packed[] = {10,40,2,80,3,60,4,100};
   mf_publish(&cam, packed, 4, NULL);
   assert(mf_poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   cam.planar = false;
   assert(SUCCEEDED(type->lpVtbl->SetGUID(type, MF_MT_SUBTYPE, MFVideoFormat_RGB32)));
   assert(mf_prepare(&cam, type));
   uint32_t bottom_up[] = {1,2,3,4};
   length = sizeof(bottom_up);
   mf_publish(&cam, (BYTE*)bottom_up, -8, &length);
   assert(mf_poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   WIN_CAMERA_RELEASE(type);
   assert(frames == 3);
}

static BYTE loan_bytes[] = {1,2,0,0,3,4,0,0,50,90,0,0};
static HANDLE advance;
static bool borrowed;

static DWORD WINAPI offer(void *data)
{
   mf_camera_t *cam = (mf_camera_t*)data;
   DWORD length = sizeof(loan_bytes);
   mf_deliver(cam, loan_bytes, 4, &length, advance);
   return 0;
}

static void RETRO_CALLCONV take_loan(const retro_camera_planar_frame *f)
{
   assert(f->planes[0] == loan_bytes && f->strides[0] == 4);
   assert(f->planes[1] == loan_bytes + 8 && f->planes[2] == loan_bytes + 9);
   SetEvent(advance);
   assert(f->planes[2][0] == 90);
   borrowed = true;
}

static void loan_test(mf_api_t &api)
{
   mf_camera_t *cam = (mf_camera_t*)mf_init(NULL, 6, 0);
   IMFMediaType *type = NULL;
   assert(cam && SUCCEEDED(api.media_type(&type)));
   assert(SUCCEEDED(type->lpVtbl->SetUINT64(type, MF_MT_FRAME_SIZE, ((UINT64)2 << 32) | 2)));
   assert(SUCCEEDED(type->lpVtbl->SetGUID(type, MF_MT_SUBTYPE, MFVideoFormat_NV12)));
   assert(mf_prepare(cam, type));
   BYTE *storage = cam->storage;
   cam->connected = true;
   assert(mf_prepare(cam, type) && storage == cam->storage);
   assert(SUCCEEDED(type->lpVtbl->SetGUID(type, MF_MT_SUBTYPE, MFVideoFormat_YUY2)));
   assert(!mf_prepare(cam, type) && storage == cam->storage);
   advance = CreateEvent(NULL, TRUE, FALSE, NULL);
   cam->thread = CreateThread(NULL, 0, offer, cam, 0, NULL);
   assert(cam->thread);
   while (WaitForSingleObject(cam->thread, 1) == WAIT_TIMEOUT)
      if (mf_poll(cam, NULL, NULL, take_loan))
         break;
   assert(borrowed);
   assert(WaitForSingleObject(cam->thread, 1000) == WAIT_OBJECT_0);
   assert(!mf_poll(cam, NULL, NULL, take_loan));
   ResetEvent(advance);
   offer(cam);
   assert(cam->copying);
   const BYTE *copied = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   assert(copied && copied != loan_bytes && copied[3] == 4 && copied[5] == 90);
   WIN_CAMERA_RELEASE(type);
   CloseHandle(advance);
   mf_destroy(cam);
}

static void read_file(mf_api_t &api, const WCHAR *path, bool planar, bool cancel)
{
   mf_camera_t cam = {};
   IMFAttributes *attrs = NULL;
   mf_completion_t *done;
   IMFSourceReader *reader = NULL;
   HRESULT (WINAPI *from_url)(LPCWSTR, IMFAttributes*, IMFSourceReader**) = NULL;
   assert(win_camera_symbol(api.rw, "MFCreateSourceReaderFromURL", from_url));
   done = mf_completion_create();
   assert(done && done->event);
   assert(SUCCEEDED(api.attributes(&attrs, 1)));
   assert(SUCCEEDED(attrs->lpVtbl->SetUnknown(attrs, MF_SOURCE_READER_ASYNC_CALLBACK, (IUnknown*)&done->iface)));
   assert(SUCCEEDED(from_url(path, attrs, &reader)));
   cam.thread = GetCurrentThread();
   cam.planar = planar;
   cam.started = CreateEvent(NULL, FALSE, FALSE, NULL);
   cam.quit = CreateEvent(NULL, TRUE, cancel, NULL);
   mf_stream(&cam, &api, reader, done);
   assert(WaitForSingleObject(cam.started, 0) == WAIT_OBJECT_0);
   if (!cancel)
      assert(mf_poll(&cam, rgb, NULL, planes));
   assert(!mf_poll(&cam, rgb, NULL, planes));
   WIN_CAMERA_RELEASE(reader);
   WIN_CAMERA_RELEASE(attrs);
   mf_release(&done->iface);
   CloseHandle(cam.started);
   CloseHandle(cam.quit);
   free(cam.storage);
   cam.storage = NULL;
}

int main(int argc, char **argv)
{
   assert(camera_mf_available());
   assert(!mf_init(NULL, 1u << RETRO_CAMERA_BUFFER_OPENGL_TEXTURE, 0));
   mf_camera_t *cam = (mf_camera_t*)mf_init("video=Missing test camera", 6, 0);
   assert(cam && !wcscmp(cam->name, L"Missing test camera"));
   assert(!mf_start(cam) && !mf_start(cam));
   mf_destroy(cam);
   assert(SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)));
   mf_api_t api;
   assert(mf_load(&api) && SUCCEEDED(api.startup(MF_VERSION, MFSTARTUP_FULL)));
   synthetic(api);
   loan_test(api);
   if (argc > 1)
   {
      WCHAR path[MAX_PATH];
      assert(MultiByteToWideChar(CP_ACP, 0, argv[1], -1, path, MAX_PATH));
      movie = true;
      read_file(api, path, true, true);
      read_file(api, path, true, false);
      read_file(api, path, false, false);
      assert(frames == 5);
   }
   api.shutdown();
   mf_unload(&api);
   CoUninitialize();
   return 0;
}
