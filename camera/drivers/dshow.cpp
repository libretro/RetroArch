/* RetroArch - DirectShow video capture
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dshow.h>
#include <new>
#include <queues/retro_triple_buffer.h>
#include <gfx/scaler/pixconv.h>
#include <formats/image_yuv_blit.h>
#include "../camera_driver.h"
#include "windows_camera.h"

#ifdef _MSC_VER
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#endif

namespace dshow_camera {
/* qedit.h disappeared from the Windows SDK. Only the two sample
 * grabber interfaces are needed. All filters are activated at runtime. */
const GUID grabber_class = {0xc1f400a0,0x3f08,0x11d3,{0x9f,0x0b,0,0x60,0x08,0x03,0x9e,0x37}};
const GUID renderer_class = {0xc1f400a4,0x3f08,0x11d3,{0x9f,0x0b,0,0x60,0x08,0x03,0x9e,0x37}};
const GUID grabber_iid = {0x6b652fff,0x11fe,0x4fce,{0x92,0xad,0x02,0x66,0xb5,0xd7,0xc7,0x8f}};
const GUID callback_iid = {0x0579154a,0x2b53,0x4994,{0xb0,0xd0,0xe7,0x73,0x14,0x8e,0xff,0x85}};
const GUID nv12 = {0x3231564e,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};

struct Callback : IUnknown
{
   STDMETHOD(SampleCB)(double, IMediaSample*) PURE;
   STDMETHOD(BufferCB)(double, BYTE*, long) PURE;
};

struct Grabber : IUnknown
{
   STDMETHOD(SetOneShot)(BOOL) PURE;
   STDMETHOD(SetMediaType)(const AM_MEDIA_TYPE*) PURE;
   STDMETHOD(GetConnectedMediaType)(AM_MEDIA_TYPE*) PURE;
   STDMETHOD(SetBufferSamples)(BOOL) PURE;
   STDMETHOD(GetCurrentBuffer)(long*, long*) PURE;
   STDMETHOD(GetCurrentSample)(IMediaSample**) PURE;
   STDMETHOD(SetCallback)(Callback*, long) PURE;
};

template<class T> struct Ref
{
   T *p;
   Ref() : p(NULL) {}
   ~Ref() { if (p) p->Release(); }
   T *operator->() const { return p; }
   HRESULT create(REFCLSID cls, REFIID iid)
   {
      return CoCreateInstance(cls, NULL, CLSCTX_INPROC_SERVER, iid, (void**)&p);
   }
private:
   Ref(const Ref&);
   Ref& operator=(const Ref&);
};

bool matches(IMoniker *moniker, const WCHAR *name)
{
   Ref<IPropertyBag> bag;
   if (!name)
      return true;
   if (FAILED(moniker->BindToStorage(NULL, NULL, IID_IPropertyBag, (void**)&bag.p)))
      return false;
   for (unsigned i = 0; i < 2; i++)
   {
      VARIANT v;
      VariantInit(&v);
      bool match = SUCCEEDED(bag->Read(i ? L"DevicePath" : L"FriendlyName", &v, NULL))
            && v.vt == VT_BSTR && v.bstrVal && !lstrcmpiW(name, v.bstrVal);
      VariantClear(&v);
      if (match)
         return true;
   }
   return false;
}

bool find_camera(const WCHAR *name, IBaseFilter **source,
      win_camera::DeviceStep *step = NULL, IMoniker **identity = NULL)
{
   Ref<ICreateDevEnum> devices;
   Ref<IEnumMoniker> list;
   if (FAILED(devices.create(CLSID_SystemDeviceEnum, IID_ICreateDevEnum))
         || devices->CreateClassEnumerator(CLSID_VideoInputDeviceCategory,
               &list.p, 0) != S_OK)
      return false;
   for (;;)
   {
      Ref<IMoniker> item;
      if (list->Next(1, &item.p, NULL) != S_OK)
         return false;
      if (step)
      {
         Ref<IPropertyBag> bag;
         VARIANT value;
         VariantInit(&value);
         if (SUCCEEDED(item->BindToStorage(NULL, NULL, IID_IPropertyBag, (void**)&bag.p))
               && SUCCEEDED(bag->Read(L"FriendlyName", &value, NULL))
               && value.vt == VT_BSTR)
            step->add(value.bstrVal);
         VariantClear(&value);
      }
      else if (identity && *identity ? item->IsEqual(*identity) == S_OK
            : matches(item.p, name))
      {
         if (FAILED(item->BindToObject(NULL, NULL, IID_IBaseFilter, (void**)source)))
            return false;
         if (identity && !*identity)
         {
            *identity = item.p;
            item->AddRef();
         }
         return true;
      }
   }
}

void clear_type(AM_MEDIA_TYPE *type)
{
   CoTaskMemFree(type->pbFormat);
   if (type->pUnk)
      type->pUnk->Release();
}

enum Format { NV12_FRAME, YUY2_FRAME, RGB24_FRAME, UNSUPPORTED };

struct Layout
{
   Format format;
   unsigned w, h, stride, bytes;

   bool read(const AM_MEDIA_TYPE &type)
   {
      if (type.formattype != FORMAT_VideoInfo || !type.pbFormat
            || type.cbFormat < sizeof(VIDEOINFOHEADER))
         return false;
      const BITMAPINFOHEADER &b = ((VIDEOINFOHEADER*)type.pbFormat)->bmiHeader;
      /* The grabber only accepts positive heights. YUV is top down,
       * RGB is a bottom-up DWORD-aligned DIB. Bound all byte counts. */
      if (b.biWidth <= 0 || b.biHeight <= 0
            || b.biWidth > 8192 || b.biHeight > 8192)
         return false;
      w = b.biWidth;
      h = b.biHeight;
      format = type.subtype == nv12 ? NV12_FRAME :
               type.subtype == MEDIASUBTYPE_YUY2 ? YUY2_FRAME :
               type.subtype == MEDIASUBTYPE_RGB24 ? RGB24_FRAME : UNSUPPORTED;
      if (format == UNSUPPORTED || (format != RGB24_FRAME && (w & 1))
            || (format == NV12_FRAME && (h & 1)))
         return false;
      unsigned rows = format == NV12_FRAME ? h + h / 2 : h;
      stride = format == NV12_FRAME ? w : format == YUY2_FRAME ?
            w * 2 : (w * 3 + 3) & ~3u;
      if (b.biSizeImage)
      {
         if (b.biSizeImage % rows || b.biSizeImage / rows < stride
               || b.biSizeImage / rows > 32768)
            return false;
         stride = b.biSizeImage / rows;
      }
      bytes = stride * rows;
      return true;
   }
};

/* Prefer the closest native mode, breaking ties by layout and frame
 * interval. Leave compressed-only devices to the graph builder. */
const GUID *choose_mode(ICaptureGraphBuilder2 *builder, IBaseFilter *source,
      unsigned dims)
{
   Ref<IAMStreamConfig> config;
   int count, size;
   if (FAILED(builder->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
            source, IID_IAMStreamConfig, (void**)&config.p))
         || FAILED(config->GetNumberOfCapabilities(&count, &size))
         || size != sizeof(VIDEO_STREAM_CONFIG_CAPS))
      return NULL;
   unsigned best = UINT_MAX;
   REFERENCE_TIME interval = 0;
   int index = -1;
   VIDEO_STREAM_CONFIG_CAPS caps;
   for (int i = 0; i < count; i++)
   {
      AM_MEDIA_TYPE *type = NULL;
      Layout layout;
      if (config->GetStreamCaps(i, &type, (BYTE*)&caps) != S_OK)
         continue;
      if (layout.read(*type))
      {
         unsigned w = VIDEO_SCALE_W(dims) ? VIDEO_SCALE_W(dims) : 640;
         unsigned h = VIDEO_SCALE_H(dims) ? VIDEO_SCALE_H(dims) : 480;
         unsigned score = 4 * (abs((int)w - (int)layout.w)
               + abs((int)h - (int)layout.h)) + layout.format;
         REFERENCE_TIME time = ((VIDEOINFOHEADER*)type->pbFormat)->AvgTimePerFrame;
         if (score < best || (score == best && time > 0
               && (!interval || time < interval)))
         {
            best = score;
            interval = time;
            index = i;
         }
      }
      clear_type(type);
      CoTaskMemFree(type);
   }
   AM_MEDIA_TYPE *type = NULL;
   const GUID *result = NULL;
   if (index >= 0 && config->GetStreamCaps(index, &type, (BYTE*)&caps) == S_OK)
   {
      if (SUCCEEDED(config->SetFormat(type)))
         result = type->subtype == nv12 ? &nv12 :
               type->subtype == MEDIASUBTYPE_YUY2 ? &MEDIASUBTYPE_YUY2 :
               &MEDIASUBTYPE_RGB24;
      clear_type(type);
      CoTaskMemFree(type);
   }
   return result;
}

/* One streaming thread writes, one frontend thread polls. Publish directly
 * into frontend storage. Never retain a device allocator sample
 * (some drivers have just one). */
struct Camera : Callback
{
   WCHAR *name;
   unsigned dims;
   bool raw, planar, use_planes, running;
   HANDLE thread, started, quit;
   Layout layout;
   LONG received;
   retro_triple_buffer_t frames;
   BYTE *storage;

   Camera() : name(NULL), running(false), thread(NULL), received(0), storage(NULL)
   {
      started = CreateEvent(NULL, FALSE, FALSE, NULL);
      quit    = CreateEvent(NULL, TRUE, FALSE, NULL);
   }

   ~Camera()
   {
      if (started) CloseHandle(started);
      if (quit) CloseHandle(quit);
      free(name);
      free(storage);
   }

   /* The owner joins the graph thread after it releases all filters. */
   STDMETHODIMP_(ULONG) AddRef() { return 2; }
   STDMETHODIMP_(ULONG) Release() { return 1; }
   STDMETHODIMP QueryInterface(REFIID id, void **out)
   {
      if (!out)
         return E_POINTER;
      *out = NULL;
      if (id != IID_IUnknown && id != callback_iid)
         return E_NOINTERFACE;
      *out = static_cast<Callback*>(this);
      AddRef();
      return S_OK;
   }

   bool prepare(const AM_MEDIA_TYPE &type)
   {
      if (!layout.read(type))
         return false;
      use_planes = planar && (!raw || layout.format != RGB24_FRAME);
      if (!use_planes && !raw)
         return false;
      size_t pixels = layout.w * layout.h;
      size_t size = use_planes ?
            pixels + ((layout.w + 1) & ~1u) * ((layout.h + 1) / 2) : pixels * 4;
      free(storage);
      storage = (BYTE*)malloc(3 * size);
      if (!storage)
         return false;
      retro_triple_buffer_init(&frames, storage, storage + size, storage + 2 * size);
      return true;
   }

   STDMETHODIMP SampleCB(double, IMediaSample*) { return E_NOTIMPL; }
   STDMETHODIMP BufferCB(double, BYTE *src, long length)
   {
      unsigned w = layout.w, h = layout.h, pitch = layout.stride;
      if (!src || length < (long)layout.bytes)
         return S_OK;
      BYTE *writer = (BYTE*)retro_triple_buffer_back(&frames);
      if (use_planes)
      {
         if (layout.format == RGB24_FRAME)
         {
            uint8_t *planes[] = {writer, writer + w * h, NULL};
            int strides[] = {(int)w, (int)((w + 1) & ~1u), 0};
            conv_pixels_yuv420(planes, strides, src + (h - 1) * pitch,
                  w, h, -(int)pitch, 3, 0);
         }
         else if (layout.format == YUY2_FRAME)
            image_yuv_422_to_nv12(writer, writer + w * h, src, pitch, w, h);
         else if (pitch == w)
            memcpy(writer, src, layout.bytes);
         else
            for (unsigned i = 0; i < h + h / 2; i++)
               memcpy(writer + i * w, src + i * pitch, w);
      }
      else if (layout.format == NV12_FRAME)
         image_yuv_nv12_to_rgb32((uint32_t*)writer, w, src, pitch,
               src + h * pitch, pitch, w, h, 0);
      else if (layout.format == YUY2_FRAME)
         conv_yuyv_argb8888(writer, src, w, h, w * 4, pitch);
      else
      {
         uint32_t *dst = (uint32_t*)writer;
         for (unsigned y = 0; y < h; y++)
         {
            const BYTE *p = src + (h - 1 - y) * pitch;
            for (unsigned x = 0; x < w; x++, p += 3)
               *dst++ = 0xff000000u | (p[2] << 16) | (p[1] << 8) | p[0];
         }
      }
      retro_triple_buffer_publish(&frames);
      InterlockedExchange(&received, 1);
      return S_OK;
   }

   bool reconnect(const AM_MEDIA_TYPE &type)
   {
      Layout next;
      return next.read(type) && next.format == layout.format
            && next.w == layout.w && next.h == layout.h
            && next.stride == layout.stride;
   }

   bool capture(IBaseFilter *source)
   {
      Ref<IGraphBuilder> graph;
      Ref<ICaptureGraphBuilder2> builder;
      Ref<IBaseFilter> filter, sink;
      Ref<Grabber> grabber;
      Ref<IMediaControl> control;
      Ref<IMediaFilter> timing;
      if (FAILED(graph.create(CLSID_FilterGraph, IID_IGraphBuilder))
            || FAILED(builder.create(CLSID_CaptureGraphBuilder2, IID_ICaptureGraphBuilder2))
            || FAILED(builder->SetFiltergraph(graph.p))
            || FAILED(filter.create(grabber_class, IID_IBaseFilter))
            || FAILED(sink.create(renderer_class, IID_IBaseFilter))
            || FAILED(filter->QueryInterface(grabber_iid, (void**)&grabber.p))
            || FAILED(graph->QueryInterface(IID_IMediaControl, (void**)&control.p))
            || FAILED(graph->AddFilter(source, L"Camera"))
            || FAILED(graph->AddFilter(filter.p, L"Frames"))
            || FAILED(graph->AddFilter(sink.p, L"Discard")))
         return false;

      const GUID *mode = choose_mode(builder.p, source, dims);
      AM_MEDIA_TYPE request = {};
      request.majortype = MEDIATYPE_Video;
      request.subtype = mode ? *mode : MEDIASUBTYPE_RGB24;
      request.formattype = FORMAT_VideoInfo;
      if (FAILED(grabber->SetMediaType(&request))
            || FAILED(builder->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
                  source, filter.p, sink.p)))
         return false;
      AM_MEDIA_TYPE connected = {};
      if (FAILED(grabber->GetConnectedMediaType(&connected)))
         return false;
      bool ok = running ? reconnect(connected) : prepare(connected);
      clear_type(&connected);
      if (!ok || FAILED(grabber->SetCallback(this, 1)))
         return false;
      /* A live source already paces itself. Don't wait for presentation. */
      if (SUCCEEDED(graph->QueryInterface(IID_IMediaFilter, (void**)&timing.p)))
         timing->SetSyncSource(NULL);
      ok = SUCCEEDED(control->Run());
      if (ok)
      {
         if (!running)
         {
            running = true;
            SetEvent(started);
         }
         /* A disconnected source may never report an error. */
         while (WaitForSingleObject(quit, 3000) == WAIT_TIMEOUT
               && InterlockedExchange(&received, 0))
         { }
      }
      control->Stop();
      grabber->SetCallback(NULL, 1);
      return ok;
   }

   static DWORD WINAPI run(void *data)
   {
      Camera *cam = (Camera*)data;
      if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
      {
         {
            Ref<IMoniker> identity;
            do
            {
               Ref<IBaseFilter> source;
               if (find_camera(cam->name, &source.p, NULL, &identity.p))
                  cam->capture(source.p);
            } while (cam->running && WaitForSingleObject(cam->quit, 1000) == WAIT_TIMEOUT);
         }
         CoUninitialize();
      }
      return 0;
   }
};

void *dshow_init(const char *device, uint64_t caps, unsigned dims)
{
   /* Placement construction keeps C-only MinGW links free of libstdc++. */
   void *memory = malloc(sizeof(Camera));
   if (!memory)
      return NULL;
   Camera *cam = new(memory) Camera;
   cam->dims = dims;
   cam->raw = (caps & (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER)) != 0;
   cam->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
   if (device && *device)
   {
      if (!strncmp(device, "video=", 6))
         device += 6;
      int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, NULL, 0);
      if (n <= 1 || !(cam->name = (WCHAR*)malloc(n * sizeof(WCHAR)))
            || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, device, -1, cam->name, n))
         goto error;
   }
   if (cam->started && cam->quit && (cam->raw || cam->planar))
      return cam;
error:
   cam->~Camera();
   free(cam);
   return NULL;
}

void dshow_stop(void *data)
{
   Camera *cam = (Camera*)data;
   if (cam->thread)
   {
      SetEvent(cam->quit);
      WaitForSingleObject(cam->thread, INFINITE);
      CloseHandle(cam->thread);
      cam->thread = NULL;
      cam->running = false;
      free(cam->storage);
      cam->storage = NULL;
   }
}

void dshow_free(void *data)
{
   dshow_stop(data);
   ((Camera*)data)->~Camera();
   free(data);
}

bool dshow_start(void *data)
{
   Camera *cam = (Camera*)data;
   if (cam->running)
      return true;
   ResetEvent(cam->quit);
   cam->thread = CreateThread(NULL, 0, Camera::run, cam, 0, NULL);
   if (!cam->thread)
      return false;
   HANDLE events[] = {cam->started, cam->thread};
   if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0)
      return true;
   dshow_stop(cam);
   return false;
}

bool dshow_poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t, retro_camera_frame_planar_t planar)
{
   Camera *cam = (Camera*)data;
   if (!cam->running || (cam->use_planes ? !planar : !raw))
      return false;
   const BYTE *reader = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   if (!reader)
      return false;

   unsigned w = cam->layout.w, h = cam->layout.h;
   if (cam->use_planes)
   {
      retro_camera_planar_frame f = {};
      f.width = w;
      f.height = h;
      f.planes[0] = reader;
      f.planes[1] = reader + w * h;
      f.planes[2] = f.planes[1] + 1;
      f.strides[0] = w;
      f.strides[1] = f.strides[2] = (w + 1) & ~1u;
      f.chroma_step = 2;
      planar(&f);
   }
   else
      raw((const uint32_t*)reader, w, h, w * 4);
   return true;
}
}

bool camera_dshow_step(char *device, size_t size, bool next, bool ffmpeg)
{
   win_camera::DeviceStep step(device, next, ffmpeg);
   HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
   if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
      return false;
   dshow_camera::find_camera(NULL, NULL, &step);
   if (SUCCEEDED(hr))
      CoUninitialize();
   return step.apply(device, size);
}

camera_driver_t camera_dshow = {
   dshow_camera::dshow_init, dshow_camera::dshow_free,
   dshow_camera::dshow_start, dshow_camera::dshow_stop,
   dshow_camera::dshow_poll, "dshow"
};
