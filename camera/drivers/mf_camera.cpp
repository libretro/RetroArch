/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include "mf_camera.h"
#ifdef HAVE_MF_CAMERA

/* Expose the SDK interfaces locally, even for an XP-targeted frontend.
 * All MF entry points are resolved at runtime. */
#undef WINVER
#undef _WIN32_WINNT
#define WINVER 0x0602
#define _WIN32_WINNT 0x0602
#define WIN32_LEAN_AND_MEAN
#include <initguid.h>
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <new>
#include <formats/image_yuv_blit.h>
#include <gfx/scaler/pixconv.h>
#include <queues/retro_triple_buffer.h>
#include "../camera_driver.h"
#include "windows_camera.h"

namespace mf_camera {

const DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;

template<class T> struct Ref
{
   T *p;
   Ref() : p(NULL) {}
   ~Ref() { if (p) p->Release(); }
   T *operator->() const { return p; }
private:
   Ref(const Ref&);
   Ref& operator=(const Ref&);
};

using win_camera::symbol;
using win_camera::system_library;

struct Api
{
   HMODULE platform, mf, rw;
   HRESULT (WINAPI *startup)(ULONG, DWORD);
   HRESULT (WINAPI *shutdown)();
   HRESULT (WINAPI *attributes)(IMFAttributes**, UINT32);
   HRESULT (WINAPI *media_type)(IMFMediaType**);
   HRESULT (WINAPI *enumerate)(IMFAttributes*, IMFActivate***, UINT32*);
   HRESULT (WINAPI *create)(IMFMediaSource*, IMFAttributes*, IMFSourceReader**);

   Api() : platform(NULL), mf(NULL), rw(NULL) {}
   ~Api()
   {
      if (rw) FreeLibrary(rw);
      if (mf) FreeLibrary(mf);
      if (platform) FreeLibrary(platform);
   }

   bool load()
   {
      return (platform = system_library(L"mfplat.dll"))
         && (mf = system_library(L"mf.dll"))
         && (rw = system_library(L"mfreadwrite.dll"))
         && symbol(platform, "MFStartup", startup)
         && symbol(platform, "MFShutdown", shutdown)
         && symbol(platform, "MFCreateAttributes", attributes)
         && symbol(platform, "MFCreateMediaType", media_type)
         && symbol(mf, "MFEnumDeviceSources", enumerate)
         && symbol(rw, "MFCreateSourceReaderFromMediaSource", create);
   }
};

static bool matches(IMFActivate *device, const WCHAR *name, REFGUID key)
{
   WCHAR *value = NULL;
   UINT32 length;
   if (FAILED(device->GetAllocatedString(key, &value, &length)))
      return false;
   bool match = !lstrcmpiW(value, name);
   CoTaskMemFree(value);
   return match;
}

static bool open_device(Api &api, const WCHAR *name, IMFMediaSource **source,
      win_camera::DeviceStep *step = NULL, WCHAR **identity = NULL)
{
   Ref<IMFAttributes> attrs;
   IMFActivate **devices = NULL;
   UINT32 count = 0;
   if (FAILED(api.attributes(&attrs.p, 1))
         || FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
               MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))
         || FAILED(api.enumerate(attrs.p, &devices, &count)))
      return false;
   bool selected = false;
   for (UINT32 i = 0; i < count; i++)
   {
      IMFActivate *d = devices[i];
      if (step)
      {
         WCHAR *friendly = NULL;
         UINT32 length;
         if (SUCCEEDED(d->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
                  &friendly, &length)))
         {
            step->add(friendly);
            CoTaskMemFree(friendly);
         }
      }
      else if (!selected && (!name || matches(d, name, MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)
            || matches(d, name, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK)))
      {
         selected = true;
         if (SUCCEEDED(d->ActivateObject(__uuidof(IMFMediaSource), (void**)source))
               && identity && !*identity)
         {
            UINT32 length;
            d->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,
                  identity, &length);
         }
      }
      d->Release();
   }
   CoTaskMemFree(devices);
   return source && *source != NULL;
}

/* Exactly one asynchronous request in flight. The callback never touches
 * frontend state or the reader. It can outlive a cancelled request. */
struct Completion : IMFSourceReaderCallback
{
   LONG refs;
   HANDLE event;
   IMFSample *sample;
   HRESULT status;
   DWORD flags;

   Completion() : refs(1), event(CreateEvent(NULL, TRUE, FALSE, NULL)),
         sample(NULL), status(E_FAIL), flags(0) {}
   ~Completion()
   {
      if (sample) sample->Release();
      if (event) CloseHandle(event);
   }
   STDMETHODIMP_(ULONG) AddRef() { return InterlockedIncrement(&refs); }
   STDMETHODIMP_(ULONG) Release()
   {
      LONG left = InterlockedDecrement(&refs);
      if (!left)
      {
         this->~Completion();
         free(this);
      }
      return left;
   }
   STDMETHODIMP QueryInterface(REFIID id, void **out)
   {
      if (!out) return E_POINTER;
      *out = NULL;
      if (id != IID_IUnknown && id != __uuidof(IMFSourceReaderCallback))
         return E_NOINTERFACE;
      *out = static_cast<IMFSourceReaderCallback*>(this);
      AddRef();
      return S_OK;
   }
   STDMETHODIMP OnReadSample(HRESULT hr, DWORD, DWORD f, LONGLONG, IMFSample *s)
   {
      if (s) s->AddRef();
      sample = s;
      flags  = f;
      status = hr;
      SetEvent(event);
      return S_OK;
   }
   STDMETHODIMP OnFlush(DWORD) { return S_OK; }
   STDMETHODIMP OnEvent(DWORD, IMFMediaEvent*) { return S_OK; }
};

static bool dimensions(IMFMediaType *type, unsigned &w, unsigned &h)
{
   UINT64 size;
   if (FAILED(type->GetUINT64(MF_MT_FRAME_SIZE, &size)))
      return false;
   w = (unsigned)(size >> 32);
   h = (unsigned)size;
   return w && h && w <= 8192 && h <= 8192 && !(w & 1) && !(h & 1);
}

/* Set an actual camera mode before asking the reader for decoded video.
 * Prefer NV12, then packed 4:2:2, then RGB32, at the closest size. */
static bool choose_mode(Api &api, IMFSourceReader *reader, unsigned dims)
{
   unsigned target_w = VIDEO_SCALE_W(dims) ? VIDEO_SCALE_W(dims) : 640;
   unsigned target_h = VIDEO_SCALE_H(dims) ? VIDEO_SCALE_H(dims) : 480;
   unsigned best = UINT_MAX;
   double fastest = 0;
   Ref<IMFMediaType> mode, native;
   unsigned native_score = UINT_MAX;
   bool decode = false;
   for (DWORD i = 0; ; i++)
   {
      Ref<IMFMediaType> type;
      GUID fmt;
      unsigned w, h;
      UINT64 rate = 0;
      if (FAILED(reader->GetNativeMediaType(video, i, &type.p)))
         break;
      if (!dimensions(type.p, w, h) || FAILED(type->GetGUID(MF_MT_SUBTYPE, &fmt)))
         continue;
      unsigned rank = fmt == MFVideoFormat_NV12 ? 0 :
            fmt == MFVideoFormat_YUY2 ? 1 : fmt == MFVideoFormat_RGB32 ? 2 : 3;
      unsigned score = 4 * (abs((int)target_w - (int)w)
            + abs((int)target_h - (int)h)) + rank;
      type->GetUINT64(MF_MT_FRAME_RATE, &rate);
      double fps = (UINT32)rate ? (double)(rate >> 32) / (UINT32)rate : 0;
      if (rank < 3 && score < native_score)
      {
         if (native.p) native->Release();
         native.p = type.p;
         native->AddRef();
         native_score = score;
      }
      if (score < best || (score == best && fps > fastest))
      {
         if (mode.p) mode->Release();
         mode.p = type.p;
         type.p = NULL;
         decode = rank == 3;
         best = score;
         fastest = fps;
      }
   }
   if (!mode.p)
      return false;
   if (SUCCEEDED(reader->SetCurrentMediaType(video, NULL, mode.p)))
   {
      if (!decode)
         return true;
      Ref<IMFMediaType> decoded;
      if (SUCCEEDED(api.media_type(&decoded.p))
            && SUCCEEDED(decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)))
      {
         const GUID *formats[] = {&MFVideoFormat_NV12, &MFVideoFormat_YUY2};
         for (unsigned i = 0; i < 2; i++)
            if (SUCCEEDED(decoded->SetGUID(MF_MT_SUBTYPE, *formats[i]))
                  && SUCCEEDED(reader->SetCurrentMediaType(video, NULL, decoded.p)))
               return true;
      }
   }
   /* A compressed mode can be advertised without a usable decoder. */
   return native.p && native.p != mode.p
         && SUCCEEDED(reader->SetCurrentMediaType(video, NULL, native.p));
}

struct Camera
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

   bool prepare(IMFMediaType *type)
   {
      UINT32 value;
      if (connected)
      {
         unsigned width, height;
         GUID subtype;
         if (!dimensions(type, width, height) || width != w || height != h
               || FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != format)
            return false;
         if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &value)))
            stride = (LONG)value;
         return true;
      }
      if (!dimensions(type, w, h) || FAILED(type->GetGUID(MF_MT_SUBTYPE, &format))
            || (format != MFVideoFormat_NV12 && format != MFVideoFormat_YUY2
               && format != MFVideoFormat_RGB32))
         return false;
      flags = 0;
      if (format != MFVideoFormat_RGB32)
      {
         if (SUCCEEDED(type->GetUINT32(MF_MT_YUV_MATRIX, &value))
               && value == MFVideoTransferMatrix_BT709)
            flags |= RETRO_CAMERA_PLANAR_BT709;
         if (SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &value))
               && value == MFNominalRange_0_255)
            flags |= RETRO_CAMERA_PLANAR_FULL_RANGE;
      }
      stride = SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &value))
            ? (LONG)value : (LONG)row_bytes();
      size_t pixels = w * h;
      size_t bytes = planar ? pixels + pixels / 2 : pixels * 4;
      free(storage);
      storage = (BYTE*)malloc(3 * bytes);
      if (!storage)
         return false;
      retro_triple_buffer_init(&frames, storage, storage + bytes, storage + 2 * bytes);
      return true;
   }

   unsigned row_bytes() const
   {
      return w * (format == MFVideoFormat_NV12 ? 1 :
            format == MFVideoFormat_YUY2 ? 2 : 4);
   }

   /* Lock2D supplies the first displayed row, including for bottom-up RGB.
    * A plain buffer instead starts at its lowest address. */
   void publish(const BYTE *src, LONG pitch, const DWORD *length)
   {
      if (!src || pitch < -65536 || pitch > 65536
            || (pitch < 0 && format != MFVideoFormat_RGB32))
         return;
      unsigned step = (unsigned)abs(pitch);
      unsigned rows = format == MFVideoFormat_NV12 ? h + h / 2 : h;
      if (step < row_bytes() || (length && *length < step * rows))
         return;
      if (length && pitch < 0)
         src += step * (h - 1);

      BYTE *out = (BYTE*)retro_triple_buffer_back(&frames);
      if (format == MFVideoFormat_RGB32)
      {
         if (planar)
         {
            BYTE *planes[] = {out, out + w * h, NULL};
            int strides[] = {(int)w, (int)w, 0};
            conv_argb8888_yuv420(planes, strides, src, w, h, pitch, 0);
         }
         else
            for (unsigned y = 0; y < h; y++)
               memcpy(out + y * w * 4, src + (ptrdiff_t)y * pitch, w * 4);
      }
      else if (format == MFVideoFormat_YUY2)
      {
         if (planar)
            image_yuv_422_to_nv12(out, out + w * h, src, step, w, h);
         else
            conv_yuyv_argb8888(out, src, w, h, w * 4, pitch);
      }
      else if (!planar)
      {
         unsigned color = (flags & RETRO_CAMERA_PLANAR_BT709 ? IMAGE_YUV_FLAG_BT709 : 0)
               | (flags & RETRO_CAMERA_PLANAR_FULL_RANGE ? IMAGE_YUV_FLAG_FULL_RANGE : 0);
         image_yuv_nv12_to_rgb32((uint32_t*)out, w, src, step,
               src + h * step, step, w, h, color);
      }
      else if (step == w)
         memcpy(out, src, w * rows);
      else
         for (unsigned y = 0; y < rows; y++)
            memcpy(out + y * w, src + y * step, w);
      retro_triple_buffer_publish(&frames);
   }

   /* The next read is already in flight. Lend a locked system-memory
    * surface until the callback returns or a newer sample arrives.
    * Only the worker touches COM. A single-buffer device may need its
    * buffer back before it can complete another read. */
   void deliver(const BYTE *data, LONG pitch, const DWORD *length, HANDLE next)
   {
      unsigned rows = format == MFVideoFormat_NV12 ? h + h / 2 : h;
      if (!copying && returned && next && data && pitch > 0 && pitch <= 65536
            && (unsigned)pitch >= row_bytes()
            && (!length || *length >= rows * (unsigned)pitch)
            && ((planar && format == MFVideoFormat_NV12)
               || (!planar && format == MFVideoFormat_RGB32 && !(pitch & 3)
                  && !((uintptr_t)data & 3))))
      {
         HANDLE events[] = {quit, returned, next};
         ResetEvent(returned);
         loan = data;
         loan_pitch = pitch;
         InterlockedExchange(&offered, 1);
         DWORD wake = WaitForMultipleObjects(3, events, FALSE, 100);
         if (InterlockedCompareExchange(&offered, 0, 1) == 2)
         {
            /* The callback owns the bytes even across cancellation. */
            WaitForSingleObject(returned, INFINITE);
            InterlockedExchange(&offered, 0);
            return;
         }
         if (wake != WAIT_TIMEOUT)
            return;
         copying = true;
      }
      publish(data, pitch, length);
   }

   void receive(IMFSample *sample, HANDLE next)
   {
      Ref<IMFMediaBuffer> buffer;
      Ref<IMF2DBuffer> surface;
      DWORD count, length;
      BYTE *data;
      LONG pitch;
      if (FAILED(sample->GetBufferCount(&count)) || !count)
         return;
      if (count == 1)
      {
         if (FAILED(sample->GetBufferByIndex(0, &buffer.p)))
            return;
      }
      else if (FAILED(sample->ConvertToContiguousBuffer(&buffer.p)))
         return;

      if (SUCCEEDED(buffer->QueryInterface(__uuidof(IMF2DBuffer), (void**)&surface.p))
            && SUCCEEDED(surface->Lock2D(&data, &pitch)))
      {
         deliver(data, pitch, NULL, next);
         surface->Unlock2D();
      }
      else if (SUCCEEDED(buffer->Lock(&data, NULL, &length)))
      {
         deliver(data, stride, &length, next);
         buffer->Unlock();
      }
   }

   void stream(Api &api, IMFSourceReader *reader, Completion *done)
   {
      Ref<IMFMediaType> type;
      if (!choose_mode(api, reader, dims)
            || FAILED(reader->GetCurrentMediaType(video, &type.p))
            || !prepare(type.p))
         return;
      HANDLE events[] = {quit, done->event};
      if (FAILED(reader->ReadSample(video, 0, NULL, NULL, NULL, NULL)))
         return;
      if (!connected)
      {
         connected = true;
         SetEvent(started);
      }
      for (;;)
      {
         /* A removed or suspended source can leave a read pending. */
         if (WaitForMultipleObjects(2, events, FALSE, 5000) != WAIT_OBJECT_0 + 1)
         {
            reader->Flush(video);
            break;
         }
         Ref<IMFSample> sample;
         sample.p = done->sample;
         done->sample = NULL;
         /* Never interpret a changed format with the previous layout. */
         if (FAILED(done->status) || (done->flags & (MF_SOURCE_READERF_ERROR
               | MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)))
            break;
         ResetEvent(done->event);
         if (FAILED(reader->ReadSample(video, 0, NULL, NULL, NULL, NULL)))
            break;
         if (sample.p)
            receive(sample.p, done->event);
      }
   }

   void capture(Api &api, IMFMediaSource *source)
   {
      Ref<IMFAttributes> attrs;
      Ref<Completion> done;
      Ref<IMFSourceReader> reader;
      void *memory = malloc(sizeof(Completion));
      if (!memory)
         return;
      done.p = new(memory) Completion;
      if (!done->event || FAILED(api.attributes(&attrs.p, 2))
            || FAILED(attrs->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, done.p)))
         return;
      /* Windows 7 accepts unknown attributes and ignores this hint. */
      attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
      if (SUCCEEDED(api.create(source, attrs.p, &reader.p)))
         stream(api, reader.p, done.p);
   }

   void session()
   {
      Api api;
      if (!api.load() || FAILED(api.startup(MF_VERSION, MFSTARTUP_FULL)))
         return;
      {
         Ref<IMFMediaSource> source;
         if (open_device(api, identity ? identity : name, &source.p, NULL, &identity))
         {
            capture(api, source.p);
            source->Shutdown();
         }
      }
      api.shutdown();
   }

   static DWORD WINAPI run(void *data)
   {
      if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
      {
         Camera *cam = (Camera*)data;
         do
         {
            cam->session();
         } while (cam->connected && cam->identity
               && WaitForSingleObject(cam->quit, 1000) == WAIT_TIMEOUT);
         CoTaskMemFree(cam->identity);
         cam->identity = NULL;
         CoUninitialize();
      }
      return 0;
   }
};

static void stop(void *data)
{
   Camera *cam = (Camera*)data;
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

static void destroy(void *data)
{
   Camera *cam = (Camera*)data;
   stop(cam);
   if (cam->in_callback)
   {
      cam->free_pending = true;
      return;
   }
   if (cam->returned) CloseHandle(cam->returned);
   if (cam->started) CloseHandle(cam->started);
   if (cam->quit) CloseHandle(cam->quit);
   free(cam->name);
   cam->~Camera();
   free(cam);
}

static void *init(const char *device, uint64_t caps, unsigned dims)
{
   if (!(caps & ((1u << RETRO_CAMERA_BUFFER_PLANAR)
         | (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER))))
      return NULL;
   void *memory = malloc(sizeof(Camera));
   if (!memory)
      return NULL;
   Camera *cam = new(memory) Camera();
   cam->dims = dims;
   cam->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
   cam->returned = CreateEvent(NULL, TRUE, FALSE, NULL);
   cam->started = CreateEvent(NULL, FALSE, FALSE, NULL);
   cam->quit = CreateEvent(NULL, TRUE, FALSE, NULL);
   if (device && *device)
   {
      if (!strncmp(device, "video=", 6))
         device += 6;
      int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, NULL, 0);
      if (n <= 1 || !(cam->name = (WCHAR*)malloc(n * sizeof(WCHAR)))
            || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, cam->name, n))
         goto error;
   }
   if (cam->started && cam->quit)
      return cam;
error:
   destroy(cam);
   return NULL;
}

static bool start(void *data)
{
   Camera *cam = (Camera*)data;
   if (cam->thread)
   {
      if (WaitForSingleObject(cam->thread, 0) == WAIT_TIMEOUT)
         return true;
      stop(cam);
   }
   ResetEvent(cam->quit);
   cam->thread = CreateThread(NULL, 0, Camera::run, cam, 0, NULL);
   if (!cam->thread)
      return false;
   HANDLE events[] = {cam->started, cam->thread};
   if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0)
      return true;
   stop(cam);
   return false;
}

static bool poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t, retro_camera_frame_planar_t planar)
{
   Camera *cam = (Camera*)data;
   if (!cam->thread || cam->in_callback || (cam->planar ? !planar : !raw))
      return false;
   bool borrowed = InterlockedCompareExchange(&cam->offered, 2, 1) == 1;
   const BYTE *buf = borrowed ? cam->loan :
         (const BYTE*)retro_triple_buffer_take(&cam->frames);
   unsigned pitch = borrowed ? cam->loan_pitch : cam->w * (cam->planar ? 1 : 4);
   if (!buf)
      return false;
   cam->in_callback = true;
   if (cam->planar)
   {
      retro_camera_planar_frame f = {};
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
      destroy(cam);
   else if (cam->stop_pending)
      stop(cam);
   return true;
}
}

bool camera_mf_step(char *device, size_t size, bool next)
{
   win_camera::DeviceStep step(device, next);
   mf_camera::Api api;
   HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
   if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
      return false;
   if (api.load() && SUCCEEDED(api.startup(MF_VERSION, MFSTARTUP_FULL)))
   {
      mf_camera::open_device(api, NULL, NULL, &step);
      api.shutdown();
   }
   if (SUCCEEDED(hr))
      CoUninitialize();
   return step.apply(device, size);
}

bool camera_mf_available(void)
{
   mf_camera::Api api;
   return api.load();
}

camera_driver_t camera_mf = {
   mf_camera::init, mf_camera::destroy, mf_camera::start,
   mf_camera::stop, mf_camera::poll, "mf"
};
#endif
