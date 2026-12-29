/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdlib.h>
#include <wchar.h>

#include <rthreads/rthreads.h>

#include <encodings/utf.h>
#include "../device_list.h"
#include <string/stdstring.h>

#include "mmdevice_common.h"
#include "mmdevice_common_inline.h"
#include "mmdevice_active.h"

#include "../audio_driver.h"
#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#endif

#include "../../verbosity.h"

static mmdevice_active_t mmdevice_active;

void mmdevice_set_active_device(void *data, unsigned data_flow)
{
   IMMDevice *device = (IMMDevice*)data;
   LPWSTR id_wstr    = NULL;

   if (device && FAILED(_IMMDevice_GetId(device, &id_wstr)))
      id_wstr = NULL;
   mmdevice_active_set(&mmdevice_active, data_flow, id_wstr);
   if (id_wstr)
      CoTaskMemFree(id_wstr);
}

/* IUnknown methods */
HRESULT STDMETHODCALLTYPE IMM_QueryInterface(IMMNotificationClient *This,
      REFIID riid, void **ppvObject)
{
#ifdef __cplusplus
   if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IMMNotificationClient))
#else
   if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IMMNotificationClient))
#endif
   {
      *ppvObject = This;
      retro_atomic_inc_int(&((MyNotificationClient*)This)->refCount);
      return S_OK;
   }
   *ppvObject = NULL;
   return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE IMM_AddRef(IMMNotificationClient *This)
{
   return (ULONG)(retro_atomic_fetch_add_int(
            &((MyNotificationClient*)This)->refCount, 1) + 1);
}

ULONG STDMETHODCALLTYPE IMM_Release(IMMNotificationClient *This)
{
   /* Release-decrement: the object's last use by another thread must
    * be ordered before the free() here. Plain InterlockedDecrement is
    * a full barrier on x86/x64 but not on ARM. */
   LONG ref = (LONG)(retro_atomic_fetch_sub_int(
            &((MyNotificationClient*)This)->refCount, 1) - 1);
   if (ref == 0)
   {
      if (((MyNotificationClient*)This)->changed)
         CloseHandle(((MyNotificationClient*)This)->changed);
      free(This);
   }
   return (ULONG)ref;
}

/* A new default microphone is the microphone's own affair, and no reason
 * to interrupt what is playing. */
static void mmdevice_capture_changed(void)
{
#ifdef HAVE_MICROPHONE
   retro_atomic_store_release_int(
         &microphone_state_get_ptr()->reopen_request, 1);
#endif
}

/* IMMNotificationClient methods */
HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(IMMNotificationClient *This,
      EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId)
{
   /* Once per role; the drivers open the console one. An open that came
    * before the notification has the new default already. */
   if (     role == eConsole
         && !(   pwstrDefaultDeviceId
              && mmdevice_active_is(&mmdevice_active, (unsigned)flow,
                 pwstrDefaultDeviceId)))
   {
      if (flow == eCapture)
         mmdevice_capture_changed();
      else
         SetEvent(((MyNotificationClient*)This)->changed);
   }

   return S_OK;
}

HRESULT STDMETHODCALLTYPE OnDeviceAdded(IMMNotificationClient *This,
      LPCWSTR pwstrDeviceId)
{
   return S_OK;
}

HRESULT STDMETHODCALLTYPE OnDeviceRemoved(IMMNotificationClient *This,
      LPCWSTR pwstrDeviceId)
{
   return S_OK;
}

HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(IMMNotificationClient *This,
      LPCWSTR pwstrDeviceId, DWORD dwNewState)
{
   /* This fires for every audio endpoint in the system, not just the
    * one in use.  Anything that exposes audio - a headset, a webcam,
    * an HDMI sink waking up, or a gamepad with a headphone jack and a
    * microphone (a DualSense adds both) - makes Windows report state
    * changes here, and reinitialising the audio driver for a device
    * this process never opened drops the stream for no reason.  A
    * single controller reconnect could do it several times over, once
    * per endpoint.  Only react to our own device. */
   /* A microphone finds out by itself that its device is gone. */
   if (mmdevice_active_match(&mmdevice_active, pwstrDeviceId))
      SetEvent(((MyNotificationClient*)This)->changed);

   return S_OK;
}

HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(IMMNotificationClient *This,
      LPCWSTR pwstrDeviceId, const PROPERTYKEY key)
{
   return S_OK;
}

/* IMMNotificationClient VTable */
IMMNotificationClientVtbl notificationVtbl = {
   IMM_QueryInterface,
   IMM_AddRef,
   IMM_Release,
   OnDeviceStateChanged,
   OnDeviceAdded,
   OnDeviceRemoved,
   OnDefaultDeviceChanged,
   OnPropertyValueChanged
};

static void mmdevice_watch_run(mmdevice_watch_t *watch)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   HRESULT hr;
   IMMDeviceEnumerator *enumerator = NULL;
   MyNotificationClient *client    = NULL;
   HANDLE events[2];
   MSG msg;

   hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
   if (FAILED(hr))
      return;

#ifdef __cplusplus
   hr = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         IID_IMMDeviceEnumerator, (void **)&enumerator);
#else
   hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         &IID_IMMDeviceEnumerator, (void **)&enumerator);
#endif
   if (FAILED(hr))
   {
      RARCH_ERR("[MMDevice] Failed to create device enumerator: %s.\n", mmdevice_hresult_name(hr));
      goto cleanup;
   }

   client = (MyNotificationClient*)malloc(sizeof(MyNotificationClient));
   if (!client)
      goto cleanup;

   client->lpVtbl   = &notificationVtbl;
   retro_atomic_int_init(&client->refCount, 1);
   /* Registration can deliver a callback before it returns. Keep that
    * signal on the client until its own watch loop consumes it. */
   client->changed = CreateEvent(NULL, TRUE, FALSE, NULL);
   if (!client->changed)
      goto cleanup;
   events[0] = watch->stop;
   events[1] = client->changed;

   hr = _IMMDeviceEnumerator_RegisterEndpointNotificationCallback(enumerator,
         (IMMNotificationClient*)client);
   if (FAILED(hr))
   {
      RARCH_ERR("[MMDevice] RegisterEndpointNotificationCallback failed: 0x%lx.\n", hr);
      goto cleanup;
   }

   for (;;)
   {
      DWORD result = MsgWaitForMultipleObjects(2, events,
            FALSE, INFINITE, QS_ALLPOSTMESSAGE);
      if (result == WAIT_OBJECT_0 + 2)
      {
         while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) { }
         continue;
      }
      if (result == WAIT_OBJECT_0 + 1)
         retro_atomic_store_release_int(watch->reinit_request, 1);
      break;
   }

   _IMMDeviceEnumerator_UnregisterEndpointNotificationCallback(enumerator,
         (IMMNotificationClient*)client);

cleanup:
   if (client)
      IMM_Release((IMMNotificationClient*)client);

   RELEASE(enumerator);

   CoUninitialize();
#endif
}

#ifdef HAVE_THREADS
static void mmdevice_watch_thread(void *data)
{
   mmdevice_watch_run((mmdevice_watch_t*)data);
}
#else
static DWORD CALLBACK mmdevice_watch_thread(PVOID data)
{
   mmdevice_watch_run((mmdevice_watch_t*)data);
   return 0;
}
#endif

bool mmdevice_watch_start(mmdevice_watch_t *watch,
      retro_atomic_int_t *reinit_request)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (watch->thread)
      return true;
   watch->reinit_request = reinit_request;
   if (!(watch->stop = CreateEvent(NULL, TRUE, FALSE, NULL)))
      return false;
#ifdef HAVE_THREADS
   watch->thread = sthread_create(mmdevice_watch_thread, watch);
#else
   watch->thread = CreateThread(NULL, 0, mmdevice_watch_thread,
         watch, 0, NULL);
#endif
   if (!watch->thread)
   {
      CloseHandle(watch->stop);
      watch->stop = NULL;
      return false;
   }
#endif
   return true;
}

void mmdevice_watch_stop(mmdevice_watch_t *watch)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (!watch->thread)
      return;
   /* Stays set, so a thread that has yet to begin sees it as well */
   SetEvent(watch->stop);
#ifdef HAVE_THREADS
   sthread_join(watch->thread);
#else
   WaitForSingleObject(watch->thread, INFINITE);
   CloseHandle(watch->thread);
#endif
   CloseHandle(watch->stop);
   watch->thread = NULL;
   watch->stop   = NULL;
#endif
}

void mmdevice_set_active_id(const char *id, unsigned data_flow)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (id)
   {
      wchar_t *wide = utf8_to_utf16_string_alloc(id);
      mmdevice_active_set(&mmdevice_active, data_flow, wide);
      free(wide);
   }
   else
   {
      IMMDeviceEnumerator *enumerator = NULL;
      IMMDevice *device               = NULL;
      bool com                        = mmdevice_com_init();
      HRESULT hr;
#ifdef __cplusplus
      hr = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
            IID_IMMDeviceEnumerator, (void **)&enumerator);
#else
      hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
            &IID_IMMDeviceEnumerator, (void **)&enumerator);
#endif
      if (SUCCEEDED(hr) && FAILED(_IMMDeviceEnumerator_GetDefaultAudioEndpoint(
                  enumerator, (EDataFlow)data_flow, eConsole, &device)))
         device = NULL;
      mmdevice_set_active_device(device, data_flow);
      RELEASE(device);
      RELEASE(enumerator);
      mmdevice_com_uninit(com);
   }
#endif
}

bool mmdevice_com_init(void)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   /* S_OK and S_FALSE both take a reference on the thread's apartment
    * and must be balanced.  RPC_E_CHANGED_MODE means the thread is
    * already in an STA: COM is usable from it and nothing is ours to
    * release. */
   return SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
#else
   return false;
#endif
}

void mmdevice_com_uninit(bool init)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (init)
      CoUninitialize();
#else
   (void)init;
#endif
}

static const char *mmdevice_data_flow_name(unsigned data_flow)
{
   switch (data_flow)
   {
      case 0:
         return "eRender";
      case 1:
         return "eCapture";
      case 2:
         return "eAll";
      default:
         break;
   }

   return "<unknown>";
}

const char *mmdevice_hresult_name(int hr)
{
   switch (hr)
   {
      /* Standard error codes */
      case CO_E_NOTINITIALIZED:
         return "CO_E_NOTINITIALIZED";
      case RPC_E_CHANGED_MODE:
         return "RPC_E_CHANGED_MODE";
      case REGDB_E_CLASSNOTREG:
         return "REGDB_E_CLASSNOTREG";
      case E_INVALIDARG:
         return "E_INVALIDARG";
      case E_NOINTERFACE:
         return "E_NOINTERFACE";
      case E_OUTOFMEMORY:
         return "E_OUTOFMEMORY";
      case E_POINTER:
         return "E_POINTER";
      /* Standard success codes */
      case S_FALSE:
         return "S_FALSE";
      case S_OK:
         return "S_OK";
      /* AUDCLNT error codes */
      case AUDCLNT_E_ALREADY_INITIALIZED:
         return "AUDCLNT_E_ALREADY_INITIALIZED";
      case AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL:
         return "AUDCLNT_E_BUFDURATION_PERIOD_NOT_EQUAL";
      case AUDCLNT_E_BUFFER_ERROR:
         return "AUDCLNT_E_BUFFER_ERROR";
      case AUDCLNT_E_BUFFER_OPERATION_PENDING:
         return "AUDCLNT_E_BUFFER_OPERATION_PENDING";
      case AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED:
         return "AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED";
      case AUDCLNT_E_BUFFER_SIZE_ERROR:
         return "AUDCLNT_E_BUFFER_SIZE_ERROR";
      case AUDCLNT_E_CPUUSAGE_EXCEEDED:
         return "AUDCLNT_E_CPUUSAGE_EXCEEDED";
      case AUDCLNT_E_DEVICE_IN_USE:
         return "AUDCLNT_E_DEVICE_IN_USE";
      case AUDCLNT_E_DEVICE_INVALIDATED:
         return "AUDCLNT_E_DEVICE_INVALIDATED";
      case AUDCLNT_E_ENDPOINT_CREATE_FAILED:
         return "AUDCLNT_E_ENDPOINT_CREATE_FAILED";
      case AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED:
         return "AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED";
      case AUDCLNT_E_INVALID_DEVICE_PERIOD:
         return "AUDCLNT_E_INVALID_DEVICE_PERIOD";
      case AUDCLNT_E_INVALID_SIZE:
         return "AUDCLNT_E_INVALID_SIZE";
      case AUDCLNT_E_NOT_INITIALIZED:
         return "AUDCLNT_E_NOT_INITIALIZED";
      case AUDCLNT_E_OUT_OF_ORDER:
         return "AUDCLNT_E_OUT_OF_ORDER";
      case AUDCLNT_E_SERVICE_NOT_RUNNING:
         return "AUDCLNT_E_SERVICE_NOT_RUNNING";
      case AUDCLNT_E_UNSUPPORTED_FORMAT:
         return "AUDCLNT_E_UNSUPPORTED_FORMAT";
      case AUDCLNT_E_WRONG_ENDPOINT_TYPE:
         return "AUDCLNT_E_WRONG_ENDPOINT_TYPE";
      /* AUDCLNT success codes */
      case AUDCLNT_S_BUFFER_EMPTY:
         return "AUDCLNT_S_BUFFER_EMPTY";
      /* Something else; probably from an API that we started using
       * after mic support was implemented */
      default:
         break;
   }

   return "<unknown>";
}

size_t mmdevice_samplerate(void *data)
{
   HRESULT hr;
   PWAVEFORMATEX devfmt_props;
   PROPVARIANT prop_var;
   IMMDevice *device          = (IMMDevice*)data;
   IPropertyStore *prop_store = NULL;
   DWORD result               = 0;

   if (!device)
      return 0;

   hr = _IMMDevice_OpenPropertyStore(device,
         STGM_READ, &prop_store);

   if (FAILED(hr))
      return 0;

   PropVariantInit(&prop_var);
   hr = _IPropertyStore_GetValue(prop_store,
         PKEY_AudioEngine_DeviceFormat, &prop_var);
   if (SUCCEEDED(hr))
   {
      devfmt_props = (PWAVEFORMATEX)prop_var.blob.pBlobData;
      result       = devfmt_props->nSamplesPerSec;
   }

   PropVariantClear(&prop_var);
   RELEASE(prop_store);
   return (size_t)result;
}

static char *mmdevice_name_into(void *data, char *buf, size_t capacity)
{
   HRESULT hr;
   PROPVARIANT prop_var;
   IMMDevice *device          = (IMMDevice*)data;
   IPropertyStore *prop_store = NULL;
   char* result               = NULL;

   if (!device)
      return NULL;

   hr = _IMMDevice_OpenPropertyStore(device,
         STGM_READ, &prop_store);

   if (FAILED(hr))
      return NULL;

   PropVariantInit(&prop_var);
   hr = _IPropertyStore_GetValue(prop_store,
         PKEY_Device_FriendlyName, &prop_var);
   if (SUCCEEDED(hr))
      result = utf16_to_utf8_string_buf_or_alloc(prop_var.pwszVal, buf, capacity);

   PropVariantClear(&prop_var);
   RELEASE(prop_store);
   return result;
}

char *mmdevice_name(void *data)
{
   return mmdevice_name_into(data, NULL, 0);
}

void *mmdevice_init_device(const char *id, unsigned data_flow)
{
   HRESULT hr;
   UINT32 dev_count, i;
   IMMDeviceEnumerator *enumerator = NULL;
   IMMDevice *device               = NULL;
   IMMDeviceCollection *collection = NULL;
   const char *data_flow_name      = mmdevice_data_flow_name(data_flow);

   if (id)
      RARCH_LOG("[MMDevice] Initializing %s device \"%s\"...\n", data_flow_name, id);
   else
      RARCH_LOG("[MMDevice] Initializing default %s device...\n", data_flow_name);

#ifdef __cplusplus
   hr = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         IID_IMMDeviceEnumerator, (void **)&enumerator);
#else
   hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         &IID_IMMDeviceEnumerator, (void **)&enumerator);
#endif
   if (FAILED(hr))
   {
      RARCH_ERR("[MMDevice] Failed to create device enumerator: %s.\n", mmdevice_hresult_name(hr));
      goto error;
   }

   if (id)
   {
      /* If a specific device was requested... */
      int32_t idx_found        = -1;
      struct audio_device_list *list = (struct audio_device_list*)mmdevice_list_new(NULL, data_flow);

      if (!list)
      {
         RARCH_ERR("[MMDevice] Failed to allocate %s device list.\n", data_flow_name);
         goto error;
      }

      if (list->entries)
      {
         size_t d;
         /* If any devices were found... */
         for (d = 0; d < list->size; d++)
         {
            if (string_is_equal(id, list->entries[d].name))
            {
               RARCH_LOG("[MMDevice] Found device #%d: \"%s\".\n", d,
                     list->entries[d].name);
               idx_found = (int32_t)d;
               break;
            }
         }

         /* Index was not found yet based on name string,
          * just assume id is a one-character number index. */
         if (idx_found == -1 && isdigit(id[0]))
         {
            idx_found = strtoul(id, NULL, 0);
            RARCH_LOG("[MMDevice] Fallback, %s device index is a single number index instead: %u.\n",
                  data_flow_name, idx_found);
         }
      }
      audio_device_list_free(list);

      if (idx_found == -1)
         idx_found = 0;

      hr = _IMMDeviceEnumerator_EnumAudioEndpoints(enumerator,
            (EDataFlow)data_flow, DEVICE_STATE_ACTIVE, &collection);
      if (FAILED(hr))
      {
         RARCH_ERR("[MMDevice] Failed to enumerate audio endpoints: %s.\n", mmdevice_hresult_name(hr));
         goto error;
      }

      hr = _IMMDeviceCollection_GetCount(collection, &dev_count);
      if (FAILED(hr))
      {
         RARCH_ERR("[MMDevice] Failed to count IMMDevices: %s.\n", mmdevice_hresult_name(hr));
         goto error;
      }

      for (i = 0; i < dev_count; ++i)
      {
         hr = _IMMDeviceCollection_Item(collection, i, &device);
         if (FAILED(hr))
         {
            RARCH_ERR("[MMDevice] Failed to get IMMDevice #%d: %s.\n", i, mmdevice_hresult_name(hr));
            goto error;
         }

         if (i == (UINT32)idx_found)
            break;

         RELEASE(device);
      }
   }
   else
   {
      hr = _IMMDeviceEnumerator_GetDefaultAudioEndpoint(
            enumerator, (EDataFlow)data_flow, eConsole, &device);
      if (FAILED(hr))
      {
         RARCH_ERR("[MMDevice] Failed to get default audio endpoint: %s.\n", mmdevice_hresult_name(hr));
         goto error;
      }
   }

   if (!device)
      goto error;

   RELEASE(collection);
   RELEASE(enumerator);
   /* Remember which endpoint we handed out, so the notification
    * callbacks can filter on it. */
   mmdevice_set_active_device(device, data_flow);
   return device;

error:
   RELEASE(collection);
   RELEASE(enumerator);

   if (id)
      RARCH_ERR("[MMDevice] Failed to initialize %s device \"%s\".\n", data_flow_name, id);
   else
      RARCH_ERR("[MMDevice] Failed to initialize default %s device.\n", data_flow_name);

   return NULL;
}

void *mmdevice_list_new_with_rate(unsigned data_flow, const char *name, int index)
{
   HRESULT hr;
   UINT i;
   int sample_rate;
   IMMDeviceEnumerator *enumerator = NULL;
   IMMDeviceCollection *collection = NULL;
   UINT dev_count                  = 0;
   IMMDevice *device               = NULL;
   LPWSTR dev_id_wstr              = NULL;
   bool br                         = false;
   char *dev_id_str                = NULL;
   char name_buf[256];
   char *dev_name_str              = NULL;
   bool com                        = mmdevice_com_init();
   struct audio_device_list *sl          = audio_device_list_new();

   if (!sl)
   {
      mmdevice_com_uninit(com);
      return NULL;
   }

   sample_rate = 0;
#ifdef __cplusplus
   hr = CoCreateInstance(CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         IID_IMMDeviceEnumerator, (void **)&enumerator);
#else
   hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
         &IID_IMMDeviceEnumerator, (void **)&enumerator);
#endif
   if (FAILED(hr))
      goto error;

   hr = _IMMDeviceEnumerator_EnumAudioEndpoints(enumerator,
         (EDataFlow)data_flow, DEVICE_STATE_ACTIVE, &collection);
   if (FAILED(hr))
      goto error;

   hr = _IMMDeviceCollection_GetCount(collection, &dev_count);
   if (FAILED(hr))
      goto error;

   for (i = 0; i < dev_count; ++i)
   {
      hr = _IMMDeviceCollection_Item(collection, i, &device);
      if (FAILED(hr))
         goto error;

      hr = _IMMDevice_GetId(device, &dev_id_wstr);
      if (FAILED(hr))
         goto error;

      if (!(dev_id_str = utf16_to_utf8_string_alloc(dev_id_wstr)))
         goto error;

      if (!(dev_name_str = mmdevice_name_into(device, name_buf, sizeof(name_buf))))
         goto error;

      sample_rate = 0;
      if (name && string_is_equal(name, dev_name_str))
      {
         sample_rate = (int)mmdevice_samplerate(device);
         name = NULL;
      }
      else if (name && index >= 0 && i == (unsigned)index)
         sample_rate = (int)mmdevice_samplerate(device);
      br = audio_device_list_append(sl, dev_name_str, sample_rate);
      if (!br)
         goto error;
      sl->entries[sl->size-1].backend_data = dev_id_str;
      dev_id_str = NULL;

      if (dev_id_wstr)
         CoTaskMemFree(dev_id_wstr);
      dev_id_wstr  = NULL;

      if (dev_name_str != name_buf)
         free(dev_name_str);
      dev_name_str = NULL;

      RELEASE(device);
   }

   RELEASE(collection);
   RELEASE(enumerator);
   mmdevice_com_uninit(com);
   return sl;

error:
   if (dev_id_str)
      free(dev_id_str);
   dev_id_str   = NULL;

   if (dev_name_str != name_buf)
      free(dev_name_str);
   dev_name_str = NULL;

   if (dev_id_wstr)
      CoTaskMemFree(dev_id_wstr);
   dev_id_wstr = NULL;

   RELEASE(device);
   RELEASE(collection);
   RELEASE(enumerator);

   if (sl)
      audio_device_list_free(sl);

   mmdevice_com_uninit(com);
   return NULL;
}

void *mmdevice_list_new(const void *u, unsigned data_flow)
{
   return mmdevice_list_new_with_rate(data_flow, NULL, -1);
}
