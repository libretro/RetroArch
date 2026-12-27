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

static HMODULE system_library(const WCHAR *name)
{
   WCHAR path[MAX_PATH + 32];
   UINT n = GetSystemDirectoryW(path, MAX_PATH);
   if (!n || n >= MAX_PATH || wcslen(name) >= 31)
      return NULL;
   path[n++] = L'\\';
   wcscpy(path + n, name);
   return LoadLibraryW(path);
}

template<class T> bool symbol(HMODULE lib, const char *name, T &dest)
{
   FARPROC f = GetProcAddress(lib, name);
   if (!f || sizeof(f) != sizeof(dest))
      return false;
   memcpy(&dest, &f, sizeof(f));
   return true;
}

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

static bool open_device(Api &api, const WCHAR *name, IMFMediaSource **source)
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
      if (!selected && (!name || matches(d, name, MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME)
            || matches(d, name, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK)))
      {
         selected = true;
         d->ActivateObject(__uuidof(IMFMediaSource), (void**)source);
      }
      d->Release();
   }
   CoTaskMemFree(devices);
   return *source != NULL;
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

   Completion() : refs(1), event(CreateEvent(NULL, FALSE, FALSE, NULL)),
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
   HANDLE thread, started, quit;
   unsigned dims, w, h, flags;
   bool planar;
   GUID format;
   LONG stride;
   BYTE *storage;
   retro_triple_buffer_t frames;

   bool prepare(IMFMediaType *type)
   {
      UINT32 value;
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

   void receive(IMFSample *sample)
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
         publish(data, pitch, NULL);
         surface->Unlock2D();
      }
      else if (SUCCEEDED(buffer->Lock(&data, NULL, &length)))
      {
         publish(data, stride, &length);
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
      bool first = true;
      while (SUCCEEDED(reader->ReadSample(video, 0, NULL, NULL, NULL, NULL)))
      {
         if (first)
         {
            SetEvent(started);
            first = false;
         }
         if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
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
         if (sample.p)
            receive(sample.p);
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
         if (open_device(api, name, &source.p))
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
         ((Camera*)data)->session();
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
      WaitForSingleObject(cam->thread, INFINITE);
      CloseHandle(cam->thread);
      cam->thread = NULL;
      free(cam->storage);
      cam->storage = NULL;
   }
}

static void destroy(void *data)
{
   Camera *cam = (Camera*)data;
   stop(cam);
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
   if (!cam->thread || (cam->planar ? !planar : !raw))
      return false;
   const BYTE *buf = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   if (!buf)
      return false;
   if (cam->planar)
   {
      retro_camera_planar_frame f = {};
      f.width = cam->w;
      f.height = cam->h;
      f.flags = cam->flags;
      f.planes[0] = buf;
      f.planes[1] = buf + cam->w * cam->h;
      f.planes[2] = f.planes[1] + 1;
      f.strides[0] = f.strides[1] = f.strides[2] = cam->w;
      f.chroma_step = 2;
      planar(&f);
   }
   else
      raw((const uint32_t*)buf, cam->w, cam->h, cam->w * 4);
   return true;
}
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
