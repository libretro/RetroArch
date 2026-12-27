/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include "mf_camera.h"
#ifdef HAVE_MF_CAMERA

/* Expose the SDK interfaces locally, even for an XP-targeted frontend.
 * All MF entry points are resolved at runtime. */
#undef WINVER
#undef _WIN32_WINNT
#define WINVER 0x0602
#define _WIN32_WINNT 0x0602
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#include <initguid.h>
#include <windows.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <formats/image_yuv_blit.h>
#include <gfx/scaler/pixconv.h>
#include <queues/retro_triple_buffer.h>
#include "../camera_driver.h"
#include "windows_camera.h"

/* mfapi.h contains C++ inline methods incompatible with CINTERFACE.
 * Use the Windows 7 startup version and the published attribute IDs. */
#define MF_VERSION 0x00020070
#define MFSTARTUP_FULL 0
DEFINE_GUID(MF_MT_MAJOR_TYPE,
      0x48eba18e, 0xf8c9, 0x4687, 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f);
DEFINE_GUID(MF_MT_SUBTYPE,
      0xf7e34c9a, 0x42e8, 0x4714, 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5);
DEFINE_GUID(MF_MT_FRAME_SIZE,
      0x1652c33d, 0xd6b2, 0x4012, 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d);
DEFINE_GUID(MF_MT_FRAME_RATE,
      0xc459a2e8, 0x3d2c, 0x4e44, 0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0);
DEFINE_GUID(MF_MT_YUV_MATRIX,
      0x3e23d450, 0x2c75, 0x4d25, 0xa0, 0x0e, 0xb9, 0x16, 0x70, 0xd1, 0x23, 0x27);
DEFINE_GUID(MF_MT_VIDEO_NOMINAL_RANGE,
      0xc21b8ee5, 0xb956, 0x4071, 0x8d, 0xaf, 0x32, 0x5e, 0xdf, 0x5c, 0xab, 0x11);
DEFINE_GUID(MF_MT_DEFAULT_STRIDE,
      0x644b4e48, 0x1e02, 0x4516, 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6);
DEFINE_GUID(MFMediaType_Video,
      0x73646976, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
DEFINE_GUID(MF_LOW_LATENCY,
      0x9c27891a, 0xed7a, 0x40e1, 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee);
DEFINE_GUID(MFVideoFormat_NV12,
      0x3231564e, 0, 0x10, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71);
DEFINE_GUID(MFVideoFormat_YUY2,
      0x32595559, 0, 0x10, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71);
DEFINE_GUID(MFVideoFormat_RGB32,
      22, 0, 0x10, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71);

/* Keep the interface IDs local so MSVC does not require mfuuid.lib. */
static const GUID mf_source_iid = {0x279a808d,0xaec7,0x40c8,{0x9c,0x6b,0xa6,0xb4,0x92,0xc7,0x8a,0x66}};
static const GUID mf_surface_iid = {0x7dc9d5f9,0x9ed9,0x44ec,{0x9b,0xbf,0x06,0x00,0xbb,0x58,0x9f,0xbb}};
static const GUID mf_callback_iid = {0xdeec8d99,0xfa1d,0x4d82,{0x84,0xc2,0x2c,0x89,0x69,0x94,0x48,0x67}};
static const DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;

typedef struct mf_api
{
   HMODULE platform, mf, rw;
   HRESULT (WINAPI *startup)(ULONG, DWORD);
   HRESULT (WINAPI *shutdown)(void);
   HRESULT (WINAPI *attributes)(IMFAttributes**, UINT32);
   HRESULT (WINAPI *media_type)(IMFMediaType**);
   HRESULT (WINAPI *enumerate)(IMFAttributes*, IMFActivate***, UINT32*);
   HRESULT (WINAPI *create)(IMFMediaSource*, IMFAttributes*, IMFSourceReader**);
} mf_api_t;

/* Exactly one asynchronous request in flight. The callback never touches
 * frontend state or the reader. It can outlive a cancelled request. */
typedef struct mf_completion
{
   IMFSourceReaderCallback iface;
   LONG refs;
   HANDLE event;
   IMFSample *sample;
   HRESULT status;
   DWORD flags;
} mf_completion_t;

typedef struct mf_camera
{
   WCHAR *name;
   HANDLE thread, started, quit, returned;
   WCHAR *identity;
   bool connected, copying, in_callback, stop_pending, free_pending;
   LONG offered;
   const BYTE *loan;
   unsigned loan_pitch;
   unsigned dims, w, h, flags;
   bool planar;
   GUID format;
   LONG stride;
   BYTE *storage;
   retro_triple_buffer_t frames;
} mf_camera_t;

static void mf_unload(mf_api_t *api)
{
   if (api->rw)
      FreeLibrary(api->rw);
   if (api->mf)
      FreeLibrary(api->mf);
   if (api->platform)
      FreeLibrary(api->platform);
}

static bool mf_load(mf_api_t *api)
{
   memset(api, 0, sizeof(*api));
   return (api->platform = win_camera_system_library(L"mfplat.dll"))
      && (api->mf = win_camera_system_library(L"mf.dll"))
      && (api->rw = win_camera_system_library(L"mfreadwrite.dll"))
      && win_camera_symbol(api->platform, "MFStartup", api->startup)
      && win_camera_symbol(api->platform, "MFShutdown", api->shutdown)
      && win_camera_symbol(api->platform, "MFCreateAttributes", api->attributes)
      && win_camera_symbol(api->platform, "MFCreateMediaType", api->media_type)
      && win_camera_symbol(api->mf, "MFEnumDeviceSources", api->enumerate)
      && win_camera_symbol(api->rw, "MFCreateSourceReaderFromMediaSource", api->create);
}

static bool mf_matches(IMFActivate *device, const WCHAR *name, REFGUID key)
{
   bool match;
   WCHAR *value = NULL;
   UINT32 length;
   if (FAILED(device->lpVtbl->GetAllocatedString(device, key, &value, &length)))
      return false;
   match = !lstrcmpiW(value, name);
   CoTaskMemFree(value);
   return match;
}

static bool mf_open_device(mf_api_t *api, const WCHAR *name, IMFMediaSource **source,
      win_camera_step_t *step, WCHAR **identity)
{
   IMFAttributes *attrs = NULL;
   IMFActivate **devices = NULL;
   UINT32 i, count = 0;
   bool selected = false;
   if (FAILED(api->attributes(&attrs, 1))
         || FAILED(attrs->lpVtbl->SetGUID(attrs, WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE),
               WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
         || FAILED(api->enumerate(attrs, &devices, &count)))
      goto done;
   for (i = 0; i < count; i++)
   {
      IMFActivate *d = devices[i];
      if (step)
      {
         WCHAR *friendly = NULL;
         UINT32 length;
         if (SUCCEEDED(d->lpVtbl->GetAllocatedString(d, WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME),
                  &friendly, &length)))
         {
            win_camera_step_add(step, friendly);
            CoTaskMemFree(friendly);
         }
      }
      else if (!selected && (!name || mf_matches(d, name, WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME))
            || mf_matches(d, name, WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK))))
      {
         selected = true;
         if (SUCCEEDED(d->lpVtbl->ActivateObject(d, WIN_CAMERA_REF(mf_source_iid), (void**)source))
               && identity && !*identity)
         {
            UINT32 length;
            d->lpVtbl->GetAllocatedString(d, WIN_CAMERA_REF(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK),
                  identity, &length);
         }
      }
      d->lpVtbl->Release(d);
   }
done:
   WIN_CAMERA_RELEASE(attrs);
   CoTaskMemFree(devices);
   return source && *source != NULL;
}

static ULONG WINAPI mf_addref(IMFSourceReaderCallback *iface)
{
   mf_completion_t *done = (mf_completion_t*)iface;
   return InterlockedIncrement(&done->refs);
}

static ULONG WINAPI mf_release(IMFSourceReaderCallback *iface)
{
   mf_completion_t *done = (mf_completion_t*)iface;
   LONG left = InterlockedDecrement(&done->refs);
   if (!left)
   {
      WIN_CAMERA_RELEASE(done->sample);
      if (done->event)
         CloseHandle(done->event);
      free(done);
   }
   return left;
}

static HRESULT WINAPI mf_query(IMFSourceReaderCallback *iface, REFIID id, void **out)
{
   if (!out)
      return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(id, WIN_CAMERA_REF(IID_IUnknown))
         && !IsEqualIID(id, WIN_CAMERA_REF(mf_callback_iid)))
      return E_NOINTERFACE;
   *out = iface;
   mf_addref(iface);
   return S_OK;
}

static HRESULT WINAPI mf_read(IMFSourceReaderCallback *iface, HRESULT hr,
      DWORD index, DWORD flags, LONGLONG time, IMFSample *sample)
{
   mf_completion_t *done = (mf_completion_t*)iface;
   (void)index;
   (void)time;
   if (sample)
      sample->lpVtbl->AddRef(sample);
   done->sample = sample;
   done->flags  = flags;
   done->status = hr;
   SetEvent(done->event);
   return S_OK;
}

static HRESULT WINAPI mf_flush(IMFSourceReaderCallback *iface, DWORD index)
{
   (void)iface;
   (void)index;
   return S_OK;
}

static HRESULT WINAPI mf_event(IMFSourceReaderCallback *iface, DWORD index,
      IMFMediaEvent *event)
{
   (void)iface;
   (void)index;
   (void)event;
   return S_OK;
}

static mf_completion_t *mf_completion_create(void)
{
   static IMFSourceReaderCallbackVtbl mf_callbacks = {
      mf_query, mf_addref, mf_release, mf_read, mf_flush, mf_event
   };

   mf_completion_t *done = (mf_completion_t*)calloc(1, sizeof(*done));
   if (done)
   {
      done->iface.lpVtbl = &mf_callbacks;
      done->refs = 1;
      done->event = CreateEvent(NULL, TRUE, FALSE, NULL);
      done->status = E_FAIL;
   }
   return done;
}

static bool mf_dimensions(IMFMediaType *type, unsigned *w, unsigned *h)
{
   UINT64 size;
   if (FAILED(type->lpVtbl->GetUINT64(type, WIN_CAMERA_REF(MF_MT_FRAME_SIZE), &size)))
      return false;
   *w = (unsigned)(size >> 32);
   *h = (unsigned)size;
   return *w && *h && *w <= 8192 && *h <= 8192 && !(*w & 1) && !(*h & 1);
}

/* Set an actual camera mode before asking the reader for decoded video.
 * Prefer NV12, then packed 4:2:2, then RGB32, at the closest size. */
static bool mf_choose_mode(mf_api_t *api, IMFSourceReader *reader, unsigned dims)
{
   unsigned target_w = VIDEO_SCALE_W(dims) ? VIDEO_SCALE_W(dims) : 640;
   unsigned target_h = VIDEO_SCALE_H(dims) ? VIDEO_SCALE_H(dims) : 480;
   unsigned best = UINT_MAX;
   double fastest = 0;
   IMFMediaType *mode = NULL, *native = NULL, *decoded = NULL;
   DWORD i;
   bool ok = false;
   unsigned native_score = UINT_MAX;
   bool decode = false;
   for (i = 0; ; i++)
   {
      IMFMediaType *type = NULL;
      GUID fmt;
      unsigned w, h, rank, score;
      double fps;
      UINT64 rate = 0;
      if (FAILED(reader->lpVtbl->GetNativeMediaType(reader, video, i, &type)))
         break;
      if (!mf_dimensions(type, &w, &h) || FAILED(type->lpVtbl->GetGUID(type, WIN_CAMERA_REF(MF_MT_SUBTYPE), &fmt)))
      {
         WIN_CAMERA_RELEASE(type);
         continue;
      }
      rank = WIN_CAMERA_EQUAL(fmt, MFVideoFormat_NV12) ? 0 :
            WIN_CAMERA_EQUAL(fmt, MFVideoFormat_YUY2) ? 1 : WIN_CAMERA_EQUAL(fmt, MFVideoFormat_RGB32) ? 2 : 3;
      score = 4 * (abs((int)target_w - (int)w)
            + abs((int)target_h - (int)h)) + rank;
      type->lpVtbl->GetUINT64(type, WIN_CAMERA_REF(MF_MT_FRAME_RATE), &rate);
      fps = (UINT32)rate ? (double)(rate >> 32) / (UINT32)rate : 0;
      if (rank < 3 && score < native_score)
      {
         WIN_CAMERA_RELEASE(native);
         native = type;
         native->lpVtbl->AddRef(native);
         native_score = score;
      }
      if (score < best || (score == best && fps > fastest))
      {
         WIN_CAMERA_RELEASE(mode);
         mode = type;
         type = NULL;
         decode = rank == 3;
         best = score;
         fastest = fps;
      }
      WIN_CAMERA_RELEASE(type);
   }
   if (mode && SUCCEEDED(reader->lpVtbl->SetCurrentMediaType(reader, video, NULL, mode)))
   {
      if (!decode)
      {
         ok = true;
         goto done;
      }
      if (SUCCEEDED(api->media_type(&decoded))
            && SUCCEEDED(decoded->lpVtbl->SetGUID(decoded, WIN_CAMERA_REF(MF_MT_MAJOR_TYPE), WIN_CAMERA_REF(MFMediaType_Video))))
      {
         const GUID *formats[] = {&MFVideoFormat_NV12, &MFVideoFormat_YUY2};
         for (i = 0; i < 2; i++)
            if (SUCCEEDED(decoded->lpVtbl->SetGUID(decoded, WIN_CAMERA_REF(MF_MT_SUBTYPE), WIN_CAMERA_REF(*formats[i])))
                  && SUCCEEDED(reader->lpVtbl->SetCurrentMediaType(reader, video, NULL, decoded)))
            {
               ok = true;
               goto done;
            }
      }
   }
   /* A compressed mode can be advertised without a usable decoder. */
   ok = native && native != mode
         && SUCCEEDED(reader->lpVtbl->SetCurrentMediaType(reader, video, NULL, native));
done:
   WIN_CAMERA_RELEASE(decoded);
   WIN_CAMERA_RELEASE(native);
   WIN_CAMERA_RELEASE(mode);
   return ok;
}

static unsigned mf_row_bytes(mf_camera_t *cam)
{
   return cam->w * (WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_NV12) ? 1 :
         WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_YUY2) ? 2 : 4);
}

static bool mf_prepare(mf_camera_t *cam, IMFMediaType *type)
{
   UINT32 value;
   size_t pixels, bytes;
   if (cam->connected)
   {
      unsigned width, height;
      GUID subtype;
      if (!mf_dimensions(type, &width, &height) || width != cam->w || height != cam->h
            || FAILED(type->lpVtbl->GetGUID(type, WIN_CAMERA_REF(MF_MT_SUBTYPE), &subtype)) || !WIN_CAMERA_EQUAL(subtype, cam->format))
         return false;
      if (SUCCEEDED(type->lpVtbl->GetUINT32(type, WIN_CAMERA_REF(MF_MT_DEFAULT_STRIDE), &value)))
         cam->stride = (LONG)value;
      return true;
   }
   if (!mf_dimensions(type, &cam->w, &cam->h) || FAILED(type->lpVtbl->GetGUID(type, WIN_CAMERA_REF(MF_MT_SUBTYPE), &cam->format))
         || (!WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_NV12) && !WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_YUY2)
            && !WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_RGB32)))
      return false;
   cam->flags = 0;
   if (!WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_RGB32))
   {
      if (SUCCEEDED(type->lpVtbl->GetUINT32(type, WIN_CAMERA_REF(MF_MT_YUV_MATRIX), &value))
            && value == MFVideoTransferMatrix_BT709)
         cam->flags |= RETRO_CAMERA_PLANAR_BT709;
      if (SUCCEEDED(type->lpVtbl->GetUINT32(type, WIN_CAMERA_REF(MF_MT_VIDEO_NOMINAL_RANGE), &value))
            && value == MFNominalRange_0_255)
         cam->flags |= RETRO_CAMERA_PLANAR_FULL_RANGE;
   }
   cam->stride = SUCCEEDED(type->lpVtbl->GetUINT32(type, WIN_CAMERA_REF(MF_MT_DEFAULT_STRIDE), &value))
         ? (LONG)value : (LONG)mf_row_bytes(cam);
   pixels = cam->w * cam->h;
   bytes = cam->planar ? pixels + pixels / 2 : pixels * 4;
   free(cam->storage);
   cam->storage = (BYTE*)malloc(3 * bytes);
   if (!cam->storage)
      return false;
   retro_triple_buffer_init(&cam->frames, cam->storage, cam->storage + bytes, cam->storage + 2 * bytes);
   return true;
}

/* Lock2D supplies the first displayed row, including for bottom-up RGB.
 * A plain buffer instead starts at its lowest address. */
static void mf_publish(mf_camera_t *cam, const BYTE *src, LONG pitch, const DWORD *length)
{
   unsigned step, rows, y;
   BYTE *out;
   if (!src || pitch < -65536 || pitch > 65536
         || (pitch < 0 && !WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_RGB32)))
      return;
   step = (unsigned)abs(pitch);
   rows = WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_NV12) ? cam->h + cam->h / 2 : cam->h;
   if (step < mf_row_bytes(cam) || (length && *length < step * rows))
      return;
   if (length && pitch < 0)
      src += step * (cam->h - 1);

   out = (BYTE*)retro_triple_buffer_back(&cam->frames);
   if (WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_RGB32))
   {
      if (cam->planar)
      {
         BYTE *planes[3];
         int strides[3];
         planes[0] = out;
         planes[1] = out + cam->w * cam->h;
         planes[2] = NULL;
         strides[0] = (int)cam->w;
         strides[1] = (int)cam->w;
         strides[2] = 0;
         conv_argb8888_yuv420(planes, strides, src, cam->w, cam->h, pitch, 0);
      }
      else
         for (y = 0; y < cam->h; y++)
            memcpy(out + y * cam->w * 4, src + (ptrdiff_t)y * pitch, cam->w * 4);
   }
   else if (WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_YUY2))
   {
      if (cam->planar)
         image_yuv_422_to_nv12(out, out + cam->w * cam->h, src, step, cam->w, cam->h);
      else
         conv_yuyv_argb8888(out, src, cam->w, cam->h, cam->w * 4, pitch);
   }
   else if (!cam->planar)
   {
      unsigned color = (cam->flags & RETRO_CAMERA_PLANAR_BT709 ? IMAGE_YUV_FLAG_BT709 : 0)
            | (cam->flags & RETRO_CAMERA_PLANAR_FULL_RANGE ? IMAGE_YUV_FLAG_FULL_RANGE : 0);
      image_yuv_nv12_to_rgb32((uint32_t*)out, cam->w, src, step,
            src + cam->h * step, step, cam->w, cam->h, color);
   }
   else if (step == cam->w)
      memcpy(out, src, cam->w * rows);
   else
      for (y = 0; y < rows; y++)
         memcpy(out + y * cam->w, src + y * step, cam->w);
   retro_triple_buffer_publish(&cam->frames);
}

/* The next read is already in flight. Lend a locked system-memory
 * surface until the callback returns or a newer sample arrives.
 * Only the worker touches COM. A single-buffer device may need its
 * buffer back before it can complete another read. */
static void mf_deliver(mf_camera_t *cam, const BYTE *data,
      LONG pitch, const DWORD *length, HANDLE next)
{
   unsigned rows = WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_NV12) ? cam->h + cam->h / 2 : cam->h;
   if (!cam->copying && cam->returned && next && data && pitch > 0 && pitch <= 65536
         && (unsigned)pitch >= mf_row_bytes(cam)
         && (!length || *length >= rows * (unsigned)pitch)
         && ((cam->planar && WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_NV12))
            || (!cam->planar && WIN_CAMERA_EQUAL(cam->format, MFVideoFormat_RGB32) && !(pitch & 3)
               && !((uintptr_t)data & 3))))
   {
      DWORD wake;
      HANDLE events[3];
      events[0] = cam->quit;
      events[1] = cam->returned;
      events[2] = next;
      ResetEvent(cam->returned);
      cam->loan = data;
      cam->loan_pitch = pitch;
      InterlockedExchange(&cam->offered, 1);
      wake = WaitForMultipleObjects(3, events, FALSE, 100);
      if (InterlockedCompareExchange(&cam->offered, 0, 1) == 2)
      {
         /* The callback owns the bytes even across cancellation. */
         WaitForSingleObject(cam->returned, INFINITE);
         InterlockedExchange(&cam->offered, 0);
         return;
      }
      if (wake != WAIT_TIMEOUT)
         return;
      cam->copying = true;
   }
   mf_publish(cam, data, pitch, length);
}

static void mf_receive(mf_camera_t *cam, IMFSample *sample, HANDLE next)
{
   IMFMediaBuffer *buffer = NULL;
   IMF2DBuffer *surface = NULL;
   DWORD count, length;
   BYTE *data;
   LONG pitch;
   if (FAILED(sample->lpVtbl->GetBufferCount(sample, &count)) || !count)
      return;
   if (count == 1)
   {
      if (FAILED(sample->lpVtbl->GetBufferByIndex(sample, 0, &buffer)))
         return;
   }
   else if (FAILED(sample->lpVtbl->ConvertToContiguousBuffer(sample, &buffer)))
      return;

   if (SUCCEEDED(buffer->lpVtbl->QueryInterface(buffer, WIN_CAMERA_REF(mf_surface_iid), (void**)&surface))
         && SUCCEEDED(surface->lpVtbl->Lock2D(surface, &data, &pitch)))
   {
      mf_deliver(cam, data, pitch, NULL, next);
      surface->lpVtbl->Unlock2D(surface);
   }
   else if (SUCCEEDED(buffer->lpVtbl->Lock(buffer, &data, NULL, &length)))
   {
      mf_deliver(cam, data, cam->stride, &length, next);
      buffer->lpVtbl->Unlock(buffer);
   }
   WIN_CAMERA_RELEASE(surface);
   WIN_CAMERA_RELEASE(buffer);
}

static void mf_stream(mf_camera_t *cam, mf_api_t *api,
      IMFSourceReader *reader, mf_completion_t *done)
{
   IMFMediaType *type = NULL;
   HANDLE events[2];
   if (!mf_choose_mode(api, reader, cam->dims)
         || FAILED(reader->lpVtbl->GetCurrentMediaType(reader, video, &type))
         || !mf_prepare(cam, type))
   {
      WIN_CAMERA_RELEASE(type);
      return;
   }
   WIN_CAMERA_RELEASE(type);
   events[0] = cam->quit;
   events[1] = done->event;
   if (FAILED(reader->lpVtbl->ReadSample(reader, video, 0, NULL, NULL, NULL, NULL)))
      return;
   if (!cam->connected)
   {
      cam->connected = true;
      SetEvent(cam->started);
   }
   for (;;)
   {
      IMFSample *sample;
      /* A removed or suspended source can leave a read pending. */
      if (WaitForMultipleObjects(2, events, FALSE, 5000) != WAIT_OBJECT_0 + 1)
      {
         reader->lpVtbl->Flush(reader, video);
         break;
      }
      sample = done->sample;
      done->sample = NULL;
      /* Never interpret a changed format with the previous layout. */
      if (FAILED(done->status) || (done->flags & (MF_SOURCE_READERF_ERROR
            | MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)))
      {
         WIN_CAMERA_RELEASE(sample);
         break;
      }
      ResetEvent(done->event);
      if (FAILED(reader->lpVtbl->ReadSample(reader, video, 0, NULL, NULL, NULL, NULL)))
      {
         WIN_CAMERA_RELEASE(sample);
         break;
      }
      if (sample)
         mf_receive(cam, sample, done->event);
      WIN_CAMERA_RELEASE(sample);
   }
}

static void mf_capture(mf_camera_t *cam, mf_api_t *api, IMFMediaSource *source)
{
   IMFAttributes *attrs = NULL;
   IMFSourceReader *reader = NULL;
   mf_completion_t *done = mf_completion_create();
   if (!done)
      return;
   if (done->event && SUCCEEDED(api->attributes(&attrs, 2))
         && SUCCEEDED(attrs->lpVtbl->SetUnknown(attrs, WIN_CAMERA_REF(MF_SOURCE_READER_ASYNC_CALLBACK),
               (IUnknown*)&done->iface)))
   {
      /* Windows 7 accepts unknown attributes and ignores this hint. */
      attrs->lpVtbl->SetUINT32(attrs, WIN_CAMERA_REF(MF_LOW_LATENCY), TRUE);
      if (SUCCEEDED(api->create(source, attrs, &reader)))
         mf_stream(cam, api, reader, done);
   }
   WIN_CAMERA_RELEASE(reader);
   WIN_CAMERA_RELEASE(attrs);
   mf_release(&done->iface);
}

static void mf_session(mf_camera_t *cam)
{
   mf_api_t api;
   if (mf_load(&api) && SUCCEEDED(api.startup(MF_VERSION, MFSTARTUP_FULL)))
   {
      IMFMediaSource *source = NULL;
      if (mf_open_device(&api, cam->identity ? cam->identity : cam->name,
               &source, NULL, &cam->identity))
      {
         mf_capture(cam, &api, source);
         source->lpVtbl->Shutdown(source);
         WIN_CAMERA_RELEASE(source);
      }
      api.shutdown();
   }
   mf_unload(&api);
}

static DWORD WINAPI mf_run(void *data)
{
   if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
   {
      mf_camera_t *cam = (mf_camera_t*)data;
      do
      {
         mf_session(cam);
      } while (cam->connected && cam->identity
            && WaitForSingleObject(cam->quit, 1000) == WAIT_TIMEOUT);
      CoTaskMemFree(cam->identity);
      cam->identity = NULL;
      CoUninitialize();
   }
   return 0;
}

static void mf_stop(void *data)
{
   mf_camera_t *cam = (mf_camera_t*)data;
   if (cam->thread)
   {
      SetEvent(cam->quit);
      if (cam->in_callback)
      {
         cam->stop_pending = true;
         return;
      }
      cam->stop_pending = false;
      WaitForSingleObject(cam->thread, INFINITE);
      CloseHandle(cam->thread);
      cam->thread = NULL;
      cam->connected = cam->copying = false;
      free(cam->storage);
      cam->storage = NULL;
   }
}

static void mf_destroy(void *data)
{
   mf_camera_t *cam = (mf_camera_t*)data;
   mf_stop(cam);
   if (cam->in_callback)
   {
      cam->free_pending = true;
      return;
   }
   if (cam->returned)
      CloseHandle(cam->returned);
   if (cam->started)
      CloseHandle(cam->started);
   if (cam->quit)
      CloseHandle(cam->quit);
   free(cam->name);
   free(cam);
}

static void *mf_init(const char *device, uint64_t caps, unsigned dims)
{
   mf_camera_t *cam;
   if (!(caps & ((1u << RETRO_CAMERA_BUFFER_PLANAR)
         | (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER))))
      return NULL;
   cam = (mf_camera_t*)calloc(1, sizeof(*cam));
   if (!cam)
      return NULL;
   cam->dims = dims;
   cam->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
   cam->returned = CreateEvent(NULL, TRUE, FALSE, NULL);
   cam->started = CreateEvent(NULL, FALSE, FALSE, NULL);
   cam->quit = CreateEvent(NULL, TRUE, FALSE, NULL);
   if (device && *device)
   {
      int n;
      if (!strncmp(device, "video=", 6))
         device += 6;
      n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, NULL, 0);
      if (n <= 1 || !(cam->name = (WCHAR*)malloc(n * sizeof(WCHAR)))
            || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, cam->name, n))
         goto error;
   }
   if (cam->started && cam->quit)
      return cam;
error:
   mf_destroy(cam);
   return NULL;
}

static bool mf_start(void *data)
{
   HANDLE events[2];
   mf_camera_t *cam = (mf_camera_t*)data;
   if (cam->thread)
   {
      if (WaitForSingleObject(cam->thread, 0) == WAIT_TIMEOUT)
         return true;
      mf_stop(cam);
   }
   ResetEvent(cam->quit);
   cam->thread = CreateThread(NULL, 0, mf_run, cam, 0, NULL);
   if (!cam->thread)
      return false;
   events[0] = cam->started;
   events[1] = cam->thread;
   if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0)
      return true;
   mf_stop(cam);
   return false;
}

static bool mf_poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t texture, retro_camera_frame_planar_t planar)
{
   mf_camera_t *cam = (mf_camera_t*)data;
   bool borrowed;
   const BYTE *buf;
   unsigned pitch;
   (void)texture;
   if (!cam->thread || cam->in_callback || (cam->planar ? !planar : !raw))
      return false;
   borrowed = InterlockedCompareExchange(&cam->offered, 2, 1) == 1;
   buf = borrowed ? cam->loan :
         (const BYTE*)retro_triple_buffer_take(&cam->frames);
   pitch = borrowed ? cam->loan_pitch : cam->w * (cam->planar ? 1 : 4);
   if (!buf)
      return false;
   cam->in_callback = true;
   if (cam->planar)
   {
      struct retro_camera_planar_frame f;
      memset(&f, 0, sizeof(f));
      f.width = cam->w;
      f.height = cam->h;
      f.flags = cam->flags;
      f.planes[0] = buf;
      f.planes[1] = buf + pitch * cam->h;
      f.planes[2] = f.planes[1] + 1;
      f.strides[0] = f.strides[1] = f.strides[2] = pitch;
      f.chroma_step = 2;
      planar(&f);
   }
   else
      raw((const uint32_t*)buf, cam->w, cam->h, pitch);
   if (borrowed)
      SetEvent(cam->returned);
   cam->in_callback = false;
   if (cam->free_pending)
      mf_destroy(cam);
   else if (cam->stop_pending)
      mf_stop(cam);
   return true;
}

bool camera_mf_step(char *device, size_t size, bool next)
{
   win_camera_step_t step;
   mf_api_t api;
   HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
   if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
      return false;
   win_camera_step_init(&step, device, next, false);
   if (mf_load(&api) && SUCCEEDED(api.startup(MF_VERSION, MFSTARTUP_FULL)))
   {
      mf_open_device(&api, NULL, NULL, &step, NULL);
      api.shutdown();
   }
   mf_unload(&api);
   if (SUCCEEDED(hr))
      CoUninitialize();
   return win_camera_step_apply(&step, device, size);
}

bool camera_mf_available(void)
{
   mf_api_t api;
   bool available = mf_load(&api);
   mf_unload(&api);
   return available;
}

camera_driver_t camera_mf = {
   mf_init, mf_destroy, mf_start,
   mf_stop, mf_poll, "mf"
};
#endif
