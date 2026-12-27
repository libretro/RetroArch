/* RetroArch - DirectShow video capture
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* Avoid dshow.h pulling in externally defined strsafe functions
 * in MinGW's C89 mode. */
#include <olectl.h>
#include <strmif.h>
#include <amvideo.h>
#include <control.h>
#include <uuids.h>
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

/* qedit.h disappeared from the Windows SDK. Only the two sample
 * grabber interfaces are needed. All filters are activated at runtime. */
static const GUID grabber_class = {0xc1f400a0,0x3f08,0x11d3,{0x9f,0x0b,0,0x60,0x08,0x03,0x9e,0x37}};
static const GUID renderer_class = {0xc1f400a4,0x3f08,0x11d3,{0x9f,0x0b,0,0x60,0x08,0x03,0x9e,0x37}};
static const GUID grabber_iid = {0x6b652fff,0x11fe,0x4fce,{0x92,0xad,0x02,0x66,0xb5,0xd7,0xc7,0x8f}};
static const GUID callback_iid = {0x0579154a,0x2b53,0x4994,{0xb0,0xd0,0xe7,0x73,0x14,0x8e,0xff,0x85}};
static const GUID nv12 = {0x3231564e,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};

typedef struct dshow_camera dshow_camera_t;
typedef struct dshow_grabber dshow_grabber_t;

typedef struct dshow_callback_vtbl
{
   HRESULT (WINAPI *QueryInterface)(dshow_camera_t*, REFIID, void**);
   ULONG (WINAPI *AddRef)(dshow_camera_t*);
   ULONG (WINAPI *Release)(dshow_camera_t*);
   HRESULT (WINAPI *SampleCB)(dshow_camera_t*, double, IMediaSample*);
   HRESULT (WINAPI *BufferCB)(dshow_camera_t*, double, BYTE*, long);
} dshow_callback_vtbl_t;

typedef struct dshow_grabber_vtbl
{
   HRESULT (WINAPI *QueryInterface)(dshow_grabber_t*, REFIID, void**);
   ULONG (WINAPI *AddRef)(dshow_grabber_t*);
   ULONG (WINAPI *Release)(dshow_grabber_t*);
   HRESULT (WINAPI *SetOneShot)(dshow_grabber_t*, BOOL);
   HRESULT (WINAPI *SetMediaType)(dshow_grabber_t*, const AM_MEDIA_TYPE*);
   HRESULT (WINAPI *GetConnectedMediaType)(dshow_grabber_t*, AM_MEDIA_TYPE*);
   HRESULT (WINAPI *SetBufferSamples)(dshow_grabber_t*, BOOL);
   HRESULT (WINAPI *GetCurrentBuffer)(dshow_grabber_t*, long*, long*);
   HRESULT (WINAPI *GetCurrentSample)(dshow_grabber_t*, IMediaSample**);
   HRESULT (WINAPI *SetCallback)(dshow_grabber_t*, dshow_camera_t*, long);
} dshow_grabber_vtbl_t;

struct dshow_grabber
{
   const dshow_grabber_vtbl_t *lpVtbl;
};

enum dshow_format { NV12_FRAME, YUY2_FRAME, RGB24_FRAME, UNSUPPORTED };

typedef struct dshow_layout
{
   enum dshow_format format;
   unsigned w, h, stride, bytes;
} dshow_layout_t;

/* One streaming thread writes, one frontend thread polls. Publish directly
 * into frontend storage. Never retain a device allocator sample
 * (some drivers have just one). */
struct dshow_camera
{
   const dshow_callback_vtbl_t *lpVtbl;
   WCHAR *name;
   unsigned dims;
   bool raw, planar, use_planes, running;
   HANDLE thread, started, quit;
   dshow_layout_t layout;
   LONG received;
   retro_triple_buffer_t frames;
   BYTE *storage;
};

#define DSHOW_CREATE(obj, cls, iid) \
   CoCreateInstance(WIN_CAMERA_REF(cls), NULL, CLSCTX_INPROC_SERVER, \
         WIN_CAMERA_REF(iid), (void**)&(obj))

static bool dshow_matches(IMoniker *moniker, const WCHAR *name)
{
   IPropertyBag *bag = NULL;
   unsigned i;
   bool match = false;
   if (!name)
      return true;
   if (FAILED(moniker->lpVtbl->BindToStorage(moniker, NULL, NULL, WIN_CAMERA_REF(IID_IPropertyBag), (void**)&bag)))
      return false;
   for (i = 0; !match && i < 2; i++)
   {
      VARIANT v;
      VariantInit(&v);
      match = SUCCEEDED(bag->lpVtbl->Read(bag, i ? L"DevicePath" : L"FriendlyName", &v, NULL))
            && v.vt == VT_BSTR && v.bstrVal && !lstrcmpiW(name, v.bstrVal);
      VariantClear(&v);
   }
   WIN_CAMERA_RELEASE(bag);
   return match;
}

static bool dshow_find_camera(const WCHAR *name, IBaseFilter **source,
      win_camera_step_t *step, IMoniker **identity)
{
   ICreateDevEnum *devices = NULL;
   IEnumMoniker *list = NULL;
   bool found = false;
   if (FAILED(DSHOW_CREATE(devices, CLSID_SystemDeviceEnum, IID_ICreateDevEnum))
         || devices->lpVtbl->CreateClassEnumerator(devices, WIN_CAMERA_REF(CLSID_VideoInputDeviceCategory),
               &list, 0) != S_OK)
      goto done;
   for (;;)
   {
      IMoniker *item = NULL;
      if (list->lpVtbl->Next(list, 1, &item, NULL) != S_OK)
         break;
      if (step)
      {
         IPropertyBag *bag = NULL;
         VARIANT value;
         VariantInit(&value);
         if (SUCCEEDED(item->lpVtbl->BindToStorage(item, NULL, NULL, WIN_CAMERA_REF(IID_IPropertyBag), (void**)&bag))
               && SUCCEEDED(bag->lpVtbl->Read(bag, L"FriendlyName", &value, NULL))
               && value.vt == VT_BSTR)
            win_camera_step_add(step, value.bstrVal);
         VariantClear(&value);
         WIN_CAMERA_RELEASE(bag);
      }
      else if (identity && *identity ? item->lpVtbl->IsEqual(item, *identity) == S_OK
            : dshow_matches(item, name))
      {
         found = SUCCEEDED(item->lpVtbl->BindToObject(item, NULL, NULL, WIN_CAMERA_REF(IID_IBaseFilter), (void**)source));
         if (found && identity && !*identity)
         {
            *identity = item;
            item->lpVtbl->AddRef(item);
         }
         WIN_CAMERA_RELEASE(item);
         break;
      }
      WIN_CAMERA_RELEASE(item);
   }
done:
   WIN_CAMERA_RELEASE(list);
   WIN_CAMERA_RELEASE(devices);
   return found;
}

static void dshow_clear_type(AM_MEDIA_TYPE *type)
{
   CoTaskMemFree(type->pbFormat);
   WIN_CAMERA_RELEASE(type->pUnk);
}

static bool dshow_read(dshow_layout_t *layout, const AM_MEDIA_TYPE *type)
{
   const BITMAPINFOHEADER *b;
   unsigned rows;
   if (!WIN_CAMERA_EQUAL(type->formattype, FORMAT_VideoInfo) || !type->pbFormat
         || type->cbFormat < sizeof(VIDEOINFOHEADER))
      return false;
   b = &((VIDEOINFOHEADER*)type->pbFormat)->bmiHeader;
   /* The grabber only accepts positive heights. YUV is top down,
    * RGB is a bottom-up DWORD-aligned DIB. Bound all byte counts. */
   if (b->biWidth <= 0 || b->biHeight <= 0
         || b->biWidth > 8192 || b->biHeight > 8192)
      return false;
   layout->w = b->biWidth;
   layout->h = b->biHeight;
   layout->format = WIN_CAMERA_EQUAL(type->subtype, nv12) ? NV12_FRAME :
            WIN_CAMERA_EQUAL(type->subtype, MEDIASUBTYPE_YUY2) ? YUY2_FRAME :
            WIN_CAMERA_EQUAL(type->subtype, MEDIASUBTYPE_RGB24) ? RGB24_FRAME : UNSUPPORTED;
   if (layout->format == UNSUPPORTED || (layout->format != RGB24_FRAME && (layout->w & 1))
         || (layout->format == NV12_FRAME && (layout->h & 1)))
      return false;
   rows = layout->format == NV12_FRAME ? layout->h + layout->h / 2 : layout->h;
   layout->stride = layout->format == NV12_FRAME ? layout->w : layout->format == YUY2_FRAME ?
         layout->w * 2 : (layout->w * 3 + 3) & ~3u;
   if (b->biSizeImage)
   {
      if (b->biSizeImage % rows || b->biSizeImage / rows < layout->stride
            || b->biSizeImage / rows > 32768)
         return false;
      layout->stride = b->biSizeImage / rows;
   }
   layout->bytes = layout->stride * rows;
   return true;
}

/* Prefer the closest native mode, breaking ties by layout and frame
 * interval. Leave compressed-only devices to the graph builder. */
static const GUID *dshow_choose_mode(ICaptureGraphBuilder2 *builder, IBaseFilter *source,
      unsigned dims)
{
   IAMStreamConfig *config = NULL;
   int count, size, i;
   AM_MEDIA_TYPE *type = NULL;
   const GUID *result = NULL;
   unsigned best = UINT_MAX;
   REFERENCE_TIME interval = 0;
   int index = -1;
   VIDEO_STREAM_CONFIG_CAPS caps;
   if (FAILED(builder->lpVtbl->FindInterface(builder, &PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
            source, WIN_CAMERA_REF(IID_IAMStreamConfig), (void**)&config))
         || FAILED(config->lpVtbl->GetNumberOfCapabilities(config, &count, &size))
         || size != sizeof(VIDEO_STREAM_CONFIG_CAPS))
      goto done;
   for (i = 0; i < count; i++)
   {
      dshow_layout_t layout;
      if (config->lpVtbl->GetStreamCaps(config, i, &type, (BYTE*)&caps) != S_OK)
         continue;
      if (dshow_read(&layout, type))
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
      dshow_clear_type(type);
      CoTaskMemFree(type);
   }
   if (index >= 0 && config->lpVtbl->GetStreamCaps(config, index, &type, (BYTE*)&caps) == S_OK)
   {
      if (SUCCEEDED(config->lpVtbl->SetFormat(config, type)))
         result = WIN_CAMERA_EQUAL(type->subtype, nv12) ? &nv12 :
               WIN_CAMERA_EQUAL(type->subtype, MEDIASUBTYPE_YUY2) ? &MEDIASUBTYPE_YUY2 :
               &MEDIASUBTYPE_RGB24;
      dshow_clear_type(type);
      CoTaskMemFree(type);
   }
done:
   WIN_CAMERA_RELEASE(config);
   return result;
}

/* The owner joins the graph thread after it releases all filters. */
static ULONG WINAPI dshow_addref(dshow_camera_t *cam)
{
   (void)cam;
   return 2;
}

static ULONG WINAPI dshow_release(dshow_camera_t *cam)
{
   (void)cam;
   return 1;
}

static HRESULT WINAPI dshow_query(dshow_camera_t *cam, REFIID id, void **out)
{
   if (!out)
      return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(id, WIN_CAMERA_REF(IID_IUnknown))
         && !IsEqualIID(id, WIN_CAMERA_REF(callback_iid)))
      return E_NOINTERFACE;
   *out = cam;
   dshow_addref(cam);
   return S_OK;
}

static HRESULT WINAPI dshow_sample(dshow_camera_t *cam, double time, IMediaSample *sample)
{
   (void)cam;
   (void)time;
   (void)sample;
   return E_NOTIMPL;
}

static bool dshow_prepare(dshow_camera_t *cam, const AM_MEDIA_TYPE *type)
{
   size_t pixels, size;
   if (!dshow_read(&cam->layout, type))
      return false;
   cam->use_planes = cam->planar && (!cam->raw || cam->layout.format != RGB24_FRAME);
   if (!cam->use_planes && !cam->raw)
      return false;
   pixels = cam->layout.w * cam->layout.h;
   size = cam->use_planes ?
         pixels + ((cam->layout.w + 1) & ~1u) * ((cam->layout.h + 1) / 2) : pixels * 4;
   free(cam->storage);
   cam->storage = (BYTE*)malloc(3 * size);
   if (!cam->storage)
      return false;
   retro_triple_buffer_init(&cam->frames, cam->storage, cam->storage + size, cam->storage + 2 * size);
   return true;
}

static HRESULT WINAPI dshow_buffer(dshow_camera_t *cam, double time, BYTE *src, long length)
{
   unsigned i, x, y;
   BYTE *writer;
   unsigned w = cam->layout.w, h = cam->layout.h, pitch = cam->layout.stride;
   (void)time;
   if (!src || length < (long)cam->layout.bytes)
      return S_OK;
   writer = (BYTE*)retro_triple_buffer_back(&cam->frames);
   if (cam->use_planes)
   {
      if (cam->layout.format == RGB24_FRAME)
      {
         uint8_t *planes[3];
         int strides[3];
         planes[0] = writer;
         planes[1] = writer + w * h;
         planes[2] = NULL;
         strides[0] = (int)w;
         strides[1] = (int)((w + 1) & ~1u);
         strides[2] = 0;
         conv_pixels_yuv420(planes, strides, src + (h - 1) * pitch,
               w, h, -(int)pitch, 3, 0);
      }
      else if (cam->layout.format == YUY2_FRAME)
         image_yuv_422_to_nv12(writer, writer + w * h, src, pitch, w, h);
      else if (pitch == w)
         memcpy(writer, src, cam->layout.bytes);
      else
         for (i = 0; i < h + h / 2; i++)
            memcpy(writer + i * w, src + i * pitch, w);
   }
   else if (cam->layout.format == NV12_FRAME)
      image_yuv_nv12_to_rgb32((uint32_t*)writer, w, src, pitch,
            src + h * pitch, pitch, w, h, 0);
   else if (cam->layout.format == YUY2_FRAME)
      conv_yuyv_argb8888(writer, src, w, h, w * 4, pitch);
   else
   {
      uint32_t *dst = (uint32_t*)writer;
      for (y = 0; y < h; y++)
      {
         const BYTE *p = src + (h - 1 - y) * pitch;
         for (x = 0; x < w; x++, p += 3)
            *dst++ = 0xff000000u | (p[2] << 16) | (p[1] << 8) | p[0];
      }
   }
   retro_triple_buffer_publish(&cam->frames);
   InterlockedExchange(&cam->received, 1);
   return S_OK;
}

static bool dshow_reconnect(dshow_camera_t *cam, const AM_MEDIA_TYPE *type)
{
   dshow_layout_t next;
   return dshow_read(&next, type) && next.format == cam->layout.format
         && next.w == cam->layout.w && next.h == cam->layout.h
         && next.stride == cam->layout.stride;
}

static void dshow_capture(dshow_camera_t *cam, IBaseFilter *source)
{
   IGraphBuilder *graph = NULL;
   ICaptureGraphBuilder2 *builder = NULL;
   IBaseFilter *filter = NULL, *sink = NULL;
   AM_MEDIA_TYPE request, connected;
   const GUID *mode;
   bool ok;
   dshow_grabber_t *grabber = NULL;
   IMediaControl *control = NULL;
   IMediaFilter *timing = NULL;
   if (FAILED(DSHOW_CREATE(graph, CLSID_FilterGraph, IID_IGraphBuilder))
         || FAILED(DSHOW_CREATE(builder, CLSID_CaptureGraphBuilder2, IID_ICaptureGraphBuilder2))
         || FAILED(builder->lpVtbl->SetFiltergraph(builder, graph))
         || FAILED(DSHOW_CREATE(filter, grabber_class, IID_IBaseFilter))
         || FAILED(DSHOW_CREATE(sink, renderer_class, IID_IBaseFilter))
         || FAILED(filter->lpVtbl->QueryInterface(filter, WIN_CAMERA_REF(grabber_iid), (void**)&grabber))
         || FAILED(graph->lpVtbl->QueryInterface(graph, WIN_CAMERA_REF(IID_IMediaControl), (void**)&control))
         || FAILED(graph->lpVtbl->AddFilter(graph, source, L"Camera"))
         || FAILED(graph->lpVtbl->AddFilter(graph, filter, L"Frames"))
         || FAILED(graph->lpVtbl->AddFilter(graph, sink, L"Discard")))
      goto done;

   mode = dshow_choose_mode(builder, source, cam->dims);
   memset(&request, 0, sizeof(request));
   request.majortype = MEDIATYPE_Video;
   request.subtype = mode ? *mode : MEDIASUBTYPE_RGB24;
   request.formattype = FORMAT_VideoInfo;
   if (FAILED(grabber->lpVtbl->SetMediaType(grabber, &request))
         || FAILED(builder->lpVtbl->RenderStream(builder, &PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video,
               (IUnknown*)source, filter, sink)))
      goto done;
   memset(&connected, 0, sizeof(connected));
   if (FAILED(grabber->lpVtbl->GetConnectedMediaType(grabber, &connected)))
      goto done;
   ok = cam->running ? dshow_reconnect(cam, &connected) : dshow_prepare(cam, &connected);
   dshow_clear_type(&connected);
   if (!ok || FAILED(grabber->lpVtbl->SetCallback(grabber, cam, 1)))
      goto done;
   /* A live source already paces itself. Don't wait for presentation. */
   if (SUCCEEDED(graph->lpVtbl->QueryInterface(graph, WIN_CAMERA_REF(IID_IMediaFilter), (void**)&timing)))
      timing->lpVtbl->SetSyncSource(timing, NULL);
   ok = SUCCEEDED(control->lpVtbl->Run(control));
   if (ok)
   {
      if (!cam->running)
      {
         cam->running = true;
         SetEvent(cam->started);
      }
      /* A disconnected source may never report an error. */
      while (WaitForSingleObject(cam->quit, 3000) == WAIT_TIMEOUT
            && InterlockedExchange(&cam->received, 0))
      { }
   }
   control->lpVtbl->Stop(control);
   grabber->lpVtbl->SetCallback(grabber, NULL, 1);
done:
   WIN_CAMERA_RELEASE(timing);
   WIN_CAMERA_RELEASE(control);
   WIN_CAMERA_RELEASE(grabber);
   WIN_CAMERA_RELEASE(sink);
   WIN_CAMERA_RELEASE(filter);
   WIN_CAMERA_RELEASE(builder);
   WIN_CAMERA_RELEASE(graph);
}

static DWORD WINAPI dshow_run(void *data)
{
   dshow_camera_t *cam = (dshow_camera_t*)data;
   if (SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
   {
      IMoniker *identity = NULL;
      do
      {
         IBaseFilter *source = NULL;
         if (dshow_find_camera(cam->name, &source, NULL, &identity))
            dshow_capture(cam, source);
         WIN_CAMERA_RELEASE(source);
      } while (cam->running && WaitForSingleObject(cam->quit, 1000) == WAIT_TIMEOUT);
      WIN_CAMERA_RELEASE(identity);
      CoUninitialize();
   }
   return 0;
}

static void dshow_dispose(dshow_camera_t *cam)
{
   if (cam->started)
      CloseHandle(cam->started);
   if (cam->quit)
      CloseHandle(cam->quit);
   free(cam->name);
   free(cam->storage);
   free(cam);
}

static void *dshow_init(const char *device, uint64_t caps, unsigned dims)
{
   static const dshow_callback_vtbl_t dshow_callbacks = {
      dshow_query, dshow_addref, dshow_release, dshow_sample, dshow_buffer
   };

   dshow_camera_t *cam = (dshow_camera_t*)calloc(1, sizeof(*cam));
   if (!cam)
      return NULL;
   cam->lpVtbl = &dshow_callbacks;
   cam->started = CreateEvent(NULL, FALSE, FALSE, NULL);
   cam->quit = CreateEvent(NULL, TRUE, FALSE, NULL);
   cam->dims = dims;
   cam->raw = (caps & (1u << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER)) != 0;
   cam->planar = (caps & (1u << RETRO_CAMERA_BUFFER_PLANAR)) != 0;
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
   if (cam->started && cam->quit && (cam->raw || cam->planar))
      return cam;
error:
   dshow_dispose(cam);
   return NULL;
}

static void dshow_stop(void *data)
{
   dshow_camera_t *cam = (dshow_camera_t*)data;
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

static void dshow_free(void *data)
{
   dshow_stop(data);
   dshow_dispose((dshow_camera_t*)data);
}

static bool dshow_start(void *data)
{
   HANDLE events[2];
   dshow_camera_t *cam = (dshow_camera_t*)data;
   if (cam->running)
      return true;
   ResetEvent(cam->quit);
   cam->thread = CreateThread(NULL, 0, dshow_run, cam, 0, NULL);
   if (!cam->thread)
      return false;
   events[0] = cam->started;
   events[1] = cam->thread;
   if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0)
      return true;
   dshow_stop(cam);
   return false;
}

static bool dshow_poll(void *data, retro_camera_frame_raw_framebuffer_t raw,
      retro_camera_frame_opengl_texture_t texture, retro_camera_frame_planar_t planar)
{
   dshow_camera_t *cam = (dshow_camera_t*)data;
   unsigned w, h;
   const BYTE *reader;
   (void)texture;
   if (!cam->running || (cam->use_planes ? !planar : !raw))
      return false;
   reader = (const BYTE*)retro_triple_buffer_take(&cam->frames);
   if (!reader)
      return false;

   w = cam->layout.w;
   h = cam->layout.h;
   if (cam->use_planes)
   {
      struct retro_camera_planar_frame f;
      memset(&f, 0, sizeof(f));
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

bool camera_dshow_step(char *device, size_t size, bool next, bool ffmpeg)
{
   win_camera_step_t step;
   HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
   if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
      return false;
   win_camera_step_init(&step, device, next, ffmpeg);
   dshow_find_camera(NULL, NULL, &step, NULL);
   if (SUCCEEDED(hr))
      CoUninitialize();
   return win_camera_step_apply(&step, device, size);
}

camera_driver_t camera_dshow = {
   dshow_init, dshow_free,
   dshow_start, dshow_stop,
   dshow_poll, "dshow"
};
