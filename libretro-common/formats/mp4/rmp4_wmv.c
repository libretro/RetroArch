/* Windows Media Video 9 software decoder for QuickTime. MIT license. */
#define CINTERFACE
#define COBJMACROS
#include <windows.h>
#include <dshow.h>
#include <mediaobj.h>
#include <stdint.h>
#include <stdlib.h>
#include "rmp4_wmv.h"

#ifdef __cplusplus
#define WMV_REF(id) (id)
#else
#define WMV_REF(id) (&(id))
#endif

typedef struct wmv_buffer
{
   IMediaBuffer iface;
   LONG refs;
   DWORD size, length;
   BYTE bytes[1];
} wmv_buffer;

static ULONG WINAPI wmv_add(IMediaBuffer *b)
{
   return InterlockedIncrement(&((wmv_buffer*)b)->refs);
}

static ULONG WINAPI wmv_release(IMediaBuffer *b)
{
   LONG refs = InterlockedDecrement(&((wmv_buffer*)b)->refs);
   if (!refs) free(b);
   return refs;
}

static HRESULT WINAPI wmv_query(IMediaBuffer *b, REFIID iid, void **out)
{
   static const IID unknown_id = {0,0,0,{0xc0,0,0,0,0,0,0,0x46}};
   static const IID buffer_id = {0x59eff8b9,0x938c,0x4a26,{0x82,0xf2,0x95,0xcb,0x84,0xcd,0xc8,0x37}};
   if (!out) return E_POINTER;
   *out = NULL;
   if (!IsEqualIID(iid, WMV_REF(buffer_id)) && !IsEqualIID(iid, WMV_REF(unknown_id)))
      return E_NOINTERFACE;
   wmv_add(b);
   *out = b;
   return S_OK;
}

static HRESULT WINAPI wmv_set(IMediaBuffer *b, DWORD length)
{
   wmv_buffer *buf = (wmv_buffer*)b;
   if (length > buf->size) return E_INVALIDARG;
   buf->length = length;
   return S_OK;
}

static HRESULT WINAPI wmv_max(IMediaBuffer *b, DWORD *size)
{
   if (!size) return E_POINTER;
   *size = ((wmv_buffer*)b)->size;
   return S_OK;
}

static HRESULT WINAPI wmv_get(IMediaBuffer *b, BYTE **data, DWORD *len)
{
   if (data) *data = ((wmv_buffer*)b)->bytes;
   if (len) *len = ((wmv_buffer*)b)->length;
   return S_OK;
}

static wmv_buffer *wmv_alloc(DWORD size)
{
   static IMediaBufferVtbl methods = {wmv_query, wmv_add, wmv_release, wmv_set, wmv_max, wmv_get};
   wmv_buffer *b;
   if (size > 128u*1024*1024 || !(b = (wmv_buffer*)malloc(sizeof(*b) + size)))
      return NULL;
   b->iface.lpVtbl = &methods;
   b->refs = 1;
   b->length = 0;
   b->size = size;
   return b;
}

struct rmp4_wmv
{
   HMODULE module;
   IMediaObject *decoder;
   wmv_buffer *output;
   DWORD frame_size;
   int pending;
   DWORD submitted;
};

void rmp4_wmv_free(rmp4_wmv *v)
{
   if (!v) return;
   if (v->decoder) IMediaObject_Release(v->decoder);
   if (v->output) wmv_release(&v->output->iface);
   if (v->module) FreeLibrary(v->module);
   free(v);
}

rmp4_wmv *rmp4_wmv_open(unsigned w, unsigned h, const uint8_t *config, size_t len)
{
   static const GUID factory_id = {1,0,0,{0xc0,0,0,0,0,0,0,0x46}};
   static const GUID cls = {0x82d353df,0x90bd,0x4382,{0x8b,0xc2,0x3f,0x61,0x92,0xb7,0x6e,0x34}};
   static const GUID dmo = {0xd8ad0f58,0x5494,0x4102,{0x97,0xc5,0xec,0x79,0x8e,0x59,0xbc,0xf4}};
   static const GUID video = {0x73646976,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
   static const GUID info = {0x05589f80,0xc356,0x11ce,{0xbf,1,0,0xaa,0,0x55,0x59,0x5a}};
   struct { VIDEOINFOHEADER hdr; BYTE extra[4]; } fmt;
   DMO_MEDIA_TYPE mt;
   IClassFactory *factory = NULL;
   HRESULT (WINAPI *get_class)(REFCLSID, REFIID, void**);
   HRESULT hr;
   rmp4_wmv *v;
   if (!w || !h || ((w | h) & 15) || w > 4096 || h > 4096 || len != 4)
      return NULL;
   if (!(v = (rmp4_wmv*)calloc(1,sizeof(*v)))) return NULL;
   v->module = LoadLibraryExW(L"wmvdecod.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
   if (!v->module) goto fail;
   get_class = (HRESULT (WINAPI *)(REFCLSID, REFIID, void**))(void*)GetProcAddress(v->module, "DllGetClassObject");
   if (!get_class || FAILED(get_class(WMV_REF(cls), WMV_REF(factory_id), (void**)&factory)))
      goto fail;
   hr = IClassFactory_CreateInstance(factory, NULL, WMV_REF(dmo), (void**)&v->decoder);
   IClassFactory_Release(factory);
   if (FAILED(hr)) goto fail;
   memset(&fmt, 0, sizeof(fmt));
   fmt.hdr.bmiHeader.biSize = 44;
   fmt.hdr.bmiHeader.biWidth = w;
   fmt.hdr.bmiHeader.biHeight = h;
   fmt.hdr.bmiHeader.biPlanes = 1;
   fmt.hdr.bmiHeader.biBitCount = 24;
   fmt.hdr.bmiHeader.biCompression = MAKEFOURCC('W','M','V','3');
   fmt.hdr.AvgTimePerFrame = 333333;
   memcpy(fmt.extra, config, 4);
   memset(&mt, 0, sizeof(mt));
   mt.majortype = mt.subtype = video;
   mt.subtype.Data1 = fmt.hdr.bmiHeader.biCompression;
   mt.formattype = info;
   mt.bTemporalCompression = TRUE;
   mt.pbFormat = (BYTE*)&fmt;
   mt.cbFormat = sizeof(VIDEOINFOHEADER) + 4;
   if (FAILED(hr = IMediaObject_SetInputType(v->decoder, 0, &mt, 0))) goto fail;
   v->frame_size = w*h*3/2;
   mt.bTemporalCompression = FALSE;
   mt.bFixedSizeSamples = TRUE;
   mt.lSampleSize = v->frame_size;
   mt.cbFormat = sizeof(VIDEOINFOHEADER);
   fmt.hdr.bmiHeader.biSize = 40;
   fmt.hdr.bmiHeader.biBitCount = 12;
   fmt.hdr.bmiHeader.biSizeImage = v->frame_size;
   mt.subtype.Data1 = fmt.hdr.bmiHeader.biCompression = MAKEFOURCC('Y','V','1','2');
   if (FAILED(hr = IMediaObject_SetOutputType(v->decoder, 0, &mt, 0))) goto fail;
   if (!(v->output = wmv_alloc(v->frame_size))) goto fail;
   return v;
fail:
   rmp4_wmv_free(v);
   return NULL;
}

int rmp4_wmv_decode(rmp4_wmv *v, const rmp4_track *track,
      const uint8_t *data, size_t size, int key,
      const uint8_t **frame)
{
   DMO_OUTPUT_DATA_BUFFER out;
   DWORD status;
   HRESULT hr;
   if (v->pending)
      SwitchToThread();
   else
   {
      wmv_buffer *in;
      if (size > UINT32_MAX || !(in = wmv_alloc((DWORD)size))) return -1;
      in->length = (DWORD)rmp4_asf_object(track, data, size, in->bytes, size);
      if (!in->length)
      {
         wmv_release(&in->iface);
         return -1;
      }
      hr = IMediaObject_ProcessInput(v->decoder, 0, &in->iface,
            key ? DMO_INPUT_DATA_BUFFERF_SYNCPOINT : 0, 0, 0);
      wmv_release(&in->iface);
      if (FAILED(hr)) return -1;
      v->submitted = GetTickCount();
   }

   memset(&out, 0, sizeof(out));
   out.pBuffer = &v->output->iface;
   v->output->length = 0;
   hr = IMediaObject_ProcessOutput(v->decoder, 0, 1, &out, &status);
   if (FAILED(hr)) return -1;
   v->pending = !v->output->length;
   /* The decoder may finish asynchronously. Let the player poll
    * again without feeding the same object twice. */
   if (v->pending) return GetTickCount() - v->submitted < 5000 ? 2 : -1;
   if (v->output->length != v->frame_size) return -1;
   *frame = v->output->bytes;
   return 1;
}
