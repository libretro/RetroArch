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

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>

#include <compat/msvc.h>
#include <retro_miscellaneous.h>
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <lists/string_list.h>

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
#ifdef HAVE_MMDEVICE
   mmdevice_watch_t watch;
#ifdef HAVE_THREADS
   sthread_t *imm_thread;
#else
   HANDLE imm_thread;
#endif
#endif
   xaudio2_t *xa;
   uint8_t flags;
} xa_t;

#ifdef HAVE_MMDEVICE
static void xaudio_imm_stop_thread(xa_t *xa)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (!xa->imm_thread)
      return;

   SetEvent(xa->watch.stop);

#ifdef HAVE_THREADS
   sthread_join(xa->imm_thread);
#else
   WaitForSingleObject(xa->imm_thread, INFINITE);
   CloseHandle(xa->imm_thread);
#endif

   CloseHandle(xa->watch.stop);
   xa->imm_thread = NULL;
#endif
}

static bool xaudio_imm_start_thread(xa_t *xa)
{
#if !defined(_XBOX) && !defined(__WINRT__)
   if (!xa->imm_thread)
   {
      xa->watch.reinit_request = &audio_state_get_ptr()->reinit_request;
      xa->watch.stop = CreateEvent(NULL, TRUE, FALSE, NULL);
      if (!xa->watch.stop)
         return false;
#ifdef HAVE_THREADS
      xa->imm_thread = sthread_create(mmdevice_watch_thread, &xa->watch);
#else
      xa->imm_thread = CreateThread(NULL, 0, mmdevice_watch_thread,
            &xa->watch, 0, NULL);
#endif
      if (!xa->imm_thread)
      {
         CloseHandle(xa->watch.stop);
         return false;
      }
   }
#endif
   return true;
}
#endif

#if defined(__cplusplus) && !defined(CINTERFACE)
struct xaudio2 : public IXAudio2VoiceCallback
#else
struct xaudio2
#endif
{
#if defined(__cplusplus) && !defined(CINTERFACE)
   xaudio2() :
      buf(0), pXAudio2(0), pMasterVoice(0),
      pSourceVoice(0), bufsize(0), bufptr(0),
      write_buffer(0), buffers(0)
   {}

   virtual ~xaudio2() {}

   STDMETHOD_(void, OnBufferStart) (void *) {}
   STDMETHOD_(void, OnBufferEnd) (void *)
   {
      /* XAudio2's engine thread: one atomic and a gated wake - no
       * syscall unless the writer is actually parked, where SetEvent
       * was one per buffer regardless. */
      retro_atomic_fetch_sub_int(&buffers, 1);
      retro_eventcount_notify(&park);
   }
   STDMETHOD_(void, OnLoopEnd) (void *) {}
   STDMETHOD_(void, OnStreamEnd) () {}
   STDMETHOD_(void, OnVoiceError) (void *, HRESULT) {}
   STDMETHOD_(void, OnVoiceProcessingPassEnd) () {}
   STDMETHOD_(void, OnVoiceProcessingPassStart) (UINT32) {}
#else
   const IXAudio2VoiceCallbackVtbl *lpVtbl;
#endif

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

#if !defined(__cplusplus) || defined(CINTERFACE)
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
#endif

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

#if defined(__cplusplus) && !defined(CINTERFACE)
   delete handle;
#else
   free(handle);
#endif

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

static void *xa_device_list_with_rate(const char *name)
{
#if defined(_XBOX) || !defined(HAVE_MMDEVICE)
   unsigned i;
   union string_list_elem_attr attr;
   uint32_t dev_count              = 0;
   IXAudio2 *ixa2                  = NULL;
   struct string_list *sl          = string_list_new();

   if (!sl)
      return NULL;

   attr.i = 0;

   if (FAILED(XAudio2Create(&ixa2, 0, XAUDIO2_DEFAULT_PROCESSOR)))
   {
      string_list_free(sl);
      return NULL;
   }

   IXAudio2_GetDeviceCount(ixa2, &dev_count);

   for (i = 0; i < dev_count; i++)
   {
      XAUDIO2_DEVICE_DETAILS dev_detail;
      if (IXAudio2_GetDeviceDetails(ixa2, i, &dev_detail) == S_OK)
      {
         char *str = utf16_to_utf8_string_alloc(dev_detail.DisplayName);

         if (str)
         {
            attr.i = name && string_is_equal(name, str)
                  ? (int)dev_detail.OutputFormat.Format.nSamplesPerSec : 0;
            string_list_append(sl, str, attr);
            free(str);
         }
      }
   }

   IXAudio2_Release(ixa2);

   return sl;
#elif defined(__WINRT__)
   return NULL;
#else
   return mmdevice_list_new_with_rate(0 /* eRender */, name);
#endif
}

static void *xa_device_list_new(void *u)
{
   return xa_device_list_with_rate(NULL);
}

static xaudio2_t *xaudio2_new(unsigned *rate, unsigned channels,
      uint32_t layout,
      unsigned latency, bool float_fmt, const char *dev_id)
{
   uint64_t slot_frames;
   HRESULT hr;
   int32_t idx_found        = -1;
   WAVEFORMATEXTENSIBLE desired_wf;
   struct string_list *list = NULL;
   xaudio2_t *handle        = NULL;

#if !defined(_XBOX) && !defined(__WINRT__)
   if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)))
      return NULL;
#endif

#if defined(__cplusplus) && !defined(CINTERFACE)
   handle = new xaudio2;
#else
   handle = (xaudio2_t*)calloc(1, sizeof(*handle));
   /* calloc zero-fill is not a portable initializer for an atomic -
    * initialize it explicitly.  (The C++ path handles this in the
    * constructor's mem-initializer list.) */
   if (handle)
      retro_atomic_int_init(&handle->buffers, 0);
#endif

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

   list = dev_id ? (struct string_list*)xa_device_list_with_rate(dev_id) : NULL;

#if !defined(__cplusplus) || defined(CINTERFACE)
   handle->lpVtbl = &xa_voice_vtable;
#endif

   if (FAILED(XAudio2Create(&handle->pXAudio2, 0, XAUDIO2_DEFAULT_PROCESSOR)))
      goto error;

   xaudio2_set_format(&desired_wf, float_fmt, channels, layout, *rate);
   RARCH_DBG("[XAudio2] Requesting %u-bit %u-channel client with %s samples at %uHz %ums.\n",
         desired_wf.Format.wBitsPerSample,
         desired_wf.Format.nChannels,
         xaudio2_wave_format_name(&desired_wf.Format),
         desired_wf.Format.nSamplesPerSec,
         latency);
   *rate = desired_wf.Format.nSamplesPerSec;

   if (dev_id)
   {
      /* Search for device name first */
      if (list && list->elems)
      {
         /* If any devices were found... */
         size_t i;
         for (i = 0; i < list->size; i++)
         {
            if (string_is_equal(dev_id, list->elems[i].data))
            {
               unsigned new_rate = (unsigned)list->elems[i].attr.i;
               RARCH_LOG("[XAudio2] Found device #%d: \"%s\".\n", i,
                     list->elems[i].data);
               idx_found = (int32_t)i;
               if (new_rate > 0)
               {
                  /* Re-derive the format at the device's native rate,
                   * honouring the negotiated sample format - this
                   * previously hardcoded float, silently overriding an
                   * int16 negotiation whenever a named device was
                   * matched. */
                  xaudio2_set_format(&desired_wf, float_fmt, channels, layout, (unsigned)new_rate);
                  *rate = desired_wf.Format.nSamplesPerSec;
               }
               break;
            }
         }

         /* Index was not found yet based on name string,
          * just assume id is a one-character number index. */
         if (idx_found == -1 && isdigit(dev_id[0]))
         {
            idx_found = strtoul(dev_id, NULL, 0);
            RARCH_LOG("[XAudio2] Fallback, device index is a single number index instead: %d.\n",
                  idx_found);
         }
      }
   }

#if (_WIN32_WINNT >= 0x0602 /*_WIN32_WINNT_WIN8*/)
   {
      wchar_t *temp = NULL;
      /* Only dereference the enumeration list for a validated index.
       * idx_found can come from the unclamped strtoul fallback (any
       * number the user typed), and list can be NULL or empty while
       * dev_id is set - either way the previous unconditional
       * list->elems[idx_found] access read out of bounds or through
       * NULL.  An unmatched name falls through with temp == NULL,
       * which selects the default device. */
      if (dev_id && list && idx_found >= 0 && (size_t)idx_found < list->size)
         temp = utf8_to_utf16_string_alloc((const char*)list->elems[idx_found].userdata);

      hr = IXAudio2_CreateMasteringVoice(handle->pXAudio2,
                  &handle->pMasterVoice, channels, *rate, 0,
                  (LPCWSTR)(uintptr_t)temp, NULL, AudioCategory_GameEffects);
      free(temp);
   }
#else
   if (idx_found == -1)
      idx_found = 0;
   /* FIXME 2.7: idx_found order depends on OS default device,
    * therefore index can be correct only by accident */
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
   /* Size whole-frame slots after a named device has selected its rate. */
   slot_frames = (((uint64_t)latency * *rate / 1000) + MAX_BUFFERS - 1)
         / MAX_BUFFERS;
   if (!slot_frames || !desired_wf.Format.nBlockAlign
         || slot_frames > (UINT32_C(0x80000000) / desired_wf.Format.nBlockAlign)
         || slot_frames > SIZE_MAX / MAX_BUFFERS / desired_wf.Format.nBlockAlign)
      goto error;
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
      string_list_free(list);
   return handle;

error:
   if (list)
      string_list_free(list);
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

#ifdef HAVE_MMDEVICE
   xaudio_imm_start_thread(xa);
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
      size_t need = MIN(len - done, handle->bufsize - handle->bufptr);
      handle->bufptr += (unsigned)need;
      if (handle->bufptr == handle->bufsize && !xa_submit(handle))
      {
         /* Keep bytes staged by an earlier call. The caller still owns
          * this slot's new bytes and can retry from the returned count. */
         handle->bufptr -= (unsigned)need;
         return done ? (ssize_t)done : -1;
      }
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

#ifdef HAVE_MMDEVICE
   xaudio_imm_stop_thread(xa);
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
   size_t last_avail = 0;
   int64_t deadline  = 0;

   if (len > total / 2)
      len = total / 2;

   for (;;)
   {
      int key;
      int64_t now;
      size_t avail = xaudio2_write_available(handle);
      if (avail >= len)
         return avail;
      key = retro_eventcount_prepare_wait(&handle->park);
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
      if (!retro_eventcount_commit_wait_timeout(&handle->park, key,
               deadline - now) && xaudio2_write_available(handle) == avail)
         return 0;
   }
}

static ssize_t xa_write(void *data, const void *s, size_t len)
{
   xa_t *xa = (xa_t*)data;
   size_t done = 0;
   size_t avail = 0;
   bool nonblock = (xa->flags & XA2_FLAG_NONBLOCK) != 0;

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
   struct string_list *sl = (struct string_list*)slp;

   if (sl)
      string_list_free(sl);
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
   xa_write_end
};
