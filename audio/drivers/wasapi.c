/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2023-2025 - Jesse Talavera-Greenberg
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

/*
 *  NOTE ON write_raw: This driver does NOT implement write_raw.
 *  RetroArch's audio rate control system works by dynamically adjusting
 *  the sinc resampler ratio each frame to keep the driver's audio buffer
 *  at ~50% saturation.  The write_raw fast path bypasses the software
 *  resampler and passes the rate_adjust parameter to the driver, which
 *  must apply it internally.  WASAPI's IAudioClient locks its stream
 *  format and internal resampling configuration at Initialize() time —
 *  there is no API to dynamically adjust the conversion ratio during
 *  streaming.  Without dynamic rate adjustment, the audio buffer would
 *  slowly drift until it underruns or overruns, breaking A/V sync
 *  within minutes.  The software sinc resampler remains the only
 *  viable path.  (CoreAudio is the only driver that implements
 *  write_raw because AudioConverter supports dynamic rate changes
 *  via AudioConverterSetProperty during playback.)
 */

#include <stdlib.h>

#include "../device_list.h"
#include "audio/common/capture_ring.h"
#include <retro_spsc.h>
#include <rthreads/retro_eventcount.h>
#include <formats/rac3.h>
#include <formats/iec61937.h>

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <retro_atomic.h>
#include <features/features_cpu.h>
#endif

#include "../common/mmdevice_common.h"
#include "../common/mmdevice_common_inline.h"
#include "../common/wasapi.h"

#include "../audio_driver.h"
#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#endif
#include "../../verbosity.h"
#include "../../configuration.h"

#if defined(HAVE_PYROWAVE) && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_64)
#define WASAPI_PRESENTATION
#include "../../record/record_pyrowave_clock.h"
#endif

#define WASAPI_TIMEOUT 256
/* The ring room set aside for the frontend's whole-pass handover
 * (wasapi_set_pass_bytes): a core frame of audio at 30 Hz, 48 kHz */
#define WASAPI_PASS_FRAMES 1600

#ifndef AUDCLNT_E_ENGINE_PERIODICITY_LOCKED
#define AUDCLNT_E_ENGINE_PERIODICITY_LOCKED AUDCLNT_ERR(0x028)
#endif
#ifndef AUDCLNT_E_ENGINE_FORMAT_LOCKED
#define AUDCLNT_E_ENGINE_FORMAT_LOCKED AUDCLNT_ERR(0x029)
#endif
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

/* Passes @hr on, and sets @lost where it says the endpoint is gone and
 * only a new client will do. The audio service restarting is one of
 * these and sends no device notification. */
static HRESULT wasapi_check(retro_atomic_int_t *lost, HRESULT hr)
{
   if (     hr == AUDCLNT_ERR(0x004)    /* AUDCLNT_E_DEVICE_INVALIDATED */
         || hr == AUDCLNT_ERR(0x010)    /* AUDCLNT_E_SERVICE_NOT_RUNNING */
         || hr == AUDCLNT_ERR(0x026))   /* AUDCLNT_E_RESOURCES_INVALIDATED */
      retro_atomic_store_release_int(lost, 1);
   return hr;
}

enum wasapi_flags
{
   WASAPI_FLG_EXCLUSIVE = (1 << 0),
   WASAPI_FLG_NONBLOCK  = (1 << 1),
   WASAPI_FLG_RUNNING   = (1 << 2),
   /* Shared client initialised via IAudioClient3 at the engine's minimum
    * period rather than its default. The client FIFO keeps its
    * audio_latency size; only the release cadence is finer. */
   WASAPI_FLG_LOWLAT    = (1 << 3),
   /* wasapi_init brought COM up on its thread; wasapi_free releases
    * it after the last COM object.  See mmdevice_com_init(). */
   WASAPI_FLG_COM       = (1 << 4)
};

typedef struct
{
   HANDLE write_event;
   mmdevice_watch_t watch;
   retro_atomic_int_t lost; /* the endpoint is gone; only a new client plays */
   IMMDevice          *device;
   IAudioClient       *client;
   IAudioRenderClient *renderer;
   /* The render ring: a lock-free retro_spsc, the writer producing
    * and the pump consuming, roles that never swap while the pump
    * exists (the no-threads build is single-threaded and both roles
    * are one thread). retro_spsc rounds capacity up to a power of
    * two; fifo_size is the size that was asked for, and every
    * room figure is capped to it so the rate control keeps the
    * latency it computed. */
   retro_spsc_t        ring;
   size_t              fifo_size;
   size_t engine_buffer_size;
#ifdef WASAPI_PRESENTATION
   record_pyrowave_clock_t *presentation;
   retro_atomic_64_t presentation_position;
   uint64_t presentation_end, presentation_taken, presentation_written, presentation_cursor;
   bool presentation_failed;
#endif
#ifdef HAVE_THREADS
   /* Room the writer may use past fifo_size, for the frontend's whole
    * pass at once (wasapi_set_pass_bytes); set and read by the writer,
    * the ring's producer, only. Left out of write_avail(). */
   retro_atomic_size_t fifo_pass_room;
   /* Exclusive mode: the thread that owns the device's event. Each
    * period it takes one from the ring and releases it, or releases
    * silence and counts an underrun. The writer parks here when the
    * ring is full; the pump notifies each time it frees a period. See
    * wasapi_pump_thread(). */
   sthread_t          *pump;
   /* The raw ring room a parked wait_writable() needs, 0 for any: the
    * pump notifies only once it is there, so a writer waiting for a
    * pass is not woken at every period to find too little. */
   retro_atomic_size_t park_want;
   retro_eventcount_t  park;
   bool                park_inited;
   retro_atomic_int_t  pump_run;
   retro_atomic_int_t  pump_grant;     /* enum audio_thread_grant */
   /* Periods the pump filled with silence for want of audio: one
    * atomic add on that path, read by the frontend's overlay. */
   retro_atomic_size_t underruns;
   /* How late the pump woke, against the period it was waiting for.
    * Only the pump updates these counters. Teardown reads them after
    * joining the pump.
    *
    * It exists to answer a question that cannot be answered by
    * reasoning: whether the multimedia class scheduler gets this
    * thread to its period more reliably than a time-critical priority
    * does. Both arrangements produce the same four numbers, so the
    * two runs can be put beside each other. */
   size_t              late_wakes;     /* wakes measured */
   size_t              late_usec_sum;  /* microseconds late, summed */
   size_t              late_usec_max;
   size_t              late_over_period; /* wakes a whole period late or worse */
   bool                mmcss;          /* the scheduler class took */
   /* Frames the device has consumed, published by the pump alone (one store
    * per period):
    * exclusive counts successfully released periods, shared counts
    * engine periods signalled. For the frontend's sink rate estimate. */
   retro_atomic_64_t   consumed;
   unsigned            sh_period_frames; /* shared: frames the engine takes per event */
   unsigned            rate;             /* the stream's, for the clock conversion */
   /* Read by the pump thread instead of the EXCLUSIVE bit in flags:
    * flags is one byte that start(), stop() and set_nonblock_state()
    * write from other threads while the pump runs, and a read of one
    * bit races with a write of another. Set at init, never changed. */
   bool                pump_exclusive;
#endif
   /* Bytes per frame: the channels at the sample size - 4 or 8 for
    * stereo, up to 32 for 7.1 float. The byte-to-frame conversions
    * on the write path divide by it; a shift was possible only while
    * every frame size was a power of two. */
   unsigned char frame_size;
   /* Float samples, whatever the channel count. */
   bool          float_format;
   /* AC-3 over IEC 61937: the frontend writes float frames of the
    * layout, the encoder takes them 1536 at a time, and what reaches
    * the fifo and the device is the 6144-byte burst - 1536 frames of
    * the 2-channel 16-bit carrier, so a layout frame and a device
    * frame are the same count and only the bytes per frame differ.
    * ac3_frame_size is the frontend's view; frame_size the device's.
    * The sizes reported to the frontend are in its own frames. */
   rac3_encoder_t *ac3;
   float         *ac3_in;         /* 1536 frames of the layout */
   unsigned       ac3_in_frames;  /* collected so far */
#ifdef HAVE_THREADS
   /* Frames the frontend has written that the device has not taken:
    * the ring's and the encoder's together, an atomic counter so
    * write_avail() reads one figure - read as two, from two threads,
    * the fifo's room and the encoder's count could be from either
    * side of a burst's push, half the buffer apart. */
   /* Writer adds, pump subtracts on drain: a two-writer counter, so
    * a real RMW atomic rather than the fifo lock it lived under. An
    * int is ample - it counts frames bounded by the ring. */
   retro_atomic_int_t  ac3_inflight;
   /* The device's own clock, where the endpoint offers one. See the
    * acquisition in wasapi_init_client() for why the event count is
    * not the same thing. */
   IAudioClock   *clock;
   IAudioClock2  *clock2;
   UINT64         clock_frequency;   /* units of an IAudioClock position, a second */
   UINT64         clock_start;
   UINT64         clock2_start;
   /* The device clock against the rate the stream runs at, in parts
    * per million.
    *
    * Both clock calls already return a QPC timestamp beside the
    * position - the instant the position was taken at, in hundreds of
    * nanoseconds - and this driver was reading it into a variable and
    * dropping it. Position against that timestamp is the rate the
    * hardware is really running at, for no call that was not already
    * being made.
    *
    * This is not the Clock-vs-events line, which compares the clock
    * against this driver's own event count and says what the
    * approximation costs. This compares the clock against nominal and
    * says what the hardware is doing.
    *
    * A fit over every sample, not two points: noise on a single anchor
    * divides by the window and reads as drift. Touched from the
    * frontend thread that calls frames_consumed(), and from nowhere
    * else. Nothing acts on it. */
   UINT64         clk_anchor_pos;
   UINT64         clk_anchor_qpc;
   int            clk_have_anchor;
   double         clk_sx, clk_sy, clk_sxx, clk_sxy, clk_n;
   int            clk_ppm;
   int            clk_valid;
   /* Whether the fifo has ever been fed: a period of silence before
    * the first audio is not an underrun. On the AC-3 path the first
    * burst is 32 ms of input and an encode away from the first write,
    * and the frontend, told of underruns meanwhile, discarded the
    * audio it had primed the pipe with, then filled the fifo at rate
    * control's pace: a quarter of a minute low. Pump-written. */
   /* The writer has ever fed the ring: written by the writer, read
    * by the pump to keep pre-first-write silence out of the underrun
    * count. Under fifo_lock once; the conversion left it a plain
    * bool across two threads, which TSan flagged in the pacing
    * suite. An atomic now. */
   retro_atomic_int_t fed;
   /* Captured at wasapi_init on the main thread: the pump thread's
    * MMCSS/priority decisions read these, never the live settings. */
   bool mmcss_enable;
   bool thread_priority;
#endif
   unsigned       ac3_frame_size;
   uint8_t       *ac3_frame;       /* Encoded output, allocated with ac3_in. */
   uint8_t flags;
   /* The speaker layout the stream opened with, as the frontend's
    * mask (WAVEFORMATEXTENSIBLE's bits): what the device took, which
    * for a shared-mode stream is the engine's mix format's mask. */
   uint32_t layout;
} wasapi_t;

static const char *wasapi_wave_subtype_name(const GUID *guid)
{
   if (!memcmp(guid, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, sizeof(GUID)))
      return "KSDATAFORMAT_SUBTYPE_IEEE_FLOAT";
   return "<unknown sub-format>";
}

static const char *wasapi_wave_format_name(const WAVEFORMATEXTENSIBLE *format)
{
   switch (format->Format.wFormatTag)
   {
      case WAVE_FORMAT_PCM:
         return "WAVE_FORMAT_PCM";
      case WAVE_FORMAT_EXTENSIBLE:
         return wasapi_wave_subtype_name(&format->SubFormat);
      default:
         break;
   }
   return "<unknown>";
}

#ifdef HAVE_THREADS
/* bytes of the carrier left the ring for the device; atomic,
 * where there is one */
static INLINE void wasapi_ac3_drained(wasapi_t *w, size_t bytes)
{
   if (w->ac3)
   {
      /* The writer charges the PCM frames before publishing a whole
       * burst. Each successfully released carrier frame retires one. */
      retro_atomic_fetch_add_int(&w->ac3_inflight, -(int)(bytes / 4));
   }
}
#endif

#ifdef HAVE_MICROPHONE
/* Only the microphone path reports Win32 errors through this. */
static const char* wasapi_error(DWORD error)
{
   /* One buffer per thread via __declspec(thread) would be ideal,
    * but that requires MSVC or GCC extensions beyond C89.
    * Use a single static buffer protected by the knowledge that
    * all callers are on the audio thread; document the limitation. */
   static char s[256];
   DWORD ret = FormatMessageA(
           FORMAT_MESSAGE_IGNORE_INSERTS
         | FORMAT_MESSAGE_FROM_SYSTEM,
         NULL, error,
         MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT),
         s, (DWORD)(sizeof(s) - 1), NULL);
   if (!ret)
      s[0] = '\0';
   /* Strip trailing CR/LF that FormatMessage appends */
   else
   {
      char *p = s + ret - 1;
      while (p >= s && (*p == '\r' || *p == '\n' || *p == ' '))
         *p-- = '\0';
   }
   return s;
}
#endif

/* The speaker mask: mono, or the frontend's layout, whose bits are
 * WAVEFORMATEXTENSIBLE's own. */
static DWORD wasapi_channel_mask(unsigned channels, uint32_t layout)
{
   if (channels == 1)
      return KSAUDIO_SPEAKER_MONO;
   if (channels == 2)
      return KSAUDIO_SPEAKER_STEREO;
   return (DWORD)layout;
}

static void wasapi_set_format(WAVEFORMATEXTENSIBLE *wf,
      bool float_fmt, unsigned rate, unsigned channels, uint32_t layout)
{
   WORD wBitsPerSample        = float_fmt ? 32 : 16;
   WORD nBlockAlign           = (channels * wBitsPerSample) / 8;
   DWORD nAvgBytesPerSec      = rate * nBlockAlign;

   wf->Format.nChannels       = channels;
   wf->Format.nSamplesPerSec  = rate;
   wf->Format.nAvgBytesPerSec = nAvgBytesPerSec;
   wf->Format.nBlockAlign     = nBlockAlign;
   wf->Format.wBitsPerSample  = wBitsPerSample;

   /* Float, or more than stereo, is WAVE_FORMAT_EXTENSIBLE with the
    * speaker mask; stereo int16 stays plain PCM, as it always was. */
   if (float_fmt || channels > 2)
   {
      wf->Format.wFormatTag           = WAVE_FORMAT_EXTENSIBLE;
      wf->Format.cbSize               = sizeof(WORD) + sizeof(DWORD) + sizeof(GUID);
      wf->Samples.wValidBitsPerSample = wBitsPerSample;
      wf->dwChannelMask               = wasapi_channel_mask(channels, layout);
      wf->SubFormat                   = float_fmt
            ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
   }
   else
   {
      wf->Format.wFormatTag           = WAVE_FORMAT_PCM;
      wf->Format.cbSize               = 0;
      wf->Samples.wValidBitsPerSample = 0;
      wf->dwChannelMask               = 0;
      memset(&wf->SubFormat, 0, sizeof(wf->SubFormat));
   }
}

/* The layout a format opened with: the mask a wider EXTENSIBLE format
 * carries, stereo for anything else. */
static uint32_t wasapi_format_layout(const WAVEFORMATEXTENSIBLE *wf)
{
   if (wf->Format.nChannels > 2 && wf->Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE)
      return (uint32_t)wf->dwChannelMask;
   return AUDIO_LAYOUT_STEREO;
}

/**
 * @param[in] format The format to check.
 * @return \c true if \c format is suitable for RetroArch.
 */
static bool wasapi_is_format_suitable(const WAVEFORMATEXTENSIBLE *format)
{
   /* Mono mic input, stereo speaker output, or a wider speaker layout
    * the frontend can fill - and for that the format must say its
    * positions: a wider format without a speaker mask is not one. */
   if (!format || format->Format.nChannels == 0)
      return false;
   if (format->Format.nChannels > 2)
   {
      if (format->Format.wFormatTag != WAVE_FORMAT_EXTENSIBLE)
         return false;
      if (!audio_layout_supported((uint32_t)format->dwChannelMask))
         return false;
      if (audio_layout_channels((uint32_t)format->dwChannelMask) != format->Format.nChannels)
         return false;
   }

   switch (format->Format.wFormatTag)
   {
      case WAVE_FORMAT_PCM:
         if (format->Format.wBitsPerSample != 16)
            /* Integer samples must be 16-bit */
            return false;
         break;
      case WAVE_FORMAT_EXTENSIBLE:
         if (memcmp(&format->SubFormat, &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, sizeof(GUID)) == 0)
         {
            if (format->Format.wBitsPerSample != 32)
               /* floating-point samples must be 32-bit */
               return false;
         }
         else if (memcmp(&format->SubFormat, &KSDATAFORMAT_SUBTYPE_PCM, sizeof(GUID)) == 0)
         {
            if (format->Format.wBitsPerSample != 16)
               return false;
         }
         else
            /* RetroArch doesn't support any other subformat */
            return false;
         break;
      default:
         /* Other formats are unsupported */
         return false;
   }
   return true;
}

/**
 * Selects a sample format suitable for the given device.
 * @param[in,out] format The place where the chosen format will be written,
 * as well as the first format checked.
 * @param[in] client The audio client (i.e. device handle) for which a format will be selected.
 * @param[in] mode The device mode (shared or exclusive) that \c client will use.
 * @param[in] channels The number of channels that will constitute one audio frame.
 * @return \c true if successful, \c false if a suitable format wasn't found or there was an error.
 * If \c true, the selected format will be written to \c format.
 * If \c false, the value referred by \c format will be unchanged.
 */
/* The other layout of the same count: 5.1 with the rear pair at the
 * sides for 5.1 with it at the back and back again. Windows' own
 * endpoints are usually the sides one (KSAUDIO_SPEAKER_5POINT1_SURROUND
 * is what a 5.1 endpoint reports), and exclusive mode takes exactly
 * the mask or nothing, so a request for one is tried as the other
 * before it is given up on - and whichever the device took is what is
 * reported, never the request. 0 when there is no sibling. */
static uint32_t wasapi_sibling_layout(uint32_t layout)
{
   if (layout == AUDIO_LAYOUT_5POINT1)
      return AUDIO_LAYOUT_5POINT1_SURROUND;
   if (layout == AUDIO_LAYOUT_5POINT1_SURROUND)
      return AUDIO_LAYOUT_5POINT1;
   return 0;
}

/* What the endpoint would take, logged once when a wide layout is
 * refused: the engine's mix format, and for six and eight channels
 * under each mask whether 16-bit, 24-in-32-bit and float are accepted
 * in the mode. The frontend writes 16-bit or float; a device that
 * takes multichannel only as 24-in-32 says so here, which is the
 * fact the next step needs. */
static void wasapi_log_endpoint_formats(IAudioClient *client, AUDCLNT_SHAREMODE mode)
{
   WAVEFORMATEXTENSIBLE *mix = NULL;
   static const struct { unsigned ch; uint32_t mask; const char *name; } lays[] = {
      { 6, AUDIO_LAYOUT_5POINT1,          "5.1 back"  },
      { 6, AUDIO_LAYOUT_5POINT1_SURROUND, "5.1 sides" },
      { 8, AUDIO_LAYOUT_7POINT1,          "7.1"       },
   };
   size_t i;

   if (SUCCEEDED(_IAudioClient_GetMixFormat(client, (WAVEFORMATEX **)&mix)) && mix)
   {
      RARCH_LOG("[WASAPI] Endpoint mix format: %s, %u channels, mask 0x%03x, %u bits (%u valid), %u Hz.\n",
            wasapi_wave_format_name(mix), mix->Format.nChannels,
            mix->Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE ? (unsigned)mix->dwChannelMask : 0u,
            mix->Format.wBitsPerSample,
            mix->Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE ? mix->Samples.wValidBitsPerSample : mix->Format.wBitsPerSample,
            (unsigned)mix->Format.nSamplesPerSec);
      /* The mix format is the endpoint's speaker setup as Windows has
       * it, and exclusive mode opens nothing wider than that setup:
       * a stereo mix format means the endpoint is configured stereo,
       * and no six-channel format will be taken until it is set to
       * 5.1 or 7.1 in Windows' sound settings - which an HDMI
       * television often does not offer, taking multichannel only as
       * a bitstream, not PCM. */
      if (mix->Format.nChannels <= 2)
         RARCH_WARN("[WASAPI] The endpoint is configured as %u-channel in Windows; a wider layout needs its speaker setup set to 5.1 or 7.1 in the sound settings, and an HDMI display may not offer that for PCM.\n",
               mix->Format.nChannels);
      CoTaskMemFree(mix);
   }
   for (i = 0; i < ARRAY_SIZE(lays); i++)
   {
      WAVEFORMATEXTENSIBLE wf;
      HRESULT h16, h24, hf;
      wasapi_set_format(&wf, false, 48000, lays[i].ch, lays[i].mask);
      h16 = _IAudioClient_IsFormatSupported(client, mode, (const WAVEFORMATEX *)&wf, NULL);
      /* 24 valid bits in a 32-bit container, the common HDMI form. */
      wf.Format.wBitsPerSample        = 32;
      wf.Format.nBlockAlign           = (WORD)(lays[i].ch * 4);
      wf.Format.nAvgBytesPerSec       = 48000 * wf.Format.nBlockAlign;
      wf.Samples.wValidBitsPerSample  = 24;
      h24 = _IAudioClient_IsFormatSupported(client, mode, (const WAVEFORMATEX *)&wf, NULL);
      wasapi_set_format(&wf, true, 48000, lays[i].ch, lays[i].mask);
      hf  = _IAudioClient_IsFormatSupported(client, mode, (const WAVEFORMATEX *)&wf, NULL);
      RARCH_LOG("[WASAPI] %s mode, %s (mask 0x%03x) at 48000 Hz: 16-bit %s, 24-in-32 %s, float %s.\n",
            mode == AUDCLNT_SHAREMODE_EXCLUSIVE ? "Exclusive" : "Shared",
            lays[i].name, lays[i].mask,
            h16 == S_OK ? "yes" : "no", h24 == S_OK ? "yes" : "no", hf == S_OK ? "yes" : "no");
   }
}

static bool wasapi_select_device_format(WAVEFORMATEXTENSIBLE *format, IAudioClient *client, AUDCLNT_SHAREMODE mode, unsigned channels, uint32_t layout, bool *convert)
{
   /* Try the requested sample format first, then try the other one. */
   WAVEFORMATEXTENSIBLE *suggested_format  = NULL;
   /* IAudioClient::IsFormatSupported allocates a format object. */
   /* The Windows docs say that casting these arguments to WAVEFORMATEX* is okay. */
   HRESULT hr                              = _IAudioClient_IsFormatSupported(
         client, mode,
         (const WAVEFORMATEX *)format,
         (WAVEFORMATEX **)&suggested_format);

   switch (hr)
   {
      case S_OK:
         /* The requested format is okay without any changes. */
         CoTaskMemFree(suggested_format);
         return true;
      case S_FALSE:
         /* The requested format is unsupported, but Windows has suggested a similar one. */
         RARCH_DBG("[WASAPI] Windows suggests a format of (%s, %u-channel, %uHz).\n",
               wasapi_wave_format_name(suggested_format),
               suggested_format->Format.nChannels,
               suggested_format->Format.nSamplesPerSec);

         /* A suggestion with fewer channels than asked is not this
          * request granted with a different sample format; it is the
          * layout refused, and the caller decides what stereo costs. */
         if (suggested_format->Format.nChannels != channels)
         {
            /* A microphone is read as mono, which the shared engine
             * makes of a wider endpoint only through its converter. */
            if (convert && channels == 1)
            {
               RARCH_LOG("[WASAPI] The endpoint has %u channels; the engine converts them to mono.\n",
                     suggested_format->Format.nChannels);
               *convert = true;
               CoTaskMemFree(suggested_format);
               return true;
            }
            RARCH_WARN("[WASAPI] Windows offers %u channels for the %u requested; layout 0x%03x refused.\n",
                  suggested_format->Format.nChannels, channels, layout);
            break;
         }
         if (wasapi_is_format_suitable(suggested_format))
         {
            *format = *suggested_format;
            CoTaskMemFree(suggested_format);
            return true;
         }
         RARCH_ERR("[WASAPI] Windows suggested a format, but RetroArch can't use it.\n");
         break;
      case AUDCLNT_E_UNSUPPORTED_FORMAT:
      {
         /* The requested format is unsupported
          * and Windows was unable to suggest another.
          * Usually happens with exclusive mode.
          * RetroArch will try selecting a format. */
         size_t i, j;
         bool preferred_formats[2];
         preferred_formats[0] = (format->Format.wFormatTag == WAVE_FORMAT_EXTENSIBLE);
         preferred_formats[1] = (format->Format.wFormatTag != WAVE_FORMAT_EXTENSIBLE);
         RARCH_WARN("[WASAPI] Requested format not supported, and Windows could not suggest one. RetroArch will do so.\n");
         /* The layout as asked, then its sibling: the same speakers
          * under the mask the device may prefer. */
         {
            uint32_t layouts[2];
            size_t   nl = 1, k;
            layouts[0] = layout;
            layouts[1] = wasapi_sibling_layout(layout);
            if (layouts[1])
               nl = 2;
         for (k = 0; k < nl; k++)
         for (i = 0; i < ARRAY_SIZE(preferred_formats); ++i)
         {
            static const unsigned preferred_rates[] = { 48000, 44100, 96000, 192000, 32000 };
            for (j = 0; j < ARRAY_SIZE(preferred_rates); ++j)
            {
               HRESULT format_check_hr;
               WAVEFORMATEXTENSIBLE possible_format;
               wasapi_set_format(&possible_format, preferred_formats[i], preferred_rates[j], channels, layouts[k]);
               format_check_hr = _IAudioClient_IsFormatSupported(client, mode, (const WAVEFORMATEX *) &possible_format, NULL);
               if (SUCCEEDED(format_check_hr))
               {
                  *format = possible_format;
                  RARCH_DBG("[WASAPI] RetroArch suggests a format of (%s, %u-channel, %uHz, mask 0x%03x).\n",
                        wasapi_wave_format_name(format),
                        format->Format.nChannels,
                        format->Format.nSamplesPerSec,
                        (unsigned)format->dwChannelMask);
                  if (k)
                     RARCH_LOG("[WASAPI] The device took layout 0x%03x in place of the requested 0x%03x: the rear pair is at the %s.\n",
                           layouts[k], layout,
                           (layouts[k] & AUDIO_SPEAKER_SIDE_LEFT) ? "sides" : "back");
                  CoTaskMemFree(suggested_format);
                  return true;
               }
            }
         }
         }
         RARCH_ERR("[WASAPI] Failed to select client format: No suitable format available.\n");
         if (channels > 2)
            wasapi_log_endpoint_formats(client, mode);
         break;
      }
      default:
         /* Something else went wrong. */
         RARCH_ERR("[WASAPI] Failed to select client format: %s.\n",
               mmdevice_hresult_name(hr));
         break;
   }

   if (suggested_format)
      CoTaskMemFree(suggested_format);
   return false;
}

/* IAudioClient::Initialize for an exclusive event-driven stream on
 * client with format wf, with the period policy and the retries every
 * exclusive stream needs: the period is a quarter of the latency
 * setting, never above it, floored at the device's minimum; an
 * unaligned buffer is retried at the size the device wants, an
 * already-initialised client and a refused period are retried on a
 * fresh client with the whole setting. On failure the client is
 * released and NULL is left in *client. */
static HRESULT wasapi_initialize_exclusive(IMMDevice *device, IAudioClient **client,
      const WAVEFORMATEX *wf, unsigned latency, unsigned rate)
{
   REFERENCE_TIME minimum_period  = 0;
   REFERENCE_TIME buffer_duration = 0;
   HRESULT hr;

   hr = _IAudioClient_GetDevicePeriod(*client, NULL, &minimum_period);
   if (FAILED(hr))
      RARCH_ERR("[WASAPI] Failed to get minimum device period of exclusive client: %s.\n",
            mmdevice_hresult_name(hr));

   /* The exclusive period, in 100 ns units. In exclusive event mode the
    * duration and the periodicity given to Initialize are one figure:
    * the WaveRT period, the device stage. It was the whole latency
    * setting - a 64 ms setting made a 64 ms hardware period, with a
    * period-sized fifo in front of it. As the ASIO driver picks its
    * period: a quarter of the setting, never above it, floored at the
    * device's minimum period as it always was. The fifo, sized in
    * wasapi_init(), holds the setting; the pump thread feeds the
    * device from it. A device that refuses the smaller period gets the
    * whole setting again, below. */
   buffer_duration = latency * 10000.0 / 4.0;
   if (buffer_duration > latency * 10000.0)
      buffer_duration = latency * 10000.0;
   if (buffer_duration < minimum_period)
      buffer_duration = minimum_period;

   hr = _IAudioClient_Initialize(*client, AUDCLNT_SHAREMODE_EXCLUSIVE,
         AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
         buffer_duration, buffer_duration, (WAVEFORMATEX*)wf, NULL);

   if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)
   {
      UINT32 buffer_length = 0;
      RARCH_WARN("[WASAPI] Unaligned buffer size: %s.\n",
            mmdevice_hresult_name(hr));
      hr = _IAudioClient_GetBufferSize(*client, &buffer_length);
      if (FAILED(hr))
      {
         RARCH_ERR("[WASAPI] Failed to get buffer size of client: %s.\n",
               mmdevice_hresult_name(hr));
         goto error;
      }

      RELEASE((*client));

      hr     = _IMMDevice_Activate(device,
            IID_IAudioClient,
            CLSCTX_ALL, NULL, (void**)client);
      if (FAILED(hr))
      {
         RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
               mmdevice_hresult_name(hr));
         *client = NULL;
         return hr;
      }

      buffer_duration = 10000.0 * 1000.0 / rate * buffer_length + 0.5;
      hr = _IAudioClient_Initialize(*client, AUDCLNT_SHAREMODE_EXCLUSIVE,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            buffer_duration, buffer_duration, (WAVEFORMATEX*)wf, NULL);
   }
   if (hr == AUDCLNT_E_ALREADY_INITIALIZED)
   {
      RELEASE((*client));

      hr     = _IMMDevice_Activate(device,
            IID_IAudioClient,
            CLSCTX_ALL, NULL, (void**)client);
      if (FAILED(hr))
      {
         RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
               mmdevice_hresult_name(hr));
         *client = NULL;
         return hr;
      }

      hr = _IAudioClient_Initialize(*client, AUDCLNT_SHAREMODE_EXCLUSIVE,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            buffer_duration, buffer_duration, (WAVEFORMATEX*)wf, NULL);
   }
   if (     hr == AUDCLNT_E_DEVICE_IN_USE
         || hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)
      goto error;

   /* A period the device will not take - some pins reject anything
    * under their own idea of a minimum, alignment aside - is retried
    * as the whole setting, which is what every device took before. */
   if (FAILED(hr) && buffer_duration < (REFERENCE_TIME)(latency * 10000.0)
         && (REFERENCE_TIME)(latency * 10000.0) >= minimum_period)
   {
      RARCH_WARN("[WASAPI] Exclusive period of %.1f ms refused (%s); retrying with the whole %u ms setting.\n",
            (float)buffer_duration / 10000.0f, mmdevice_hresult_name(hr), latency);
      RELEASE((*client));
      hr = _IMMDevice_Activate(device, IID_IAudioClient, CLSCTX_ALL, NULL, (void**)client);
      if (FAILED(hr))
      {
         RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
               mmdevice_hresult_name(hr));
         *client = NULL;
         return hr;
      }
      buffer_duration = latency * 10000.0;
      hr = _IAudioClient_Initialize(*client, AUDCLNT_SHAREMODE_EXCLUSIVE,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_NOPERSIST,
            buffer_duration, buffer_duration, (WAVEFORMATEX*)wf, NULL);
      if (hr == AUDCLNT_E_DEVICE_IN_USE || hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED)
         goto error;
   }

   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI] IAudioClient::Initialize failed: %s.\n",
            mmdevice_hresult_name(hr));
      goto error;
   }
   return hr;

error:
   RELEASE((*client));
   *client = NULL;
   return hr;
}

static IAudioClient *wasapi_init_client_ex(IMMDevice *device,
      bool *float_fmt, unsigned *rate, unsigned latency, unsigned channels,
      uint32_t layout, uint32_t *layout_out)
{
   WAVEFORMATEXTENSIBLE wf;
   IAudioClient *client           = NULL;
   HRESULT hr                     = _IMMDevice_Activate(device,
         IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&client);

   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
            mmdevice_hresult_name(hr));
      return NULL;
   }

   wasapi_set_format(&wf, *float_fmt, *rate, channels, layout);
   RARCH_DBG("[WASAPI] Requesting exclusive %u-bit %u-channel client with %s samples at %uHz %ums.\n",
         wf.Format.wBitsPerSample,
         wf.Format.nChannels,
         wasapi_wave_format_name(&wf),
         wf.Format.nSamplesPerSec,
         latency);

   if (!wasapi_select_device_format(&wf, client, AUDCLNT_SHAREMODE_EXCLUSIVE, channels, layout, NULL))
   {
      RARCH_ERR("[WASAPI] Failed to select a suitable device format.\n");
      RELEASE(client);
      return NULL;
   }

   if (FAILED(wasapi_initialize_exclusive(device, &client, (const WAVEFORMATEX*)&wf, latency, *rate)))
      return NULL;

   *float_fmt = wf.Format.wFormatTag != WAVE_FORMAT_PCM
         && memcmp(&wf.SubFormat, &KSDATAFORMAT_SUBTYPE_PCM, sizeof(GUID)) != 0;
   *rate      = wf.Format.nSamplesPerSec;
   if (layout_out)
      *layout_out = wasapi_format_layout(&wf);
   return client;
}

/* An exclusive stream carrying AC-3 in IEC 61937 bursts, for a
 * device - a TV or receiver on HDMI or S/PDIF - that takes no more
 * than stereo PCM but decodes Dolby Digital: what the frontend's
 * wider layout becomes when the PCM form of it is refused. The
 * stream the device sees is 2-channel 16-bit at the encoder's rate;
 * *rate is forced to one the encoder takes (48 kHz unless it already
 * is 44.1 or 32). NULL, quietly, when the device does not take the
 * format: the caller has stereo PCM to fall back on. */
static IAudioClient *wasapi_init_client_ac3(IMMDevice *device,
      unsigned *rate, unsigned latency, unsigned channels, unsigned kbps)
{
   mmdevice_iec61937_format_t wf;
   IAudioClient *client = NULL;
   HRESULT hr;

   if (*rate != 48000 && *rate != 44100 && *rate != 32000)
      *rate = 48000;

   hr = _IMMDevice_Activate(device, IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&client);
   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
            mmdevice_hresult_name(hr));
      return NULL;
   }

   wf.FormatExt.Format.wFormatTag           = WAVE_FORMAT_EXTENSIBLE;
   wf.FormatExt.Format.nChannels            = 2;
   wf.FormatExt.Format.nSamplesPerSec       = *rate;
   wf.FormatExt.Format.wBitsPerSample       = 16;
   wf.FormatExt.Format.nBlockAlign          = 4;
   wf.FormatExt.Format.nAvgBytesPerSec      = *rate * 4;
   wf.FormatExt.Format.cbSize               = sizeof(wf) - sizeof(WAVEFORMATEX);
   wf.FormatExt.Samples.wValidBitsPerSample = 16;
   wf.FormatExt.dwChannelMask               = 0x3;   /* FL FR: the carrier */
   wf.FormatExt.SubFormat                   = mmdevice_SUBTYPE_IEC61937_DOLBY_DIGITAL;
   wf.dwEncodedSamplesPerSec                = *rate;
   wf.dwEncodedChannelCount                 = channels;
   wf.dwAverageBytesPerSec                  = kbps * 1000 / 8;

   hr = _IAudioClient_IsFormatSupported(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
         (const WAVEFORMATEX*)&wf, NULL);
   if (hr != S_OK)
   {
      RARCH_DBG("[WASAPI] Device does not take AC-3 over IEC 61937 in exclusive mode (%s).\n",
            mmdevice_hresult_name(hr));
      RELEASE(client);
      return NULL;
   }
   RARCH_LOG("[WASAPI] Device takes AC-3 over IEC 61937: encoding %u channels at %u kbit/s, %u Hz.\n",
         channels, kbps, *rate);

   if (FAILED(wasapi_initialize_exclusive(device, &client, (const WAVEFORMATEX*)&wf, latency, *rate)))
      return NULL;
   return client;
}

static IAudioClient *wasapi_init_client_sh(IMMDevice *device,
      bool *float_fmt, unsigned *rate, unsigned latency, unsigned channels,
      uint32_t layout, uint32_t *layout_out, unsigned *engine_period)
{
   WAVEFORMATEXTENSIBLE wf;
   IAudioClient *client           = NULL;
   settings_t *settings           = config_get_ptr();
   unsigned sh_buffer_length      = settings->uints.audio_wasapi_sh_buffer_length;
   REFERENCE_TIME default_period  = 0;
   REFERENCE_TIME buffer_duration = 0;
   DWORD stream_flags             = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
   bool convert                   = false;
   HRESULT hr                     = _IMMDevice_Activate(device,
         IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&client);

   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
            mmdevice_hresult_name(hr));
      return NULL;
   }

   hr = _IAudioClient_GetDevicePeriod(client, &default_period, NULL);
   if (FAILED(hr))
      RARCH_ERR("[WASAPI] Failed to get default device period of shared client: %s.\n",
            mmdevice_hresult_name(hr));

   /* The engine buffer on the legacy path, in 100 ns units. It was the
    * whole latency setting, with a fifo the same size in front of it -
    * twice the setting in all, 128 ms for 64 - because the writer fed
    * the engine only when the fifo was full and needed the engine deep
    * to cover its frame-sized cadence. The pump feeds the engine every
    * period now; two periods of engine buffer cover it, and the fifo,
    * sized in wasapi_init(), holds the setting. */
   if (     (sh_buffer_length < WASAPI_SH_BUFFER_DEVICE_PERIOD)
         || (sh_buffer_length > WASAPI_SH_BUFFER_CLIENT_BUFFER))
      buffer_duration = default_period * 2;

   wasapi_set_format(&wf, *float_fmt, *rate, channels, layout);
   RARCH_DBG("[WASAPI] Requesting shared %u-bit %u-channel client with %s samples at %uHz %ums.\n",
         wf.Format.wBitsPerSample,
         wf.Format.nChannels,
         wasapi_wave_format_name(&wf),
         wf.Format.nSamplesPerSec,
         latency);

   if (!wasapi_select_device_format(&wf, client, AUDCLNT_SHAREMODE_SHARED, channels, layout, &convert))
   {
      RARCH_ERR("[WASAPI] Failed to select a suitable device format.\n");
      goto error;
   }

   if (convert)
      stream_flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
                    | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

   if (engine_period)
      *engine_period = 0;

#ifdef __IAudioClient3_INTERFACE_DEFINED__
   /* Windows 10 1607+: ask the engine for its minimum shared-mode
    * period instead of the default 10 ms. The write event then fires
    * at that period, and a client blocking on it is released on a
    * grid several times finer - which, with audio_sync on, is the grid
    * the whole frame loop is released on. The periods
    * are for the engine's own format, so a converted stream skips it. */
   if (!convert && engine_period)
   {
      IAudioClient3 *client3 = NULL;
      hr = _IAudioClient_QueryInterface(client,
            &mmdevice_IID_IAudioClient3, (void**)&client3);
      if (SUCCEEDED(hr) && client3)
      {
         UINT32 p_default = 0, p_fundamental = 0, p_min = 0, p_max = 0;
         hr = _IAudioClient3_GetSharedModeEnginePeriod(client3,
               (WAVEFORMATEX*)&wf, &p_default, &p_fundamental, &p_min, &p_max);
         /* Every way out of this path is said at INFO: a user comparing
          * the engine buffer in the statistics overlay against what the
          * device can do needs to know why it is 10 ms and not 3. */
         if (FAILED(hr))
            RARCH_DBG("[WASAPI] IAudioClient3::GetSharedModeEnginePeriod failed: %s; using the engine's default period.\n",
                  mmdevice_hresult_name(hr));
         else if (!(p_min > 0 && p_min < p_default))
            RARCH_DBG("[WASAPI] Engine periods: default %u, fundamental %u, min %u, max %u frames; the minimum is not below the default, so the default period it is.\n",
                  p_default, p_fundamental, p_min, p_max);
         else
         {
            UINT32 period = p_min;
            RARCH_DBG("[WASAPI] Engine periods: default %u, fundamental %u, min %u, max %u frames; asking for %u.\n",
                  p_default, p_fundamental, p_min, p_max, period);
            hr = _IAudioClient3_InitializeSharedAudioStream(client3,
                  AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                  (WAVEFORMATEX*)&wf, NULL);
            if (hr == AUDCLNT_E_ENGINE_PERIODICITY_LOCKED)
            {
               /* Another stream holds the engine at its period: join it.
                * It is whatever it is - often the 10 ms default - but a
                * stream on the engine's actual cadence beats the legacy
                * path's assumption of one. */
               WAVEFORMATEX *cur_fmt = NULL;
               UINT32        cur     = 0;
               if (SUCCEEDED(_IAudioClient3_GetCurrentSharedModeEnginePeriod(client3, &cur_fmt, &cur)) && cur > 0)
               {
                  RARCH_LOG("[WASAPI] Engine period is locked by another stream at %u frames; joining it.\n", cur);
                  period = cur;
                  hr = _IAudioClient3_InitializeSharedAudioStream(client3,
                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period,
                        (WAVEFORMATEX*)&wf, NULL);
               }
               if (cur_fmt)
                  CoTaskMemFree(cur_fmt);
            }
            if (SUCCEEDED(hr))
            {
               *engine_period = period;
               RARCH_LOG("[WASAPI] Shared client at engine period %u frames (%.2f ms; default %u).\n",
                     period, (double)period * 1000.0 / (double)wf.Format.nSamplesPerSec,
                     p_default);
            }
            else
            {
               /* A failed initialization may leave the client unusable. */
               RELEASE(client);
               RARCH_LOG("[WASAPI] IAudioClient3::InitializeSharedAudioStream at %u frames failed: %s; using the engine's default period.\n",
                     period, mmdevice_hresult_name(hr));
            }
         }
         _IAudioClient3_Release(client3);
      }
      else
         RARCH_LOG("[WASAPI] IAudioClient3 not offered by this endpoint (%s); using the engine's default period.\n",
               mmdevice_hresult_name(hr));

      if (*engine_period)
         goto initialized;

      /* Capability queries alone leave the original client uninitialized. */
      if (!client)
      {
         hr = _IMMDevice_Activate(device, IID_IAudioClient, CLSCTX_ALL, NULL,
               (void**)&client);
         if (FAILED(hr))
         {
            RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
                  mmdevice_hresult_name(hr));
            return NULL;
         }
      }
   }
#else
   RARCH_LOG("[WASAPI] Built without IAudioClient3 (the SDK's audioclient.h predates it); shared mode uses the engine's default period.\n");
#endif

   hr = _IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
         stream_flags,
         buffer_duration, 0, (WAVEFORMATEX*)&wf, NULL);

   if (hr == AUDCLNT_E_ALREADY_INITIALIZED)
   {
      RELEASE(client);

      hr     = _IMMDevice_Activate(device,
            IID_IAudioClient,
            CLSCTX_ALL, NULL, (void**)&client);
      if (FAILED(hr))
      {
         RARCH_ERR("[WASAPI] IMMDevice::Activate failed: %s.\n",
               mmdevice_hresult_name(hr));
         return NULL;
      }

      hr = _IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED,
            stream_flags,
            buffer_duration, 0, (WAVEFORMATEX*)&wf, NULL);
   }

   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI] IAudioClient::Initialize failed: %s.\n",
            mmdevice_hresult_name(hr));
      goto error;
   }

#ifdef __IAudioClient3_INTERFACE_DEFINED__
initialized:
#endif
   *float_fmt = wf.Format.wFormatTag != WAVE_FORMAT_PCM
         && memcmp(&wf.SubFormat, &KSDATAFORMAT_SUBTYPE_PCM, sizeof(GUID)) != 0;
   *rate      = wf.Format.nSamplesPerSec;
   if (layout_out)
      *layout_out = wasapi_format_layout(&wf);
   return client;

error:
   RELEASE(client);
   return NULL;
}


static IAudioClient *wasapi_init_client(IMMDevice *device, bool *exclusive,
      bool *float_fmt, unsigned *rate, unsigned latency, unsigned channels,
      uint32_t layout, uint32_t *layout_out, unsigned *engine_period,
      UINT32 *endpoint_frames, REFERENCE_TIME *playback_latency)
{
   HRESULT hr;
   IAudioClient *client;
   float latency_res;
   REFERENCE_TIME device_period     = 0;
   REFERENCE_TIME device_period_min = 0;
   REFERENCE_TIME stream_latency    = 0;
   UINT32 buffer_length             = 0;

   *endpoint_frames = 0;
   if (*exclusive)
   {
      client = wasapi_init_client_ex(device, float_fmt, rate, latency, channels, layout, layout_out);
      if (!client)
      {
         RARCH_WARN("[WASAPI] Failed to initialize exclusive client, attempting shared client.\n");
         client = wasapi_init_client_sh(device, float_fmt, rate, latency, channels, layout, layout_out, engine_period);
         if (client)
            *exclusive = false;
      }
   }
   else
   {
      client = wasapi_init_client_sh(device, float_fmt, rate, latency, channels, layout, layout_out, engine_period);
      if (!client)
      {
         RARCH_WARN("[WASAPI] Failed to initialize shared client, attempting exclusive client.\n");
         client = wasapi_init_client_ex(device, float_fmt, rate, latency, channels, layout, layout_out);
         if (client)
            *exclusive = true;
      }
   }

   if (!client)
      return NULL;

   /* Record endpoint capacity for the caller alongside startup diagnostics. */

   hr = _IAudioClient_GetDevicePeriod(client, &device_period, &device_period_min);
   if (SUCCEEDED(hr))
   {
      RARCH_DBG("[WASAPI] Default device period is %.1fms.\n", (float)device_period * 100 / 1e6);
      RARCH_DBG("[WASAPI] Minimum device period is %.1fms.\n", (float)device_period_min * 100 / 1e6);
   }
   else
      RARCH_WARN("[WASAPI] IAudioClient::GetDevicePeriod failed: %s.\n",
            mmdevice_hresult_name(hr));

   if (!*exclusive)
   {
      hr = _IAudioClient_GetStreamLatency(client, &stream_latency);
      if (SUCCEEDED(hr))
      {
         if (playback_latency)
            *playback_latency = stream_latency;
         RARCH_DBG("[WASAPI] Shared stream latency is %.1fms.\n", (float)stream_latency * 100 / 1e6);
      }
      else
         RARCH_WARN("[WASAPI] IAudioClient::GetStreamLatency failed: %s.\n",
               mmdevice_hresult_name(hr));
   }

   hr = _IAudioClient_GetBufferSize(client, &buffer_length);
   if (SUCCEEDED(hr))
   {
      size_t num_samples = buffer_length * channels;
      size_t num_bytes = num_samples * (*float_fmt ? sizeof(float) : sizeof(int16_t));
      *endpoint_frames = buffer_length;
      RARCH_DBG("[WASAPI] Endpoint buffer size is %u frames (%u samples, %u bytes, %.1f ms).\n",
            buffer_length, num_samples, num_bytes, (float)buffer_length * 1000.0 / *rate);
   }
   else
      RARCH_WARN("[WASAPI] IAudioClient::GetBufferSize failed: %s.\n",
            mmdevice_hresult_name(hr));

   if (*exclusive)
      latency_res = (float)buffer_length * 1000.0 / (*rate);
   else
   {
      settings_t *settings      = config_get_ptr();
      unsigned sh_buffer_length = settings->uints.audio_wasapi_sh_buffer_length;

      switch (sh_buffer_length)
      {
         case WASAPI_SH_BUFFER_AUDIO_LATENCY:
         case WASAPI_SH_BUFFER_CLIENT_BUFFER:
            latency_res = (float)buffer_length * 1000.0 / (*rate);
            break;
         case WASAPI_SH_BUFFER_DEVICE_PERIOD:
            latency_res = (float)(stream_latency + device_period) / 10000.0;
            break;
         default:
            latency_res = (float)sh_buffer_length * 1000.0 / (*rate);
            break;
      }
   }

   RARCH_LOG("[WASAPI] Client initialized (%s, %s, %uHz, %.1fms).\n",
         *exclusive ? "exclusive" : "shared",
         *float_fmt ? "FLOAT" : "PCM",
         *rate, latency_res);
   return client;
}

#ifdef HAVE_MICROPHONE
typedef struct
{
   HANDLE              read_event;
   IMMDevice           *device;
   char                *device_name;
   IAudioClient        *client;
   IAudioCaptureClient *capture;

   /**
    * The buffer in which samples from the microphone will be read and stored
    * until the frontend fetches them.
    */
   capture_ring_t       fifo;

   /**
    * The size of an audio frame, in bytes.
    * Mic input is in one channel with either 16-bit ints or 32-bit floats,
    * so this will be 2 or 4.
    */
   size_t frame_size;
   size_t engine_buffer_size;
   size_t ready_bytes; /* Shared packet announced by wait_readable, still device-owned. */
   /* Set by a start: what is queued predates it. The queue is the
    * reader's, so the reader drops it. */
   retro_atomic_int_t discard_pending;
   retro_atomic_int_t lost; /* the endpoint is gone; only a new client captures */
   bool exclusive;
   bool running;
   /* open_mic brought COM up on its thread; close_mic releases it
    * after the last COM object.  See mmdevice_com_init(). */
   bool com_init;
} wasapi_microphone_handle_t;

typedef struct wasapi_microphone
{
   bool nonblock;
} wasapi_microphone_t;

/* The shared-mode capture FIFO, in bytes: the length the user set, but
 * never less than the engine buffer. A packet goes into the FIFO whole
 * or waits; one larger than the whole FIFO could never go in, and the
 * microphone delivered nothing for the rest of the session. */
static size_t wasapi_microphone_fifo_bytes(size_t frames, size_t frame_size,
      size_t engine_bytes)
{
   size_t bytes = frames * frame_size;
   return bytes < engine_bytes ? engine_bytes : bytes;
}

static bool wasapi_microphone_fifo_init(wasapi_microphone_handle_t *mic,
      size_t bytes)
{
   return capture_ring_init(&mic->fifo, bytes);
}

static size_t wasapi_microphone_fifo_room(const wasapi_microphone_handle_t *mic)
{
   return mic->fifo.size - mic->fifo.used;
}

static HRESULT wasapi_microphone_check(wasapi_microphone_handle_t *mic, HRESULT hr)
{
   return wasapi_check(&mic->lost, hr);
}

static void wasapi_microphone_retire(wasapi_microphone_handle_t *mic)
{
   if (     retro_atomic_load_acquire_int(&mic->discard_pending)
         && retro_atomic_exchange_int(&mic->discard_pending, 0))
   {
      mic->fifo.first  = 0;
      mic->fifo.used   = 0;
      mic->ready_bytes = 0;
   }
}

static void wasapi_microphone_free_handle(wasapi_microphone_handle_t *mic)
{
   /* So that it is noticed when it comes back. */
   mmdevice_set_active_device(NULL, 1 /* eCapture */);
   RELEASE(mic->capture);
   RELEASE(mic->client);
   RELEASE(mic->device);
   mmdevice_com_uninit(mic->com_init);

   if (mic->read_event)
      CloseHandle(mic->read_event);
   free(mic->fifo.buffer);
   if (mic->device_name)
      free(mic->device_name);
   free(mic);
}

static void wasapi_microphone_close_mic(void *driver_context, void *mic_context)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)mic_context;
   if (!driver_context || !mic)
      return;
   if (mic->client)
      _IAudioClient_Stop(mic->client);
   wasapi_microphone_free_handle(mic);
}

static void *wasapi_microphone_init(void)
{
   wasapi_microphone_t *wasapi = (wasapi_microphone_t*)calloc(1, sizeof(wasapi_microphone_t));
   if (!wasapi)
   {
      RARCH_ERR("[WASAPI mic] Failed to allocate microphone driver context.\n");
      return NULL;
   }
   wasapi->nonblock = !config_get_ptr()->bools.audio_sync;
   return wasapi;
}

static void wasapi_microphone_free(void *driver_context)
{
   wasapi_microphone_t *wasapi = (wasapi_microphone_t*)driver_context;
   if (wasapi)
      free(wasapi);
}

/* A wait can leave its final shared packet on the endpoint. Remember only
 * its size so the read can copy directly after draining the queued prefix. */
static bool wasapi_microphone_announce(wasapi_microphone_handle_t *mic,
      UINT32 frames, size_t want)
{
   size_t avail = mic->fifo.used;
   size_t room_frames = wasapi_microphone_fifo_room(mic) / mic->frame_size;
   size_t bytes;
   if (!frames || frames > mic->engine_buffer_size / mic->frame_size)
      return false;
   bytes = (size_t)frames * mic->frame_size;
   if (avail > INT_MAX || bytes > INT_MAX - avail ||
         (avail + bytes < want && frames < room_frames))
      return false;
   mic->ready_bytes = bytes;
   return true;
}

/* A reader with an empty FIFO can take its prefix straight from the
 * device packet. Queue the remainder before releasing the packet.
 * A prefetch (NULL destination) reports queued and announced bytes. */
static int wasapi_microphone_fetch(wasapi_microphone_handle_t *mic, uint8_t *dst, size_t len)
{
   size_t delivered = 0;
   size_t committed = 0;
   size_t room = wasapi_microphone_fifo_room(mic);
   size_t prefetch_budget = room;
   UINT32 next_packet_size = 0;
   /* Shared-mode capture streams split their input buffer into multiple packets,
    * while exclusive-mode capture streams just use the one.
    *
    * The following loop will run at least once;
    * for exclusive-mode streams, that's all that we'll need.
    */

   do
   {
      size_t previous_used       = mic->fifo.used;
      BYTE *mic_input           = NULL;
      UINT32 frames_read        = 0;
      UINT32 bytes_read         = 0;
      DWORD buffer_status_flags = 0;
      HRESULT hr = _IAudioCaptureClient_GetBuffer(mic->capture,
            &mic_input, &frames_read, &buffer_status_flags, NULL, NULL);
      if (FAILED(wasapi_microphone_check(mic, hr)))
      {
         RARCH_ERR("[WASAPI mic] Failed to get capture device \"%s\"'s buffer: %s.\n",
            mic->device_name, mmdevice_hresult_name(hr));
         return committed ? (int)committed : -1;
      }
      if (!frames_read)
         break;
      bytes_read = (UINT32)(frames_read * mic->frame_size);

      /* If the queue has room for the packets we just got,
       * then enqueue the bytes directly from the mic's buffer */
      if (room >= bytes_read && bytes_read > 0)
      {
         size_t direct = dst ? MIN(len - delivered, bytes_read) : 0;
         prefetch_budget -= MIN(prefetch_budget, bytes_read);
         if (direct)
         {
            if (buffer_status_flags & AUDCLNT_BUFFERFLAGS_SILENT)
               memset(dst + delivered, 0, direct);
            else
            {
               memcpy(dst + delivered, mic_input, direct);
               mic_input += direct;
            }
            delivered += direct;
            bytes_read -= (UINT32)direct;
         }
         if (bytes_read)
         {
            if (buffer_status_flags & AUDCLNT_BUFFERFLAGS_SILENT)
               capture_ring_write(&mic->fifo, NULL, bytes_read);
            else
               capture_ring_write(&mic->fifo, mic_input, bytes_read);
         }
      }
      else /* Not enough space for new frames, so we can't consume this packet right now */
         frames_read = 0;
      /* If there's insufficient room in the queue, then we can't read the packet.
       * In that case, we leave the packet for next time. */

      hr = _IAudioCaptureClient_ReleaseBuffer(mic->capture, frames_read);
      if (FAILED(wasapi_microphone_check(mic, hr)))
      {
         mic->fifo.used = previous_used;
         RARCH_ERR("[WASAPI mic] Failed to release capture device \"%s\"'s buffer after consuming %u frames: %s.\n",
            mic->device_name, frames_read, mmdevice_hresult_name(hr));
         return committed ? (int)committed : -1;
      }

      committed = delivered;
      /* While the caller still needs bytes, direct delivery leaves the
       * FIFO available for a packet tail. Once the read is satisfied,
       * retain the original limit on speculative packet acquisition. */
      room = dst && delivered < len ? wasapi_microphone_fifo_room(mic) : prefetch_budget;

      /* If this is a shared-mode stream and
       * we didn't run out of room in the sample queue... */
      if (!mic->exclusive && frames_read > 0 && room >= mic->frame_size)
      {
         hr = _IAudioCaptureClient_GetNextPacketSize(mic->capture, &next_packet_size);
         /* Get the number of frames that the mic has for us. */
         if (FAILED(wasapi_microphone_check(mic, hr)))
         {
            RARCH_ERR("[WASAPI mic] Failed to get capture device \"%s\"'s next packet size: %s.\n",
                      mic->device_name, mmdevice_hresult_name(hr));
            return committed ? (int)committed : -1;
         }
         if (!dst && len && wasapi_microphone_announce(mic, next_packet_size, len))
            return (int)(mic->fifo.used + mic->ready_bytes);
      }
      /* Exclusive-mode streams only deliver one packet at a time, though it's bigger. */
      else
         next_packet_size = 0;
   }
   while (next_packet_size != 0 && next_packet_size <= room / mic->frame_size);
   return dst ? (int)delivered : (int)mic->fifo.used;
}

/**
 * Blocks until the provided microphone's capture event is signalled.
 *
 * @param microphone The microphone to wait on.
 * @param timeout The amount of time to wait, in milliseconds.
 * @return \c true if the event was signalled,
 * \c false if it timed out or there was an error.
 */
static bool wasapi_microphone_wait_for_capture_event(wasapi_microphone_handle_t *mic, DWORD timeout)
{
   /*...then let's wait for the mic to tell us that samples are ready. */
   switch (WaitForSingleObject(mic->read_event, timeout))
   {
      case WAIT_OBJECT_0:
         /* Okay, there's data available. */
         return true;
      case WAIT_TIMEOUT:
         /* Time out; there's nothing here for us. An endpoint that is
          * gone signals nothing either, so ask whether it is. */
         {
            UINT32 frames = 0;
            wasapi_microphone_check(mic,
                  _IAudioCaptureClient_GetNextPacketSize(mic->capture, &frames));
         }
         RARCH_ERR("[WASAPI mic] Failed to wait for capture device \"%s\" event: Timeout after %ums.\n",
               mic->device_name, timeout);
         break;
      default:
         RARCH_ERR("[WASAPI mic] Failed to wait for capture device \"%s\" event: %s.\n",
               mic->device_name, wasapi_error(GetLastError()));
         break;
   }
   return false;
}

/**
 * Reads samples from a microphone,
 * fetching more from it if necessary.
 * Works for exclusive and shared-mode streams.
 *
 * @param microphone Pointer to the context of the microphone
 * from which samples will be read.
 * @param buffer The buffer in which the fetched samples will be stored.
 * @param buffer_size The size of buffer, in bytes.
 * @param timeout Timeout for new samples, in milliseconds.
 * 0 means that this function won't wait for new samples,
 * \c INFINITE means that this function will wait indefinitely.
 * @return The number of samples that were retrieved,
 * or -1 if there was an error (including timeout).
 */
static int wasapi_microphone_read_buffered(
   wasapi_microphone_handle_t *mic, void *s, size_t len,
   DWORD timeout)
{
   size_t prefix;
   int fetched;
   if (!len)
      return 0;
   wasapi_microphone_retire(mic);
   prefix = MIN(mic->fifo.used, len);
   if (prefix)
   {
      capture_ring_read(&mic->fifo, s, prefix);
      if (prefix == len || !mic->ready_bytes)
         return (int)prefix;
   }
   if (!mic->ready_bytes && !wasapi_microphone_wait_for_capture_event(mic, timeout))
      return -1;

   mic->ready_bytes = 0;
   fetched = wasapi_microphone_fetch(mic, (uint8_t*)s + prefix, len - prefix);
   if (fetched < 0)
      return prefix ? (int)prefix : -1;
   return (int)prefix + fetched;
}

/* Wait at most one capture event and report the readable byte count. */
static size_t wasapi_microphone_wait_readable(void *driver_context,
      void *mic_context, size_t len)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)mic_context;
   int avail;

   if (!mic || !mic->fifo.buffer)
      return 0;

   wasapi_microphone_retire(mic);
   avail = (int)mic->fifo.used;
   if (mic->ready_bytes)
      return (size_t)avail + mic->ready_bytes;
   if (!len)
   {
      /* What the endpoint has already, with no wait for its event. */
      wasapi_microphone_fetch(mic, NULL, 0);
      return mic->fifo.used;
   }
   if ((size_t)avail >= len)
      return (size_t)avail;

   if (!wasapi_microphone_wait_for_capture_event(mic, WASAPI_TIMEOUT))
      return (avail > 0) ? (size_t)avail : 0;

   /* The queued prefix and next shared packet can satisfy one read.
    * Keep its size across the auto-reset event, never its data pointer. */
   if (!mic->exclusive)
   {
      UINT32 frames = 0;
      if (SUCCEEDED(wasapi_microphone_check(mic,
            _IAudioCaptureClient_GetNextPacketSize(mic->capture, &frames))))
      {
         if (!frames)
            return (size_t)avail;
         if (wasapi_microphone_announce(mic, frames, len))
            return (size_t)avail + mic->ready_bytes;
      }
   }

   if ((avail = wasapi_microphone_fetch(mic, NULL, len)) < 0)
      /* Earlier packets remain readable if a later acquisition fails. */
      return mic->fifo.used;

   return (size_t)avail;
}

/* Only lend bytes already owned by the capture reader. Never hold a
 * WASAPI packet open across resampling. A prior byte-granularity read
 * can leave the cursor between samples. */
static const void *wasapi_microphone_borrow(void *context, size_t len)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)context;
   capture_ring_t *q = &mic->fifo;
   wasapi_microphone_retire(mic);
   if (len > q->used || len > q->size - q->first
         || ((uintptr_t)(q->buffer + q->first) & (mic->frame_size - 1)))
      return NULL;
   return q->buffer + q->first;
}

static void wasapi_microphone_release(void *context, size_t len)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)context;
   capture_ring_t *q = &mic->fifo;
   capture_ring_consume(q, len);
}

static int wasapi_microphone_read(void *driver_context, void *mic_context, void *s, size_t len)
{
   int read;
   int bytes_read = 0;
   wasapi_microphone_t     *wasapi = (wasapi_microphone_t *)driver_context;
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)mic_context;

   if (!wasapi || !mic || !s)
      return -1;

   /* The driver's read callback returns a signed byte count. */
   if (len > INT_MAX)
      len = INT_MAX;

   /* If microphones shouldn't block... */
   if (wasapi->nonblock)
      return wasapi_microphone_read_buffered(mic, s, len, 0);

   /* Both exclusive and shared modes use the same blocking read loop;
    * the distinction is handled inside wasapi_microphone_read_buffered.
    *
    * WASAPI_TIMEOUT rather than INFINITE: every other wait in this
    * driver is bounded, and an unbounded one here parks the thread the
    * core runs on with no way out if the device stops signalling its
    * capture event - an unplug, a driver reset, a format
    * renegotiation.  It also made the timeout branch of
    * wasapi_microphone_wait_for_capture_event, message and all,
    * unreachable.
    *
    * Stopping on a zero-length read matters just as much.
    * wasapi_microphone_fetch_fifo returns the queue's fill level, and
    * that is legitimately still zero when GetBuffer hands back no
    * frames, or when the packet is larger than the whole queue and
    * gets dropped - which is reachable whenever the shared-buffer
    * length setting is smaller than one device packet.  The old loop
    * only ever left on error or on a full read, so either case span
    * forever on an event that kept firing while no data ever arrived.
    *
    * A short count is not a failure the caller has to guess at:
    * microphone_driver_flush treats <= 0 as "no frames this time" and
    * microphone_driver_read counts the stalls, substituting silence
    * once they pile up.  Looping here defeated that.  Errors are still
    * reported as errors, but only when nothing was read at all -
    * otherwise the bytes already collected are worth more to the core
    * than the error code. */
   while ((size_t)bytes_read < len)
   {
      read = wasapi_microphone_read_buffered(mic,
            (char *)s   + bytes_read,
            len         - bytes_read,
            WASAPI_TIMEOUT);

      if (read < 0)
         return (bytes_read > 0) ? bytes_read : -1;
      if (read == 0)
         break;

      bytes_read += read;
   }
   return bytes_read;
}

static void *wasapi_microphone_open_mic(void *driver_context, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   HRESULT hr;
   settings_t *settings            = config_get_ptr();
   UINT32 frame_count              = 0;
   REFERENCE_TIME dev_period       = 0;
   bool float_format               = settings->bools.microphone_wasapi_float_format;
   bool exclusive_mode             = settings->bools.microphone_wasapi_exclusive_mode;
   unsigned sh_buffer_length       = settings->uints.microphone_wasapi_sh_buffer_length;
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)calloc(
         1, sizeof(wasapi_microphone_handle_t));

   if (!mic)
      return NULL;

   retro_atomic_int_init(&mic->discard_pending, 0);
   retro_atomic_int_init(&mic->lost, 0);
   mic->exclusive         = exclusive_mode;
   mic->com_init          = mmdevice_com_init();
   mic->device            = (IMMDevice*)mmdevice_init_device(device, 1 /* eCapture */);

   /* If we requested a particular capture device, but couldn't open it... */
   if (device && !mic->device)
   {
      RARCH_WARN("[WASAPI mic] Failed to open requested capture device \"%s\", attempting to open default device.\n",
            device);
      mic->device = (IMMDevice*)mmdevice_init_device(NULL, 1 /* eCapture */);
   }

   if (!mic->device)
   {
      RARCH_ERR("[WASAPI mic] Failed to open capture device.\n");
      goto error;
   }

   if (!(mic->device_name = mmdevice_name(mic->device)))
   {
      RARCH_ERR("[WASAPI mic] Failed to get friendly name of capture device.\n");
      goto error;
   }

   mic->client = wasapi_init_client(mic->device,
      &mic->exclusive, &float_format, &rate, latency, 1,
      AUDIO_LAYOUT_STEREO, NULL, NULL, &frame_count, NULL);
   if (!mic->client)
   {
      RARCH_ERR("[WASAPI mic] Failed to open client for capture device \"%s\".\n", mic->device_name);
      goto error;
   }

   if (!frame_count && FAILED(hr = _IAudioClient_GetBufferSize(mic->client, &frame_count)))
   {
      RARCH_ERR("[WASAPI mic] Failed to get buffer size of IAudioClient for capture device \"%s\": %s.\n",
          mic->device_name, mmdevice_hresult_name(hr));
      goto error;
   }

   mic->frame_size         = float_format ? sizeof(float) : sizeof(int16_t);
   mic->engine_buffer_size = frame_count * mic->frame_size;

   /* If this mic should be used *exclusively* by RetroArch... */
   if (mic->exclusive)
   {
      if (!wasapi_microphone_fifo_init(mic, mic->engine_buffer_size))
      {
         RARCH_ERR("[WASAPI mic] Failed to initialize FIFO queue for capture device.\n");
         goto error;
      }

      RARCH_LOG("[WASAPI mic] Intermediate exclusive-mode capture buffer length is %u frames (%.1fms, %u bytes).\n",
                frame_count, (double)frame_count * 1000.0 / rate, mic->engine_buffer_size);
   }
   else
   {
      /* If the user selected the "default" shared buffer length... */
      if (sh_buffer_length <= 0)
      {
         hr = _IAudioClient_GetDevicePeriod(mic->client, &dev_period, NULL);
         if (FAILED(hr))
            goto error;

         sh_buffer_length = (unsigned)((dev_period * rate / 10000000) * 2);
         /* Default buffer seems to be too small, resulting in slowdown.
          * Doubling it seems to work okay. Dunno why. */
      }

      {
         size_t fifo_bytes = wasapi_microphone_fifo_bytes(sh_buffer_length,
               mic->frame_size, mic->engine_buffer_size);
         size_t fifo_frames = fifo_bytes / mic->frame_size;

         if (!wasapi_microphone_fifo_init(mic, fifo_bytes))
            goto error;

         RARCH_LOG("[WASAPI mic] Intermediate shared-mode capture buffer length is %u frames (%.1fms, %u bytes).\n",
                   (unsigned)fifo_frames, (double)fifo_frames * 1000.0 / rate,
                   (unsigned)fifo_bytes);
      }
   }

   if (!(mic->read_event = CreateEventA(NULL, FALSE, FALSE, NULL)))
   {
      RARCH_ERR("[WASAPI mic] Failed to allocate capture device's event handle.\n");
      goto error;
   }

   hr = _IAudioClient_SetEventHandle(mic->client, mic->read_event);
   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI mic] Failed to set capture device's event handle: %s.\n",
            mmdevice_hresult_name(hr));
      goto error;
   }

   hr = _IAudioClient_GetService(mic->client,
         IID_IAudioCaptureClient, (void**)&mic->capture);
   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI mic] Failed to get capture device's IAudioCaptureClient service: %s.\n",
            mmdevice_hresult_name(hr));
      goto error;
   }

   /* The rate was (possibly) modified when we initialized the client */
   if (new_rate)
      *new_rate = rate;
   return mic;

error:
   wasapi_microphone_free_handle(mic);
   return NULL;
}

static bool wasapi_microphone_start_mic(void *driver_context, void *mic_context)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)mic_context;
   HRESULT hr;
   if (!mic)
      return false;
   if (!mic->running)
   {
      /* Packets the endpoint still holds from before the stop. */
      _IAudioClient_Reset(mic->client);
      retro_atomic_store_release_int(&mic->discard_pending, 1);
   }
   hr = _IAudioClient_Start(mic->client);

   /* Starting an already-active microphone is not an error */
   if (SUCCEEDED(hr) || hr == AUDCLNT_E_NOT_STOPPED)
      mic->running = true;
   else
   {
      RARCH_ERR("[WASAPI mic] Failed to start capture device \"%s\"'s IAudioClient: %s.\n",
         mic->device_name, mmdevice_hresult_name(hr));
      mic->running = false;
   }
   return mic->running;
}

static bool wasapi_microphone_stop_mic(void *driver_context, void *mic_context)
{
   HRESULT hr;
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t*)mic_context;
   if (!mic)
      return false;
   hr = _IAudioClient_Stop(mic->client);
   if (FAILED(hr))
   {
      RARCH_ERR("[WASAPI mic] Failed to stop capture device \"%s\"'s IAudioClient: %s.\n",
         mic->device_name, mmdevice_hresult_name(hr));
      return false;
   }
   RARCH_LOG("[WASAPI mic] Stopped capture device \"%s\".\n", mic->device_name);
   mic->running = false;
   return true;
}

static bool wasapi_microphone_mic_alive(const void *driver_context, const void *mic_context)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t *)mic_context;
   return mic && mic->running && !retro_atomic_load_acquire_int(&mic->lost);
}

static struct audio_device_list *wasapi_microphone_device_list_new(const void *driver_context)
{
   return (struct audio_device_list*)mmdevice_list_new(driver_context, 1 /* eCapture */);
}

static void wasapi_microphone_device_list_free(const void *driver_context, struct audio_device_list *devices)
{
   struct audio_device_list *sl = (struct audio_device_list*)devices;
   if (sl)
      audio_device_list_free(sl);
}

static bool wasapi_microphone_use_float(const void *driver_context, const void *mic_context)
{
   wasapi_microphone_handle_t *mic = (wasapi_microphone_handle_t *)mic_context;
   return (mic && (mic->frame_size == sizeof(float)));
}

microphone_driver_t microphone_wasapi = {
      wasapi_microphone_init,
      wasapi_microphone_free,
      wasapi_microphone_read,
      "wasapi",
      wasapi_microphone_device_list_new,
      wasapi_microphone_device_list_free,
      wasapi_microphone_open_mic,
      wasapi_microphone_close_mic,
      wasapi_microphone_mic_alive,
      wasapi_microphone_start_mic,
      wasapi_microphone_stop_mic,
      wasapi_microphone_use_float,
      wasapi_microphone_wait_readable,
      wasapi_microphone_borrow,
      wasapi_microphone_release
};
#endif

#ifdef HAVE_THREADS
static bool wasapi_pump_start(wasapi_t *w);
static void wasapi_pump_stop(wasapi_t *w);
#endif

static bool wasapi_init_ring(wasapi_t *w)
{
   size_t pass_bytes = 0;
#ifdef HAVE_THREADS
   /* Only a PCM pump can accept extra space via set_pass_bytes. */
   if (!w->ac3)
      pass_bytes = (size_t)WASAPI_PASS_FRAMES * w->frame_size;
#endif
   return w->fifo_size <= SIZE_MAX - pass_bytes &&
         retro_spsc_init_mirrored(&w->ring, w->fifo_size + pass_bytes);
}

static void *wasapi_init(const char *dev_id, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   HRESULT hr;
   UINT32 frame_count        = 0;
   REFERENCE_TIME dev_period = 0;
   BYTE *dest                = NULL;
   settings_t *settings      = config_get_ptr();
   bool float_format         = (settings->uints.audio_format_negotiation
         == AUDIO_FORMAT_NEGOTIATION_FLOAT);
   bool exclusive_mode       = settings->bools.audio_wasapi_exclusive_mode;
   bool audio_sync           = settings->bools.audio_sync;
   unsigned sh_buffer_length = settings->uints.audio_wasapi_sh_buffer_length;
   unsigned engine_period    = 0;
   REFERENCE_TIME playback_latency = -1;
   uint32_t layout           = AUDIO_LAYOUT_STEREO;
   unsigned req_rate         = rate;
   wasapi_t *w               = (wasapi_t*)calloc(1, sizeof(wasapi_t));

   if (!w)
      return NULL;

#ifdef HAVE_THREADS
   w->mmcss_enable    = settings->bools.audio_wasapi_mmcss;
   w->thread_priority = settings->bools.audio_thread_priority;
   retro_atomic_size_init(&w->underruns, 0);
#endif
   if (mmdevice_com_init())
      w->flags              |= WASAPI_FLG_COM;
   w->device                 = (IMMDevice*)mmdevice_init_device(dev_id, 0 /* eRender */);
   if (!w->device && dev_id)
      w->device              = (IMMDevice*)mmdevice_init_device(NULL, 0 /* eRender */);
   if (!w->device)
      goto error;

   /* The layout the frontend asked for; a device that will not open
    * with it gets stereo, and the frontend learns which from the
    * layout hook. */
   layout    = audio_driver_requested_layout();
   w->layout = AUDIO_LAYOUT_STEREO;
   if (layout == AUDIO_LAYOUT_STEREO)
      w->client = wasapi_init_client(w->device,
            &exclusive_mode, &float_format, &rate, latency, 2,
            AUDIO_LAYOUT_STEREO, NULL, &engine_period, &frame_count, &playback_latency);
   else
   {
      /* A wider layout, in the preferred mode first; a device that
       * will not open with it in that mode gets stereo in that mode
       * before the other mode is tried with either, so a refused
       * layout costs the layout and never the mode - exclusive mode
       * is the latency, and the layout is not worth it. */
      bool     want_ex  = exclusive_mode;
      unsigned ch       = audio_layout_channels(layout);
      bool     f0       = float_format;
      unsigned pass;
      for (pass = 0; pass < 4 && !w->client; pass++)
      {
         bool     ex   = (pass < 2) ? want_ex : !want_ex;
         uint32_t lay  = (pass & 1) ? AUDIO_LAYOUT_STEREO : layout;
         unsigned chs  = (pass & 1) ? 2 : ch;
         uint32_t *lo  = (pass & 1) ? NULL : &w->layout;
         float_format  = f0;
         rate          = req_rate;
         w->layout     = AUDIO_LAYOUT_STEREO;
         w->client     = ex
               ? wasapi_init_client_ex(w->device, &float_format, &rate, latency, chs, lay, lo)
               : wasapi_init_client_sh(w->device, &float_format, &rate, latency, chs, lay, lo, &engine_period);
         /* A wider layout refused as PCM in exclusive mode is tried
          * as AC-3 over IEC 61937 before stereo: a TV or receiver that
          * advertises stereo PCM only, on HDMI or S/PDIF, usually
          * decodes Dolby Digital, and the layout survives as a
          * bit stream. A/52 takes 1.0 to 5.1; a 7.1 request goes as
          * 5.1, its back pair folded into the surround pair by the
          * upmix to what the layout hook reports. */
         if (!w->client && ex && !(pass & 1))
         {
            uint32_t enc_layout = layout;
            unsigned enc_ch;
            if (enc_layout & 0x030u)   /* BL BR: fold onto SL SR */
               enc_layout = (enc_layout & ~0x030u) | 0x600u;
            if (rac3_layout_acmod(enc_layout) < 0)
               enc_layout = (enc_layout & 0x008u) ? 0x60Fu : 0x607u;
            enc_ch = audio_layout_channels(enc_layout);
            w->client = wasapi_init_client_ac3(w->device, &rate, latency, enc_ch,
                  enc_ch >= 5 ? 640 : enc_ch >= 3 ? 448 : 256);
            if (w->client)
            {
               size_t pcm_samples = (size_t)1536 * enc_ch;
               w->ac3 = rac3_encoder_new(rate, enc_layout, enc_ch >= 5 ? 640 : enc_ch >= 3 ? 448 : 256);
               if (w->ac3)
                  w->ac3_in = (float*)malloc(pcm_samples * sizeof(float)
                        + rac3_encoder_frame_bytes(w->ac3));
               if (!w->ac3_in)
               {
                  rac3_encoder_free(w->ac3);
                  w->ac3 = NULL;
                  RELEASE(w->client);
                  w->client = NULL;
               }
               else
               {
                  w->ac3_frame    = (uint8_t*)(w->ac3_in + pcm_samples);
                  w->layout       = enc_layout;
                  w->ac3_frame_size = enc_ch * sizeof(float);
                  float_format    = false;   /* the carrier: 16-bit stereo */
                  RARCH_LOG("[WASAPI] Layout 0x%03x goes to the device as AC-3 over IEC 61937 (the device takes stereo PCM only).\n",
                        w->layout);
               }
            }
         }
         if (w->client)
         {
            exclusive_mode = ex;
            if (pass & 1)
               RARCH_WARN("[WASAPI] Device would not open with layout 0x%03x in %s mode; opened stereo in it instead.\n",
                     layout, ex ? "exclusive" : "shared");
            else if (pass)
               RARCH_WARN("[WASAPI] Device would not open in %s mode; opened layout 0x%03x in %s mode instead.\n",
                     want_ex ? "exclusive" : "shared", w->layout, ex ? "exclusive" : "shared");
         }
      }
      if (w->client)
         RARCH_LOG("[WASAPI] Client initialized (%s).\n", exclusive_mode ? "exclusive" : "shared");
   }
   if (!w->client)
      goto error;
   if (exclusive_mode)
      w->flags              |= WASAPI_FLG_EXCLUSIVE;
#ifdef HAVE_THREADS
   w->pump_exclusive = exclusive_mode;
#endif
   if (engine_period)
      w->flags              |= WASAPI_FLG_LOWLAT;

#ifdef HAVE_THREADS
   /* Shared: frames the engine takes per event, for the pump's count of
    * what the device consumed - the IAudioClient3 period when that path
    * opened the stream, the default period otherwise. */
   if (!(w->flags & WASAPI_FLG_EXCLUSIVE))
   {
      REFERENCE_TIME def_period = 0;
      w->sh_period_frames = engine_period;
      if (!w->sh_period_frames
            && SUCCEEDED(_IAudioClient_GetDevicePeriod(w->client, &def_period, NULL))
            && def_period > 0)
         w->sh_period_frames = (unsigned)(def_period * rate / 10000000);
   }
#endif

   if (!frame_count && FAILED(_IAudioClient_GetBufferSize(w->client, &frame_count)))
      goto error;

   w->float_format           = float_format;
   w->frame_size             = (unsigned char)(audio_layout_channels(w->layout)
         * (float_format ? sizeof(float) : sizeof(int16_t)));
   /* AC-3: the device's frame is the carrier's, 2 channels of 16 bits,
    * whatever layout the encoder takes */
   if (w->ac3)
      w->frame_size          = 4;
   w->engine_buffer_size     = frame_count * w->frame_size;

   if (w->flags & WASAPI_FLG_EXCLUSIVE)
   {
      /* The fifo holds the latency setting, as the other drivers'
       * buffers do, and never less than two engine buffers. It was one
       * engine buffer, when the engine buffer was the whole setting;
       * now the period is a quarter of it, this is where the setting
       * lives, what buffer_size() reports, and what the pump thread
       * feeds the device from. */
      size_t fifo_bytes = ((size_t)rate * latency / 1000) * w->frame_size;
      if (fifo_bytes < (size_t)w->engine_buffer_size * 2)
         fifo_bytes     = (size_t)w->engine_buffer_size * 2;
      /* AC-3 arrives a whole burst - 32 ms - at a time, encoded on the
       * writer's thread when its 1536 frames are in: the fifo holds
       * four, so a burst's encode and the writer's own pace never find
       * it empty, and rate control sees the fill in steps of a burst
       * against a span of four. A TV or receiver decoding the stream
       * adds its own latency to this in any case. */
      if (w->ac3 && fifo_bytes < (size_t)IEC61937_AC3_BURST_BYTES * 4 + 1)
         fifo_bytes     = (size_t)IEC61937_AC3_BURST_BYTES * 4 + 1;
      w->fifo_size = fifo_bytes;
      RARCH_LOG("[WASAPI] Exclusive: %u ms setting as a %u-frame fifo (%u ms, rate control holds it about half full) in front of a %u-frame device period (%.1f ms); about %u ms from write to the device.\n",
            latency,
            (unsigned)(fifo_bytes / w->frame_size),
            (unsigned)(fifo_bytes / w->frame_size * 1000 / rate),
            frame_count,
            (float)frame_count * 1000.0f / rate,
            (unsigned)(fifo_bytes / w->frame_size * 1000 / rate / 2
               + frame_count * 1000 / rate));
      /* With audio sync off the frame-synchronous writer does not
       * wait: the fifo must take a whole frame of core audio at once -
       * 16.7 ms at 60 fps - or the remainder is dropped, every frame.
       * The threaded pipeline's writer hands over at most half the
       * buffer a pass and keeps the rest in its ring, so it drops
       * nothing at any size. */
      if (     !settings->bools.audio_sync
            && !settings->bools.audio_threaded_pipeline
            && fifo_bytes / w->frame_size * 1000 / rate < 20)
         RARCH_WARN("[WASAPI] Audio sync is off and the %u ms buffer holds less than one frame of audio at 60 fps; a latency setting of 20 ms or more avoids dropping the remainder each frame.\n",
               (unsigned)(fifo_bytes / w->frame_size * 1000 / rate));
   }
   else
   {
      switch (sh_buffer_length)
      {
         case WASAPI_SH_BUFFER_AUDIO_LATENCY:
            /* Under IAudioClient3 the engine sizes its own buffer to the
             * small period, so frame_count is a few ms and no longer
             * reflects audio_latency. Keep the FIFO at the latency the
             * user asked for; the engine buffer is only the drain step. */
            /* The setting less the engine buffer in front of it, never
             * under two engine buffers: the writer's burst - a frame of
             * core audio, with audio sync off - must fit. On the legacy
             * path the engine is two 10 ms periods, so a 64 ms setting
             * is a 44 ms fifo and reads as 64; under IAudioClient3 the
             * engine is a few ms and the fifo is nearly the setting. */
            {
               /* The floor: what the writer's burst needs. The writer
                * hands the fifo a whole frame of core audio at a time
                * and the pump only frees room once per period.
                *
                * A writer that blocks inside retro_run() - audio sync
                * on, the frame-synchronous pipeline - gets a frame at
                * 50 fps plus a period, the room the pump frees while
                * the frame is written, and never under the engine
                * buffer: fifo_new() keeps a byte and rate control
                * stretches the chunk, so a fifo of exactly one frame
                * would make it wait a period on every frame.
                *
                * A writer that cannot stall a frame - the threaded
                * pipeline's audio thread, or any writer with audio sync
                * off - needs only the frame to fit: one at 50 fps, plus
                * the 2% rate control can stretch it, plus a frame of
                * slack, never under two periods.
                *
                * Periods, not engine buffers: the engine buffer is two
                * periods on the legacy path, and a floor of two of
                * those would swallow every setting below 44 ms. */
               unsigned period_frames = engine_period;
               unsigned floor_frames;
               bool writer_blocks_frame = audio_sync
                     && !settings->bools.audio_threaded_pipeline;
#ifdef HAVE_THREADS
               period_frames = w->sh_period_frames;
#else
               if (!period_frames)
               {
                  hr = _IAudioClient_GetDevicePeriod(w->client, &dev_period, NULL);
                  if (SUCCEEDED(hr) && dev_period > 0)
                     period_frames = (unsigned)(dev_period * rate / 10000000);
               }
#endif
               if (writer_blocks_frame)
               {
                  floor_frames = rate / 50 + period_frames;
                  if (floor_frames < frame_count)
                     floor_frames = frame_count;
               }
               else
                  floor_frames = rate / 50 + rate / 2000 + 1;
               if (floor_frames < period_frames * 2)
                  floor_frames = period_frames * 2;
               sh_buffer_length = (unsigned)(((uint64_t)latency * rate) / 1000);
               if (sh_buffer_length > frame_count + floor_frames)
                  sh_buffer_length -= frame_count;
               else
                  sh_buffer_length = floor_frames;
            }
            break;
         case WASAPI_SH_BUFFER_CLIENT_BUFFER:
            sh_buffer_length = frame_count;
            break;
         case WASAPI_SH_BUFFER_DEVICE_PERIOD:
            hr = _IAudioClient_GetDevicePeriod(w->client, &dev_period, NULL);

            if (FAILED(hr))
               goto error;

            sh_buffer_length = (unsigned)(dev_period * rate / 10000000);
            break;
         default:
            break;
      }

      w->fifo_size = sh_buffer_length * w->frame_size;
      RARCH_LOG("[WASAPI] Shared: %u ms setting as a %u-frame fifo (%u ms) in front of a %u-frame engine buffer (%u ms) fed a %s-frame period at a time; %u ms in all, rate control holds the fifo about half full.\n",
            latency, sh_buffer_length, (unsigned)((uint64_t)sh_buffer_length * 1000 / rate),
            frame_count, (unsigned)((uint64_t)frame_count * 1000 / rate),
            (w->flags & WASAPI_FLG_LOWLAT) ? "small" : "480",
            (unsigned)(((uint64_t)sh_buffer_length + frame_count) * 1000 / rate));
   }

   if (!wasapi_init_ring(w))
      goto error;

#ifdef HAVE_THREADS
   /* The ring is shared between the writer and the pump, in both
    * modes: lock-free, single producer, single consumer. */
   retro_atomic_64_init(&w->consumed, 0);
   retro_atomic_int_init(&w->ac3_inflight, 0);
   retro_atomic_int_init(&w->fed, 0);
   retro_atomic_size_init(&w->park_want, 0);
   w->park_inited = retro_eventcount_init(&w->park);
   if (!w->park_inited)
      goto error;
#endif

   if (!(w->write_event = CreateEventA(NULL, FALSE, FALSE, NULL)))
      goto error;

   hr = _IAudioClient_SetEventHandle(w->client, w->write_event);
   if (FAILED(hr))
      goto error;

   hr = _IAudioClient_GetService(w->client,
         IID_IAudioRenderClient, (void**)&w->renderer);
   if (FAILED(hr))
      goto error;

#ifdef HAVE_THREADS
   /* The device's own clock, where it has one. frames_consumed() is
    * specified as frames the device has consumed on its own clock,
    * and what it returned was service events counted and multiplied
    * by a period - which is the same number only while every event is
    * seen and every event is one period. A pump descheduled past two
    * periods wakes once and counts one, and the window it lands in
    * reads slow by the difference.
    *
    * IAudioClock2 gives the hardware's position in frames and is
    * shared-mode only; IAudioClock gives a position in units of its
    * own frequency. Neither is required of a device, so the count
    * stays as the fallback and as something to compare against. */
   if (SUCCEEDED(_IAudioClient_GetService(w->client,
               mmdevice_IID_IAudioClock, (void**)&w->clock)) && w->clock)
   {
      UINT64 freq = 0;
      if (SUCCEEDED(_IAudioClock_GetFrequency(w->clock, &freq)) && freq)
      {
         UINT64 pos = 0, qpc = 0;
         w->clock_frequency = freq;
         if (SUCCEEDED(_IAudioClock_GetPosition(w->clock, &pos, &qpc)))
            w->clock_start = pos;
         else
            w->clock_frequency = 0;
      }
      /* No frequency is no usable clock, and the pointer goes with it:
       * what says a clock is there is the pointer, never a flag beside
       * it - a flag outlives the interface it describes. */
      if (!w->clock_frequency)
         RELEASE(w->clock);
   }
   if (w->clock && SUCCEEDED(_IAudioClock_QueryInterface(w->clock,
               mmdevice_IID_IAudioClock2, (void**)&w->clock2)) && w->clock2)
   {
      UINT64 pos = 0, qpc = 0;
      if (SUCCEEDED(_IAudioClock2_GetDevicePosition(w->clock2, &pos, &qpc)))
         w->clock2_start = pos;
      else
         RELEASE(w->clock2);
   }
   RARCH_LOG("[WASAPI] Device clock: %s.\n",
         w->clock2 ? "hardware position, in frames (IAudioClock2)"
         : w->clock ? "stream position (IAudioClock)"
         : "none; the service events are counted instead");
#endif

#ifdef WASAPI_PRESENTATION
   if (audio_driver_presentation_requested() && w->clock && !w->clock_start && !w->ac3)
   {
      w->presentation = record_pyrowave_clock_new(256);
      if (!w->presentation || !record_pyrowave_clock_reset(w->presentation, 1, 1)) goto error;
      retro_atomic_64_init(&w->presentation_position, 0);
      w->presentation_end = frame_count;
   }
#endif

   hr = _IAudioRenderClient_GetBuffer(w->renderer, frame_count, &dest);
   if (FAILED(hr))
      goto error;

   hr = _IAudioRenderClient_ReleaseBuffer(
         w->renderer, frame_count,
         AUDCLNT_BUFFERFLAGS_SILENT);
   if (FAILED(hr))
      goto error;

#ifdef HAVE_THREADS
   /* The pump beside the client, as start() brings them up together.
    * The synchronous path never calls start(): audio_driver_init()
    * leaves that to the runloop, which only issues it around pause,
    * menu and thread-wait transitions. With the client running and no
    * pump the fifo filled and nothing drained - silence, with the
    * threaded pipeline off, since the pump replaced the writer feeding
    * the device itself. */
   /* Before the pump exists, because the pump reads it to work out
    * the period it is due at - and a write after sthread_create is a
    * race with that read, which is what TSan reported. Kept for the
    * device-clock conversion too, which turns a position in the
    * clock's own units into frames. */
   w->rate = rate;

   if (!wasapi_pump_start(w))
   {
      RARCH_ERR("[WASAPI] Failed to start the pump thread.\n");
      goto error;
   }
#endif
   hr = _IAudioClient_Start(w->client);
   if (FAILED(hr))
      goto error;

   w->flags    |=   WASAPI_FLG_RUNNING;
   if (audio_sync)
      w->flags &= ~WASAPI_FLG_NONBLOCK;
   else
      w->flags |=  (WASAPI_FLG_NONBLOCK);

   if (new_rate)
      *new_rate = rate;

   /* The device stage behind what buffer_size() reports, for the
    * statistics overlay. Exclusive: buffer_size() is the fifo, and the
    * endpoint buffer - one period, event-driven - is the device's own.
    * Shared: buffer_size() spans fifo and engine buffer already, so
    * what remains is the engine's own latency between that buffer and
    * the endpoint, which GetStreamLatency gives. */
   {
      size_t device_frames = 0;
      if (w->flags & WASAPI_FLG_EXCLUSIVE)
         device_frames = frame_count;
      else if (playback_latency >= 0 ||
            SUCCEEDED(_IAudioClient_GetStreamLatency(w->client, &playback_latency)))
         device_frames = (size_t)((uint64_t)playback_latency * rate / 10000000);
      audio_driver_set_device_latency(device_frames);
   }

   if (!mmdevice_watch_start(&w->watch, &audio_state_get_ptr()->reinit_request))
      goto error;

#ifdef HAVE_THREADS
   /* Only the shared PCM pump has a period in these units. */
   if (w->pump && !exclusive_mode && !w->ac3
         && w->fifo_size >= (w->fifo_size + w->engine_buffer_size) / 4)
      audio_driver_set_device_period(w->sh_period_frames);
#endif
   return w;

error:
#ifdef HAVE_THREADS
   /* A pump that came up before Start failed must be joined before
    * the event and the client it waits on go away. */
   wasapi_pump_stop(w);
#endif
#ifdef HAVE_THREADS
   RELEASE(w->clock2);
   RELEASE(w->clock);
#endif
   RELEASE(w->renderer);
   RELEASE(w->client);
   RELEASE(w->device);
   mmdevice_com_uninit((w->flags & WASAPI_FLG_COM) != 0);

   if (w->write_event)
      CloseHandle(w->write_event);
   retro_spsc_free(&w->ring);
#ifdef WASAPI_PRESENTATION
   record_pyrowave_clock_free(w->presentation);
#endif
   if (w->ac3)
      rac3_encoder_free(w->ac3);
   if (w->ac3_in)
      free(w->ac3_in);
#ifdef HAVE_THREADS
   retro_eventcount_free(&w->park);
#endif
   free(w);
   return NULL;
}

/* The endpoint owns dest. Keep the corresponding ring bytes available
 * for retry until ReleaseBuffer accepts this packet. */
static HRESULT wasapi_release_audio(wasapi_t *w, BYTE *dest, UINT32 frames, size_t bytes)
{
   size_t packet = (size_t)frames * w->frame_size;
   HRESULT hr;
   if (bytes)
   {
      bytes = retro_spsc_peek(&w->ring, dest, bytes);
      if (bytes && bytes < packet)
         memset(dest + bytes, 0, packet - bytes);
   }
   hr = wasapi_check(&w->lost, _IAudioRenderClient_ReleaseBuffer(w->renderer,
            frames, bytes ? 0 : AUDCLNT_BUFFERFLAGS_SILENT));
   if (SUCCEEDED(hr) && bytes)
   {
      retro_spsc_read_end(&w->ring, bytes);
#ifdef HAVE_THREADS
      wasapi_ac3_drained(w, bytes);
#endif
   }
   return hr;
}

/* Producer-side room, capped to the size that was asked for:
 * retro_spsc rounds capacity up to a power of two, and the rate
 * control's latency figures assume the requested size. */
static INLINE size_t wasapi_room_at_capacity(wasapi_t *w, size_t capacity)
{
   size_t excess = w->ring.capacity - capacity;
   size_t room   = retro_spsc_write_avail(&w->ring);
   return room > excess ? room - excess : 0;
}

static INLINE size_t wasapi_ring_room(wasapi_t *w)
{
   size_t capacity = w->fifo_size;
#ifdef HAVE_THREADS
   capacity += retro_atomic_load_acquire_size(&w->fifo_pass_room);
#endif
   return wasapi_room_at_capacity(w, capacity);
}

#ifdef HAVE_THREADS
/* How long one wait on the pump may last, in microseconds: twice what
 * it takes the device to free @bytes, or a period where that is less,
 * never under a millisecond. The pump notifies as it frees room, so
 * the bound only ends a wait whose notify never came. It was a flat
 * millisecond, which on a 3 to 10 ms period woke the writer a thousand
 * times a second to look at a fifo that had not moved. */
static INLINE int64_t wasapi_wait_bound_us(const wasapi_t *w, size_t bytes)
{
   int64_t us;
   if (bytes < (size_t)w->engine_buffer_size)
      bytes = (size_t)w->engine_buffer_size;
   if (!w->frame_size || !w->rate)
      return 1000;
   us = (int64_t)(bytes / w->frame_size) * 2000000 / (int64_t)w->rate;
   return us < 1000 ? 1000 : us;
}

/* The waits' lap count for that bound: the WASAPI_TIMEOUT milliseconds
 * in all that a flat millisecond a lap gave, which is what a device
 * that stopped answering holds the writer for. */
static INLINE int wasapi_wait_laps(int64_t bound_us)
{
   int64_t laps = (int64_t)WASAPI_TIMEOUT * 1000 / bound_us;
   return laps < 1 ? 1 : (int)laps;
}

/* The pump's notify, once a period is freed: only where a parked
 * wait_writable() has the room it published, or where none published
 * any. Fenced against the writer's store of what it needs and its look
 * at the ring, so one of the two sees the other. */
static INLINE void wasapi_park_notify(wasapi_t *w)
{
   size_t want;
   retro_atomic_thread_fence_seq_cst();
   want = retro_atomic_load_acquire_size(&w->park_want);
   if (!want || retro_spsc_write_avail(&w->ring) >= want)
      retro_eventcount_notify(&w->park);
}
#endif

#ifdef HAVE_THREADS
/* Exclusive mode, event-driven: the endpoint buffer is one period, the
 * device raises write_event when it wants the next, and an event
 * nobody answers is a period of silence. The write path used to
 * answer it, and only when the fifo was full - which was every period
 * while the fifo was one engine buffer, and one period in four once
 * it held the setting; with audio sync off the writer does not wait at
 * all, and between its calls nothing answered. This thread answers
 * every one: a period from the fifo when one is there, silence and an
 * underrun counted when not. */
static bool wasapi_push_sh(wasapi_t *w, size_t *engine_room);

#ifdef WASAPI_PRESENTATION
static void wasapi_presentation_fail(wasapi_t *w)
{
   w->presentation_failed = true;
   retro_atomic_store_release_64(&w->presentation_position, 3);
}

/* Pump owner. Absolute stream frames, including the known initial prefill
 * and every explicit silent packet. Never extrapolate a missed period. */
static void wasapi_presentation_poll(wasapi_t *w)
{
   UINT64 raw = 0, qpc = 0, frame, whole, fraction;
   record_pyrowave_clock_position_t position;
   HRESULT result;
   int64_t packed = 0;
   if (!w->presentation || w->presentation_failed) return;
   result = _IAudioClock_GetPosition(w->clock, &raw, &qpc);
   if (FAILED(result)) { wasapi_presentation_fail(w); return; }
   if (result != S_OK)
   {
      retro_atomic_store_release_64(&w->presentation_position, 0);
      return;
   }
   whole = raw / w->clock_frequency;
   fraction = raw % w->clock_frequency;
   if (whole > (((uint64_t)-1) >> 3) / w->rate
         || fraction > ((uint64_t)-1) / w->rate)
   { wasapi_presentation_fail(w); return; }
   frame = whole * w->rate + fraction * w->rate / w->clock_frequency;
   if (frame > w->presentation_end || frame < w->presentation_cursor)
   { wasapi_presentation_fail(w); return; }
   w->presentation_cursor = frame;
   if (record_pyrowave_clock_poll(w->presentation, frame, &position))
      packed = (int64_t)(position.source_sample * 4 + 1);
   else if (w->presentation_taken
         && record_pyrowave_clock_drained(w->presentation, w->presentation_taken))
      packed = (int64_t)(w->presentation_taken * 4 + 2);
   retro_atomic_store_release_64(&w->presentation_position, packed);
}

static bool wasapi_presentation_room(wasapi_t *w)
{
   return !w->presentation || (!w->presentation_failed
         && record_pyrowave_clock_room(w->presentation));
}

/* Commit only after ReleaseBuffer accepted the packet. */
static void wasapi_presentation_commit(wasapi_t *w, UINT32 frames, UINT32 audio_frames)
{
   if (!w->presentation || w->presentation_failed) return;
   if (w->presentation_end > (uint64_t)-1 - frames
         || w->presentation_taken > (((uint64_t)-1) >> 3) - audio_frames
         || (audio_frames && !record_pyrowave_clock_commit(w->presentation,
            w->presentation_end, audio_frames, w->presentation_taken,
            audio_frames, audio_frames, 0)))
   { wasapi_presentation_fail(w); return; }
   w->presentation_end += frames;
   w->presentation_taken += audio_frames;
}
#endif

/* The multimedia class scheduler, where the system has it: what
 * Windows offers a thread that must run inside a device period, and
 * what Microsoft's own low-latency event-driven WASAPI sample uses.
 * Loaded by name rather than imported, and the reason is loading
 * rather than linking: avrt.dll arrived with Vista, and this binary
 * still runs on Windows versions that predate it. A static import is
 * resolved before any code runs, so one would stop the whole program
 * starting on those - including for a user who never chooses WASAPI
 * and ends up on DirectSound. Asking for the library at the moment
 * the pump starts makes a system without it a "no" here instead of a
 * program that will not load.
 *
 * There is nothing to save by reaching past it, either: what the
 * function does is read the task's profile out of the registry and
 * hand the thread to the MMCSS kernel driver over a private
 * interface, so there is no arithmetic to inline - only an
 * undocumented handshake that a Windows update may change without
 * saying so. And this runs once, on the pump thread, before its loop:
 * not per period, not per frame.
 *
 * Asked for only where the setting says so, and the setting is off:
 * the class is not reliably better than raising the priority
 * directly, and where it is worse it is the worst wake that suffers,
 * which is the number that matters at a period of a few
 * milliseconds. The fallback is the priority this thread has always
 * run at. Either way the summary at teardown says which ran and how
 * late it woke, so the two can be measured rather than argued. */
typedef HANDLE (WINAPI *wasapi_av_set_t)(LPCWSTR, LPDWORD);
typedef BOOL   (WINAPI *wasapi_av_revert_t)(HANDLE);

static HANDLE wasapi_pump_mmcss_begin(HMODULE *avrt,
      bool mmcss_enable, bool thread_priority)
{
   wasapi_av_set_t set;
   HANDLE          task = NULL;
   DWORD           idx  = 0;

   *avrt = NULL;
   /* Off unless asked for. It is not reliably the better of the two:
    * on some systems the class raises the worst wake rather than
    * lowering it, which is the number that matters at a period of a
    * few milliseconds. The setting says which to ask for and the
    * summary at teardown says how each did. */
   if (!mmcss_enable)
      return NULL;
   if (!thread_priority)
      return NULL;
   if (!(*avrt = LoadLibraryA("avrt.dll")))
      return NULL;
   if ((set = (wasapi_av_set_t)GetProcAddress(*avrt,
               "AvSetMmThreadCharacteristicsW")))
      task = set(L"Pro Audio", &idx);
   if (!task || task == INVALID_HANDLE_VALUE)
   {
      FreeLibrary(*avrt);
      *avrt = NULL;
      return NULL;
   }
   return task;
}

static void wasapi_pump_mmcss_end(HMODULE avrt, HANDLE task)
{
   if (avrt)
   {
      wasapi_av_revert_t revert = (wasapi_av_revert_t)GetProcAddress(
            avrt, "AvRevertMmThreadCharacteristics");
      if (revert && task)
         revert(task);
      FreeLibrary(avrt);
   }
}

static void wasapi_pump_thread(void *data)
{
   wasapi_t *w         = (wasapi_t*)data;
   HMODULE   avrt      = NULL;
   HANDLE    mmtask    = wasapi_pump_mmcss_begin(&avrt,
         w->mmcss_enable, w->thread_priority);
   int64_t   due_usec  = 0;
   int64_t   period_us = 0;
   /* Resume from the previous pump's final published position on restart. */
   int64_t   consumed  = retro_atomic_load_acquire_64(&w->consumed);

   /* A period late is a period of silence. Under the scheduler's Pro
    * Audio class where it took, and otherwise at the priority this
    * thread has always run at - the two are not combined, since the
    * class carries its own priority. */
   w->mmcss = (mmtask != NULL);
   if (mmtask)
      retro_atomic_store_release_int(&w->pump_grant, AUDIO_THREAD_GRANT_MMCSS);
   else
      retro_atomic_store_release_int(&w->pump_grant,
            SetThreadPriority(GetCurrentThread(),
               THREAD_PRIORITY_TIME_CRITICAL)
            ? AUDIO_THREAD_GRANT_RAISED : AUDIO_THREAD_GRANT_REFUSED);
   if (w->rate)
   {
      /* Shared mode names the engine's period outright; exclusive
       * takes the whole endpoint buffer each time, which is its
       * period. */
      unsigned frames = w->sh_period_frames ? w->sh_period_frames
            : (w->frame_size ? (unsigned)(w->engine_buffer_size / w->frame_size) : 0);
      if (frames)
         period_us = (int64_t)frames * 1000000 / w->rate;
   }
   while (retro_atomic_load_acquire_int(&w->pump_run))
   {
      int64_t woke_usec;

      if (WaitForSingleObject(w->write_event, WASAPI_TIMEOUT) != WAIT_OBJECT_0)
      {
         /* A timeout is the device not asking, not this thread being
          * late; the next wake starts its own reckoning. A device that
          * is gone does not ask either, and says so only when asked. */
         UINT32 padding = 0;
         due_usec       = 0;
         wasapi_check(&w->lost,
               _IAudioClient_GetCurrentPadding(w->client, &padding));
         continue;
      }
      if (!retro_atomic_load_acquire_int(&w->pump_run))
         break;

#ifdef WASAPI_PRESENTATION
      wasapi_presentation_poll(w);
#endif

      /* How late against the period this wake was due at. The first
       * wake has nothing to be late against and only sets the mark. */
      if (period_us > 0)
      {
         woke_usec = (int64_t)cpu_features_get_time_usec();
         if (due_usec > 0)
         {
            int64_t late = woke_usec - due_usec;
            if (late < 0)
               late = 0;
            w->late_wakes++;
            w->late_usec_sum += (size_t)late;
            if ((size_t)late > w->late_usec_max)
               w->late_usec_max = (size_t)late;
            if (late >= period_us)
               w->late_over_period++;
         }
         /* Due at the period after the one just served, measured from
          * when it was due rather than when it arrived, so lateness
          * does not accumulate into the next reckoning. */
         due_usec = (due_usec > 0 ? due_usec : woke_usec) + period_us;
         if (woke_usec - due_usec > period_us * 8)
            due_usec = woke_usec + period_us;   /* far adrift: start again */
      }
      if (w->pump_exclusive)
      {
         BYTE *dest         = NULL;
         UINT32 frame_count = (UINT32)(w->engine_buffer_size / w->frame_size);
         size_t audio_bytes;
         if (FAILED(wasapi_check(&w->lost, _IAudioRenderClient_GetBuffer(
                     w->renderer, frame_count, &dest))))
         {
#ifdef WASAPI_PRESENTATION
            if (w->presentation) wasapi_presentation_fail(w);
#endif
            continue;
         }
         audio_bytes = retro_spsc_read_avail(&w->ring);
         if (audio_bytes > w->engine_buffer_size) audio_bytes = w->engine_buffer_size;
#ifdef WASAPI_PRESENTATION
         if ((!w->presentation && audio_bytes < w->engine_buffer_size)
               || !wasapi_presentation_room(w)) audio_bytes = 0;
#else
         if (audio_bytes < w->engine_buffer_size) audio_bytes = 0;
#endif
         if (FAILED(wasapi_release_audio(w, dest, frame_count, audio_bytes)))
         {
#ifdef WASAPI_PRESENTATION
            if (w->presentation) wasapi_presentation_fail(w);
#endif
            continue;
         }
         if (!audio_bytes && retro_atomic_load_acquire_int(&w->fed))
            retro_atomic_fetch_add_size(&w->underruns, 1);
#ifdef WASAPI_PRESENTATION
         wasapi_presentation_commit(w, frame_count, (UINT32)(audio_bytes / w->frame_size));
#endif
         /* Each period released is one the device takes; silence
          * counts too, the device's clock does not stop for it. */
         consumed += frame_count;
      }
      else
      {
         /* Shared: the engine signals each period; move what it has
          * room for. Under the legacy 10 ms engine with a buffer the
          * size of the setting the writer alone kept it fed; under the
          * IAudioClient3 engine at 3 ms the buffer is three periods and
          * the writer's frame-sized cadence starved it - 46% of periods,
          * in the harness - so the pump feeds it here too. */
         wasapi_push_sh(w, NULL);
         /* The engine signals once per period and takes one period per
          * signal, our audio or its own silence: the event is the
          * device's clock. Released less padding stopped counting
          * during an underrun, when the engine plays silence of its
          * own, and read the same pin 400 to 1000 ppm slow that
          * exclusive read at +11. */
         consumed += w->sh_period_frames;
      }
      retro_atomic_store_release_64(&w->consumed, consumed);
      wasapi_park_notify(w);
   }

   /* The class is the thread's, so it is given back where the thread
    * ends - and the library with it. Without this the characteristic
    * is never reverted and avrt keeps a reference for every audio
    * init the session makes, which on a driver that reinitialises per
    * content load is every one of them. */
   wasapi_pump_mmcss_end(avrt, mmtask);
   retro_atomic_store_release_int(&w->pump_grant, AUDIO_THREAD_GRANT_NONE);
}

static bool wasapi_pump_start(wasapi_t *w)
{
   if (w->pump)
      return true;
   retro_atomic_store_release_int(&w->pump_run, 1);
   w->pump     = sthread_create(wasapi_pump_thread, w);
   if (!w->pump)
   {
      retro_atomic_store_release_int(&w->pump_run, 0);
      return false;
   }
   return true;
}

static void wasapi_pump_stop(wasapi_t *w)
{
   if (!w->pump)
      return;
   retro_atomic_store_release_int(&w->pump_run, 0);
   /* The pump waits on the device's event with a timeout, so it sees
    * the flag within WASAPI_TIMEOUT even if the device has gone quiet;
    * a raised event ends the wait sooner. */
   SetEvent(w->write_event);
   sthread_join(w->pump);
   w->pump = NULL;
}
#endif

static bool wasapi_shared_padding(wasapi_t *w, UINT32 *padding)
{
   return SUCCEEDED(wasapi_check(&w->lost,
               _IAudioClient_GetCurrentPadding(w->client, padding))) &&
         *padding <= w->engine_buffer_size / w->frame_size;
}

/* Shared mode: move what the engine has room for from the fifo into
 * it. The writer used to do this only when the fifo was full, so a
 * fifo bigger than the writer's burst - the latency setting, against
 * a frame of core audio - filled for several frames while the engine
 * ran dry; a fifo of exactly one frame was the only size that worked
 * with audio sync off, which is what a reporter found by hand. Now on
 * every write. Returns false on a render-client failure. */
static bool wasapi_push_sh(wasapi_t *w, size_t *engine_room)
{
   UINT32 padding    = 0;
   size_t read_avail, engine_free, n, audio_bytes;
#ifndef HAVE_THREADS
   read_avail = retro_spsc_read_avail(&w->ring);
   /* Reserving or committing a partial frame needs no device query. */
   if (!engine_room && read_avail < w->frame_size)
      return true;
#endif
   if (!wasapi_shared_padding(w, &padding))
   {
#ifdef WASAPI_PRESENTATION
      if (w->presentation) wasapi_presentation_fail(w);
#endif
      return false;
   }
#ifdef HAVE_THREADS
   read_avail = retro_spsc_read_avail(&w->ring);
#endif
   engine_free = w->engine_buffer_size - padding * w->frame_size;
   n           = read_avail < engine_free ? read_avail : engine_free;
   n           = (n / w->frame_size) * w->frame_size;
   audio_bytes = n;
#ifdef WASAPI_PRESENTATION
   if (w->presentation)
   {
      /* A drained shared endpoint can insert unaccounted engine silence.
       * Reject that timeline rather than placing new data after a guess. */
      if (!padding) wasapi_presentation_fail(w);
      if (!wasapi_presentation_room(w)) audio_bytes = 0;
      n = engine_free;
   }
#endif
   if (n)
   {
      BYTE *dest         = NULL;
      UINT32 frame_count = (UINT32)(n / w->frame_size);
      if (FAILED(wasapi_check(&w->lost, _IAudioRenderClient_GetBuffer(
                     w->renderer, frame_count, &dest))))
         return false;
      if (FAILED(wasapi_release_audio(w, dest, frame_count, audio_bytes)))
      {
#ifdef WASAPI_PRESENTATION
         if (w->presentation) wasapi_presentation_fail(w);
#endif
         return false;
      }
#ifdef WASAPI_PRESENTATION
      wasapi_presentation_commit(w, frame_count, (UINT32)(audio_bytes / w->frame_size));
#endif
   }
   if (engine_room)
      *engine_room = engine_free - n;
   return true;
}

#ifndef HAVE_THREADS
/* Threadless shared PCM: fill one endpoint packet in playback order,
 * then stage only the caller bytes that the endpoint could not take. */
static ssize_t wasapi_write_shared_once(wasapi_t *w, const uint8_t *src, size_t len)
{
   UINT32 padding, frames;
   size_t space, queued, prefix, accepted, packet, direct;
   BYTE *dest;
   queued = retro_spsc_read_avail(&w->ring);
   accepted = queued < w->fifo_size ? w->fifo_size - queued : 0;
   accepted = MIN(accepted, len);
   /* No complete frame can reach the endpoint on this write. */
   if (len < w->frame_size && queued < w->frame_size - len)
      return accepted ? (ssize_t)retro_spsc_write(&w->ring, src, accepted) : 0;
   if (!wasapi_shared_padding(w, &padding))
      return -1;

   space = w->engine_buffer_size - (size_t)padding * w->frame_size;
   prefix = MIN(queued, space);
   /* Each endpoint byte either takes caller data directly or frees a
    * queued byte for staging. Count both parts of the writable space. */
   accepted += MIN(space, len - accepted);
   packet = prefix + MIN(accepted, space - prefix);
   frames = (UINT32)(packet / w->frame_size);
   packet = (size_t)frames * w->frame_size;
   prefix = MIN(prefix, packet);
   direct = packet - prefix;
   if (frames)
   {
      if (FAILED(wasapi_check(&w->lost, _IAudioRenderClient_GetBuffer(
                     w->renderer, frames, &dest))))
         return -1;
      if (prefix)
         retro_spsc_peek(&w->ring, dest, prefix);
      if (direct)
         memcpy(dest + prefix, src, direct);
      if (FAILED(wasapi_check(&w->lost, _IAudioRenderClient_ReleaseBuffer(
                     w->renderer, frames, 0))))
         return -1;
      retro_spsc_read_end(&w->ring, prefix);
   }
   if (accepted > direct)
      retro_spsc_write(&w->ring, src + direct, accepted - direct);
   return (ssize_t)accepted;
}

/* The exclusive writer also serves the device in a threadless build. */
static HRESULT wasapi_drain_exclusive(wasapi_t *w, DWORD timeout)
{
   BYTE *dest = NULL;
   UINT32 frames = (UINT32)(w->engine_buffer_size / w->frame_size);
   HRESULT hr;
   if (retro_spsc_read_avail(&w->ring) < w->engine_buffer_size)
      return S_FALSE;
   if (WaitForSingleObject(w->write_event, timeout) != WAIT_OBJECT_0)
   {
      UINT32 padding = 0;
      if (timeout)
         wasapi_check(&w->lost,
               _IAudioClient_GetCurrentPadding(w->client, &padding));
      return S_FALSE;
   }
   hr = wasapi_check(&w->lost,
         _IAudioRenderClient_GetBuffer(w->renderer, frames, &dest));
   if (FAILED(hr))
      return hr;
   return wasapi_release_audio(w, dest, frames, w->engine_buffer_size);
}
#endif

static ssize_t wasapi_write_raw(wasapi_t *w, const void *data, size_t len);


#ifdef HAVE_THREADS
/* Wait only on the slow path. Keep the eventcount recheck between
 * prepare and commit so a concurrent drain cannot lose a wakeup. */
static size_t wasapi_wait_ring_room(wasapi_t *w, size_t needed, int *laps)
{
   int64_t bound_us = wasapi_wait_bound_us(w, 0);
   int laps_max = wasapi_wait_laps(bound_us);
   size_t room;
   while (!(w->flags & WASAPI_FLG_NONBLOCK) &&
         retro_atomic_load_acquire_int(&w->pump_run) && ++*laps <= laps_max)
   {
      int key = retro_eventcount_prepare_wait(&w->park);
      if ((room = wasapi_ring_room(w)) >= needed)
      {
         retro_eventcount_cancel_wait(&w->park);
         return room;
      }
      retro_eventcount_commit_wait_timeout(&w->park, key, bound_us);
      if ((room = wasapi_ring_room(w)) >= needed)
         return room;
   }
   return 0;
}
#endif

static ssize_t wasapi_write_ac3_burst(wasapi_t *w, size_t frame_bytes, bool has_room)
{
   void *dest;
   size_t burst;
#ifdef HAVE_THREADS
   int laps = 0;
#endif
   if (!frame_bytes)
      return -1;
   /* Only this writer consumes free space during the synchronous encode. */
   if (!has_room)
      has_room = wasapi_ring_room(w) >= IEC61937_AC3_BURST_BYTES;
#ifdef HAVE_THREADS
   if (!has_room)
      has_room = wasapi_wait_ring_room(w, IEC61937_AC3_BURST_BYTES, &laps) != 0;
#endif
   if (has_room &&
         retro_spsc_write_reserve(&w->ring, &dest, IEC61937_AC3_BURST_BYTES))
   {
      burst = iec61937_wrap_ac3(w->ac3_frame, frame_bytes, 0,
            (uint8_t*)dest, IEC61937_AC3_BURST_BYTES);
      retro_spsc_write_end(&w->ring, burst);
      if (!burst)
         return -1;
#ifdef HAVE_THREADS
      retro_atomic_store_release_int(&w->fed, 1);
#endif
      return (ssize_t)burst;
   }
   if (has_room)
   {
      /* A physical wrap prevents packing in place. Stage just the IEC
       * preamble and word-aligned payload, then publish the padding from
       * shared zero storage in the same ring write. */
      static const uint8_t padding[IEC61937_AC3_BURST_BYTES] = {0};
      size_t prefix;
      if (frame_bytes > IEC61937_AC3_BURST_BYTES - 8)
         return -1;
      prefix = 8 + frame_bytes + (frame_bytes & 1);
      if (!iec61937_burst(IEC61937_AC3, w->ac3_frame, frame_bytes, true,
               prefix, (uint8_t*)w->ac3_in, (size_t)1536 * w->ac3_frame_size))
         return -1;
      burst = retro_spsc_write_pair(&w->ring, w->ac3_in, prefix,
            padding, IEC61937_AC3_BURST_BYTES - prefix);
#ifdef HAVE_THREADS
      if (burst)
         retro_atomic_store_release_int(&w->fed, 1);
#endif
      return (ssize_t)burst;
   }
#ifndef HAVE_THREADS
   /* The threadless writer may need to drain a period during the copy. */
   burst = iec61937_wrap_ac3(w->ac3_frame, frame_bytes, 0,
         (uint8_t*)w->ac3_in, (size_t)1536 * w->ac3_frame_size);
   return burst ? wasapi_write_raw(w, w->ac3_in, burst) : -1;
#else
   return 0;
#endif
}

/* Account for input already in place. A partial block needs no encode.
 * For a complete block return the number of carrier bytes submitted. */
static ssize_t wasapi_ac3_commit_frames(wasapi_t *w, const float *pcm,
      unsigned frames, bool has_room)
{
   size_t n;
   ssize_t written;
   w->ac3_in_frames += frames;
#ifdef HAVE_THREADS
   retro_atomic_fetch_add_int(&w->ac3_inflight, (int)frames);
#endif
   if (w->ac3_in_frames < 1536)
      return 0;
   n = rac3_encode_frame(w->ac3, pcm, w->ac3_frame, rac3_encoder_frame_bytes(w->ac3));
   written = wasapi_write_ac3_burst(w, n, has_room);
   w->ac3_in_frames = 0;
#ifdef HAVE_THREADS
   if (written != IEC61937_AC3_BURST_BYTES)
   {
      /* The threaded writer publishes a whole burst or none. */
      retro_atomic_fetch_add_int(&w->ac3_inflight, -1536);
      if (written >= 0)
         retro_atomic_fetch_add_size(&w->underruns, 1);
   }
#endif
   return written;
}

/* AC-3: float frames of the layout in, bursts to the fifo. Frames are
 * collected until a syncframe's worth, encoded, wrapped, and the
 * burst written to the fifo through the raw path, which blocks or
 * not as the mode says; a burst that does not fit in non-blocking
 * mode is the frames that are dropped. Returns the input bytes
 * taken, which is all of them unless a burst was dropped. */
static ssize_t wasapi_write_ac3(wasapi_t *w, const void *data, size_t len)
{
   const uint8_t *src = (const uint8_t*)data;
   size_t frames      = len / w->ac3_frame_size, done = 0;
   while (done < frames)
   {
      const float *pcm = w->ac3_in;
      uint8_t *slot = (uint8_t*)w->ac3_in + (size_t)w->ac3_in_frames * w->ac3_frame_size;
      ssize_t written;
      bool has_room = false;
      size_t take = 1536 - w->ac3_in_frames;
      if (take > frames - done)
         take = frames - done;
      /* A burst goes whole or not at all: part of one in the stream
       * puts the receiver out of sync until the next preamble. Without
       * blocking, the frames that would complete a burst are not taken
       * until the fifo has room for it; the caller offers them again. */
      if ((w->flags & WASAPI_FLG_NONBLOCK) && w->ac3_in_frames + take == 1536)
      {
         size_t room = wasapi_ring_room(w);
#ifndef HAVE_THREADS
         if (room < IEC61937_AC3_BURST_BYTES)
         {
            HRESULT hr = wasapi_drain_exclusive(w, 0);
            if (FAILED(hr))
               return done ? (ssize_t)(done * w->ac3_frame_size) : -1;
            if (hr == S_OK)
               room += w->engine_buffer_size;
         }
#endif
         if (room < IEC61937_AC3_BURST_BYTES)
            break;
         has_room = true;
      }
      /* A complete block is borrowed only for this synchronous encode. */
      if (take == 1536 && !((uintptr_t)(src + done * w->ac3_frame_size) % sizeof(float)))
         pcm = (const float*)(src + done * w->ac3_frame_size);
      else if (src + done * w->ac3_frame_size != slot)
         memcpy(slot, src + done * w->ac3_frame_size, take * w->ac3_frame_size);
      written = wasapi_ac3_commit_frames(w, pcm, (unsigned)take, has_room);
      if (written < 0)
         return -1;
      done += take;
      if (!w->ac3_in_frames && written != IEC61937_AC3_BURST_BYTES)
         break;
   }
   return (ssize_t)(done * w->ac3_frame_size);
}

static ssize_t wasapi_write(void *wh, const void *data, size_t len)
{
   wasapi_t *w = (wasapi_t*)wh;
   if (!(w->flags & WASAPI_FLG_RUNNING))
      return -1;
   if (w->ac3)
      return wasapi_write_ac3(w, data, len);
   return wasapi_write_raw(w, data, len);
}

static ssize_t wasapi_write_raw(wasapi_t *w, const void *data, size_t len)
{
   size_t _len = 0;
#ifndef HAVE_THREADS
   uint8_t flg = w->flags;
#endif

#ifdef WASAPI_PRESENTATION
   if (w->presentation && len % w->frame_size) return -1;
#endif

#ifdef HAVE_THREADS
   {
      /* Both modes: the fifo only; the pump feeds the device.
       * Non-blocking: what fits. Blocking: wait for the pump to free
       * room, bounded as every wait here is. */
      int laps = 0;
      while (_len < len)
      {
         size_t room = wasapi_ring_room(w);
         size_t ir   = len - _len;
         if (!room && !(room = wasapi_wait_ring_room(w, 1, &laps)))
            break;
         if (ir > room)
            ir = room;
#ifdef WASAPI_PRESENTATION
         if (w->presentation) w->presentation_written += ir / w->frame_size;
#endif
         retro_spsc_write(&w->ring, (const char*)data + _len, ir);
         retro_atomic_store_release_int(&w->fed, 1);
         _len += ir;
      }
   }
#else
   if (flg & WASAPI_FLG_EXCLUSIVE)
   {
      /* Without threads there is no pump: the old, writer-paced path. */
      while (_len < len)
      {
         size_t ir;
         size_t write_avail = wasapi_ring_room(w);
         if (!write_avail)
         {
            HRESULT hr = wasapi_drain_exclusive(w,
                  (flg & WASAPI_FLG_NONBLOCK) ? 0 : WASAPI_TIMEOUT);
            if (hr == S_FALSE)
               break;
            if (FAILED(hr))
               return _len ? (ssize_t)_len : -1;
            /* The FIFO was full and this thread just removed one period. */
            write_avail = w->engine_buffer_size;
         }
         ir = (len - _len < write_avail) ? len - _len : write_avail;
         retro_spsc_write(&w->ring, (const char*)data + _len, ir);
         _len += ir;
      }
   }
   else
   {
      if (flg & WASAPI_FLG_NONBLOCK)
         return wasapi_write_shared_once(w, (const uint8_t*)data, len);
      while (_len < len)
      {
         ssize_t accepted = wasapi_write_shared_once(w,
               (const uint8_t*)data + _len, len - _len);
         if (accepted < 0)
            return _len ? (ssize_t)_len : -1;
         if (!accepted && WaitForSingleObject(w->write_event, WASAPI_TIMEOUT) != WAIT_OBJECT_0)
            break;
         _len += (size_t)accepted;
      }
   }
#endif
   return _len;
}

/* AC-3 lends encoder input. PCM lends space in the playback ring. */
static size_t wasapi_write_begin(void *wh, size_t len, void **region)
{
   wasapi_t *w = (wasapi_t*)wh;
   *region     = NULL;
   if (!len || !(w->flags & WASAPI_FLG_RUNNING))
      return 0;
   if (w->ac3)
   {
      size_t remaining = 1536 - w->ac3_in_frames;
      size_t frames = len / w->ac3_frame_size;
      if (frames >= remaining)
      {
         size_t room = wasapi_ring_room(w);
#ifndef HAVE_THREADS
         if (room < IEC61937_AC3_BURST_BYTES &&
               wasapi_drain_exclusive(w, 0) == S_OK)
            room += w->engine_buffer_size;
#endif
         frames = remaining;
         if (room < IEC61937_AC3_BURST_BYTES)
            frames--;
      }
      if (!frames)
         return 0;
      *region = (uint8_t*)w->ac3_in + (size_t)w->ac3_in_frames * w->ac3_frame_size;
      return frames * w->ac3_frame_size;
   }
   {
      void  *ptr  = NULL;
      size_t room, span;
#ifndef HAVE_THREADS
      if (!(w->flags & WASAPI_FLG_EXCLUSIVE) && !wasapi_push_sh(w, NULL))
         return 0;
#endif
      room = wasapi_ring_room(w);
#ifndef HAVE_THREADS
      if (!room && (w->flags & WASAPI_FLG_EXCLUSIVE) &&
            wasapi_drain_exclusive(w, 0) == S_OK)
         room = w->engine_buffer_size;
#endif
      len = MIN(len, room);
#ifdef WASAPI_PRESENTATION
      if (w->presentation) len -= len % w->frame_size;
#endif
      if (!len)
         return 0;
      /* The producer already checked total room. Usually the request
       * fits contiguously, so reserve that size without querying the
       * maximum span. A physical wrap can still yield a shorter lend. */
      if (retro_spsc_write_reserve(&w->ring, region, len))
         return len;
      span = retro_spsc_write_begin(&w->ring, &ptr);
      span = MIN(span, len);
#ifdef WASAPI_PRESENTATION
      if (w->presentation) span -= span % w->frame_size;
#endif
      if (!span)
      {
         retro_spsc_write_end(&w->ring, 0);
         return 0;
      }
      *region = ptr;
      return span;
   }
}

static ssize_t wasapi_write_end(void *wh, size_t len)
{
   wasapi_t *w = (wasapi_t*)wh;
   if (!len)
   {
      if (!w->ac3)
         retro_spsc_write_end(&w->ring, 0);
      return 0;
   }
   if (w->ac3)
   {
      size_t frames = len / w->ac3_frame_size;
      if (len % w->ac3_frame_size || frames > 1536 - w->ac3_in_frames)
         return -1;
      /* write_begin only lends the final frame if the burst fits. */
      return wasapi_ac3_commit_frames(w, w->ac3_in, (unsigned)frames, true) < 0
            ? -1 : (ssize_t)len;
   }
#ifdef WASAPI_PRESENTATION
   if (w->presentation && len % w->frame_size)
   {
      retro_spsc_write_end(&w->ring, 0);
      return -1;
   }
   if (w->presentation) w->presentation_written += len / w->frame_size;
#endif
   retro_spsc_write_end(&w->ring, len);
#ifdef HAVE_THREADS
   retro_atomic_store_release_int(&w->fed, 1);
#else
   /* The ring owns the committed bytes even when submission needs a retry. */
   if (!(w->flags & WASAPI_FLG_EXCLUSIVE) && (w->flags & WASAPI_FLG_NONBLOCK))
      wasapi_push_sh(w, NULL);
#endif
   return (ssize_t)len;
}

static bool wasapi_stop(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;

#ifdef HAVE_THREADS
   wasapi_pump_stop(w);
#endif
   if (FAILED(_IAudioClient_Stop(w->client)))
      return (!(w->flags & WASAPI_FLG_RUNNING));

#ifdef WASAPI_PRESENTATION
   /* The pump is quiescent and the stream clock is now frozen. */
   wasapi_presentation_poll(w);
#endif

   w->flags &= ~WASAPI_FLG_RUNNING;
   return true;
}

static bool wasapi_start(void *wh, bool u)
{
   wasapi_t *w = (wasapi_t*)wh;
   HRESULT  hr;
#ifdef HAVE_THREADS
   /* The pump first, so it is waiting on the event before the device
    * raises the first one; the other way round, the first periods
    * went unanswered while the thread came up. */
   if (!wasapi_pump_start(w))
   {
      RARCH_ERR("[WASAPI] Failed to start the exclusive-mode pump thread.\n");
      return false;
   }
#endif
   hr = wasapi_check(&w->lost, _IAudioClient_Start(w->client));
   if (hr != AUDCLNT_E_NOT_STOPPED)
   {
      if (FAILED(hr))
      {
#ifdef HAVE_THREADS
         wasapi_pump_stop(w);
#endif
         return (w->flags & WASAPI_FLG_RUNNING) != 0;
      }
      w->flags  |= WASAPI_FLG_RUNNING;
   }
   return true;
}

static bool wasapi_alive(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;
   return (w->flags & WASAPI_FLG_RUNNING) != 0;
}

static void wasapi_set_nonblock_state(void *wh, bool nonblock)
{
   wasapi_t *w = (wasapi_t*)wh;

   if (nonblock)
      w->flags |=  WASAPI_FLG_NONBLOCK;
   else
      w->flags &= ~WASAPI_FLG_NONBLOCK;
}

static void wasapi_free(void *wh)
{
   wasapi_t *w        = (wasapi_t*)wh;
   HANDLE write_event = w->write_event;

   mmdevice_watch_stop(&w->watch);
#ifdef HAVE_THREADS
   wasapi_pump_stop(w);
   /* How the pump did, said once, here - the device is going away and
    * nothing is disturbed. Never logged from the pump itself: a line
    * inside a three-millisecond period costs a fraction of its
    * margin. Which scheduling it ran under is on the same line, so
    * two runs can be put beside each other. */
   /* And what the device's clock was doing against nominal, for the
    * same reason the other drivers say it: logged, never acted on. */
   if (w && w->clk_valid)
      RARCH_DBG("[WASAPI] Device clock, fitted against the QPC"
            " timestamps: %+d ppm against %u Hz.\n", w->clk_ppm, w->rate);

   if (w)
   {
      size_t wakes = w->late_wakes;
      if (wakes)
         RARCH_DBG("[WASAPI] Pump (%s): %u wake%s, %.2f ms late on average, %.2f ms at worst, %u a period or more late.\n",
               w->mmcss ? "Pro Audio" : "time-critical",
               (unsigned)wakes, wakes == 1 ? "" : "s",
               (double)w->late_usec_sum
                     / (double)wakes / 1000.0,
               (double)w->late_usec_max / 1000.0,
               (unsigned)w->late_over_period);
   }
#endif

   if (w->client)
      _IAudioClient_Stop(w->client);

#ifdef WASAPI_PRESENTATION
   record_pyrowave_clock_free(w->presentation);
#endif

#ifdef HAVE_THREADS
   RELEASE(w->clock2);
   RELEASE(w->clock);
#endif
   RELEASE(w->renderer);
   RELEASE(w->client);
   RELEASE(w->device);
   mmdevice_com_uninit((w->flags & WASAPI_FLG_COM) != 0);

   retro_spsc_free(&w->ring);
   if (w->ac3)
      rac3_encoder_free(w->ac3);
   if (w->ac3_in)
      free(w->ac3_in);
#ifdef HAVE_THREADS
   retro_eventcount_free(&w->park);
#endif
   free(w);

   /* Nothing waits on the event once the pump is joined and the client
    * stopped: it closes unconditionally. It used to close only when a
    * wait found it signalled, and leaked otherwise. */
   if (write_event)
      CloseHandle(write_event);
}

static bool wasapi_lost(void *wh)
{
   return retro_atomic_load_acquire_int(&((wasapi_t*)wh)->lost) != 0;
}

static bool wasapi_use_float(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;
   /* The encoder takes float whatever the carrier is */
   return w->float_format || w->ac3;
}

static uint32_t wasapi_layout(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;
   return w ? w->layout : AUDIO_LAYOUT_STEREO;
}

static void *wasapi_device_list_new(void *u)
{
   return mmdevice_list_new(u, 0 /* eRender */);
}

static void wasapi_device_list_free(void *u, void *slp)
{
   struct audio_device_list *sl = (struct audio_device_list*)slp;

   if (sl)
      audio_device_list_free(sl);
}

/* Report free bytes across the FIFO and the shared endpoint. */
static size_t wasapi_shared_write_avail(wasapi_t *w, size_t ring_room)
{
   UINT32 padding;
   if (!wasapi_shared_padding(w, &padding))
   {
#ifdef HAVE_THREADS
      return ring_room;
#else
      return 0;
#endif
   }
   return ring_room + (w->engine_buffer_size - padding * w->frame_size);
}

static size_t wasapi_queue_write_avail(void *wh)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   if (w->pump && !(w->flags & WASAPI_FLG_EXCLUSIVE) && !w->ac3)
      return wasapi_ring_room(w);
#endif
   return SIZE_MAX;
}

static size_t wasapi_write_avail(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;

   if (w->flags & WASAPI_FLG_EXCLUSIVE)
   {
      if (w->ac3)
      {
         size_t cap = w->fifo_size / w->frame_size;
#ifdef HAVE_THREADS
         size_t inflight =
               (size_t)retro_atomic_load_acquire_int(&w->ac3_inflight);
#else
         /* One thread owns both buffers. Count only PCM still staged
          * and carrier bytes actually queued, including a partial frame. */
         size_t bytes = retro_spsc_read_avail(&w->ring);
         size_t inflight = w->ac3_in_frames + bytes / w->frame_size +
               (bytes % w->frame_size != 0);
#endif
         return (cap > inflight ? cap - inflight : 0) * w->ac3_frame_size;
      }
      return wasapi_room_at_capacity(w, w->fifo_size);
   }
   return wasapi_shared_write_avail(w, wasapi_room_at_capacity(w, w->fifo_size));
}

/* Lets the fifo take a whole pass of the frontend's past fifo_size:
 * see set_pass_bytes in audio_driver.h. The pump feeds the device a
 * period at a time whatever the fifo holds, so this moves where the
 * audio in flight waits, not how much there is. Only with the pump,
 * and not for AC-3, whose fifo counts bursts. The writer, the ring's
 * producer, is the only caller. */
static size_t wasapi_set_pass_bytes(void *wh, size_t bytes)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   size_t    max;
   if (!w || !w->pump || w->ac3 || !w->frame_size)
      return 0;
   max      = (size_t)WASAPI_PASS_FRAMES * w->frame_size;
   if (bytes > max)
      bytes = max;
   bytes   -= bytes % w->frame_size;
   retro_atomic_store_release_size(&w->fifo_pass_room, bytes);
   return bytes;
#else
   (void)wh; (void)bytes;
   return 0;
#endif
}

static size_t wasapi_buffer_size(void *wh)
{
   wasapi_t *w = (wasapi_t*)wh;

   /* Must bound what write_avail reports: exclusive mode's avail spans
    * the fifo only (the engine double buffer is the device's own), and
    * shared mode's spans fifo + engine.  Reporting only the fifo in
    * shared mode let avail exceed the "buffer size", pushing the rate
    * controller's direction term past its intended +-1 range. */
   if (w->flags & WASAPI_FLG_EXCLUSIVE)
   {
      if (w->ac3)
         return w->fifo_size / w->frame_size * w->ac3_frame_size;
      return w->fifo_size;
   }
   /* The ring reports the size that was asked for (the power-of-two
    * excess never shows through wasapi_ring_room). */
   return w->fifo_size + w->engine_buffer_size;
}

/* Sleep on the engine's event until the fifo in front of it has room.
 * The fifo only frees when a period is moved into the engine, and that
 * move is the same one wasapi_write() makes when it finds the fifo
 * full: in exclusive mode the engine takes the whole fifo, in shared
 * mode as much as its padding allows. Returns the free space
 * write_avail() would report, or 0 when the stream is not running or
 * the event never came. len is a lower bound the caller would like;
 * what is returned may be less than that when the fifo is only partly
 * free, and the write's own loop then blocks at most one period for the
 * remainder, after the fill rate control needs has been read. */
static size_t wasapi_wait_writable(void *wh, size_t len)
{
   wasapi_t *w = (wasapi_t*)wh;

   if (!(w->flags & WASAPI_FLG_RUNNING))
      return 0;

#ifdef HAVE_THREADS
   {
      /* Room comes from the pump, in either mode; wait for it, capped
       * at half the fifo so the wait always ends, bounded in time as
       * every wait here. */
      size_t  room;
      size_t  cap  = w->fifo_size / 2;
      size_t  pass = (size_t)retro_atomic_load_acquire_size(&w->fifo_pass_room);
      int     laps = 0;
      int64_t bound_us;
      int     laps_max;
      /* a whole pass, where the frontend was allowed one */
      if (pass > cap)
         cap = pass;
      if (w->ac3 && len)
      {
         /* The caller counts layout PCM bytes. The ring counts carrier
          * bytes, and must also accommodate the unfinished PCM block. */
         size_t frames = len / w->ac3_frame_size + (len % w->ac3_frame_size != 0);
         frames = MIN(frames, cap / w->frame_size);
         len = (frames + w->ac3_in_frames) * w->frame_size;
      }
      else if (len > cap)
         len = cap;
      bound_us = wasapi_wait_bound_us(w, len);
      laps_max = wasapi_wait_laps(bound_us);
      while ((room = wasapi_room_at_capacity(w, w->fifo_size + pass)) < len
            && retro_atomic_load_acquire_int(&w->pump_run) && ++laps <= laps_max)
      {
         int key;
         /* What the ring must have free, raw, for this to return:
          * published before the look below, so the pump's notify,
          * gated on it, cannot be missed. */
         retro_atomic_store_release_size(&w->park_want, len
               + (w->ring.capacity - w->fifo_size - pass));
         key = retro_eventcount_prepare_wait(&w->park);
         if ((room = wasapi_room_at_capacity(w, w->fifo_size + pass)) >= len)
         {
            retro_eventcount_cancel_wait(&w->park);
            retro_atomic_store_release_size(&w->park_want, 0);
            break;
         }
         retro_eventcount_commit_wait_timeout(&w->park, key, bound_us);
         retro_atomic_store_release_size(&w->park_want, 0);
      }
      return w->ac3 ? wasapi_write_avail(w) : room;
   }
#else
   if (w->flags & WASAPI_FLG_EXCLUSIVE)
   {
      size_t room;
      /* AC-3 input includes the partial encoder block. Carrier ring
       * space alone can remain positive while input room is zero. */
      while (!(room = wasapi_write_avail(w)))
         if (wasapi_drain_exclusive(w, WASAPI_TIMEOUT) != S_OK)
            return 0;
      return room;
   }
   {
      size_t engine_room, ring_room = wasapi_ring_room(w);
      (void)len;
      if (ring_room)
         return wasapi_shared_write_avail(w, ring_room);
      for (;;)
      {
         /* An earlier wait may already have consumed the event while
          * the endpoint still has room for queued frames. */
         if (!wasapi_push_sh(w, &engine_room))
            return 0;
         ring_room = wasapi_ring_room(w);
         if (ring_room)
            return ring_room + engine_room;
         if (WaitForSingleObject(w->write_event, WASAPI_TIMEOUT) != WAIT_OBJECT_0)
            return 0;
      }
   }
#endif
}

static size_t wasapi_underruns(void *wh)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   return w ? retro_atomic_load_acquire_size(&w->underruns) : 0;
#else
   (void)wh;
   return 0;
#endif
}

#ifdef HAVE_THREADS
/* One step of the device-clock fit. frames is the position since the
 * stream started; qpc is the timestamp both clock calls hand back
 * beside it, in hundreds of nanoseconds. See the note on the fields. */
static void wasapi_clock_fit(wasapi_t *w, UINT64 frames, UINT64 qpc)
{
   double x, y, d;

   if (!qpc || !w->rate)
      return;

   if (!w->clk_have_anchor)
   {
      w->clk_anchor_pos   = frames;
      w->clk_anchor_qpc   = qpc;
      w->clk_have_anchor  = 1;
      w->clk_sx = w->clk_sy = w->clk_sxx = w->clk_sxy = w->clk_n = 0.0;
      return;
   }
   if (qpc <= w->clk_anchor_qpc || frames < w->clk_anchor_pos)
   {
      /* The stream restarted, or the timestamp did not move. */
      w->clk_anchor_pos = frames;
      w->clk_anchor_qpc = qpc;
      w->clk_sx = w->clk_sy = w->clk_sxx = w->clk_sxy = w->clk_n = 0.0;
      return;
   }

   /* QPC positions here are in 100 ns units, which the interface
    * specifies - not the raw counter, so no frequency is needed. */
   x = (double)(qpc - w->clk_anchor_qpc) / 10000000.0;
   y = (double)(frames - w->clk_anchor_pos);

   w->clk_sx  += x;
   w->clk_sy  += y;
   w->clk_sxx += x * x;
   w->clk_sxy += x * y;
   w->clk_n   += 1.0;

   d = w->clk_n * w->clk_sxx - w->clk_sx * w->clk_sx;
   if (x >= 1.0 && d > 0.0)
   {
      double slope = (w->clk_n * w->clk_sxy - w->clk_sx * w->clk_sy) / d;
      double ppm   = (slope / (double)w->rate - 1.0) * 1000000.0;
      if (ppm > -100000.0 && ppm < 100000.0)
      {
         w->clk_ppm   = (int)ppm;
         w->clk_valid = 1;
      }
   }
}

#endif

static enum audio_thread_grant wasapi_thread_grant(void *wh)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   if (!w)
      return AUDIO_THREAD_GRANT_NONE;
   return (enum audio_thread_grant)retro_atomic_load_acquire_int(
         &w->pump_grant);
#else
   (void)wh;
   return AUDIO_THREAD_GRANT_NONE;
#endif
}

/* The device clock, for the statistics overlay. */
static bool wasapi_device_clock_ppm(void *wh, double *ppm)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   if (!w || !w->clk_valid)
      return false;
   *ppm = (double)w->clk_ppm;
   return true;
#else
   (void)wh;
   (void)ppm;
   return false;
#endif
}

static size_t wasapi_frames_consumed(void *wh)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;

   if (w)
   {
      UINT64  pos = 0, qpc = 0;
      /* The hardware's position, in frames, where the endpoint reports
       * it. Nothing to convert and nothing to infer. */
      if (w->clock2 && SUCCEEDED(
               _IAudioClock2_GetDevicePosition(w->clock2, &pos, &qpc)))
      {
         wasapi_clock_fit(w, pos - w->clock2_start, qpc);
         return (size_t)(pos - w->clock2_start);
      }

      /* Otherwise the stream's position, which is in units of the
       * clock's own frequency rather than in frames - the documentation
       * is explicit that they are not to be assumed the same - so it is
       * converted through that frequency and the rate the stream runs
       * at. */
      if (w->clock && w->clock_frequency && w->rate && SUCCEEDED(
               _IAudioClock_GetPosition(w->clock, &pos, &qpc)))
      {
         UINT64 frames = ((pos - w->clock_start) * (UINT64)w->rate)
            / w->clock_frequency;
         wasapi_clock_fit(w, frames, qpc);
         return (size_t)frames;
      }

      return (size_t)retro_atomic_load_acquire_64(&w->consumed);
   }
#endif
   return 0;
}

/* The service events counted and multiplied by a period, which is
 * what frames_consumed() returned outright before it had a clock to
 * read. Reported so the two can be compared, never acted on. */
static size_t wasapi_frames_consumed_fallback(void *wh)
{
#ifdef HAVE_THREADS
   wasapi_t *w = (wasapi_t*)wh;
   if (w)
      return (size_t)retro_atomic_load_acquire_64(&w->consumed);
#endif
   return 0;
}

static bool wasapi_presentation_position(void *wh,
      audio_presentation_position_t *position)
{
#ifdef WASAPI_PRESENTATION
   wasapi_t *w = (wasapi_t*)wh;
   uint64_t packed;
   if (!w || !w->presentation || !position) return false;
   packed = (uint64_t)retro_atomic_load_acquire_64(&w->presentation_position);
   memset(position, 0, sizeof(*position));
   position->epoch = 1;
   position->lend_complete = true;
   position->silence_continuous = true;
   position->written = w->presentation_written;
   position->played = packed >> 2;
   position->valid = (packed & 3) == 1;
   position->drained = (packed & 3) == 2 && position->played == position->written;
   position->failed = (packed & 3) == 3;
   return true;
#else
   (void)wh;
   (void)position;
   return false;
#endif
}

audio_driver_t audio_wasapi = {
   wasapi_init,
   wasapi_write,
   wasapi_stop,
   wasapi_start,
   wasapi_alive,
   wasapi_set_nonblock_state,
   wasapi_free,
   wasapi_use_float,
   "wasapi",
   wasapi_device_list_new,
   wasapi_device_list_free,
   wasapi_write_avail,
   wasapi_buffer_size,
   NULL, /* write_raw */
   wasapi_wait_writable,
   wasapi_frames_consumed,
   wasapi_underruns,
   wasapi_layout,
   wasapi_frames_consumed_fallback,
   wasapi_device_clock_ppm,
   wasapi_thread_grant,
   wasapi_write_begin,
   wasapi_write_end,
   wasapi_presentation_position,
   wasapi_set_pass_bytes,
   true, /* lend_complete */
   false, /* lend_tail_readable */
   wasapi_queue_write_avail,
   wasapi_lost
};
