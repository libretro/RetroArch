/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later
 * Link with pixconv.c, image_yuv_blit.c, ole32 and uuid. Optional input:
 * ffmpeg -f lavfi -i color=red:s=64x48:r=30 -frames:v 8 -c:v libx264 red.mp4
 */
#ifndef HAVE_THREADS
#define HAVE_THREADS 1
#endif
#include "../../camera/drivers/mf_camera.cpp"
#include <assert.h>

using namespace mf_camera;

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

static void synthetic(Api &api)
{
   Camera cam = {};
   Ref<IMFMediaType> type;
   assert(SUCCEEDED(api.media_type(&type.p)));
   assert(SUCCEEDED(type->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)2 << 32) | 2)));
   assert(SUCCEEDED(type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709)));
   cam.thread = GetCurrentThread();
   cam.planar = true;
   assert(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)));
   assert(cam.prepare(type.p));
   BYTE padded[] = {1,2,0,0,3,4,0,0,50,90,0,0};
   DWORD length = 11;
   cam.publish(padded, 4, &length);
   assert(!poll(&cam, rgb, NULL, planes));
   length++;
   for (BYTE i = 1; i <= 10; i++)
   {
      padded[0] = i;
      cam.publish(padded, 4, &length);
   }
   assert(!poll(&cam, rgb, NULL, NULL));
   assert(poll(&cam, rgb, NULL, planes));
   assert(!poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   assert(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_YUY2)));
   assert(cam.prepare(type.p));
   BYTE packed[] = {10,40,2,80,3,60,4,100};
   cam.publish(packed, 4, NULL);
   assert(poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   cam.planar = false;
   assert(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)));
   assert(cam.prepare(type.p));
   uint32_t bottom_up[] = {1,2,3,4};
   length = sizeof(bottom_up);
   cam.publish((BYTE*)bottom_up, -8, &length);
   assert(poll(&cam, rgb, NULL, planes));
   free(cam.storage);
   cam.storage = NULL;
   assert(frames == 3);
}

static BYTE loan_bytes[] = {1,2,0,0,3,4,0,0,50,90,0,0};
static HANDLE advance;
static bool borrowed;

static DWORD WINAPI offer(void *data)
{
   Camera *cam = (Camera*)data;
   DWORD length = sizeof(loan_bytes);
   cam->deliver(loan_bytes, 4, &length, advance);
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

static void loan_test(Api &api)
{
   Camera *cam = (Camera*)init(NULL, 6, 0);
   Ref<IMFMediaType> type;
   assert(cam && SUCCEEDED(api.media_type(&type.p)));
   assert(SUCCEEDED(type->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)2 << 32) | 2)));
   assert(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)));
   assert(cam->prepare(type.p));
   BYTE *storage = cam->storage;
   cam->connected = true;
   assert(cam->prepare(type.p) && storage == cam->storage);
   assert(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_YUY2)));
   assert(!cam->prepare(type.p) && storage == cam->storage);
   advance = CreateEvent(NULL, TRUE, FALSE, NULL);
   cam->thread = CreateThread(NULL, 0, offer, cam, 0, NULL);
   assert(cam->thread);
   while (WaitForSingleObject(cam->thread, 1) == WAIT_TIMEOUT)
      if (poll(cam, NULL, NULL, take_loan))
         break;
   assert(borrowed);
   assert(WaitForSingleObject(cam->thread, 1000) == WAIT_OBJECT_0);
   assert(!poll(cam, NULL, NULL, take_loan));
   ResetEvent(advance);
   offer(cam);
   assert(cam->copying);
   const BYTE *copied = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   assert(copied && copied != loan_bytes && copied[3] == 4 && copied[5] == 90);
   CloseHandle(advance);
   destroy(cam);
}

static void read_file(Api &api, const WCHAR *path, bool planar, bool cancel)
{
   Camera cam = {};
   Ref<IMFAttributes> attrs;
   Ref<Completion> done;
   Ref<IMFSourceReader> reader;
   HRESULT (WINAPI *from_url)(LPCWSTR, IMFAttributes*, IMFSourceReader**) = NULL;
   assert(symbol(api.rw, "MFCreateSourceReaderFromURL", from_url));
   done.p = new(malloc(sizeof(Completion))) Completion;
   assert(SUCCEEDED(api.attributes(&attrs.p, 1)));
   assert(SUCCEEDED(attrs->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, done.p)));
   assert(SUCCEEDED(from_url(path, attrs.p, &reader.p)));
   cam.thread = GetCurrentThread();
   cam.planar = planar;
   cam.started = CreateEvent(NULL, FALSE, FALSE, NULL);
   cam.quit = CreateEvent(NULL, TRUE, cancel, NULL);
   cam.stream(api, reader.p, done.p);
   assert(WaitForSingleObject(cam.started, 0) == WAIT_OBJECT_0);
   if (!cancel)
      assert(poll(&cam, rgb, NULL, planes));
   assert(!poll(&cam, rgb, NULL, planes));
   CloseHandle(cam.started);
   CloseHandle(cam.quit);
   free(cam.storage);
   cam.storage = NULL;
}

int main(int argc, char **argv)
{
   assert(camera_mf_available());
   assert(!init(NULL, 1u << RETRO_CAMERA_BUFFER_OPENGL_TEXTURE, 0));
   Camera *cam = (Camera*)init("video=Missing test camera", 6, 0);
   assert(cam && !wcscmp(cam->name, L"Missing test camera"));
   assert(!start(cam) && !start(cam));
   destroy(cam);
   assert(SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)));
   Api api;
   assert(api.load() && SUCCEEDED(api.startup(MF_VERSION, MFSTARTUP_FULL)));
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
   CoUninitialize();
   return 0;
}
