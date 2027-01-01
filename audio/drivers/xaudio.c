/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#if !defined(_XBOX) && (_MSC_VER == 1310) || defined(_MSC_VER) && (_WIN32_WINNT <= _WIN32_WINNT_WIN2K)
#ifndef _WIN32_DCOM
/* needed for CoInitializeEx */
#define _WIN32_DCOM
#endif
#endif

#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <boolean.h>

#include <compat/msvc.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include "../device_list.h"

#if (_WIN32_WINNT >= 0x0602 /*_WIN32_WINNT_WIN8*/)
/* XAudio 2.7 is part of the old DirectX SDKs. XAudio 2.8+ is part of the
 * Windows OS itself (starting from Windows 8). Since UWP lets you access
 * only libraries that are built-in to the OS, the headers had to be
 * upgraded to the newer version to get audio support working. */
#include "xaudio29.h"
#else
/* The old version still has to be there since XAudio 2.8 is not available
 * on Windows 7 and earlier */
#include "xaudio27.h"
#endif

#if defined(_WIN32_WINNT) && (_WIN32_WINNT >= 0x0600 /*_WIN32_WINNT_VISTA */)
#ifndef HAVE_MMDEVICE
#define HAVE_MMDEVICE
#endif
#endif

#include <retro_atomic.h>
#include <features/features_cpu.h>

#ifdef HAVE_MMDEVICE
#include "../common/mmdevice_common.h"
#include "../common/mmdevice_common_inline.h"
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif
#endif

#include "../audio_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"

typedef struct xaudio2 xaudio2_t;

#define MAX_BUFFERS      16
#define MAX_BUFFERS_MASK (MAX_BUFFERS - 1)
/* Padding width used to isolate the cross-thread fields of struct
 * xaudio2 on their own cache line.  64 covers x86-64, AArch64 and
 * modern ARM/PowerPC; Apple Silicon's effective coherency granule is
 * 128, where this still removes the sharing, just less tightly. */
#define XA_CACHE_LINE    64
#define XAUDIO_TIMEOUT   256

enum xa_flags
{
   XA2_FLAG_NONBLOCK  = (1 << 0),
   XA2_FLAG_IS_PAUSED = (1 << 1)
};

typedef struct
{
#if defined(HAVE_MMDEVICE) && !defined(_XBOX) && !defined(__WINRT__)
   mmdevice_watch_t watch;
#endif
   xaudio2_t *xa;
   uint8_t flags;
} xa_t;

/* The engine's own callbacks: what tells of a device that is gone. */
typedef struct
{
   const IXAudio2EngineCallbackVtbl *lpVtbl;
   retro_atomic_int_t lost;
} xa_engine_t;

struct xaudio2
{
   const IXAudio2VoiceCallbackVtbl *lpVtbl;
   xa_engine_t engine;
   uint8_t *buf;
   IXAudio2 *pXAudio2;
   IXAudio2MasteringVoice *pMasterVoice;
   IXAudio2SourceVoice *pSourceVoice;
   uint32_t layout;   /* the frontend's mask the source voice carries */
   bool float_format;

   /* Producer-only (emulator thread).  bufptr and write_buffer are
    * stored on every chunk copied in xa_write. */
   size_t bufsize;
   unsigned bufptr;
   unsigned write_buffer;

   /* A full cache line of padding on either side of the cross-thread
    * pair below, so no allocation alignment can put a producer-only
    * field on the same line as `buffers`.  See the commit message. */
   char _pad0[XA_CACHE_LINE];

   /* Touched by the XAudio2 engine thread: OnBufferEnd decrements
    * `buffers` and notifies `park`.  The producer reads both.
    * retro_atomic rather than raw Interlocked + volatile: the
    * Interlocked RMWs were full barriers, but the producer-side
    * plain volatile reads carried no acquire ordering, which is
    * real on Windows-on-ARM (MSVC defaults to /volatile:iso on
    * ARM64, unlike /volatile:ms on x86/x64). */
   /* The writer's park; OnBufferEnd notifies. */
   retro_eventcount_t park;
   retro_atomic_int_t buffers;

   char _pad1[XA_CACHE_LINE];
};

static INLINE size_t xaudio2_write_available(xaudio2_t *handle)
{
   int buffers = retro_atomic_load_acquire_int(&handle->buffers);
   return handle->bufsize * (size_t)(MAX_BUFFERS - buffers) - handle->bufptr;
}

static void WINAPI xa_voice_on_buffer_end(IXAudio2VoiceCallback *handle_, void *data)
{
   xaudio2_t *handle = (xaudio2_t*)handle_;
   (void)data;
   retro_atomic_fetch_sub_int(&handle->buffers, 1);
   retro_eventcount_notify(&handle->park);
}

static void WINAPI xa_dummy_voidp(IXAudio2VoiceCallback *handle, void *data) { (void)handle; (void)data; }
static void WINAPI xa_dummy_nil(IXAudio2VoiceCallback *handle) { (void)handle; }
static void WINAPI xa_dummy_uint32(IXAudio2VoiceCallback *handle, UINT32 dummy) { (void)handle; (void)dummy; }
static void WINAPI xa_dummy_voidp_hresult(IXAudio2VoiceCallback *handle, void *data, HRESULT dummy) { (void)handle; (void)data; (void)dummy; }

const struct IXAudio2VoiceCallbackVtbl xa_voice_vtable = {
   xa_dummy_uint32,
   xa_dummy_nil,
   xa_dummy_nil,
   xa_dummy_voidp,
   xa_voice_on_buffer_end,
   xa_dummy_voidp,
   xa_dummy_voidp_hresult,
};

static void WINAPI xa_engine_on_pass(IXAudio2EngineCallback *handle) { (void)handle; }

/* The engine stops for good, its voices with it. */
static void WINAPI xa_engine_on_critical_error(IXAudio2EngineCallback *handle, HRESULT hr)
{
   (void)hr;
   retro_atomic_store_release_int(&((xa_engine_t*)handle)->lost, 1);
}

static const struct IXAudio2EngineCallbackVtbl xa_engine_vtable = {
   xa_engine_on_pass,
   xa_engine_on_pass,
   xa_engine_on_critical_error
};

/* The source voice's format. Stereo is the plain WAVEFORMATEX it
 * always was; a wider layout is a WAVEFORMATEXTENSIBLE with the
 * speaker mask - the frontend's bits are Windows' own - so XAudio2
 * knows which channel is which and routes each to the mastering
 * voice's speaker of that position, mixing where the device lacks
 * one. Without the mask it would assume a default layout for the
 * count, and six channels' rear pair would be the back pair whatever
 * was meant. */
static void xaudio2_set_format(WAVEFORMATEXTENSIBLE *wfx,
      bool float_fmt, unsigned channels, uint32_t layout, unsigned rate)
{
   WAVEFORMATEX *wf      = &wfx->Format;
   WORD wBitsPerSample   = float_fmt ? 32 : 16;
   WORD nBlockAlign      = (channels * wBitsPerSample) / 8;
   DWORD nAvgBytesPerSec = rate * nBlockAlign;

   memset(wfx, 0, sizeof(*wfx));
   wf->nChannels         = channels;
   wf->nSamplesPerSec    = rate;
   wf->nAvgBytesPerSec   = nAvgBytesPerSec;
   wf->nBlockAlign       = nBlockAlign;
   wf->wBitsPerSample    = wBitsPerSample;

   if (channels > 2)
   {
      wf->wFormatTag              = WAVE_FORMAT_EXTENSIBLE;
      wf->cbSize                  = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
      wfx->Samples.wValidBitsPerSample = wBitsPerSample;
      wfx->dwChannelMask          = (DWORD)layout;
      wfx->SubFormat              = float_fmt
            ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
   }
   else
   {
      wf->wFormatTag        = float_fmt ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM;
      wf->cbSize            = 0;
   }
}

static void xaudio2_free(xaudio2_t *handle)
{
   if (!handle)
      return;

   if (handle->pSourceVoice)
      /* DestroyVoice stops playback and waits for callbacks and buffer
       * reads to finish before the ring and eventcount are freed. */
      IXAudio2SourceVoice_DestroyVoice(handle->pSourceVoice);

   if (handle->pMasterVoice)
   {
      IXAudio2MasteringVoice_DestroyVoice(handle->pMasterVoice);
   }

   if (handle->pXAudio2)
   {
      IXAudio2_Release(handle->pXAudio2);
   }

   retro_eventcount_free(&handle->park);

   free(handle->buf);

   free(handle);

#if !defined(_XBOX) && !defined(__WINRT__)
   CoUninitialize();
#endif
}

static const char *xaudio2_wave_format_name(WAVEFORMATEX *format)
{
   switch (format->wFormatTag)
   {
      case WAVE_FORMAT_PCM:
         return "WAVE_FORMAT_PCM";
      case WAVE_FORMAT_IEEE_FLOAT:
         return "WAVE_FORMAT_IEEE_FLOAT";
      default:
         break;
   }

   return "<unknown>";
}

static void *xa_device_list_with_rate(const char *name, int index)
{
#if defined(_XBOX) || !defined(HAVE_MMDEVICE)
   unsigned i;
   int sample_rate;
   uint32_t dev_count              = 0;
   IXAudio2 *ixa2                  = NULL;
   struct audio_device_list *sl          = audio_device_list_new();

   if (!sl)
      return NULL;

   sample_rate = 0;

   if (FAILED(XAudio2Create(&ixa2, 0, XAUDIO2_DEFAULT_PROCESSOR)))
   {
      audio_device_list_free(sl);
      return NULL;
   }

   IXAudio2_GetDeviceCount(ixa2, &dev_count);

   for (i = 0; i < dev_count; i++)
   {
      XAUDIO2_DEVICE_DETAILS dev_detail;
      if (IXAudio2_GetDeviceDetails(ixa2, i, &dev_detail) == S_OK)
      {
         /* Up to three UTF-8 bytes per UTF-16 code unit, plus NUL. */
         char str[3 * (ARRAY_SIZE(dev_detail.DisplayName) - 1) + 1];
         int bytes;
         char *dest;

         if (!dev_detail.DisplayName[0])
            continue;
         bytes = WideCharToMultiByte(CP_UTF8, 0, dev_detail.DisplayName,
               -1, str, sizeof(str), NULL, NULL);
         if (!bytes)
            bytes = WideCharToMultiByte(CP_ACP, 0, dev_detail.DisplayName,
                  -1, str, sizeof(str), NULL, NULL);
         if (!bytes)
            continue;

         sample_rate = name && (string_is_equal(name, str) ||
               (index >= 0 && sl->size == (size_t)index))
               ? (int)dev_detail.OutputFormat.Format.nSamplesPerSec : 0;
         dest = audio_device_list_append_alloc(sl, (size_t)bytes - 1, sample_rate);
         if (dest)
            memcpy(dest, str, bytes);
      }
   }

   IXAudio2_Release(ixa2);

   return sl;
#elif defined(__WINRT__)
   return NULL;
#else
   return mmdevice_list_new_with_rate(0 /* eRender */, name, index);
#endif
}

static void *xa_device_list_new(void *u)
{
   return xa_device_list_with_rate(NULL, -1);
}

static xaudio2_t *xaudio2_new(unsigned *rate, unsigned channels,
      uint32_t layout,
      unsigned latency, bool float_fmt, const char *dev_id)
{
   uint64_t slot_frames;
   HRESULT hr;
   int32_t idx_found        = -1;
   WAVEFORMATEXTENSIBLE desired_wf;
   struct audio_device_list *list = NULL;
   xaudio2_t *handle        = NULL;

#if !defined(_XBOX) && !defined(__WINRT__)
   if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)))
      return NULL;
#endif

   handle = (xaudio2_t*)calloc(1, sizeof(*handle));
   /* calloc zero-fill is not a portable initializer for an atomic -
    * initialize it explicitly.  (The C++ path handles this in the
    * constructor's mem-initializer list.) */
   if (handle)
   {
      retro_atomic_int_init(&handle->buffers, 0);
      retro_atomic_int_init(&handle->engine.lost, 0);
   }

   if (!handle)
   {
#if !defined(_XBOX) && !defined(__WINRT__)
      CoUninitialize();
#endif
      return NULL;
   }

   /* Every error below destroys the eventcount, including failures
    * before a voice exists. The C++ callback is allocated with new. */
   if (!retro_eventcount_init(&handle->park))
      goto error;

   handle->lpVtbl        = &xa_voice_vtable;
   handle->engine.lpVtbl = &xa_engine_vtable;

   if (dev_id)
   {
      int index = -1;
      if (isdigit((unsigned char)dev_id[0]))
      {
         char *end;
         unsigned long parsed = strtoul(dev_id, &end, 0);
         if (!*end && parsed <= INT32_MAX)
            index = (int)parsed;
      }
      list = (struct audio_device_list*)xa_device_list_with_rate(dev_id, index);
      /* Search for device name first */
      if (list && list->entries)
      {
         /* If any devices were found... */
         size_t i;
         for (i = 0; i < list->size; i++)
         {
            if (string_is_equal(dev_id, list->entries[i].name))
            {
               RARCH_LOG("[XAudio2] Found device #%d: \"%s\".\n", i,
                     list->entries[i].name);
               idx_found = (int32_t)i;
               break;
            }
         }

         if (idx_found == -1 && index >= 0 && (size_t)index < list->size)
         {
            idx_found = index;
            RARCH_LOG("[XAudio2] Using device index %d.\n", idx_found);
         }
         if (idx_found >= 0 && list->entries[idx_found].value > 0)
            *rate = (unsigned)list->entries[idx_found].value;
      }
   }

   xaudio2_set_format(&desired_wf, float_fmt, channels, layout, *rate);
   RARCH_DBG("[XAudio2] Requesting %u-bit %u-channel client with %s samples at %uHz %ums.\n",
         desired_wf.Format.wBitsPerSample,
         desired_wf.Format.nChannels,
         xaudio2_wave_format_name(&desired_wf.Format),
         desired_wf.Format.nSamplesPerSec,
         latency);
   slot_frames = (((uint64_t)latency * *rate / 1000) + MAX_BUFFERS - 1)
         / MAX_BUFFERS;
   if (!slot_frames || !desired_wf.Format.nBlockAlign
         || slot_frames > (UINT32_C(0x80000000) / desired_wf.Format.nBlockAlign)
         || slot_frames > (size_t)PTRDIFF_MAX / MAX_BUFFERS / desired_wf.Format.nBlockAlign)
      goto error;

   if (FAILED(XAudio2Create(&handle->pXAudio2, 0, XAUDIO2_DEFAULT_PROCESSOR)))
      goto error;
   if (FAILED(IXAudio2_RegisterForCallbacks(handle->pXAudio2,
               (IXAudio2EngineCallback*)&handle->engine)))
      RARCH_WARN("[XAudio2] No engine callbacks: a lost device may go unnoticed.\n");

#if defined(HAVE_MMDEVICE) && !defined(_XBOX) && !defined(__WINRT__)
   mmdevice_set_active_id(idx_found >= 0
         ? (const char*)list->entries[idx_found].backend_data : NULL,
         0 /* eRender */);
#endif

#if (_WIN32_WINNT >= 0x0602 /*_WIN32_WINNT_WIN8*/)
   {
      wchar_t wide_buf[MAX_PATH];
      wchar_t *temp = NULL;
      /* NULL selects the system default when no entry matched. */
      if (idx_found >= 0)
         temp = utf8_to_utf16_string_buf_or_alloc(
               (const char*)list->entries[idx_found].backend_data, wide_buf, MAX_PATH);

      hr = IXAudio2_CreateMasteringVoice(handle->pXAudio2,
                  &handle->pMasterVoice, channels, *rate, 0,
                  (LPCWSTR)(uintptr_t)temp, NULL, AudioCategory_GameEffects);
      if (temp != wide_buf)
         free(temp);
   }
#else
#if defined(HAVE_MMDEVICE) && !defined(_XBOX) && !defined(__WINRT__)
   if (idx_found >= 0)
   {
      /* XAudio2 2.7 puts the default endpoint first. Resolve the
       * selected MMDevice ID in the engine's own enumeration. */
      UINT32 i, count = 0;
      wchar_t wide_buf[MAX_PATH];
      wchar_t *id;
      if (FAILED(IXAudio2_GetDeviceCount(handle->pXAudio2, &count)))
         goto error;
      id = utf8_to_utf16_string_buf_or_alloc(
            (const char*)list->entries[idx_found].backend_data, wide_buf, MAX_PATH);
      if (!id)
         goto error;
      for (i = 0; i < count; i++)
      {
         XAUDIO2_DEVICE_DETAILS details;
         if (SUCCEEDED(IXAudio2_GetDeviceDetails(handle->pXAudio2, i, &details))
               && wcscmp(details.DeviceID, id) == 0)
            break;
      }
      if (id != wide_buf)
         free(id);
      if (i == count)
         goto error;
      idx_found = (int32_t)i;
   }
#endif
   if (idx_found == -1)
      idx_found = 0;
   hr = IXAudio2_CreateMasteringVoice(handle->pXAudio2,
               &handle->pMasterVoice, channels, *rate, 0, idx_found, NULL);
#endif
   if (FAILED(hr))
   {
      RARCH_ERR("[XAudio2] CreateMasteringVoice failed at %u Hz, %u channels (HRESULT 0x%08lx).\n",
            *rate, channels, (unsigned long)hr);
      goto error;
   }

   if (FAILED(IXAudio2_CreateSourceVoice(handle->pXAudio2,
               &handle->pSourceVoice, &desired_wf.Format,
               XAUDIO2_VOICE_NOSRC, XAUDIO2_DEFAULT_FREQ_RATIO,
               (IXAudio2VoiceCallback*)handle, 0, 0)))
      goto error;

   handle->float_format = float_fmt;
   handle->layout       = layout;
   handle->bufsize = (size_t)slot_frames * desired_wf.Format.nBlockAlign;
   handle->buf     = (uint8_t*)malloc(handle->bufsize * MAX_BUFFERS);
   if (!handle->buf)
      goto error;

   if (FAILED(IXAudio2SourceVoice_Start(handle->pSourceVoice, 0,
               XAUDIO2_COMMIT_NOW)))
      goto error;

   RARCH_LOG("[XAudio2] Requesting %u ms latency, using %u ms latency.\n",
         latency, (unsigned)(slot_frames * MAX_BUFFERS * 1000 / *rate));

   if (list)
      audio_device_list_free(list);
   return handle;

error:
   if (list)
      audio_device_list_free(list);
   xaudio2_free(handle);
   return NULL;
}

static void *xa_init(const char *dev_id, unsigned rate, unsigned latency,
       unsigned *new_rate)
{
   uint32_t layout;
   unsigned channels;
   bool want_float = (config_get_ptr()->uints.audio_format_negotiation
         == AUDIO_FORMAT_NEGOTIATION_FLOAT);
   xa_t *xa    = (xa_t*)calloc(1, sizeof(*xa));

   if (!xa)
      return NULL;

   if (latency < 8)
      latency  = 8; /* Do not allow shenanigans. */

   /* The layout the frontend asked for; XAudio2 routes its positions
    * to the mastering voice's speakers, so what is asked is carried. */
   layout      = audio_driver_requested_layout();
   channels    = audio_layout_channels(layout);
   if (!(xa->xa = xaudio2_new(&rate, channels, layout, latency, want_float, dev_id)))
   {
      RARCH_ERR("[XAudio2] Failed to init driver.\n");
      free(xa);
      return NULL;
   }

   *new_rate = rate;

#if defined(HAVE_MMDEVICE) && !defined(_XBOX) && !defined(__WINRT__)
   mmdevice_watch_start(&xa->watch, &audio_state_get_ptr()->reinit_request);
#endif

   return xa;
}

/* The buffer at the head, full, to the voice; the head moves on */
static bool xa_submit(xaudio2_t *handle)
{
   XAUDIO2_BUFFER xa2buffer;

   xa2buffer.Flags      = 0;
   xa2buffer.AudioBytes = (UINT32)handle->bufsize;
   xa2buffer.pAudioData = handle->buf + handle->write_buffer * handle->bufsize;
   xa2buffer.PlayBegin  = 0;
   xa2buffer.PlayLength = 0;
   xa2buffer.LoopBegin  = 0;
   xa2buffer.LoopLength = 0;
   xa2buffer.LoopCount  = 0;
   xa2buffer.pContext   = NULL;

   /* Publish ownership before the engine can complete this slot. */
   retro_atomic_fetch_add_int(&handle->buffers, 1);
   if (FAILED(IXAudio2SourceVoice_SubmitSourceBuffer(
               handle->pSourceVoice, &xa2buffer, NULL)))
   {
      retro_atomic_fetch_sub_int(&handle->buffers, 1);
      return false;
   }

   handle->bufptr       = 0;
   handle->write_buffer = (handle->write_buffer + 1) & MAX_BUFFERS_MASK;
   return true;
}

/* The buffers are one allocation, so the free ones after the head are
 * one span up to the allocation's end: lent there, the frontend's
 * output lands in the buffer XAudio2 plays instead of being copied in.
 * The span stops where the free room does, so filling it submits only
 * buffers that have a slot, and write_end never waits. */
static size_t xa_contiguous_span(xaudio2_t *handle, size_t free_bytes, void **region)
{
   size_t     pos    = handle->write_buffer * handle->bufsize
         + handle->bufptr;
   size_t     to_end = (size_t)MAX_BUFFERS * handle->bufsize - pos;
   size_t     len    = MIN(free_bytes, to_end);

   *region = len ? handle->buf + pos : NULL;
   return len;
}

static size_t xa_write_begin(void *data, size_t len, void **region)
{
   xa_t *xa = (xa_t*)data;
   size_t avail = xaudio2_write_available(xa->xa);
   return xa_contiguous_span(xa->xa, MIN(len, avail), region);
}

static ssize_t xa_write_end(void *data, size_t len)
{
   xa_t      *xa     = (xa_t*)data;
   xaudio2_t *handle = xa->xa;
   size_t     done   = 0;

   while (done < len)
   {
      size_t need = handle->bufsize - handle->bufptr;
      if (len - done < need)
      {
         handle->bufptr += (unsigned)(len - done);
         return (ssize_t)len;
      }
      /* xa_submit advances the head on success. Until then bufptr
       * still describes the bytes accepted by earlier calls. */
      if (!xa_submit(handle))
         return done ? (ssize_t)done : -1;
      done += need;
   }
   return (ssize_t)done;
}

static bool xa_stop(void *data)
{
   xa_t *xa   = (xa_t*)data;
   xa->flags |= XA2_FLAG_IS_PAUSED;
   return true;
}

static bool xa_alive(void *data)
{
   xa_t *xa = (xa_t*)data;
   if (!xa)
      return false;
   return !(xa->flags & XA2_FLAG_IS_PAUSED);
}

static void xa_set_nonblock_state(void *data, bool state)
{
   xa_t *xa = (xa_t*)data;
   if (xa)
   {
      if (state)
         xa->flags |=  XA2_FLAG_NONBLOCK;
      else
         xa->flags &= ~XA2_FLAG_NONBLOCK;
   }
}

static bool xa_start(void *data, bool is_shutdown)
{
   xa_t *xa   = (xa_t*)data;
   if (!xa)
      return false;
   xa->flags &= ~(XA2_FLAG_IS_PAUSED);
   return true;
}

static bool xa_lost(void *data)
{
   xa_t *xa = (xa_t*)data;
   return retro_atomic_load_acquire_int(&xa->xa->engine.lost) != 0;
}

static uint32_t xa_layout(void *data)
{
   xa_t *xa = (xa_t*)data;
   return (xa && xa->xa) ? xa->xa->layout : AUDIO_LAYOUT_STEREO;
}

static bool xa_use_float(void *data)
{
   xa_t *xa              = (xa_t*)data;
   xaudio2_t *handle     = xa->xa;
   return handle && handle->float_format;
}

static void xa_free(void *data)
{
   xa_t *xa = (xa_t*)data;

   if (!xa)
      return;

#if defined(HAVE_MMDEVICE) && !defined(_XBOX) && !defined(__WINRT__)
   mmdevice_watch_stop(&xa->watch);
#endif

   if (xa->xa)
      xaudio2_free(xa->xa);
   free(xa);
}

/* Sleep on the event the voice's OnBufferEnd callback sets until at
 * least len bytes fit across the queued buffers, capped at half the
 * total so the wait always ends. Returns the free space then, or 0 when
 * free space stops increasing for the timeout. */
static size_t xa_wait_writable(void *data, size_t len)
{
   xa_t *xa          = (xa_t*)data;
   xaudio2_t *handle = xa->xa;
   size_t total      = handle->bufsize * (size_t)MAX_BUFFERS;
   size_t avail      = xaudio2_write_available(handle);
   size_t last_avail = 0;
   int64_t deadline  = 0;

   if (len > total / 2)
      len = total / 2;

   while (avail < len)
   {
      bool woke;
      int64_t now;
      int key = retro_eventcount_prepare_wait(&handle->park);
      avail = xaudio2_write_available(handle);
      if (avail >= len)
      {
         retro_eventcount_cancel_wait(&handle->park);
         return avail;
      }
      /* Only a completed slot renews the stall timeout. The producer
       * does not advance the write head while it waits. */
      now = cpu_features_get_time_usec();
      if (!deadline || avail > last_avail)
         deadline = now + (int64_t)XAUDIO_TIMEOUT * 1000;
      last_avail = avail;
      if (now >= deadline)
      {
         retro_eventcount_cancel_wait(&handle->park);
         return 0;
      }
      woke = retro_eventcount_commit_wait_timeout(&handle->park, key,
            deadline - now);
      avail = xaudio2_write_available(handle);
      if (!woke && avail == last_avail)
         return 0;
   }
   return avail;
}

static ssize_t xa_write(void *data, const void *s, size_t len)
{
   xa_t *xa = (xa_t*)data;
   size_t done = 0;
   size_t avail = 0;
   bool nonblock = (xa->flags & XA2_FLAG_NONBLOCK) != 0;

   /* A blocking write can span multiple rings. Its accepted byte count
    * must still fit in the signed return type. */
   if (len > (size_t)PTRDIFF_MAX)
      return -1;

   /* Only this producer consumes free space. Carry the unused part of
    * each snapshot across the end of the allocation. */
   while (done < len)
   {
      void *region;
      ssize_t written;
      size_t span;
      if (!avail)
      {
         if (nonblock && done)
            break;
         avail = nonblock ? xaudio2_write_available(xa->xa)
                          : xa_wait_writable(xa, 1);
         if (!avail)
            break;
      }
      span = xa_contiguous_span(xa->xa, MIN(len - done, avail), &region);
      memcpy(region, (const uint8_t*)s + done, span);
      written = xa_write_end(xa, span);
      if (written < 0)
         return done ? (ssize_t)done : written;
      done += (size_t)written;
      if ((size_t)written < span)
         break;
      avail -= span;
   }
   return (ssize_t)done;
}

static size_t xa_write_avail(void *data)
{
   xa_t *xa = (xa_t*)data;
   return xaudio2_write_available(xa->xa);
}

/* No frames_consumed(): XAudio2 exposes no device clock. SamplesPlayed
 * counts our samples rendered and pauses whenever the voice runs dry -
 * for a stretch with a non-blocking writer, for a moment between bursts
 * even with a blocking one - while the device runs on. On a pin that
 * reads +11 ppm through asio, WASAPI exclusive and WASAPI shared it read
 * -1569 non-blocking and -1480 climbing to -754 blocking: a count
 * diluting over a growing baseline, not a clock. The sink rate estimate
 * leaves xaudio alone; dsound and wasapi report on the same devices. */

static size_t xa_buffer_size(void *data)
{
   xa_t *xa = (xa_t*)data;
   if (!xa)
      return 0;
   return xa->xa->bufsize * MAX_BUFFERS;
}

static void xa_device_list_free(void *u, void *slp)
{
   struct audio_device_list *sl = (struct audio_device_list*)slp;

   if (sl)
      audio_device_list_free(sl);
}

audio_driver_t audio_xa = {
   xa_init,
   xa_write,
   xa_stop,
   xa_start,
   xa_alive,
   xa_set_nonblock_state,
   xa_free,
   xa_use_float,
   "xaudio",
   xa_device_list_new,
   xa_device_list_free,
   xa_write_avail,
   xa_buffer_size,
   NULL, /* write_raw */
   xa_wait_writable,
   NULL, /* frames_consumed */
   NULL, /* underruns */
   xa_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   xa_write_begin,
   xa_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   false, /* lend_complete */
   true, /* lend_tail_readable: only submitted slots pass to the voice */
   NULL, /* queue_write_avail */
   xa_lost
};
